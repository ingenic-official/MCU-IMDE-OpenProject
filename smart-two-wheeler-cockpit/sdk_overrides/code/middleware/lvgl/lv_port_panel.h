/**
 * @file lv_port_panel.h
 * @brief LVGL panel bring-up shared by the 8.x and 9.x ports.
 */
#ifndef LV_PORT_PANEL_H
#define LV_PORT_PANEL_H

#include <stdint.h>
#include <stdbool.h>

#include "fb.h"
#include "im_error.h"
#include "lcd_panel.h"

/**
 * @brief Register the panel with the framebuffer, open fb0, and turn the
 *        backlight on.
 *
 * @param panel Panel descriptor to display. The board owns the descriptor and
 *              its pin binding; it must remain valid until panel deinit.
 * @return IM_OK on success, the underlying error otherwise (IM_ERR_UNSUPPORTED
 *         when the framebuffer pixel format is not ARGB8888).
 * @note Stop the display port and drain borrowers before panel deinit.
 */
error_code_t lv_port_panel_init(const lcd_panel_t *panel);

/** @brief Descriptor of the active panel; NULL until lv_port_panel_init succeeds. */
const lcd_panel_t *lv_port_panel_get_panel(void);

/**
 * @brief Turn the active panel backlight on or off.
 * @param enabled true to enable the backlight, false to keep the panel dark.
 * @return IM_OK, IM_ERR_NOT_READY before panel init, or the board GPIO error.
 * @note Panel power stays enabled. Call only from task context.
 */
error_code_t lv_port_panel_backlight_set(bool enabled);

/** @brief Panel width in pixels; 0 until lv_port_panel_init succeeds. */
uint32_t lv_port_panel_get_width(void);

/** @brief Panel height in lines; 0 until lv_port_panel_init succeeds. */
uint32_t lv_port_panel_get_height(void);

/** @brief Bytes per line including padding; 0 until lv_port_panel_init succeeds. */
uint32_t lv_port_panel_get_bytes_per_line(void);

/** @brief Bytes per frame; 0 until lv_port_panel_init succeeds. */
uint32_t lv_port_panel_get_bytes_per_frame(void);

/** @brief Framebuffer frame count used by lv_port_panel_pan_display; 0 until init. */
uint32_t lv_port_panel_get_frame_count(void);

/**
 * @brief Framebuffer base address.
 * @return Framebuffer base address, owned by the fb layer and only borrowed by
 *         the caller; NULL until lv_port_panel_init succeeds.
 */
uint8_t *lv_port_panel_get_mem(void);

/**
 * @brief Wait until the most recently presented frame's display-end completes.
 * @param frame_index Native frame index currently being reused.
 * @return IM_OK, IM_ERR_TIMEOUT, IM_ERR_NOT_READY, or invalid parameter.
 */
error_code_t lv_port_panel_wait_presented(uint32_t frame_index);

/**
 * @brief Show the given framebuffer frame.
 * @param frame_index Frame index, less than lv_port_panel_get_frame_count().
 * @return The underlying fb_pan_display error code.
 */
error_code_t lv_port_panel_pan_display(uint32_t frame_index);

/**
 * @brief Show a framebuffer frame with one-shot presentation metadata.
 * @param frame_index Frame index, less than lv_port_panel_get_frame_count().
 * @param flags Framebuffer pan flags for this exact presentation.
 * @return The underlying fb_pan_display_ex() error code.
 */
error_code_t lv_port_panel_pan_display_ex(uint32_t frame_index,
                                          uint32_t flags);

/** @brief Underlying fb handle for callers that drive fb directly. */
fb_handle_t *lv_port_panel_get_fb_handle(void);

/**
 * @brief Close the panel after the display port and consumers stop.
 * @return IM_OK if closed, IM_ERR_BUSY if borrowed, otherwise the FB error.
 * @note Task context; serialize against initialization and presents.
 */
error_code_t lv_port_panel_deinit(void);

/**
 * @brief Borrowed output handle and cookie.
 * @note Do not close the handle; return the cookie unchanged.
 */
typedef struct {
    fb_handle_t *handle;
    uint32_t cookie;
} lv_port_panel_lease_t;

/**
 * @brief Borrow the panel output.
 * @param owner Non-NULL identity kept alive until the loan is returned.
 * @param lease_out Receives the borrowed handle/cookie; non-NULL.
 * @return IM_OK, IM_ERR_INVALID_PARAM or IM_ERR_BUSY.
 * @note Native port under the GUI mutex; repeated borrowing returns BUSY.
 */
error_code_t lv_port_panel_begin_external(void *owner, lv_port_panel_lease_t *lease_out);

/**
 * @brief Return the output loan after native restoration.
 * @param owner Identity used to borrow the output.
 * @param cookie Unchanged cookie from that loan.
 * @return IM_OK, IM_ERR_INVALID_PARAM or IM_ERR_NOT_READY.
 * @note Native port under the GUI mutex; stop consumers first. Errors retain it.
 */
error_code_t lv_port_panel_end_external(void *owner, uint32_t cookie);

/** @brief Query whether an output loan is live; task context only. */
bool lv_port_panel_is_borrowed(void);

/**
 * @brief Copy a complete ARGB8888 UI into the native FB and present it.
 * @param pixels Caller-owned image, readable until return; non-NULL.
 * @param stride Source bytes per row, at least width * 4.
 * @param width Native panel width in pixels.
 * @param height Native panel height in pixels.
 * @return IM_OK on success, otherwise the layout/state/FB error.
 * @note Native port under the GUI mutex; copies pixels synchronously.
 */
error_code_t lv_port_panel_copy_native(const void *pixels, uint32_t stride,
                                      uint32_t width, uint32_t height);

/**
 * @brief Stop external scanout and restore native UI.
 * @param owner Identity used to borrow the output.
 * @param cookie Unchanged cookie from that loan.
 * @param pixels ARGB8888 UI readable until return; NULL clears the frame.
 * @param stride Source bytes per row; ignored for NULL pixels.
 * @param width Native width in pixels; ignored for NULL pixels.
 * @param height Native height in pixels; ignored for NULL pixels.
 * @return IM_OK on success, otherwise the validation/state/FB error.
 * @note Native port under the GUI mutex; stop consumers first. The panel
 *       stays enabled: only the DPU layer is re-pointed at the native frame.
 *       Errors retain the loan and may leave scanout on the graph frame.
 *       Return the loan only on success.
 */
error_code_t lv_port_panel_restore_native(void *owner, uint32_t cookie,
    const void *pixels, uint32_t stride, uint32_t width, uint32_t height);

/** @brief Report whether an external lease is retained after restore failure. */
bool lv_port_panel_external_restore_failed(void);

#endif /* LV_PORT_PANEL_H */
