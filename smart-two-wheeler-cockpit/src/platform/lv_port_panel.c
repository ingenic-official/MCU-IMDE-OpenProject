/**
 * @file lv_port_panel.c
 * @brief LVGL panel bring-up shared by the 8.x and 9.x ports.
 */
#include "lv_port_panel.h"
#include <string.h>
#include <os.h>

#include "board_lcd.h"
#include "board_pins.h"
#include "cpm_regs.h"
#include "dpu_regs.h"
#include "ll_cpm.h"
#include "fb_dpu.h"
#include "im_gpio.h"
#include "im_cache.h"
#include "im_log.h"
#include "im_time.h"

/* The SDK include path supplies fb_dpu.h.  Keep the project-private completion
 * extensions local to this adapter rather than widening the SDK public API. */
error_code_t fb_dpu_frame_end_count(uint64_t *count);
error_code_t fb_dpu_committed_end_count(uint64_t *count);
error_code_t fb_dpu_committed_frame_get(uint32_t *frame_index);
error_code_t fb_dpu_wait_committed(uint32_t timeout_ms);

#if defined(G32S105_DPU_QOS_HIGH)
/*
 * DPU_PCFG_RD_CTRL (0x2018):
 *   comp_arqos_min_val[4:3], comp_arqos_val[2:1], comp_arqos_ctrl[0].
 *
 * The reset value selects software QoS level 1. ARGB8888 scanout at
 * 1024x600 competes with CPU/LVGL stores in PSRAM, and level 1 lets the
 * display read fall behind. Raise the software value to 3 while retaining
 * minimum level 1 and preserving fields outside the documented low five bits.
 */
static void raise_dpu_read_qos(void)
{
    const uint32_t field_mask = 0x1FU;
    const uint32_t high_qos = (1U << 3U) | (3U << 1U) | 1U;
    const uint32_t before = DPU->pcfg_rd_ctrl;
    const uint32_t after = (before & ~field_mask) | high_qos;

    DPU->pcfg_rd_ctrl = after;
    IM_LOGI("LVGL panel: DPU read QoS 0x%08x -> 0x%08x "
            "(software value 3, minimum 1; protects scanout)",
            (unsigned int)before, (unsigned int)after);

    /*
     * MPRIO0 CH4 is AHB1_X1, the PSRAM port used by DPU/ISP. MPRIO1 X1M0
     * and X1M1 are its two DPU AXI masters. Raise only those DPU fields.
     * Other masters retain their existing arbitration levels.
     */
    const uint32_t mprio0_before = ll_cpm_get_mprio0();
    const uint32_t mprio1_before = ll_cpm_get_mprio1();
    ll_cpm_set_mprio0_ch4_priority(7U);
    ll_cpm_set_mprio1_x1m0_priority(3U);
    ll_cpm_set_mprio1_x1m1_priority(3U);
    IM_LOGI("LVGL panel: PSRAM DPU priority MPRIO0 0x%08x -> 0x%08x "
            "(AHB1_X1=%u), MPRIO1 0x%08x -> 0x%08x (DPU=%u/%u)",
            (unsigned int)mprio0_before, (unsigned int)ll_cpm_get_mprio0(),
            (unsigned int)ll_cpm_get_mprio0_ch4_priority(),
            (unsigned int)mprio1_before, (unsigned int)ll_cpm_get_mprio1(),
            (unsigned int)ll_cpm_get_mprio1_x1m0_priority(),
            (unsigned int)ll_cpm_get_mprio1_x1m1_priority());
}
#endif

static fb_handle_t *s_fb_handle;
static fb_info_t s_fb_info;
static const lcd_panel_t *s_panel;
static void *s_external_owner;
static uint32_t s_cookie, s_next_cookie, s_native_index;
static bool s_native_valid, s_native_fault;
static bool s_stop_unknown;
static bool s_native_restored;

static error_code_t stop_panel(void)
{
    error_code_t ret;
    /* Failed driver stop is not recoverable by repeating its idempotent API. */
    if (s_stop_unknown) {
        return IM_ERR_INVALID_STATE;
    }
    ret = fb_disable(s_fb_handle);
    if (ret != IM_OK) {
        s_stop_unknown = true;
    }
    return ret;
}

static error_code_t ensure_native_blank(void)
{
    const uint32_t frame_bytes = s_fb_info.bytes_per_frame;
    uint32_t slot;

    if (!s_fb_info.fb_mem || (s_fb_info.frame_count == 0U) ||
        (frame_bytes == 0U)) {
        return IM_ERR_NOT_READY;
    }
    /*
     * The backlight is dark during OFF. Clearing every DPU-owned frame here
     * prevents a retained DSI descriptor from exposing the previous session
     * while the next splash acquires the panel.
     */
    for (slot = 0U; slot < s_fb_info.frame_count; slot++) {
        uint8_t *dst = (uint8_t *)s_fb_info.fb_mem +
                       (size_t)slot * frame_bytes;

        memset(dst, 0, frame_bytes);
        sys_cache_data_clean_by_addr(dst, frame_bytes);
    }
    return IM_OK;
}

error_code_t lv_port_panel_init(const lcd_panel_t *panel)
{
    error_code_t ret;

    if (s_fb_handle) {
        return IM_ERR_ALREADY_EXISTS;
    }

    ret = fb_dpu_register(panel);
    if (ret != IM_OK && ret != IM_ERR_ALREADY_REGISTERED) {
        IM_LOGE("LVGL panel: fb_dpu_register failed ret=%d", (int)ret);
        return ret;
    }

    ret = fb_open("fb0", &s_fb_handle);
    if (ret != IM_OK) {
        IM_LOGE("LVGL panel: fb_open failed ret=%d", (int)ret);
        return ret;
    }

    ret = fb_enable(s_fb_handle);
    if (ret != IM_OK) {
        IM_LOGE("LVGL panel: fb_enable failed ret=%d", (int)ret);
        goto close_fb;
    }

#if defined(G32S105_DPU_QOS_HIGH)
    raise_dpu_read_qos();
#endif

    ret = fb_get_info(s_fb_handle, &s_fb_info);
    if (ret != IM_OK) {
        IM_LOGE("LVGL panel: fb_get_info failed ret=%d", (int)ret);
        goto close_fb;
    }

    ret = ensure_native_blank();
    if (ret != IM_OK) {
        IM_LOGE("LVGL panel: native blank failed ret=%d", (int)ret);
        goto close_fb;
    }

    if ((s_fb_info.format != FB_PIXEL_FORMAT_RGB565) &&
        (s_fb_info.format != FB_PIXEL_FORMAT_ARGB8888)) {
        IM_LOGE("LVGL panel: unsupported format=%d", (int)s_fb_info.format);
        ret = IM_ERR_UNSUPPORTED;
        goto close_fb;
    }

    IM_LOGI("LVGL panel: ready %ux%u bpl=%u frames=%u",
            (unsigned int)s_fb_info.width,
            (unsigned int)s_fb_info.height,
            (unsigned int)s_fb_info.bytes_per_line,
            (unsigned int)s_fb_info.frame_count);

    s_panel = panel;
    return IM_OK;

/* Any failure after fb_open must close the handle to avoid leaking it. */
close_fb:
    /* Preserve a failed rollback for checked deinit to retry. */
    if (stop_panel() == IM_OK && fb_close(s_fb_handle) == IM_OK) {
        s_fb_handle = NULL;
        memset(&s_fb_info, 0, sizeof(s_fb_info));
    }
    return ret;
}

const lcd_panel_t *lv_port_panel_get_panel(void)
{
    return s_panel;
}

error_code_t lv_port_panel_backlight_set(bool enabled)
{
    if (!s_fb_handle) {
        return IM_ERR_NOT_READY;
    }
    return board_lcd_backlight_set(enabled);
}

uint32_t lv_port_panel_get_width(void)
{
    return (uint32_t)s_fb_info.width;
}

uint32_t lv_port_panel_get_height(void)
{
    return (uint32_t)s_fb_info.height;
}

uint32_t lv_port_panel_get_bytes_per_line(void)
{
    return s_fb_info.bytes_per_line;
}

uint32_t lv_port_panel_get_bytes_per_frame(void)
{
    return s_fb_info.bytes_per_frame;
}

uint32_t lv_port_panel_get_frame_count(void)
{
    return s_fb_info.frame_count;
}

uint8_t *lv_port_panel_get_mem(void)
{
    return (uint8_t *)s_fb_info.fb_mem;
}

error_code_t lv_port_panel_wait_presented(uint32_t frame_index)
{
    uint32_t committed_frame;
    error_code_t ret;

    if (frame_index >= lv_port_panel_get_frame_count()) {
        return IM_ERR_INVALID_PARAM;
    }
    ret = fb_dpu_committed_frame_get(&committed_frame);
    if ((ret != IM_OK) || (committed_frame != frame_index)) {
        return (ret != IM_OK) ? ret : IM_ERR_INVALID_STATE;
    }
    return fb_dpu_wait_committed(100U);
}

error_code_t lv_port_panel_pan_display(uint32_t frame_index)
{
    return lv_port_panel_pan_display_ex(frame_index, FB_PAN_FLAG_NONE);
}

error_code_t lv_port_panel_pan_display_ex(uint32_t frame_index,
                                          uint32_t flags)
{
    error_code_t ret;
    if (s_external_owner) {
        return IM_ERR_BUSY;
    }
    ret = fb_pan_display_ex(s_fb_handle, frame_index, flags);
    if (ret == IM_OK) {
        s_native_index = frame_index;
        s_native_valid = true;
    } else {
        s_native_fault = true;
    }
    return ret;
}

fb_handle_t *lv_port_panel_get_fb_handle(void)
{
    return s_fb_handle;
}

error_code_t lv_port_panel_deinit(void)
{
    error_code_t ret;
    if (s_external_owner) {
        return IM_ERR_BUSY;
    }
    if (!s_fb_handle) {
        return IM_OK;
    }
    ret = stop_panel();
    if (ret != IM_OK) {
        return ret;
    }
    ret = fb_close(s_fb_handle);
    if (ret != IM_OK) {
        return ret;
    }
    s_fb_handle = NULL;
    s_panel = NULL;
    s_fb_info = (fb_info_t){0};
    s_native_fault = false;
    s_native_valid = false;
    return IM_OK;
}

bool lv_port_panel_is_borrowed(void)
{
    bool busy;
    os_enter_critical();
    busy = s_external_owner != NULL;
    os_exit_critical();
    return busy;
}

error_code_t lv_port_panel_begin_external(void *owner, lv_port_panel_lease_t *lease_out)
{
    error_code_t ret;

    if (!owner || !lease_out || !s_fb_handle) {
        return IM_ERR_INVALID_PARAM;
    }
    /* A stale native descriptor must only be able to expose black while the
     * external owner installs its first descriptor. */
    ret = ensure_native_blank();
    if (ret != IM_OK) {
        return ret;
    }
    os_enter_critical();
    if (s_external_owner || s_next_cookie == UINT32_MAX) {
        os_exit_critical();
        return IM_ERR_BUSY;
    }
    s_external_owner = owner;
    s_cookie = ++s_next_cookie;
    s_native_restored = false;
    lease_out->handle = s_fb_handle;
    lease_out->cookie = s_cookie;
    os_exit_critical();
    return IM_OK;
}

error_code_t lv_port_panel_end_external(void *owner, uint32_t cookie)
{
    os_enter_critical();
    if (!owner || owner != s_external_owner || cookie != s_cookie) {
        os_exit_critical();
        return IM_ERR_INVALID_PARAM;
    }
    if (!s_native_restored || s_native_fault || s_stop_unknown) {
        os_exit_critical();
        return IM_ERR_NOT_READY;
    }
    s_external_owner = NULL;
    s_cookie = 0;
    s_native_restored = false;
    os_exit_critical();
    return IM_OK;
}

static uint32_t panel_bytes_per_pixel(void)
{
    return (s_fb_info.format == FB_PIXEL_FORMAT_RGB565) ? 2U : 4U;
}

static error_code_t validate_pixels(uint32_t slot, const void *pixels,
                                    uint32_t stride, uint32_t width, uint32_t height)
{
    uint64_t row_bytes = (uint64_t)s_fb_info.width * panel_bytes_per_pixel();
    if (!s_fb_info.fb_mem || slot >= s_fb_info.frame_count ||
        row_bytes > s_fb_info.bytes_per_line || !s_fb_info.bytes_per_line ||
        (uint64_t)s_fb_info.bytes_per_line * s_fb_info.height > s_fb_info.bytes_per_frame) {
        return IM_ERR_INVALID_PARAM;
    }
    if (pixels && (width != s_fb_info.width || height != s_fb_info.height ||
                   stride < row_bytes)) {
        return IM_ERR_INVALID_PARAM;
    }
    return IM_OK;
}

static error_code_t copy_pixels(uint32_t slot, const void *pixels,
                                uint32_t stride, uint32_t width, uint32_t height)
{
    uint8_t *dst;
    uint32_t row;
    uint64_t row_bytes = (uint64_t)s_fb_info.width * panel_bytes_per_pixel();
    error_code_t ret;

    ret = validate_pixels(slot, pixels, stride, width, height);
    if (ret != IM_OK) {
        return ret;
    }
    dst = (uint8_t *)s_fb_info.fb_mem + (size_t)slot * s_fb_info.bytes_per_frame;
    if (!pixels) {
        memset(dst, 0, s_fb_info.bytes_per_frame);
    } else {
        for (row = 0; row < height; ++row) {
            memcpy(dst + (size_t)row * s_fb_info.bytes_per_line,
                   (const uint8_t *)pixels + (size_t)row * stride, (size_t)row_bytes);
        }
    }
    return IM_OK;
}

error_code_t lv_port_panel_copy_native(const void *pixels, uint32_t stride,
                                       uint32_t width, uint32_t height)
{
    uint32_t slot;
    error_code_t ret;
    if (s_external_owner) {
        return IM_ERR_BUSY;
    }
    if (s_native_fault) {
        return IM_ERR_INVALID_STATE;
    }
    if (!pixels || s_fb_info.frame_count < 2U) {
        return IM_ERR_UNSUPPORTED;
    }
    slot = s_native_valid ? s_native_index ^ 1U : 0U;
    ret = copy_pixels(slot, pixels, stride, width, height);
    if (ret != IM_OK) {
        return ret;
    }
    return lv_port_panel_pan_display(slot);
}

error_code_t lv_port_panel_restore_native(void *owner, uint32_t cookie,
    const void *pixels, uint32_t stride, uint32_t width, uint32_t height)
{
    error_code_t ret;
    if (!owner || owner != s_external_owner || cookie != s_cookie) {
        return IM_ERR_INVALID_PARAM;
    }

    /* A new attempt must not inherit an earlier success. */
    s_native_restored = false;
    ret = validate_pixels(0U, pixels, stride, width, height);
    if (ret != IM_OK) {
        return ret;
    }

    /*
     * The splash owns the DPU while active.  Switch the framebuffer back to
     * its native memory source.  Keep the DPU enabled; the backend's
     * disable_config() removes the user layer without power-cycling LCD_3V3.
     */
    ret = fb_disable_config(s_fb_handle);
    if (ret != IM_OK) {
        goto fail;
    }
    ret = copy_pixels(0U, pixels, stride, width, height);
    if (ret != IM_OK) {
        goto fail;
    }
    ret = fb_pan_display(s_fb_handle, 0U);
    if (ret != IM_OK) {
        goto fail;
    }

    s_native_index = 0U;
    s_native_valid = true;
    s_native_fault = false;
    s_native_restored = true;
    return IM_OK;

fail:
    s_native_fault = true;
    return ret;
}

bool lv_port_panel_external_restore_failed(void)
{
    bool failed;

    os_enter_critical();
    failed = s_external_owner != NULL && s_native_fault;
    os_exit_critical();
    return failed;
}
