/**
 * @file fb_dpu.h
 * @brief DPU-backed framebuffer registration and frame-completion diagnostics.
 */
#ifndef FB_DPU_H
#define FB_DPU_H

#include <stdint.h>

#include "im_error.h"
#include "lcd_panel.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register a DPU framebuffer device.
 * @param panel Static panel description used when the framebuffer is opened.
 * @return IM_OK on success, IM_ERR_INVALID_PARAM for an invalid panel, or an
 *         error from fb_register_device().
 * @note Call once during system initialization before concurrent framebuffer use.
 *       Repeated registration returns IM_ERR_ALREADY_REGISTERED.
 */
error_code_t fb_dpu_register(const lcd_panel_t *panel);

/**
 * @brief Read the most recent displayed commit's completion epoch.
 *
 * Returns the EOD generation that must be reached before the frame passed to
 * the latest fb_pan_display() is safe to overwrite.
 */
error_code_t fb_dpu_frame_end_count(uint64_t *count);

/** Return the EOD epoch by which the latest submitted frame is known retired. */
error_code_t fb_dpu_committed_end_count(uint64_t *count);

/** Return the framebuffer index bound to that epoch. */
error_code_t fb_dpu_committed_frame_get(uint32_t *frame_index);

/** Wait until the latest submitted frame has reached its DISPLAY_END. */
error_code_t fb_dpu_wait_committed(uint32_t timeout_ms);

/** Snapshot software and register state for submit/EOD diagnostics. */
typedef struct {
    uint64_t eod_generation;
    uint64_t committed_generation;
    uint32_t committed_frame;
    uint32_t frame_in_flight;
    uint32_t last_irq_status;
    uint32_t underrun_count;
    uint32_t dpu_status;
    uint32_t irq_mask;
    uint32_t irq_status;
    uint32_t frame_desc_addr;
    uint32_t layer_desc_addr;
    uint32_t internal_clean_hint_count;
    uint32_t commit_clean_skip_count;
    uint32_t commit_clean_count;
    uint32_t commit_clean_last_us;
    uint32_t commit_clean_avg_us;
} fb_dpu_diag_t;

error_code_t fb_dpu_diag_get(fb_dpu_diag_t *diag);

/** Return the framebuffer base and one frame size for pixel diagnostics. */
error_code_t fb_dpu_memory_get(const uint8_t **base, uint32_t *frame_bytes);

#ifdef __cplusplus
}
#endif

#endif /* FB_DPU_H */
