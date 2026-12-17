/**
 * @file lv_port_disp.c
 * @brief LVGL 9 display port that renders directly into the DPU framebuffer.
 */
#include "lv_port_disp.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "im_cache.h"
#include "im_log.h"
#include "im_time.h"
#include "lv_port_lvgl_mutex.h"
#include "lv_port_panel.h"
#include "lvgl.h"
#include "os.h"
#include "src/misc/lv_area_private.h"
#include "src/draw/lv_draw_buf_private.h"
#include "src/core/lv_refr_private.h"
#if defined(G32S105_LVGL_I2D)
#include "lv_port_i2d.h"
#endif

#define PORT_BYTES_PER_PIXEL 4U
#define PORT_LVGL_COLOR_FORMAT LV_COLOR_FORMAT_ARGB8888
#define PORT_COLOR_NAME "ARGB8888"

typedef struct {
    lv_display_t *display;
    uint8_t *frame[2];
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t frame_bytes;
    int32_t presented;
    int32_t composing;
    int32_t pending;
    bool frame_clean_base[2];
    bool frame_clean_cycle[2];
    bool frame_clean_fault[2];
    bool ready;
#if defined(G32S105_LVGL_I2D)
    im_i2d_t *i2d;
    uint32_t i2d_tasks;
    uint32_t i2d_errors;
    uint32_t i2d_last_error_ms;
    uint32_t i2d_retry_at_ms;
#endif
} port_state_t;

static void port_flush_wait(lv_display_t *display);
#if defined(G32S105_LVGL_I2D)
static error_code_t port_i2d_open(void);
#endif

static port_state_t s_port;
#if defined(G32S105_LVGL_I2D)
static lv_draw_buf_copy_cb_t s_i2d_orig_buf_copy_cb;
#endif

typedef struct {
    uint64_t render_start_us;
    uint64_t window_render_total_us;
    uint64_t wait_start_us;
    uint64_t wait_total_us;
    uint64_t cache_total_us;
    uint64_t i2d_total_us;
    uint32_t i2d_count;
    uint32_t window_content_render_cycles;
    uint32_t wait_count;
    uint32_t cache_count;
} port_perf_t;

typedef struct {
    lv_area_t scroll_area;
    int32_t scroll_dx;
    int32_t scroll_dy;
    bool scroll_pending;
} port_scroll_t;

static port_perf_t s_perf;
static port_scroll_t s_scroll;

#define PORT_I2D_TIMEOUT_MS 50U
#define PORT_I2D_MIN_PIXELS 16384U
#ifndef G32S105_LVGL_I2D_MIN_PIXELS
#define G32S105_LVGL_I2D_MIN_PIXELS PORT_I2D_MIN_PIXELS
#endif

static bool port_cache_rect_init(im_cache_rect_t *cache_rect,
                                 const uint8_t *base, uint32_t stride,
                                 const lv_area_t *area)
{
    const int64_t width = (area != NULL) ?
        ((int64_t)area->x2 - area->x1 + 1) : 0;
    const int64_t height = (area != NULL) ?
        ((int64_t)area->y2 - area->y1 + 1) : 0;
    uint64_t row_bytes;
    uint64_t offset;

    if ((cache_rect == NULL) || (base == NULL) || (area == NULL) ||
        (width <= 0) || (height <= 0) || (area->x1 < 0) ||
        (area->y1 < 0)) {
        return false;
    }
    row_bytes = (uint64_t)width * PORT_BYTES_PER_PIXEL;
    if ((row_bytes == 0U) || (row_bytes > stride) ||
        ((uint64_t)height > SIZE_MAX)) {
        return false;
    }
    offset = (uint64_t)area->y1 * stride +
             (uint64_t)area->x1 * PORT_BYTES_PER_PIXEL;
    if (offset > SIZE_MAX) {
        return false;
    }

    cache_rect->address = base + (size_t)offset;
    cache_rect->stride_bytes = stride;
    cache_rect->row_bytes = (size_t)row_bytes;
    cache_rect->row_count = (size_t)height;
    return true;
}

static bool port_clean_rect(uint8_t *frame, uint32_t stride,
                            const lv_area_t *area)
{
    im_cache_rect_t cache_rect;
    const uint64_t start_us = sys_time_get_us();

    if (!port_cache_rect_init(&cache_rect, frame, stride, area)) {
        return false;
    }
    /*
     * Maintain each valid row independently. The SDK batches all row CIVA
     * operations and performs SYNC_IO plus one CPU fence after the rectangle.
     */
    sys_cache_data_clean_rects_by_addr(&cache_rect, 1U);
    {
        const uint64_t elapsed_us = sys_time_get_us() - start_us;

        os_enter_critical();
        s_perf.cache_total_us += elapsed_us;
        s_perf.cache_count++;
        os_exit_critical();
    }
    return true;
}

static int32_t port_frame_index(const uint8_t *frame)
{
    return (frame == s_port.frame[0]) ? 0 :
           (frame == s_port.frame[1]) ? 1 : -1;
}

static void port_mark_frame_dirty(const uint8_t *frame)
{
    const int32_t index = port_frame_index(frame);

    if (index >= 0) {
        s_port.frame_clean_cycle[index] = false;
    }
}

static void port_force_frame_full_clean(const uint8_t *frame)
{
    const int32_t index = port_frame_index(frame);

    if (index >= 0) {
        s_port.frame_clean_cycle[index] = false;
        s_port.frame_clean_fault[index] = true;
    }
}

static bool port_frame_can_skip_commit_clean(int32_t frame)
{
    return (frame >= 0) && (frame < 2) &&
           s_port.frame_clean_base[frame] &&
           s_port.frame_clean_cycle[frame] &&
           !s_port.frame_clean_fault[frame];
}

static void port_frame_clean_ok(int32_t frame)
{
    if ((frame >= 0) && (frame < 2) &&
        !s_port.frame_clean_fault[frame]) {
        s_port.frame_clean_cycle[frame] = true;
    }
}

static void port_frame_clean_fail(int32_t frame)
{
    if ((frame >= 0) && (frame < 2)) {
        s_port.frame_clean_cycle[frame] = false;
        s_port.frame_clean_fault[frame] = true;
    }
}

static void port_frame_commit_success(int32_t frame)
{
    if ((frame >= 0) && (frame < 2)) {
        s_port.frame_clean_base[frame] = true;
        s_port.frame_clean_cycle[frame] = true;
        s_port.frame_clean_fault[frame] = false;
    }
}

static void port_frame_commit_fail(int32_t frame)
{
    if ((frame >= 0) && (frame < 2)) {
        s_port.frame_clean_cycle[frame] = false;
        s_port.frame_clean_fault[frame] = true;
    }
}

void lv_port_disp_queue_scroll(const lv_area_t *area, int32_t dx, int32_t dy)
{
    lv_area_t invalidate;
    lv_draw_buf_t *active = lv_display_get_buf_active(s_port.display);

    if ((area == NULL) || ((dx == 0) && (dy == 0))) {
        return;
    }
    if ((active != NULL) && (active->data != NULL)) {
        port_mark_frame_dirty(active->data);
    }
    invalidate = *area;
    if (!lv_area_intersect(&invalidate, &invalidate,
                           &(lv_area_t){0, 0,
                               (int32_t)s_port.width - 1,
                               (int32_t)s_port.height - 1})) {
        return;
    }
    if (invalidate.x1 < 0) invalidate.x1 = 0;
    if (invalidate.y1 < 0) invalidate.y1 = 0;
    if (invalidate.x2 >= (int32_t)s_port.width) {
        invalidate.x2 = (int32_t)s_port.width - 1;
    }
    if (invalidate.y2 >= (int32_t)s_port.height) {
        invalidate.y2 = (int32_t)s_port.height - 1;
    }
    if (s_scroll.scroll_pending) {
        /*
         * LVGL reports exposure strips for every individual delta. Coalesce
         * their net displacement and rebuild the back buffer from the current
         * front buffer before those strips are rendered.
         */
        s_scroll.scroll_dx += dx;
        s_scroll.scroll_dy += dy;
    } else {
        s_scroll.scroll_area = invalidate;
        s_scroll.scroll_dx = dx;
        s_scroll.scroll_dy = dy;
        s_scroll.scroll_pending = true;
    }
}

static void port_apply_scroll_shift(lv_display_t *display)
{
    lv_draw_buf_t *active = lv_display_get_buf_active(display);
    lv_area_t area;
    uint8_t *front = NULL;
    int32_t dx;
    int32_t dy;
    int32_t front_index = -1;
    int32_t active_index = -1;

    if ((active == NULL) || (active->data == NULL)) {
        return;
    }
    if (!s_scroll.scroll_pending) {
        return;
    }
    port_force_frame_full_clean(active->data);
    area = s_scroll.scroll_area;
    dx = s_scroll.scroll_dx;
    dy = s_scroll.scroll_dy;
    s_scroll.scroll_pending = false;

    /*
     * The display port uses LVGL's incremental translation for horizontal
     * content only. LV_EVENT_SCROLL_MOVE reports child displacement, which is
     * opposite to the framebuffer copy displacement. The viewport itself is
     * stationary: only move pixels inside that viewport, never include exposed
     * strips or adjacent widgets.
     */
    if (dy != 0) {
        (void)lv_inv_area(display, &area);
        return;
    }
    /*
     * LVGL reports exposure strips for each individual delta. When several
     * deltas arrive in one refresh, the front-to-back translation must use
     * their net displacement or the background will land on a different
     * scroll position than those strips. A zero net displacement requires a
     * full viewport redraw rather than a copy.
     */
    if ((dx == 0) || (dx == INT32_MIN)) {
        (void)lv_inv_area(display, &area);
        return;
    }
    if (s_port.presented < 0) {
        (void)lv_inv_area(display, &area);
        return;
    }
    if (s_port.pending >= 0) {
        port_flush_wait(display);
    }
    /* Re-read after waiting: the just-presented frame is the correct source. */
    front_index = s_port.presented;
    active_index = (active->data == s_port.frame[0]) ? 0 :
                   (active->data == s_port.frame[1]) ? 1 : -1;
    if ((front_index < 0) || (active_index < 0) ||
        (active_index == front_index)) {
        (void)lv_inv_area(display, &area);
        return;
    }
    front = s_port.frame[front_index];

    {
        im_i2d_transform_t transform;
        const int32_t width = area.x2 - area.x1 + 1;
        const int32_t height = area.y2 - area.y1 + 1;
        const int32_t abs_dx = (dx < 0) ? -dx : dx;
        const int32_t overlap_width = width - abs_dx;
        int32_t copy_width = overlap_width;
        int32_t copy_height = height;
        int32_t src_x;
        int32_t dst_x;
        lv_area_t uncovered;
        uint64_t start_us;
        error_code_t ret;

        if ((width <= 0) || (height <= 0) ||
            (abs_dx >= width) || (overlap_width < 8) ||
            (copy_height < 8)) {
            (void)lv_inv_area(display, &area);
            return;
        }
        if ((s_port.i2d == NULL) && (port_i2d_open() != IM_OK)) {
            (void)lv_inv_area(display, &area);
            return;
        }
        /*
         * ARGB8888 requires even I2D dimensions. Rounding down can leave at
         * most one column and one row outside the hardware copy; invalidate
         * those pixels below so LVGL redraws them before the frame is shown.
         */
        copy_width &= ~1;
        copy_height &= ~1;
        if ((copy_width < 8) || (copy_height < 8)) {
            (void)lv_inv_area(display, &area);
            return;
        }
        /*
         * dx is the child/front-content displacement. Positive dx moves the
         * old content right, so the overlapping source starts at the viewport
         * left edge and its destination starts dx pixels to the right. The
         * negative case mirrors that relation.
         */
        src_x = area.x1 + ((dx < 0) ? abs_dx : 0);
        dst_x = area.x1 + ((dx > 0) ? dx : 0);
        im_i2d_transform_default(&transform);
        transform.src.y = front +
            (size_t)area.y1 * s_port.stride +
            (size_t)src_x * PORT_BYTES_PER_PIXEL;
        transform.dst.y = s_port.frame[active_index] +
            (size_t)area.y1 * s_port.stride +
            (size_t)dst_x * PORT_BYTES_PER_PIXEL;
        transform.src.stride_y = s_port.stride;
        transform.dst.stride_y = s_port.stride;
        transform.width = (uint32_t)copy_width;
        transform.height = (uint32_t)copy_height;
        transform.format = IM_I2D_FORMAT_ARGB8888;
        transform.rotate = IM_I2D_ROTATE_0;

        {
            const uint64_t src_offset =
                (uint64_t)((uint8_t *)transform.src.y - front);
            const uint64_t dst_offset =
                (uint64_t)((uint8_t *)transform.dst.y -
                           s_port.frame[active_index]);
            const uint64_t end_offset =
                (uint64_t)(copy_height - 1) * s_port.stride +
                (uint64_t)copy_width * PORT_BYTES_PER_PIXEL;

            if (((uint8_t *)transform.src.y < front) ||
                ((uint8_t *)transform.dst.y <
                 s_port.frame[active_index]) ||
                (src_offset + end_offset > s_port.frame_bytes) ||
                (dst_offset + end_offset > s_port.frame_bytes)) {
                (void)lv_inv_area(display, &area);
                return;
            }
        }

        {
            im_cache_rect_t cache_rects[2];
            im_cache_rect_t *src_rect = &cache_rects[0];
            im_cache_rect_t *dst_rect = &cache_rects[1];
            lv_area_t copy_area = {
                0, 0, copy_width - 1, copy_height - 1
            };

            if (!port_cache_rect_init(src_rect, transform.src.y,
                                      transform.src.stride_y,
                                      &copy_area) ||
                !port_cache_rect_init(dst_rect, transform.dst.y,
                                      transform.dst.stride_y,
                                      &copy_area)) {
                (void)lv_inv_area(display, &area);
                return;
            }
            sys_cache_data_clean_rects_by_addr(cache_rects, 2U);
        }

        start_us = sys_time_get_us();
        ret = im_i2d_process(s_port.i2d, &transform, PORT_I2D_TIMEOUT_MS);
        s_perf.i2d_total_us += sys_time_get_us() - start_us;
        s_perf.i2d_count++;
        s_port.i2d_tasks++;
        if (ret != IM_OK) {
            s_port.i2d_errors++;
            (void)lv_inv_area(display, &area);
            return;
        }
        /*
         * The exposed strip and any one-pixel rounding remainder are queued
         * while LVGL still considers this RENDER_START preparation, before
         * rendering_in_progress is set.
         */
        if (dx > 0) {
            uncovered.x1 = area.x1;
            uncovered.x2 = area.x1 + dx - 1;
        } else {
            uncovered.x1 = area.x2 + dx + 1;
            uncovered.x2 = area.x2;
        }
        uncovered.y1 = area.y1;
        uncovered.y2 = area.y2;
        (void)lv_inv_area(display, &uncovered);

        if (copy_width < overlap_width) {
            uncovered.x1 = dst_x + copy_width;
            uncovered.x2 = dst_x + overlap_width - 1;
            uncovered.y1 = area.y1;
            uncovered.y2 = area.y2;
            (void)lv_inv_area(display, &uncovered);
        }
        if (copy_height < height) {
            uncovered.x1 = area.x1;
            uncovered.x2 = area.x2;
            uncovered.y1 = area.y1 + copy_height;
            uncovered.y2 = area.y2;
            (void)lv_inv_area(display, &uncovered);
        }
    }
}

static void port_perf_event(lv_event_t *event)
{
    const uint64_t now = sys_time_get_us();

    switch (lv_event_get_code(event)) {
    case LV_EVENT_RENDER_START:
        s_perf.render_start_us = now;
        break;
    case LV_EVENT_RENDER_READY:
        {
            const uint64_t render_us = now - s_perf.render_start_us;

            s_perf.window_render_total_us += render_us;
            s_perf.window_content_render_cycles++;
        }
        break;
    case LV_EVENT_FLUSH_WAIT_START:
        s_perf.wait_start_us = now;
        break;
    case LV_EVENT_FLUSH_WAIT_FINISH:
        {
            const uint64_t wait_us = now - s_perf.wait_start_us;

            s_perf.wait_total_us += wait_us;
        }
        s_perf.wait_count++;
        break;
    default:
        break;
    }
}

void lv_port_disp_perf_detail_snapshot(uint32_t *frame_us,
                                       uint32_t *wait_us,
                                       uint32_t *cache_us,
                                       uint32_t *i2d_us)
{
    if (frame_us != NULL) {
        *frame_us = (s_perf.window_content_render_cycles == 0U) ? 0U :
            (uint32_t)(s_perf.window_render_total_us /
                       s_perf.window_content_render_cycles);
    }
    if (wait_us != NULL) {
        *wait_us = (s_perf.wait_count == 0U) ? 0U :
            (uint32_t)(s_perf.wait_total_us / s_perf.wait_count);
    }
    if (cache_us != NULL) {
        *cache_us = (s_perf.cache_count == 0U) ? 0U :
            (uint32_t)(s_perf.cache_total_us / s_perf.cache_count);
    }
    if (i2d_us != NULL) {
        *i2d_us = (s_perf.i2d_count == 0U) ? 0U :
            (uint32_t)(s_perf.i2d_total_us / s_perf.i2d_count);
    }
}

void lv_port_disp_i2d_snapshot(uint32_t *count, uint32_t *errors,
                               uint32_t *average_ms)
{
    if (count != NULL) {
#if defined(G32S105_LVGL_I2D)
        *count = s_port.i2d_tasks;
#else
        *count = 0U;
#endif
    }
    if (errors != NULL) {
#if defined(G32S105_LVGL_I2D)
        *errors = s_port.i2d_errors;
#else
        *errors = 0U;
#endif
    }
    if (average_ms != NULL) {
#if defined(G32S105_LVGL_I2D)
        *average_ms = (s_perf.i2d_count == 0U) ? 0U :
            (uint32_t)((s_perf.i2d_total_us / s_perf.i2d_count) / 1000U);
#else
        *average_ms = 0U;
#endif
    }
    s_perf.i2d_total_us = 0U;
    s_perf.i2d_count = 0U;
}

error_code_t lv_port_disp_i2d_recover(void)
{
#if defined(G32S105_LVGL_I2D)
    error_code_t ret = IM_OK;

    if (s_port.i2d != NULL) {
        ret = im_i2d_deinit(s_port.i2d);
        s_port.i2d = NULL;
    }
    s_port.i2d_retry_at_ms = 0U;
    if (port_i2d_open() == IM_OK) {
        IM_LOGW("LVGL I2D: recovered after transfer fault ret=%d", (int)ret);
        return IM_OK;
    }
    return (ret != IM_OK) ? ret : IM_ERR_HARDWARE;
#else
    return IM_ERR_UNSUPPORTED;
#endif
}

#if defined(G32S105_LVGL_I2D)
static void port_cpu_buf_copy(lv_draw_buf_t *dest,
                              const lv_area_t *dest_area,
                              const lv_draw_buf_t *src,
                              const lv_area_t *src_area)
{
    const lv_area_t *area = dest_area != NULL ? dest_area : src_area;
    lv_area_t full_area;
    uint8_t *src_pixels;
    uint8_t *dest_pixels;
    uint32_t row_bytes;

    if ((dest == NULL) || (src == NULL) ||
        (dest->data == NULL) || (src->data == NULL)) {
        return;
    }
    port_mark_frame_dirty(dest->data);
    if (area == NULL) {
        full_area.x1 = 0;
        full_area.y1 = 0;
        full_area.x2 = (int32_t)dest->header.w - 1;
        full_area.y2 = (int32_t)dest->header.h - 1;
        area = &full_area;
    }

    src_pixels = lv_draw_buf_goto_xy(
        src, (uint32_t)((src_area != NULL) ? src_area->x1 : area->x1),
        (uint32_t)((src_area != NULL) ? src_area->y1 : area->y1));
    dest_pixels = lv_draw_buf_goto_xy(
        dest, (uint32_t)((dest_area != NULL) ? dest_area->x1 : area->x1),
        (uint32_t)((dest_area != NULL) ? dest_area->y1 : area->y1));
    if ((src_pixels == NULL) || (dest_pixels == NULL)) {
        return;
    }
    row_bytes = (uint32_t)(((uint64_t)(area->x2 - area->x1 + 1) *
                             lv_color_format_get_bpp(dest->header.cf) + 7U) >> 3U);
    for (int32_t y = area->y1; y <= area->y2; ++y) {
        memcpy(dest_pixels, src_pixels, row_bytes);
        src_pixels += src->header.stride;
        dest_pixels += dest->header.stride;
    }
    if (!port_clean_rect(dest->data, dest->header.stride, area)) {
        port_frame_clean_fail(port_frame_index(dest->data));
    } else {
        port_frame_clean_ok(port_frame_index(dest->data));
    }
}

static bool port_i2d_frame_buffer(const lv_draw_buf_t *buf)
{
    return (buf != NULL) &&
           ((buf->data == s_port.frame[0]) || (buf->data == s_port.frame[1]));
}

static error_code_t port_i2d_open(void)
{
    im_i2d_config_t config;
    im_i2d_t *handle = NULL;
    const error_code_t ret =
        lv_port_i2d_init(&config, &handle,
                         G32S105_I2D_OUTSTANDING_LIMIT);

    if (ret == IM_OK) {
        s_port.i2d = handle;
        s_port.i2d_retry_at_ms = 0U;
        IM_LOGI("LVGL I2D: outstanding_limit=%u (AXI read requests)",
                (unsigned)lv_port_i2d_outstanding_get());
    } else {
        s_port.i2d = NULL;
        s_port.i2d_retry_at_ms = sys_time_get_ms() + 1000U;
        IM_LOGW("LVGL I2D: initialization failed ret=%d; CPU fallback for 1s",
                (int)ret);
    }
    return ret;
}

static void port_expand_copy_rect(const lv_draw_buf_t *src,
                                  const lv_draw_buf_t *dest,
                                  lv_area_t *src_area,
                                  lv_area_t *dest_area)
{
    const int32_t edge = (int32_t)(HAL_I2D_BUFFER_ALIGN /
                                   PORT_BYTES_PER_PIXEL);
    int32_t src_x1;
    int32_t dest_x1;
    int32_t width;

    if ((src == NULL) || (dest == NULL) ||
        (src_area == NULL) || (dest_area == NULL)) {
        return;
    }

    /* I2D uses 64-byte cache-line aligned source and destination addresses.
     * Expand the leading and trailing edge to that boundary in the common
     * case where the two frames have equal stride and the same relative x. */
    if ((src->header.stride != dest->header.stride) ||
        (src_area->x1 != dest_area->x1) ||
        (src_area->x2 != dest_area->x2)) {
        return;
    }
    src_x1 = src_area->x1 -
             (src_area->x1 & (edge - 1));
    dest_x1 = dest_area->x1 -
              (dest_area->x1 & (edge - 1));
    width = src_area->x2 - src_x1 + 1;
    width = (width + edge - 1) & ~(edge - 1);

    if ((src_x1 < 0) || (dest_x1 < 0) ||
        ((src_x1 + width) > (int32_t)src->header.w) ||
        ((dest_x1 + width) > (int32_t)dest->header.w)) {
        return;
    }

    src_area->x1 = src_x1;
    src_area->x2 = src_x1 + width - 1;
    dest_area->x1 = dest_x1;
    dest_area->x2 = dest_x1 + width - 1;
}

static void port_prepare_i2d_destination(const lv_draw_buf_t *dest,
                                         const lv_area_t *area)
{
    if ((dest == NULL) || (dest->data == NULL)) {
        return;
    }
    if (!port_clean_rect(dest->data, dest->header.stride, area)) {
        port_frame_clean_fail(port_frame_index(dest->data));
    } else {
        port_frame_clean_ok(port_frame_index(dest->data));
    }
}

static void port_i2d_buf_copy(lv_draw_buf_t *dest,
                              const lv_area_t *dest_area,
                              const lv_draw_buf_t *src,
                              const lv_area_t *src_area)
{
    im_i2d_transform_t transform = {0};
    lv_area_t full_area;
    lv_area_t dest_copy;
    lv_area_t src_copy;
    const lv_area_t *dest_ref = dest_area;
    const lv_area_t *src_ref = src_area;
    uint32_t width;
    uint32_t height;
    uint64_t start_us;
    error_code_t ret;
    uint32_t now_ms;

    if ((dest == NULL) || (src == NULL) ||
        (dest->header.cf != PORT_LVGL_COLOR_FORMAT) ||
        (src->header.cf != PORT_LVGL_COLOR_FORMAT) ||
        !port_i2d_frame_buffer(dest) || !port_i2d_frame_buffer(src)) {
        port_cpu_buf_copy(dest, dest_area, src, src_area);
        return;
    }
    port_mark_frame_dirty(dest->data);
    now_ms = sys_time_get_ms();
    if ((s_port.i2d == NULL) &&
        ((s_port.i2d_retry_at_ms == 0U) ||
         ((s_port.i2d_retry_at_ms != UINT32_MAX) &&
          ((int32_t)(now_ms - s_port.i2d_retry_at_ms) >= 0)))) {
        (void)port_i2d_open();
    }

    if ((dest_ref == NULL) && (src_ref == NULL)) {
        full_area.x1 = 0;
        full_area.y1 = 0;
        full_area.x2 = (int32_t)dest->header.w - 1;
        full_area.y2 = (int32_t)dest->header.h - 1;
        dest_copy = full_area;
        src_copy = full_area;
    } else if (dest_ref != NULL) {
        dest_copy = *dest_ref;
        if (src_ref != NULL) {
            src_copy = *src_ref;
        } else {
            src_copy = dest_copy;
        }
    } else if (src_ref != NULL) {
        src_copy = *src_ref;
        dest_copy = src_copy;
    } else {
        port_cpu_buf_copy(dest, dest_area, src, src_area);
        return;
    }

    port_expand_copy_rect(src, dest, &src_copy, &dest_copy);

    if ((lv_area_get_width(&dest_copy) != lv_area_get_width(&src_copy)) ||
        (lv_area_get_height(&dest_copy) != lv_area_get_height(&src_copy))) {
        port_cpu_buf_copy(dest, dest_area, src, src_area);
        return;
    }

    width = (uint32_t)lv_area_get_width(&dest_copy);
    height = (uint32_t)lv_area_get_height(&dest_copy);
    /*
     * I2D has an 8x8 minimum and is inefficient for the narrow strips LVGL
     * produces while synchronising a double buffered DIRECT display. Decide
     * from the logical damage rectangle before 64-byte edge expansion: a very
     * narrow dirty strip must not become an expensive full I2D job merely
     * because its edges were rounded out to cache-line boundaries.
     */
    if (((uint64_t)(uint32_t)lv_area_get_width(
             (dest_ref != NULL) ? dest_ref : src_ref) *
         (uint64_t)(uint32_t)lv_area_get_height(
             (dest_ref != NULL) ? dest_ref : src_ref)) <
            G32S105_LVGL_I2D_MIN_PIXELS) {
        port_cpu_buf_copy(dest, dest_area, src, src_area);
        return;
    }
    if ((width < 8U) || (height < 8U) ||
        ((width & 1U) != 0U) || ((height & 1U) != 0U) ||
        (s_port.i2d == NULL)) {
        port_cpu_buf_copy(dest, dest_area, src, src_area);
        return;
    }

    im_i2d_transform_default(&transform);
    transform.src.y = lv_draw_buf_goto_xy(
        src, (uint32_t)src_copy.x1, (uint32_t)src_copy.y1);
    transform.dst.y = lv_draw_buf_goto_xy(
        dest, (uint32_t)dest_copy.x1, (uint32_t)dest_copy.y1);
    if ((transform.src.y == NULL) || (transform.dst.y == NULL)) {
        port_cpu_buf_copy(dest, dest_area, src, src_area);
        return;
    }
    transform.src.stride_y = src->header.stride;
    transform.dst.stride_y = dest->header.stride;
    transform.width = width;
    transform.height = height;
    transform.format = IM_I2D_FORMAT_ARGB8888;
    transform.rotate = IM_I2D_ROTATE_0;

    /*
     * Source and destination use the same G32S10 CIVA class operation. Batch
     * both rectangles into one SDK call so the fence is paid once before I2D.
     */
    {
        im_cache_rect_t cache_rects[2];

        if (!port_cache_rect_init(&cache_rects[0], transform.src.y,
                                  transform.src.stride_y, &src_copy) ||
            !port_cache_rect_init(&cache_rects[1], transform.dst.y,
                                  transform.dst.stride_y, &dest_copy)) {
            port_cpu_buf_copy(dest, dest_area, src, src_area);
            return;
        }
        sys_cache_data_clean_rects_by_addr(cache_rects, 2U);
    }

    start_us = sys_time_get_us();
    ret = im_i2d_process(s_port.i2d, &transform, PORT_I2D_TIMEOUT_MS);
    s_perf.i2d_total_us += sys_time_get_us() - start_us;
    s_perf.i2d_count++;
    s_port.i2d_tasks++;
    if (ret != IM_OK) {
        s_port.i2d_errors++;
        now_ms = sys_time_get_ms();
        if ((s_port.i2d_last_error_ms == 0U) ||
            ((uint32_t)(now_ms - s_port.i2d_last_error_ms) >= 1000U)) {
            IM_LOGW("LVGL I2D: copy failed ret=%d area=%d,%d-%d,%d; "
                    "errors=%u, CPU fallback",
                    (int)ret, (int)dest_copy.x1, (int)dest_copy.y1,
                    (int)dest_copy.x2, (int)dest_copy.y2,
                    (unsigned)s_port.i2d_errors);
            s_port.i2d_last_error_ms = now_ms;
        }
        port_cpu_buf_copy(dest, dest_area, src, src_area);
    } else {
        port_prepare_i2d_destination(dest, &dest_copy);
#if !defined(G32S105_LOW_NOISE)
        if ((s_port.i2d_tasks & 0x1FU) == 1U) {
            IM_LOGI("LVGL I2D: tasks=%u errors=%u last=%ux%u",
                    (unsigned)s_port.i2d_tasks,
                    (unsigned)s_port.i2d_errors,
                    (unsigned)width, (unsigned)height);
        }
#endif
    }
}
#endif

static void port_flush_v9(lv_display_t *display, const lv_area_t *area,
                          uint8_t *pixels)
{
    lv_draw_buf_t *active = lv_display_get_buf_active(display);
    int32_t frame = (pixels == s_port.frame[0]) ? 0 :
                    (pixels == s_port.frame[1]) ? 1 : -1;
    error_code_t ret;

    if ((frame < 0) || (pixels == NULL) || (area == NULL) ||
        (active == NULL)) {
        lv_display_flush_ready(display);
        return;
    }

    /*
     * A DIRECT refresh can contain several disjoint areas. Clean every one as
     * it is rendered; waiting for the last area leaves earlier cache lines
     * dirty and lets asynchronous eviction compete with DPU scanout.
     */
    if (!port_clean_rect(pixels, active->header.stride, area)) {
        port_frame_clean_fail(frame);
    } else {
        port_frame_clean_ok(frame);
    }
    if (!lv_display_flush_is_last(display)) {
        lv_display_flush_ready(display);
        return;
    }
    {
        const uint32_t flags =
            port_frame_can_skip_commit_clean(frame) ?
            FB_PAN_FLAG_INTERNAL_FRAME_CLEAN : FB_PAN_FLAG_NONE;

        ret = lv_port_panel_pan_display_ex((uint32_t)frame, flags);
    }
    if (ret != IM_OK) {
        IM_LOGE("LVGL direct: fb_pan_display(%d) failed ret=%d",
                (int)frame, (int)ret);
        port_frame_commit_fail(frame);
        lv_display_flush_ready(display);
        return;
    }
    port_frame_commit_success(frame);
    s_port.pending = frame;
    /* Keep flushing=1 until LVGL asks to reuse the next DIRECT buffer. */
}

static void port_flush_wait(lv_display_t *display)
{
    error_code_t ret;
    int32_t frame;
    (void)display;
    if (s_port.pending < 0) {
        return;
    }
    frame = s_port.pending;
    ret = lv_port_panel_wait_presented((uint32_t)frame);
    if (ret == IM_OK) {
        s_port.presented = frame;
        s_port.pending = -1;
        return;
    }

    /*
     * The descriptor has already been committed, so this frame is the best
     * known front image even if the expected EOD was lost or arrived after the
     * bounded lease expired. A second buffer is available for the next render;
     * retain the GUI lock would leave touch, shell diagnostics, and recovery
     * paths permanently blocked. Publish the committed frame and let LVGL
     * continue with conservative full-area fallbacks where necessary.
     */
    IM_LOGE("LVGL direct: EOD wait frame=%d failed ret=%d; "
            "release GUI lock and keep committed frame as front",
            (int)frame, (int)ret);
    port_force_frame_full_clean(s_port.frame[frame]);
    s_port.presented = frame;
    s_port.pending = -1;
}

static void port_render_start(lv_event_t *event)
{
    lv_display_t *display = lv_event_get_target(event);
    lv_draw_buf_t *active = lv_display_get_buf_active(display);

    if ((active != NULL) && (active->data != NULL)) {
        port_mark_frame_dirty(active->data);
    }

    /*
     * The scroll shift writes the newly active DIRECT buffer before normal
     * damage rendering starts. If that was the previous on-screen buffer, do
     * not memmove it until its post-commit EOD lease has retired.
     */
    port_apply_scroll_shift(display);
}

static bool port_layout(const lcd_panel_t *panel)
{
    const uint32_t width = lv_port_panel_get_width();
    const uint32_t height = lv_port_panel_get_height();
    const uint32_t stride = lv_port_panel_get_bytes_per_line();
    const uint32_t frame_bytes = lv_port_panel_get_bytes_per_frame();
    uint8_t *base = lv_port_panel_get_mem();

    if ((panel == NULL) || (base == NULL) || (width == 0U) || (height == 0U) ||
        (stride < width * PORT_BYTES_PER_PIXEL) ||
        (lv_port_panel_get_frame_count() < 2U) ||
        (frame_bytes < stride * height)) {
        return false;
    }
    s_port.frame[0] = base;
    s_port.frame[1] = base + frame_bytes;
    s_port.width = width;
    s_port.height = height;
    s_port.stride = stride;
    s_port.frame_bytes = frame_bytes;
    s_port.frame_clean_base[0] = false;
    s_port.frame_clean_base[1] = false;
    s_port.frame_clean_cycle[0] = false;
    s_port.frame_clean_cycle[1] = false;
    s_port.frame_clean_fault[0] = false;
    s_port.frame_clean_fault[1] = false;
    return true;
}

error_code_t lv_port_disp_init(const lcd_panel_t *panel)
{
    error_code_t ret;

    if (s_port.ready) {
        return IM_ERR_ALREADY_EXISTS;
    }
    if (lv_port_lvgl_mutex_is_owner()) {
        return IM_ERR_BUSY;
    }
    if (lv_port_panel_get_fb_handle() != NULL) {
        return IM_ERR_BUSY;
    }

    s_port.presented = -1;
    s_port.pending = -1;
    lv_port_lvgl_mutex_init();

    ret = lv_port_panel_init(panel);
    if (ret != IM_OK) {
        IM_LOGE("LVGL direct: panel init failed ret=%d", (int)ret);
        return ret;
    }
    if (!port_layout(panel)) {
        IM_LOGE("LVGL direct: unsupported DPU framebuffer layout");
        (void)lv_port_panel_deinit();
        return IM_ERR_UNSUPPORTED;
    }

    lv_port_lvgl_mutex_lock();
    s_port.display = lv_display_create((int32_t)s_port.width,
                                       (int32_t)s_port.height);
    if (s_port.display != NULL) {
        lv_display_set_color_format(s_port.display, PORT_LVGL_COLOR_FORMAT);
        /* DIRECT updates only changed areas into the DPU framebuffer.
         * The I2D hook below bounds and offloads the two-frame synchronization;
         * small/invalid rectangles and hardware failures fall back to CPU. */
        lv_display_set_buffers_with_stride(
            s_port.display, s_port.frame[0], s_port.frame[1],
            s_port.frame_bytes, s_port.stride,
            LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_render_mode(s_port.display,
                                   LV_DISPLAY_RENDER_MODE_DIRECT);
        lv_display_set_flush_cb(s_port.display, port_flush_v9);
        lv_display_set_flush_wait_cb(s_port.display, port_flush_wait);
        lv_display_add_event_cb(s_port.display, port_perf_event,
                                LV_EVENT_ALL, NULL);
        lv_display_add_event_cb(s_port.display, port_render_start,
                                LV_EVENT_RENDER_START, NULL);
#if defined(G32S105_LVGL_I2D)
        (void)port_i2d_open();
        if (s_port.i2d != NULL) {
            lv_draw_buf_handlers_t *handlers =
                lv_draw_buf_get_handlers();
            if (handlers != NULL) {
                s_i2d_orig_buf_copy_cb = handlers->buf_copy_cb;
                handlers->buf_copy_cb = port_i2d_buf_copy;
            }
        }
#endif
    }
    lv_port_lvgl_mutex_unlock();

    if (s_port.display == NULL) {
        IM_LOGE("LVGL direct: display creation failed");
        (void)lv_port_panel_deinit();
        s_port.display = NULL;
        s_port.presented = -1;
        return IM_ERR_NO_MEMORY;
    }

    s_port.ready = true;
    memset(&s_perf, 0, sizeof(s_perf));
    memset(&s_scroll, 0, sizeof(s_scroll));
#define PORT_RENDER_MODE_NAME "DIRECT"
    IM_LOGI("LVGL direct: %s %ux%u stride=%u, %s DPU-owned 2-frame buffers, "
            "i2d=%s",
            PORT_COLOR_NAME, (unsigned)s_port.width,
            (unsigned)s_port.height, (unsigned)s_port.stride,
            PORT_RENDER_MODE_NAME,
#if defined(G32S105_LVGL_I2D)
            "DIRECT-copy/outstanding=" G32S105_I2D_OUTSTANDING_TEXT
#else
            "off"
#endif
            );
    return IM_OK;
}

error_code_t lv_port_disp_deinit_checked(void)
{
    error_code_t ret;

    if (!s_port.ready) {
        return IM_OK;
    }
    if (lv_port_lvgl_mutex_is_owner() || lv_port_panel_is_borrowed()) {
        return IM_ERR_BUSY;
    }
    lv_port_lvgl_mutex_lock();
#if defined(G32S105_LVGL_I2D)
    {
        lv_draw_buf_handlers_t *handlers = lv_draw_buf_get_handlers();
        if ((handlers != NULL) &&
            (handlers->buf_copy_cb == port_i2d_buf_copy)) {
            handlers->buf_copy_cb = s_i2d_orig_buf_copy_cb;
        }
        s_i2d_orig_buf_copy_cb = NULL;
    }
#endif
    lv_display_delete(s_port.display);
    s_port.display = NULL;
#if defined(G32S105_LVGL_I2D)
    if (s_port.i2d != NULL) {
        (void)im_i2d_deinit(s_port.i2d);
        s_port.i2d = NULL;
    }
#endif
    lv_port_lvgl_mutex_unlock();
    ret = lv_port_panel_deinit();
    if (ret != IM_OK) {
        return ret;
    }
    s_port.display = NULL;
    s_port.frame[0] = NULL;
    s_port.frame[1] = NULL;
    s_port.width = 0U;
    s_port.height = 0U;
    s_port.stride = 0U;
    s_port.frame_bytes = 0U;
    s_port.composing = -1;
    s_port.frame_clean_base[0] = false;
    s_port.frame_clean_base[1] = false;
    s_port.frame_clean_cycle[0] = false;
    s_port.frame_clean_cycle[1] = false;
    s_port.frame_clean_fault[0] = false;
    s_port.frame_clean_fault[1] = false;
    s_port.ready = false;
#if defined(G32S105_LVGL_I2D)
    s_port.i2d = NULL;
    s_port.i2d_tasks = 0U;
    s_port.i2d_errors = 0U;
    s_port.i2d_last_error_ms = 0U;
    s_port.i2d_retry_at_ms = 0U;
#endif
    s_port.presented = -1;
    s_port.pending = -1;
    memset(&s_scroll, 0, sizeof(s_scroll));
    return IM_OK;
}

void lv_port_disp_deinit(void)
{
    const error_code_t ret = lv_port_disp_deinit_checked();

    if (ret != IM_OK) {
        IM_LOGW("LVGL direct: deinit failed ret=%d", (int)ret);
    }
}

error_code_t lv_port_disp_begin_external(void *owner,
    lv_port_panel_lease_t *lease_out, uint64_t deadline_us)
{
    (void)owner;
    (void)lease_out;
    (void)deadline_us;
    return IM_ERR_UNSUPPORTED;
}

error_code_t lv_port_disp_end_external(void *owner,
    const lv_port_panel_lease_t *lease, uint64_t deadline_us)
{
    (void)owner;
    (void)lease;
    (void)deadline_us;
    return IM_ERR_UNSUPPORTED;
}
