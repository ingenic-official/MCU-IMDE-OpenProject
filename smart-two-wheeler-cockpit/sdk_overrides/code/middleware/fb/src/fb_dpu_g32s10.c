/**
 * @file fb_dpu_g32s10.c
 * @brief DPU-backed framebuffer device.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "hal_dpu.h"
#include "hal_dsi.h"
#include "im_utils.h"
#include "im_cache.h"
#include "im_check.h"
#include "im_log.h"
#include "im_time.h"
#include "fb_dpu.h"
#include "fb.h"
#include "os.h"
#include "irqflags.h"

#define FB_DPU_FRAME_COUNT     2U
#define FB_DPU_NV_Y_ALIGN      8U
#define FB_DPU_FRAME_ALIGN     8U
#define FB_DPU_DESC_FIELD_MAX  (DPU_SIZE_WIDTH_MASK >> DPU_SIZE_WIDTH_SHIFT)
#define FB_DPU_SLCD_TIMEOUT_US 100000U
#define FB_DPU_SLCD_DRAIN_US   10000U
#define FB_DPU_DSI_TIMEOUT_US  100000U
#define FB_DPU_WAIT_DONE_MS    300U
#define FB_DPU_PAN_WAIT_MS     80U
#define FB_DPU_IRQ_MASK        (HAL_DPU_IRQ_DISPLAY_END | HAL_DPU_IRQ_TFT_UNDERRUN)

/* MIPI DCS minimum waits after sleep-out (0x11) and display-on (0x29). */
#define FB_DSI_SLEEP_OUT_DELAY_MS  120U
#define FB_DSI_DISPLAY_ON_DELAY_MS 20U

typedef struct {
    dpu_regs_t *dpux;
    const lcd_panel_t *panel;
    fb_info_t info;
    fb_layer_config_t user_config;

    critical_thread_cond_t done_cond;
    thread_waiter_t done_waiter;
    mutex_t cfg_lock;
    mutex_t submit_lock;
    bool is_enabled;
    bool is_open;
    bool has_user_config;
    bool user_config_enabled;
    fb_layer_source_t input_source;
    volatile bool frame_in_flight;  /* a committed frame is still being scanned */
    volatile uint64_t eod_generation; /* incremented at every DISPLAY_END */
    volatile uint64_t committed_generation; /* EOD target after commit */
    volatile uint32_t committed_frame_index; /* diagnostic ownership token */
    volatile uint32_t last_irq_status;
    volatile uint32_t underrun_count;
    uint32_t underrun_reported_count;
    uint32_t underrun_last_log_ms;
    volatile uint32_t internal_clean_hint_count;
    volatile uint32_t commit_clean_skip_count;
    volatile uint32_t commit_clean_count;
    volatile uint32_t commit_clean_last_us;
    volatile uint64_t commit_clean_total_us;
} fb_dpu_state_t;

static fb_dpu_state_t s_fb_dpu_state = {
    .dpux        = DPU,
    .done_cond   = __CRITICAL_THREAD_COND_INITIALIZER(s_fb_dpu_state.done_cond),
    .cfg_lock    = __MUTEX_INITIALIZER(s_fb_dpu_state.cfg_lock),
    .submit_lock = __MUTEX_INITIALIZER(s_fb_dpu_state.submit_lock),
};

static bool fb_dpu_format_is_yuv420(fb_pixel_format_t format)
{
    return (format == FB_PIXEL_FORMAT_NV12) || (format == FB_PIXEL_FORMAT_NV21);
}

static bool fb_dpu_format_is_supported(fb_pixel_format_t format)
{
    switch (format) {
    case FB_PIXEL_FORMAT_RGB555:
    case FB_PIXEL_FORMAT_ARGB1555:
    case FB_PIXEL_FORMAT_RGB565:
    case FB_PIXEL_FORMAT_RGB888:
    case FB_PIXEL_FORMAT_ARGB8888:
    case FB_PIXEL_FORMAT_NV12:
    case FB_PIXEL_FORMAT_NV21:
    case FB_PIXEL_FORMAT_YUV422:
        return true;
    default:
        return false;
    }
}

static bool fb_dpu_addr_is_aligned(const void *addr, uint32_t align)
{
    return (((uintptr_t)addr & (uintptr_t)(align - 1U)) == 0U);
}

static error_code_t fb_dpu_validate_panel(const lcd_panel_t *panel)
{
    IM_PARAM_CHECK(panel->ops != NULL);
    IM_PARAM_CHECK(panel->ops->power_on != NULL);
    IM_PARAM_CHECK((panel->interface == LCD_PANEL_IF_SLCD) ||
                   (panel->interface == LCD_PANEL_IF_TFT) ||
                   (panel->interface == LCD_PANEL_IF_DSI));
    IM_PARAM_CHECK(fb_dpu_format_is_supported(panel->default_fb_format));
#ifndef CONFIG_DRIVER_DSI
    IM_PARAM_CHECK(panel->interface != LCD_PANEL_IF_DSI);
#endif

    return IM_OK;
}

static error_code_t fb_dpu_setup_info(fb_dpu_state_t *state)
{
    const lcd_panel_t *panel = state->panel;
    fb_pixel_format_t format = panel->default_fb_format;
    uint16_t width = panel->timing.hactive;
    uint16_t height = panel->timing.vactive;
    uint64_t bytes_per_line;
    uint64_t bytes_per_frame;
    uint8_t bytes_per_pixel = hal_dpu_packed_bytes_per_pixel(format);
    bool is_yuv420 = fb_dpu_format_is_yuv420(format);
    bool config_is_valid;
    bool info_size_is_valid;

    config_is_valid = (width != 0U) && (height != 0U) && (width <= FB_DPU_DESC_FIELD_MAX) &&
                      (height <= FB_DPU_DESC_FIELD_MAX);
    if (is_yuv420) {
        config_is_valid = config_is_valid && ((width & 1U) == 0U) && ((height & 1U) == 0U);
    } else {
        config_is_valid = config_is_valid && (bytes_per_pixel != 0U);
        if (format == FB_PIXEL_FORMAT_YUV422) {
            config_is_valid = config_is_valid && ((width & 1U) == 0U);
        }
    }
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, config_is_valid, IM_ERR_INVALID_PARAM);

    if (is_yuv420) {
        bytes_per_line  = width;
        bytes_per_frame = IM_ALIGN_UP(bytes_per_line * height, FB_DPU_FRAME_ALIGN);
        bytes_per_frame += bytes_per_line * (height / 2U);
    } else {
        bytes_per_line  = (uint64_t)width * bytes_per_pixel;
        bytes_per_frame = bytes_per_line * height;
    }
    info_size_is_valid = (bytes_per_line <= UINT32_MAX) &&
                         (bytes_per_frame <= (UINT32_MAX - (FB_DPU_FRAME_ALIGN - 1U)));
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, info_size_is_valid, IM_ERR_INVALID_PARAM);

    state->info.width  = width;
    state->info.height = height;
    state->info.format = format;
    state->info.bytes_per_line  = (uint32_t)bytes_per_line;
    state->info.bytes_per_frame = IM_ALIGN_UP((uint32_t)bytes_per_frame, FB_DPU_FRAME_ALIGN);
    state->info.frame_count     = FB_DPU_FRAME_COUNT;

    return IM_OK;
}

static error_code_t fb_dpu_alloc_mem(fb_dpu_state_t *state)
{
    uint64_t calc = (uint64_t)state->info.bytes_per_frame * state->info.frame_count;
    uint32_t size_bytes;

    if (state->info.fb_mem != NULL) {
        return IM_OK;
    }
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, calc <= UINT32_MAX, IM_ERR_INVALID_PARAM);

    size_bytes = (uint32_t)calc;

    state->info.fb_mem = sys_cache_aligned_malloc(size_bytes);
    if (state->info.fb_mem == NULL) {
        return IM_ERR_NO_MEMORY;
    }

    memset(state->info.fb_mem, 0, size_bytes);

    return IM_OK;
}

static void fb_dpu_free_mem(fb_dpu_state_t *state)
{
    if (state->info.fb_mem != NULL) {
        sys_cache_free(state->info.fb_mem);
        state->info.fb_mem = NULL;
    }
}

/*
 * Wait until the currently in-flight frame (if any) has finished scanning.
 *
 * state->frame_in_flight is set when a frame is committed and cleared by the
 * DISPLAY_END (EOD) interrupt, so this always waits for exactly the frame that
 * is currently being scanned; an EOD left over from an earlier frame cannot
 * satisfy it.  On return that frame is fully scanned, so its descriptor and
 * pixel buffer are free to be rewritten.
 *
 * Used before a commit on command-mode panels (SLCD: the descriptor must not be
 * re-pointed while the previous frame is still scanning) and after a commit on
 * video-mode panels (TFT/DSI: to block until this frame's display-end).
 *
 * SLCD (FRM_CFG_END=1: scan one frame, then stop) emits exactly one EOD per
 * commit.  TFT/DSI (FRM_CFG_END=0: continuous scan) emit an EOD every frame.
 */
static error_code_t fb_dpu_retire_frame(fb_dpu_state_t *state)
{
    error_code_t ret = IM_OK;
    uint32_t status = 0U;
    const uint64_t deadline_us =
        sys_time_get_us() + ((uint64_t)FB_DPU_WAIT_DONE_MS * 1000ULL);

    os_enter_critical();
    while (state->frame_in_flight) {
        const uint64_t now_us = sys_time_get_us();

        if (now_us >= deadline_us) {
            ret = IM_ERR_TIMEOUT;
            /* The frame is still owned by scanout.  Keep the in-flight state
             * set so neither this path nor a later SLCD commit can reuse its
             * descriptor while recovery is attempted. */
            break;
        }
        (void)os_critical_thread_cond_wait_until(&state->done_cond,
                                                  deadline_us);
    }
    os_exit_critical();

    if (ret == IM_ERR_TIMEOUT) {
        (void)hal_dpu_get_status(state->dpux, &status);
        IM_LOGE("fb_dpu_retire_frame timeout: DC_ST=0x%08x last_irq=0x%08x",
                (unsigned int)status, (unsigned int)state->last_irq_status);
    }

    return ret;
}

error_code_t fb_dpu_wait_committed(uint32_t timeout_ms)
{
    fb_dpu_state_t *state = &s_fb_dpu_state;
    const uint64_t deadline_us =
        sys_time_get_us() + ((uint64_t)timeout_ms * 1000ULL);
    error_code_t ret = IM_OK;

    os_enter_critical();
    while (state->eod_generation < state->committed_generation) {
        if (sys_time_get_us() >= deadline_us) {
            ret = IM_ERR_TIMEOUT;
            break;
        }
        (void)os_critical_thread_cond_wait_until(&state->done_cond,
                                                  deadline_us);
    }
    os_exit_critical();

    return ret;
}

static void fb_dpu_irq(dpu_regs_t *dpux, uint32_t irq_status, void *user_ctx)
{
    fb_dpu_state_t *state = (fb_dpu_state_t *)user_ctx;

    if ((state == NULL) || (state->dpux != dpux)) {
        return;
    }

    state->last_irq_status = irq_status;

    /*
     * TFT underrun indicates a display-pipeline stall (TFT fetch fell behind); it
     * is a hardware error signal, not a finished frame. Do not wake the frame
     * waiter and do not log here: the SDK logger performs blocking UART writes,
     * so logging at the display interrupt rate starves every task. The count is
     * reported from fb_dpu_pan_display() in task context instead.
     */
    if ((irq_status & HAL_DPU_IRQ_TFT_UNDERRUN) != 0U) {
        state->underrun_count++;
    }

    if ((irq_status & HAL_DPU_IRQ_DISPLAY_END) != 0U) {
        state->eod_generation++;
        state->frame_in_flight = false;
        os_critical_thread_cond_signal(&state->done_cond);
        os_thread_waiter_wakeup(&state->done_waiter);
    }
}

static void fb_dpu_report_underruns(fb_dpu_state_t *state)
{
    uint32_t count;
    uint32_t now_ms;

    if (state == NULL) {
        return;
    }
    os_enter_critical();
    count = state->underrun_count;
    os_exit_critical();
    now_ms = sys_time_get_ms();
    if ((count != state->underrun_reported_count) &&
        ((state->underrun_last_log_ms == 0U) ||
         ((uint32_t)(now_ms - state->underrun_last_log_ms) >= 1000U))) {
        IM_LOGE("fb: lcd tft underrun total=%u",
                (unsigned int)count);
        state->underrun_reported_count = count;
        state->underrun_last_log_ms = now_ms;
    }
}

#ifdef CONFIG_DRIVER_DSI
static error_code_t fb_dpu_send_dsi_dcs_short(const lcd_panel_t *panel, uint8_t command)
{
    const lcd_panel_dsi_packet_t packet = {
        .packet_type    = HAL_DSI_PACKET_DCS_SHORT_WRITE_0_PARAM,
        .cmd0_or_wc_lsb = command,
        .cmd1_or_wc_msb = 0U,
        .payload        = NULL,
        .payload_len    = 0U,
    };

    return hal_dsi_send_packet(MIPI_DSI, panel->dsi.virtual_channel, &packet,
                               FB_DPU_DSI_TIMEOUT_US);
}

static error_code_t fb_dpu_start_dsi_panel(const lcd_panel_t *panel)
{
    error_code_t ret;

    ret = hal_dsi_send_init_packets(MIPI_DSI, panel, FB_DPU_DSI_TIMEOUT_US);
    if (ret != IM_OK) {
        return ret;
    }

    /* Panels that run their own sleep-out/display-on sequence carry those
     * commands (and their delays) in dsi_init_packets; do not inject them. */
    if ((panel->dsi_init_includes & LCD_PANEL_DSI_INIT_INCLUDES_SLEEP_OUT) == 0U) {
        ret = fb_dpu_send_dsi_dcs_short(panel, 0x11U);
        if (ret != IM_OK) {
            return ret;
        }
        os_msleep(FB_DSI_SLEEP_OUT_DELAY_MS);
    }

    if ((panel->dsi_init_includes & LCD_PANEL_DSI_INIT_INCLUDES_DISPLAY_ON) == 0U) {
        ret = fb_dpu_send_dsi_dcs_short(panel, 0x29U);
        if (ret != IM_OK) {
            return ret;
        }
        os_msleep(FB_DSI_DISPLAY_ON_DELAY_MS);
    }

    return hal_dsi_enter_video_mode(MIPI_DSI, panel);
}

static error_code_t fb_dpu_stop_dsi_panel(const lcd_panel_t *panel)
{
    error_code_t ret;
    error_code_t sleep_ret;

    ret = hal_dsi_enter_command_mode(MIPI_DSI);
    if (ret != IM_OK) {
        return ret;
    }

    ret = fb_dpu_send_dsi_dcs_short(panel, 0x28U);
    sleep_ret = fb_dpu_send_dsi_dcs_short(panel, 0x10U);

    return (ret != IM_OK) ? ret : sleep_ret;
}
#endif

static error_code_t fb_dpu_link_init(const fb_dpu_state_t *state)
{
#ifdef CONFIG_DRIVER_DSI
    if (state->panel->interface == LCD_PANEL_IF_DSI) {
        return hal_dsi_init(MIPI_DSI, MIPI_DPHY_TX, state->panel);
    }
    return hal_dsi_ttl_mode_init(MIPI_DSI, MIPI_DPHY_TX);
#else
    (void)state;
#endif

    return IM_OK;
}

static error_code_t fb_dpu_link_start(const fb_dpu_state_t *state)
{
#ifdef CONFIG_DRIVER_DSI
    if (state->panel->interface == LCD_PANEL_IF_DSI) {
        return fb_dpu_start_dsi_panel(state->panel);
    }
#else
    (void)state;
#endif

    return IM_OK;
}

static error_code_t fb_dpu_link_stop(const fb_dpu_state_t *state)
{
#ifdef CONFIG_DRIVER_DSI
    if (state->panel->interface == LCD_PANEL_IF_DSI) {
        return fb_dpu_stop_dsi_panel(state->panel);
    }
#else
    (void)state;
#endif

    return IM_OK;
}

static error_code_t fb_dpu_link_deinit(const fb_dpu_state_t *state)
{
#ifdef CONFIG_DRIVER_DSI
    if (state->panel->interface == LCD_PANEL_IF_DSI) {
        return hal_dsi_deinit(MIPI_DSI);
    }
    return hal_dsi_ttl_mode_deinit(MIPI_DSI, MIPI_DPHY_TX);
#else
    (void)state;
#endif

    return IM_OK;
}

static error_code_t fb_dpu_init_controller(fb_dpu_state_t *state)
{
    const hal_dpu_config_t config = {
        .output             = (state->panel->interface == LCD_PANEL_IF_SLCD) ? HAL_DPU_OUTPUT_SLCD
                                                                             : HAL_DPU_OUTPUT_TFT,
        /* The validated board setting is 16 beats for every panel. */
        .burst_len          = HAL_DPU_BURST_LEN_16,
        .direct_mode_enable = false,
        .callback           = fb_dpu_irq,
        .callback_user_ctx  = state,
        .irq_priority       = HAL_PLIC_PRIORITY_1,
        .panel              = state->panel,
    };

    IM_PARAM_CHECK(state->panel != NULL);
    return hal_dpu_init(state->dpux, &config);
}

/* YUV 图层的默认 YUV->RGB 转换系数。 */
static const hal_dpu_csc_config_t s_fb_dpu_default_csc = {
    .mult_y  = 0x4A8U, /* 1.164 * 1024 */
    .mult_rv = 0x662U, /* 1.596 * 1024 */
    .mult_gu = 0x190U, /* 0.391 * 1024 */
    .mult_gv = 0x341U, /* 0.813 * 1024 */
    .mult_bu = 0x812U, /* 2.018 * 1024 */
    .sub_y   = 0x00U,  /* spec: 0 in every preset */
    .sub_uv  = 0x80U,  /* chroma is centred on 128 */
};

static error_code_t fb_dpu_config_default_csc(fb_dpu_state_t *state)
{
    return hal_dpu_config_csc(state->dpux, &s_fb_dpu_default_csc);
}

static error_code_t fb_dpu_configure_panel(fb_dpu_state_t *state)
{
    switch (state->panel->interface) {
    case LCD_PANEL_IF_SLCD: {
        error_code_t ret = hal_dpu_config_slcd(state->dpux, state->panel);

        if (ret != IM_OK) {
            return ret;
        }
        return hal_dpu_slcd_send_init_table(state->dpux, state->panel, FB_DPU_SLCD_TIMEOUT_US);
    }
    case LCD_PANEL_IF_TFT:
    case LCD_PANEL_IF_DSI:
        return hal_dpu_config_tft(state->dpux, state->panel);
    default:
        return IM_ERR_INVALID_PARAM;
    }
}

static error_code_t fb_dpu_enable_frame_irq(fb_dpu_state_t *state)
{
    error_code_t ret;

    ret = hal_dpu_clear_irq_status(state->dpux, DPU_IRQ_MASK_ALL);
    if (ret != IM_OK) {
        return ret;
    }

    return hal_dpu_enable_irq(state->dpux, FB_DPU_IRQ_MASK);
}

static error_code_t fb_dpu_init_hw(fb_dpu_state_t *state)
{
    error_code_t ret;

    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->panel != NULL, IM_ERR_NOT_READY);

    ret = state->panel->ops->power_on(state->panel);
    if (ret != IM_OK) {
        IM_LOGE("panel power_on failed: %d", (int)ret);
        return ret;
    }

    ret = fb_dpu_link_init(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_link_init failed: %d", (int)ret);
        goto err_power_off;
    }

    ret = fb_dpu_init_controller(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_init_controller failed: %d", (int)ret);
        goto err_deinit_dsi;
    }

    ret = fb_dpu_config_default_csc(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_config_default_csc failed: %d", (int)ret);
        goto err_deinit_dpu;
    }

    ret = fb_dpu_configure_panel(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_configure_panel failed: %d", (int)ret);
        goto err_deinit_dpu;
    }

    ret = fb_dpu_link_start(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_link_start failed: %d", (int)ret);
        goto err_deinit_dpu;
    }

    ret = fb_dpu_enable_frame_irq(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_enable_frame_irq failed: %d", (int)ret);
        goto err_stop_dsi_panel;
    }

    return IM_OK;

err_stop_dsi_panel:
    (void)hal_dpu_deinit(state->dpux);
    (void)fb_dpu_link_stop(state);
    goto err_deinit_dsi;

err_deinit_dpu:
    (void)hal_dpu_deinit(state->dpux);

err_deinit_dsi:
    (void)fb_dpu_link_deinit(state);

err_power_off:
    if (state->panel->ops->power_off != NULL) {
        (void)state->panel->ops->power_off(state->panel);
    }

    return ret;
}

static bool fb_dpu_plane_size_is_valid(uint32_t stride_bytes, uint16_t height)
{
    return ((uint64_t)stride_bytes * height) <= SIZE_MAX;
}

static error_code_t fb_dpu_validate_user_config(const fb_dpu_state_t *state,
                                                const fb_layer_config_t *config)
{
    uint32_t min_stride;
    uint8_t bytes_per_pixel;

    IM_PARAM_CHECK(state != NULL);
    IM_PARAM_CHECK(config != NULL);
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);

    if (config->source == FB_LAYER_SOURCE_IPU) {
        IM_PARAM_CHECK(config->width != 0U);
        IM_PARAM_CHECK(config->height != 0U);
        IM_PARAM_CHECK(((uint32_t)config->xpos + config->width) <= state->info.width);
        IM_PARAM_CHECK(((uint32_t)config->ypos + config->height) <= state->info.height);
        return IM_OK;
    }
    IM_PARAM_CHECK(config->source == FB_LAYER_SOURCE_MEMORY);

    IM_PARAM_CHECK(fb_dpu_format_is_supported(config->format));
    IM_PARAM_CHECK(config->width != 0U);
    IM_PARAM_CHECK(config->height != 0U);
    IM_PARAM_CHECK(((uint32_t)config->xpos + config->width) <= state->info.width);
    IM_PARAM_CHECK(((uint32_t)config->ypos + config->height) <= state->info.height);

    if (fb_dpu_format_is_yuv420(config->format)) {
        IM_PARAM_CHECK(((config->width & 1U) == 0U) && ((config->height & 1U) == 0U));
        IM_PARAM_CHECK(config->y.addr != NULL);
        IM_PARAM_CHECK(config->uv.addr != NULL);
        IM_PARAM_CHECK(config->y.stride_bytes >= config->width);
        IM_PARAM_CHECK(config->uv.stride_bytes >= config->width);
        IM_PARAM_CHECK(config->y.stride_bytes <= FB_DPU_DESC_FIELD_MAX);
        IM_PARAM_CHECK(config->uv.stride_bytes <= FB_DPU_DESC_FIELD_MAX);
        IM_PARAM_CHECK(fb_dpu_addr_is_aligned(config->y.addr, FB_DPU_NV_Y_ALIGN));
        IM_PARAM_CHECK(fb_dpu_plane_size_is_valid(config->y.stride_bytes, config->height));
        IM_PARAM_CHECK(fb_dpu_plane_size_is_valid(config->uv.stride_bytes, config->height / 2U));
        return IM_OK;
    }

    bytes_per_pixel = hal_dpu_packed_bytes_per_pixel(config->format);
    IM_PARAM_CHECK(bytes_per_pixel != 0U);
    min_stride = (uint32_t)config->width * bytes_per_pixel;
    IM_PARAM_CHECK(config->rgb.addr != NULL);
    IM_PARAM_CHECK(config->rgb.stride_bytes >= min_stride);
    if (config->format == FB_PIXEL_FORMAT_YUV422) {
        IM_PARAM_CHECK((config->width & 1U) == 0U);
    }
    IM_PARAM_CHECK((config->rgb.stride_bytes % bytes_per_pixel) == 0U);
    IM_PARAM_CHECK((config->rgb.stride_bytes / bytes_per_pixel) <= FB_DPU_DESC_FIELD_MAX);
    IM_PARAM_CHECK(fb_dpu_plane_size_is_valid(config->rgb.stride_bytes, config->height));

    return IM_OK;
}

static void fb_dpu_clean_memory_layer(const fb_layer_config_t *layer)
{
    const uint64_t start_us = sys_time_get_us();

    if (fb_dpu_format_is_yuv420(layer->format)) {
        sys_cache_data_clean_by_addr(layer->y.addr, (size_t)layer->y.stride_bytes * layer->height);
        sys_cache_data_clean_by_addr(layer->uv.addr,
                                    (size_t)layer->uv.stride_bytes * (layer->height / 2U));
    } else {
        sys_cache_data_clean_by_addr(layer->rgb.addr,
                                    (size_t)layer->rgb.stride_bytes * layer->height);
    }
    {
        const uint64_t elapsed_us = sys_time_get_us() - start_us;
        const uint32_t sample_us = (elapsed_us > UINT32_MAX) ?
            UINT32_MAX : (uint32_t)elapsed_us;

        os_enter_critical();
        s_fb_dpu_state.commit_clean_last_us = sample_us;
        if (s_fb_dpu_state.commit_clean_total_us >
            (UINT64_MAX - elapsed_us)) {
            s_fb_dpu_state.commit_clean_total_us = 0U;
            s_fb_dpu_state.commit_clean_count = 0U;
        }
        s_fb_dpu_state.commit_clean_total_us += elapsed_us;
        s_fb_dpu_state.commit_clean_count++;
        os_exit_critical();
    }
}

static error_code_t fb_dpu_stop_hw(fb_dpu_state_t *state)
{
    error_code_t cleanup_ret;
    error_code_t ret = IM_OK;

    /* Stopping the controller: no further display-end IRQ will come, so drop
     * the in-flight flag and keep the next enable/pan_display from waiting on it. */
    os_enter_critical();
    state->frame_in_flight = false;
    os_exit_critical();

    cleanup_ret = hal_dpu_deinit(state->dpux);
    if (ret == IM_OK) {
        ret = cleanup_ret;
    }

    cleanup_ret = fb_dpu_link_stop(state);
    if (ret == IM_OK) {
        ret = cleanup_ret;
    }

    cleanup_ret = fb_dpu_link_deinit(state);
    if (ret == IM_OK) {
        ret = cleanup_ret;
    }

    if ((state->panel != NULL) && (state->panel->ops != NULL) &&
        (state->panel->ops->power_off != NULL)) {
        cleanup_ret = state->panel->ops->power_off(state->panel);
        if (ret == IM_OK) {
            ret = cleanup_ret;
        }
    }

    return ret;
}

static error_code_t fb_dpu_open(fb_device_t *dev)
{
    fb_dpu_state_t *state;
    error_code_t ret;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, !state->is_open, IM_ERR_BUSY);

    ret = fb_dpu_setup_info(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_setup_info failed: %d", (int)ret);
        return ret;
    }

    memset(&state->user_config, 0, sizeof(state->user_config));
    state->is_enabled          = false;
    state->has_user_config     = false;
    state->user_config_enabled = false;
    state->input_source        = FB_LAYER_SOURCE_MEMORY;
    state->frame_in_flight     = false;
    state->eod_generation      = 0U;
    state->committed_generation = 0U;
    state->committed_frame_index = UINT32_MAX;
    state->last_irq_status     = 0U;
    state->underrun_count      = 0U;
    state->underrun_reported_count = 0U;
    state->underrun_last_log_ms = 0U;
    state->internal_clean_hint_count = 0U;
    state->commit_clean_skip_count = 0U;
    state->commit_clean_count = 0U;
    state->commit_clean_last_us = 0U;
    state->commit_clean_total_us = 0U;
    os_thread_waiter_init(&state->done_waiter);
    state->is_open             = true;

    return IM_OK;
}

static error_code_t fb_dpu_close(fb_device_t *dev)
{
    fb_dpu_state_t *state;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    if (state->is_enabled) {
        return IM_ERR_BUSY;
    }
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);

    os_thread_waiter_uninit(&state->done_waiter);
    fb_dpu_free_mem(state);
    state->is_open = false;
    memset(&state->info, 0, sizeof(state->info));
    memset(&state->user_config, 0, sizeof(state->user_config));
    state->has_user_config     = false;
    state->user_config_enabled = false;
    state->input_source        = FB_LAYER_SOURCE_MEMORY;
    state->frame_in_flight     = false;
    state->eod_generation      = 0U;
    state->committed_generation = 0U;
    state->committed_frame_index = UINT32_MAX;
    state->last_irq_status     = 0U;
    state->underrun_count      = 0U;
    state->underrun_reported_count = 0U;
    state->underrun_last_log_ms = 0U;
    state->internal_clean_hint_count = 0U;
    state->commit_clean_skip_count = 0U;
    state->commit_clean_count = 0U;
    state->commit_clean_last_us = 0U;
    state->commit_clean_total_us = 0U;

    return IM_OK;
}

static error_code_t fb_dpu_enable(fb_device_t *dev)
{
    fb_dpu_state_t *state;
    error_code_t ret;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);
    fb_dpu_report_underruns(state);
    if (state->is_enabled) {
        return IM_OK;
    }

    ret = fb_dpu_init_hw(state);
    if (ret != IM_OK) {
        IM_LOGE("fb_dpu_init_hw failed: %d", (int)ret);
        return ret;
    }

    state->is_enabled = true;
    return IM_OK;
}

static error_code_t fb_dpu_disable(fb_device_t *dev)
{
    fb_dpu_state_t *state;
    error_code_t ret;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);
    if (!state->is_enabled) {
        return IM_OK;
    }

    os_mutex_lock(&state->submit_lock);
    ret = fb_dpu_stop_hw(state);
    state->is_enabled = false;
    os_mutex_lock(&state->cfg_lock);
    state->input_source        = FB_LAYER_SOURCE_MEMORY;
    os_mutex_unlock(&state->cfg_lock);
    os_mutex_unlock(&state->submit_lock);
    return ret;
}

static error_code_t fb_dpu_is_enabled(fb_device_t *dev, bool *enabled)
{
    fb_dpu_state_t *state;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);
    IM_PARAM_CHECK(enabled != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);

    *enabled = state->is_enabled;
    return IM_OK;
}

static error_code_t fb_dpu_get_info(fb_device_t *dev, fb_info_t *info)
{
    fb_dpu_state_t *state;
    fb_layer_source_t source;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);
    IM_PARAM_CHECK(info != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);
    os_mutex_lock(&state->cfg_lock);
    source = state->input_source;
    os_mutex_unlock(&state->cfg_lock);
    if ((source == FB_LAYER_SOURCE_MEMORY) && (state->info.fb_mem == NULL)) {
        error_code_t ret = fb_dpu_alloc_mem(state);
        if (ret != IM_OK) {
            IM_LOGE("fb_dpu_alloc_mem failed: %d", (int)ret);
            return ret;
        }
    }

    *info = state->info;
    return IM_OK;
}

static error_code_t fb_dpu_set_config(fb_device_t *dev, const fb_layer_config_t *config)
{
    fb_dpu_state_t *state;
    error_code_t ret;
    hal_dpu_size_t frame_size;
    hal_dpu_size_t layer_size;
    hal_dpu_position_t layer_pos;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);
    IM_PARAM_CHECK(config != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    ret = fb_dpu_validate_user_config(state, config);
    if (ret != IM_OK) {
        return ret;
    }

    if (config->source == FB_LAYER_SOURCE_IPU) {
        frame_size.width = state->info.width;
        frame_size.height = state->info.height;
        layer_size.width = config->width;
        layer_size.height = config->height;
        layer_pos.x = config->xpos;
        layer_pos.y = config->ypos;

        os_mutex_lock(&state->submit_lock);
        if (!state->is_enabled) {
            ret = IM_ERR_NOT_READY;
            goto out_direct;
        }
        ret = hal_dpu_disable_irq(state->dpux, DPU_IRQ_MASK_ALL);
        if (ret == IM_OK) {
            ret = hal_dpu_clear_irq_status(state->dpux, DPU_IRQ_MASK_ALL);
        }
        if (ret == IM_OK) {
            ret = hal_dpu_set_cfg_end(state->dpux, false);
        }
        if (ret == IM_OK) {
            ret = hal_dpu_enable_direct_mode(state->dpux, true);
        }
        if (ret == IM_OK) {
            ret = hal_dpu_config_direct_layer(state->dpux, &frame_size,
                                              &layer_size, &layer_pos);
        }
        if (ret == IM_OK) {
            os_enter_critical();
            state->frame_in_flight = true;
            os_exit_critical();
            ret = hal_dpu_start(state->dpux);
        }
        if (ret == IM_OK) {
            ret = hal_dpu_enable_irq(state->dpux, FB_DPU_IRQ_MASK);
        }
        if (ret != IM_OK) {
            os_enter_critical();
            state->frame_in_flight = false;
            os_exit_critical();
            (void)hal_dpu_enable_direct_mode(state->dpux, false);
            (void)hal_dpu_set_cfg_end(state->dpux, true);
            goto out_direct;
        }
        os_mutex_lock(&state->cfg_lock);
        state->user_config         = *config;
        state->has_user_config     = true;
        state->input_source        = FB_LAYER_SOURCE_IPU;
        os_mutex_unlock(&state->cfg_lock);
out_direct:
        os_mutex_unlock(&state->submit_lock);
        return ret;
    }

    /* Memory-to-memory configuration only updates the snapshot consumed by
     * the next pan_display(), so it must stay concurrent with a frame wait.
     * The submit lock is needed only when switching an active direct stream
     * back to PSRAM, because that changes the hardware source itself. */
    os_mutex_lock(&state->cfg_lock);
    const bool leave_direct =
        (state->input_source == FB_LAYER_SOURCE_IPU) && state->is_enabled;
    os_mutex_unlock(&state->cfg_lock);
    if (leave_direct) {
        os_mutex_lock(&state->submit_lock);
    }
    if (leave_direct) {
        ret = hal_dpu_enable_direct_mode(state->dpux, false);
        if (ret == IM_OK) {
            ret = hal_dpu_set_cfg_end(state->dpux, true);
        }
    } else {
        ret = IM_OK;
    }
    if (ret == IM_OK) {
        os_mutex_lock(&state->cfg_lock);
        state->user_config     = *config;
        state->has_user_config = true;
        state->input_source    = FB_LAYER_SOURCE_MEMORY;
        os_mutex_unlock(&state->cfg_lock);
    }
    if (leave_direct) {
        os_mutex_unlock(&state->submit_lock);
    }
    return ret;
}

static error_code_t fb_dpu_enable_config(fb_device_t *dev)
{
    fb_dpu_state_t *state;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->has_user_config, IM_ERR_NOT_READY);

    os_mutex_lock(&state->cfg_lock);
    state->user_config_enabled = true;
    os_mutex_unlock(&state->cfg_lock);
    return IM_OK;
}

static error_code_t fb_dpu_disable_config(fb_device_t *dev)
{
    fb_dpu_state_t *state;
    error_code_t ret;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);

    os_mutex_lock(&state->cfg_lock);
    state->user_config_enabled = false;
    os_mutex_unlock(&state->cfg_lock);

    /*
     * A layered frame may still be scanning when the producer asks to retire
     * the external configuration.  Clear the in-flight lease after the normal
     * DPU retire path so the next native pan_display() is free to program the
     * internal memory layer instead of failing in hal_dpu_init() with BUSY.
     * Callers that require lossless timing drain the final EOD first; keep
     * this bounded fallback for the splash -> LVGL handoff.
     */
    os_mutex_lock(&state->submit_lock);
    ret = fb_dpu_retire_frame(state);
    if (ret == IM_ERR_TIMEOUT) {
        os_enter_critical();
        state->frame_in_flight = false;
        os_exit_critical();
    }
    os_mutex_unlock(&state->submit_lock);
    return IM_OK;
}

static void fb_dpu_make_internal_layer(const fb_dpu_state_t *state, uint32_t frame_index,
                                       fb_layer_config_t *layer)
{
    uint8_t *frame_addr = (uint8_t *)state->info.fb_mem +
                          (state->info.bytes_per_frame * frame_index);

    layer->source = FB_LAYER_SOURCE_MEMORY;
    layer->format = state->info.format;
    layer->width  = state->info.width;
    layer->height = state->info.height;
    layer->xpos   = 0U;
    layer->ypos   = 0U;
    if (fb_dpu_format_is_yuv420(state->info.format)) {
        layer->y.addr         = frame_addr;
        layer->y.stride_bytes = state->info.bytes_per_line;
        layer->uv.addr = frame_addr + IM_ALIGN_UP(state->info.bytes_per_line * state->info.height,
                                                  FB_DPU_FRAME_ALIGN);
        layer->uv.stride_bytes = state->info.bytes_per_line;
    } else {
        layer->rgb.addr         = frame_addr;
        layer->rgb.stride_bytes = state->info.bytes_per_line;
    }
}

static error_code_t fb_dpu_get_input_source(fb_device_t *dev, fb_layer_source_t *source)
{
    fb_dpu_state_t *state;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);
    IM_PARAM_CHECK(source != NULL);
    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);
    os_mutex_lock(&state->cfg_lock);
    *source = state->input_source;
    os_mutex_unlock(&state->cfg_lock);
    return IM_OK;
}

static error_code_t fb_dpu_get_frame_end_count(fb_device_t *dev,
                                               uint64_t *count)
{
    fb_dpu_state_t *state;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);
    IM_PARAM_CHECK(count != NULL);
    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_enabled,
                          IM_ERR_NOT_READY);
    os_enter_critical();
    *count = state->eod_generation;
    os_exit_critical();
    return IM_OK;
}

error_code_t fb_dpu_frame_end_count(uint64_t *count)
{
    fb_dpu_state_t *state = &s_fb_dpu_state;

    IM_PARAM_CHECK(count != NULL);
    os_enter_critical();
    *count = state->eod_generation;
    os_exit_critical();
    return IM_OK;
}

error_code_t fb_dpu_committed_end_count(uint64_t *count)
{
    fb_dpu_state_t *state = &s_fb_dpu_state;

    IM_PARAM_CHECK(count != NULL);
    os_enter_critical();
    *count = state->committed_generation;
    os_exit_critical();
    return IM_OK;
}

error_code_t fb_dpu_committed_frame_get(uint32_t *frame_index)
{
    fb_dpu_state_t *state = &s_fb_dpu_state;

    IM_PARAM_CHECK(frame_index != NULL);
    os_enter_critical();
    *frame_index = state->committed_frame_index;
    os_exit_critical();
    return IM_OK;
}

error_code_t fb_dpu_diag_get(fb_dpu_diag_t *diag)
{
    fb_dpu_state_t *state = &s_fb_dpu_state;

    IM_PARAM_CHECK(diag != NULL);
    memset(diag, 0, sizeof(*diag));
    os_enter_critical();
    diag->eod_generation = state->eod_generation;
    diag->committed_generation = state->committed_generation;
    diag->committed_frame = state->committed_frame_index;
    diag->frame_in_flight = state->frame_in_flight ? 1U : 0U;
    diag->last_irq_status = state->last_irq_status;
    diag->underrun_count = state->underrun_count;
    diag->internal_clean_hint_count = state->internal_clean_hint_count;
    diag->commit_clean_skip_count = state->commit_clean_skip_count;
    diag->commit_clean_count = state->commit_clean_count;
    diag->commit_clean_last_us = state->commit_clean_last_us;
    diag->commit_clean_avg_us = (state->commit_clean_count == 0U) ? 0U :
        (uint32_t)(state->commit_clean_total_us /
                   state->commit_clean_count);
    os_exit_critical();
    if (state->is_open && (state->dpux != NULL)) {
        diag->dpu_status = state->dpux->status;
        diag->irq_mask = state->dpux->irq_mask;
        diag->irq_status = state->dpux->irq_flag;
        diag->frame_desc_addr = state->dpux->frm_desc_read;
        diag->layer_desc_addr = state->dpux->layer_desc_read;
    }
    return IM_OK;
}

error_code_t fb_dpu_memory_get(const uint8_t **base, uint32_t *frame_bytes)
{
    fb_dpu_state_t *state = &s_fb_dpu_state;

    IM_PARAM_CHECK(base != NULL);
    IM_PARAM_CHECK(frame_bytes != NULL);
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->info.fb_mem != NULL,
                          IM_ERR_NOT_READY);
    *base = (const uint8_t *)state->info.fb_mem;
    *frame_bytes = state->info.bytes_per_frame;
    return IM_OK;
}

static error_code_t fb_dpu_pan_display_ex(fb_device_t *dev, uint32_t frame_index,
                                          uint32_t flags)
{
    fb_dpu_state_t *state;
    bool is_slcd;
    fb_layer_config_t layer = {0};
    fb_layer_source_t input_source;
    uint64_t start_generation;
    uint64_t deadline_us;
    bool use_user_config;
    bool clean_layer;
    int wait_ret = 0;
    error_code_t ret = IM_OK;

    IM_PARAM_CHECK(dev != NULL);
    IM_PARAM_CHECK(dev->user_ctx != NULL);
    if ((flags & ~FB_PAN_FLAG_ALL) != 0U) {
        return IM_ERR_INVALID_PARAM;
    }

    state = (fb_dpu_state_t *)dev->user_ctx;
    IM_STATE_CHECK_RETURN(IM_CHECK_SCOPE_STATE, state->is_open, IM_ERR_NOT_READY);

    os_mutex_lock(&state->cfg_lock);
    use_user_config = state->user_config_enabled;
    input_source = state->input_source;
    if (use_user_config) {
        layer = state->user_config;
    }
    os_mutex_unlock(&state->cfg_lock);

    if (input_source == FB_LAYER_SOURCE_IPU) {
        IM_PARAM_CHECK(frame_index == 0U);
        os_mutex_lock(&state->submit_lock);
        if (!state->is_enabled) {
            ret = IM_ERR_NOT_READY;
            goto out_submit;
        }
        os_enter_critical();
        start_generation = state->eod_generation;
        os_exit_critical();
        goto wait_frame_end;
    }

    start_generation = 0U;

    if (use_user_config) {
        IM_PARAM_CHECK(frame_index == 0U);
    } else {
        if ((input_source == FB_LAYER_SOURCE_MEMORY) && (state->info.fb_mem == NULL)) {
            ret = fb_dpu_alloc_mem(state);
            if (ret != IM_OK) {
                IM_LOGE("fb_dpu_alloc_mem failed: %d", (int)ret);
                return ret;
            }
        }
        IM_PARAM_CHECK(frame_index < state->info.frame_count);
        fb_dpu_make_internal_layer(state, frame_index, &layer);
    }

    os_mutex_lock(&state->submit_lock);
    if (!state->is_enabled) {
        ret = IM_ERR_NOT_READY;
        goto out_submit;
    }
    is_slcd = (state->panel->interface == LCD_PANEL_IF_SLCD);

    /*
     * The producer-clean hint is valid only for an internal frame in this
     * exact one-shot presentation. User configurations, including splash and
     * external memory layers, retain the backend's full-layer maintenance.
     */
    clean_layer =
        ((flags & FB_PAN_FLAG_INTERNAL_FRAME_CLEAN) == 0U) ||
        use_user_config ||
        (input_source != FB_LAYER_SOURCE_MEMORY) ||
        (state->info.fb_mem == NULL);
    /* A hint is counted only when the backend actually accepts it. User
     * configurations and external layers keep the conservative clean path. */
    if ((flags & FB_PAN_FLAG_INTERNAL_FRAME_CLEAN) != 0U) {
        os_enter_critical();
        state->internal_clean_hint_count++;
        if (!clean_layer) {
            state->commit_clean_skip_count++;
        }
        os_exit_critical();
    }

    /* Command-mode panels (SLCD) must not re-point the descriptor while the
     * previous frame is still scanning, so wait before the commit; that frame
     * is then safe to reuse.  Video-mode panels (TFT/DSI) latch the new
     * descriptor at the next frame boundary and need no pre-commit wait. */
    if (is_slcd) {
        ret = fb_dpu_retire_frame(state);
        if (ret != IM_OK) {
            goto out_submit;
        }
        /* Match jzfb lcdc_slcd_pan_display(): EOD frees the scan buffer, but
         * the final 8080 beats may still be draining.  Re-pointing the next
         * descriptor before BUSY clears can split one panel refresh between
         * the old and new colours. */
        ret = hal_dpu_wait_slcd_idle(state->dpux, FB_DPU_SLCD_DRAIN_US);
        if (ret != IM_OK) {
            goto out_submit;
        }
    }

    /*
     * Keep the conservative full-layer clean and descriptor publication in the
     * same submit transaction. Legacy calls always take this path.
     */
    if (clean_layer) {
        fb_dpu_clean_memory_layer(&layer);
    }

    state->last_irq_status = 0U;

    ret = hal_dpu_clear_irq_status(state->dpux, DPU_IRQ_MASK_ALL);
    if (ret == IM_OK) {
        /* FRM_CFG_END: SLCD scans one frame then stops; TFT/DSI scan
         * continuously (self-pointing descriptor). */
        ret = hal_dpu_config_frame(state->dpux, &layer, state->info.width,
                                   state->info.height, is_slcd, true);
    }
    if (ret != IM_OK) {
        goto out_submit;
    }

    /* Commit first, then sample the EOD counter.  An EOD that races between
     * the register write and the sample is conservatively included in the
     * baseline, so the lease can only become longer, never shorter. */
    ret = hal_dpu_commit_frame(state->dpux);
    if (ret == IM_OK) {
        os_enter_critical();
        state->committed_generation = state->eod_generation + 1U;
        state->committed_frame_index = frame_index;
        state->frame_in_flight = true;
        os_exit_critical();
    } else {
        os_enter_critical();
        state->frame_in_flight = false;
        os_exit_critical();
        goto out_submit;
    }

    /* In DSI/TFT video mode the descriptor is latched at the next frame
     * boundary.  Keep submission non-blocking; the display port holds a reader
     * lease and waits in fb_dpu_wait_committed() before reusing the prior
     * scanout buffer.  Command-mode panels still wait for their completed
     * frame below. */
    if (!is_slcd) {
        ret = IM_OK;
        goto out_submit;
    }

wait_frame_end:
    deadline_us = sys_time_get_us() +
                  ((uint64_t)FB_DPU_PAN_WAIT_MS * 1000ULL);
    for (;;) {
        uint64_t generation;

        os_enter_critical();
        generation = state->eod_generation;
        os_exit_critical();
        if (generation != start_generation) {
            if (state->panel->interface != LCD_PANEL_IF_SLCD) {
                ret = IM_OK;
                break;
            }
            {
                const uint64_t now_us = sys_time_get_us();
                const uint64_t remaining_us =
                    (now_us < deadline_us) ? (deadline_us - now_us) : 0U;
                const uint32_t drain_us =
                    (remaining_us > UINT32_MAX) ? UINT32_MAX : (uint32_t)remaining_us;

                ret = hal_dpu_wait_slcd_idle(state->dpux, drain_us);
                break;
            }
        }
        if ((wait_ret != 0) || (sys_time_get_us() >= deadline_us)) {
            /*
             * A timed-out scan is still in flight. Leave frame_in_flight set
             * so the next SLCD operation must retire it; clearing it could
             * reuse the scanned descriptor and framebuffer.
             */
            ret = IM_ERR_TIMEOUT;
            break;
        }
        wait_ret = os_thread_waiter_wait_until(&state->done_waiter, deadline_us);
    }

out_submit:
    os_mutex_unlock(&state->submit_lock);
    fb_dpu_report_underruns(state);
    return ret;
}

static const fb_ops_t s_fb_dpu_ops = {
    .open                = fb_dpu_open,
    .close               = fb_dpu_close,
    .enable              = fb_dpu_enable,
    .disable             = fb_dpu_disable,
    .is_enabled          = fb_dpu_is_enabled,
    .get_info            = fb_dpu_get_info,
    .set_config          = fb_dpu_set_config,
    .enable_config       = fb_dpu_enable_config,
    .disable_config      = fb_dpu_disable_config,
    .pan_display_ex      = fb_dpu_pan_display_ex,
    .get_input_source    = fb_dpu_get_input_source,
    .get_frame_end_count = fb_dpu_get_frame_end_count,
};

static fb_device_t s_fb_dpu_device = {
    .name     = CONFIG_MIDDLEWARE_FB_DPU_NAME,
    .ops      = &s_fb_dpu_ops,
    .user_ctx = &s_fb_dpu_state,
};

error_code_t fb_dpu_register(const lcd_panel_t *panel)
{
    IM_PARAM_CHECK(panel != NULL);

    error_code_t ret = fb_dpu_validate_panel(panel);
    if (ret != IM_OK) {
        return ret;
    }

    ret = fb_register_device(&s_fb_dpu_device);
    if (ret != IM_OK) {
        return ret;
    }

    s_fb_dpu_state.panel = panel;
    return IM_OK;
}
