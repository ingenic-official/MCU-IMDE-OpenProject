/**
 * @file fb.h
 * @brief Framebuffer middleware -- shared type definitions.
 */
#ifndef IM_FB_H
#define IM_FB_H

#include <stdint.h>
#include <stdbool.h>

#include "im_error.h"

#ifdef __cplusplus
extern "C" {
#endif

struct fb_device;

typedef struct fb_handle fb_handle_t;

/**
 * @brief Framebuffer pixel format.
 */
typedef enum {
    FB_PIXEL_FORMAT_RGB555   = 0, /**< 16-bit RGB555. */
    FB_PIXEL_FORMAT_ARGB1555 = 1, /**< 16-bit RGB555; A bit is ignored by DPU. */
    FB_PIXEL_FORMAT_RGB565   = 2, /**< 16-bit RGB565. */
    FB_PIXEL_FORMAT_RGB888   = 3, /**< RGB in a 32-bit lane; bits 31:24 are ignored. */
    FB_PIXEL_FORMAT_ARGB8888 = 4, /**< 32-bit ARGB8888; A byte is ignored by DPU. */
    FB_PIXEL_FORMAT_NV12     = 5, /**< Y plus interleaved UV 4:2:0 planes. */
    FB_PIXEL_FORMAT_NV21     = 6, /**< Y plus interleaved VU 4:2:0 planes. */
    FB_PIXEL_FORMAT_YUV422   = 7, /**< Packed YUYV: Y0, U, Y1, V. */
} fb_pixel_format_t;

/**
 * @brief Framebuffer layer data source.
 */
typedef enum {
    FB_LAYER_SOURCE_MEMORY = 0,
    FB_LAYER_SOURCE_IPU,
} fb_layer_source_t;

/**
 * @brief One-shot presentation flags for fb_pan_display_ex().
 */
typedef enum {
    FB_PAN_FLAG_NONE = 0,
    /**
     * The complete internal frame is already clean in the data cache.
     *
     * The caller must have completed every write to the internal frame and
     * performed the corresponding cache maintenance before this call. The
     * flag applies only to this presentation and must not be used for external
     * or user-supplied memory layers.
     */
    FB_PAN_FLAG_INTERNAL_FRAME_CLEAN = 1U << 0,
} fb_pan_flags_t;

#define FB_PAN_FLAG_ALL ((uint32_t)FB_PAN_FLAG_INTERNAL_FRAME_CLEAN)

/**
 * @brief One framebuffer memory plane.
 */
typedef struct {
    /** Plane base address. */
    void *addr;
    /** Line stride in bytes. */
    uint32_t stride_bytes;
} fb_plane_t;

/**
 * @brief One framebuffer layer configuration.
 *
 * Single-layer only. Scaling, rotation, and alpha composition are not
 * supported; source crop coordinates are not configured explicitly.
 */
typedef struct {
    /** Layer input source. */
    fb_layer_source_t source;
    /** Pixel format stored in the framebuffer. */
    fb_pixel_format_t format;
    /** Layer width in pixels. */
    uint16_t width;
    /** Layer height in pixels. */
    uint16_t height;
    /** X offset in frame, pixels from left edge. */
    uint16_t xpos;
    /** Y offset in frame, pixels from top edge. */
    uint16_t ypos;
    /** Packed buffer plane. Used by RGB formats and packed YUYV. */
    fb_plane_t rgb;
    /** Y/luma buffer plane. Used by NV12/NV21 formats. */
    fb_plane_t y;
    /** UV/chroma buffer plane. Used by NV12/NV21 formats. */
    fb_plane_t uv;
} fb_layer_config_t;

/**
 * @brief Internal framebuffer allocation information.
 */
typedef struct {
    uint16_t width;
    uint16_t height;
    fb_pixel_format_t format;
    /** Packed line size, or the common Y/UV line size for planar formats. */
    uint32_t bytes_per_line;
    /** One internal frame, including planar boundary and tail alignment padding. */
    uint32_t bytes_per_frame;
    uint32_t frame_count;
    void *fb_mem;
} fb_info_t;

typedef struct {
    error_code_t (*open)(struct fb_device *dev);
    error_code_t (*close)(struct fb_device *dev);
    error_code_t (*enable)(struct fb_device *dev);
    error_code_t (*disable)(struct fb_device *dev);
    error_code_t (*is_enabled)(struct fb_device *dev, bool *enabled);
    error_code_t (*get_info)(struct fb_device *dev, fb_info_t *info);
    error_code_t (*set_config)(struct fb_device *dev, const fb_layer_config_t *config);
    error_code_t (*enable_config)(struct fb_device *dev);
    error_code_t (*disable_config)(struct fb_device *dev);
    /** Compatibility callback for legacy backends. */
    error_code_t (*pan_display)(struct fb_device *dev, uint32_t frame_index);
    /** Optional flags-aware operation with strict one-shot flag semantics. */
    error_code_t (*pan_display_ex)(struct fb_device *dev, uint32_t frame_index,
                                   uint32_t flags);
    error_code_t (*get_input_source)(struct fb_device *dev, fb_layer_source_t *source);
    error_code_t (*get_frame_end_count)(struct fb_device *dev, uint64_t *count);
} fb_ops_t;

typedef struct fb_device {
    const char *name;
    const fb_ops_t *ops;
    void *user_ctx;
} fb_device_t;

/**
 * @brief Register one framebuffer device.
 * @param dev Framebuffer device descriptor.
 * @return IM_OK on success, or an error code.
 * @note Call this during system initialization before concurrent fb API use.
 */
error_code_t fb_register_device(fb_device_t *dev);

/**
 * @brief Open a registered framebuffer device by name.
 * @param name Framebuffer device name, such as "fb0".
 * @param handle_out Output handle. Set to NULL on failure.
 * @return IM_OK, IM_ERR_NOT_READY, IM_ERR_NOT_FOUND, IM_ERR_BUSY, or an error code.
 * @note Thread context only. The opened handle is the sole handle for the device.
 */
error_code_t fb_open(const char *name, fb_handle_t **handle_out);

/**
 * @brief Close a framebuffer handle.
 * @param handle Handle returned by fb_open().
 * @return IM_OK, IM_ERR_BUSY when enabled, or an error code.
 */
error_code_t fb_close(fb_handle_t *handle);

/**
 * @brief Enable the framebuffer hardware.
 * @param handle Handle returned by fb_open().
 * @return IM_OK on success, or an error code.
 * @note Does not submit an initial frame.
 */
error_code_t fb_enable(fb_handle_t *handle);

/**
 * @brief Disable the framebuffer hardware.
 * @param handle Handle returned by fb_open().
 * @return IM_OK on success, or the first cleanup error.
 * @note Retains internal buffers and the stored user configuration.
 */
error_code_t fb_disable(fb_handle_t *handle);

/**
 * @brief Query whether framebuffer hardware is enabled.
 * @param handle Handle returned by fb_open().
 * @param enabled Output enabled state.
 * @return IM_OK on success, or an error code.
 */
error_code_t fb_is_enabled(fb_handle_t *handle, bool *enabled);

/**
 * @brief Query internal framebuffer information.
 * @param handle Handle returned by fb_open().
 * @param info Output internal framebuffer information.
 * @return IM_OK on success, or an error code.
 * @note For an internal memory layer, this call allocates the scanout
 *       buffers on first use. A direct IPU layer does not allocate them.
 *       For NV12/NV21, frame N starts at fb_mem + N * bytes_per_frame.
 *       Its Y plane starts at the frame base and UV plane starts at
 *       IM_ALIGN_UP(bytes_per_line * height, 8) bytes from the frame base.
 *       YUV422 uses one packed YUYV buffer with bytes_per_line equal to
 *       width * 2.
 */
error_code_t fb_get_info(fb_handle_t *handle, fb_info_t *info);

/**
 * @brief Store one complete external memory layer configuration.
 * @param handle Handle returned by fb_open().
 * @param config Complete layer configuration copied by this call.
 * @return IM_OK, IM_ERR_INVALID_PARAM, IM_ERR_UNSUPPORTED, or an error code.
 * @note Plane addresses are CPU virtual addresses in DPU-accessible memory.
 *       The caller owns their storage and must provide enough bytes for each
 *       plane; framebuffer does not copy, pad, or derive plane data. Storage
 *       must remain valid until fb_disable() completes, because the DPU may
 *       still be scanning the most recently presented external layer.
 *       NV12/NV21 use the y and uv planes and require even width and height.
 *       YUV422 uses rgb as a packed YUYV plane; its width must be even and
 *       its byte stride must be a multiple of 2 and at least width * 2.
 */
error_code_t fb_set_config(fb_handle_t *handle, const fb_layer_config_t *config);

/**
 * @brief Select the stored external layer for the next presentation.
 * @param handle Handle returned by fb_open().
 * @return IM_OK, IM_ERR_NOT_READY when no configuration is stored, or an error code.
 */
error_code_t fb_enable_config(fb_handle_t *handle);

/**
 * @brief Select the internal framebuffer for the next presentation.
 * @param handle Handle returned by fb_open().
 * @return IM_OK on success, or an error code.
 */
error_code_t fb_disable_config(fb_handle_t *handle);

/**
 * @brief Present one framebuffer by index.
 * @param handle Handle returned by fb_open().
 * @param frame_index Internal frame index, or zero for an enabled user layer.
 * @return IM_OK, IM_ERR_NOT_READY, IM_ERR_TIMEOUT, or an error code.
 * @note The call waits for the preceding frame when required, submits the
 *       requested frame, and waits for one new display-end before returning.
 *       For IPU sources the IPU owns pixel submission; this call then only
 *       waits for the frame already fed to the DPU. It is the single display
 *       and frame-boundary API; it is not ISR-safe.
 *       User memory planes remain in use until fb_disable() completes; cache
 *       clean is automatic.
 */
error_code_t fb_pan_display(fb_handle_t *handle, uint32_t frame_index);

/**
 * @brief Present one framebuffer by index with one-shot producer metadata.
 * @param handle Handle returned by fb_open().
 * @param frame_index Internal frame index, or zero for an enabled user layer.
 * @param flags A combination of fb_pan_flags_t values.
 * @return IM_OK, IM_ERR_INVALID_PARAM, IM_ERR_UNSUPPORTED, IM_ERR_NOT_READY,
 *         IM_ERR_TIMEOUT, or another backend error.
 * @note FB_PAN_FLAG_INTERNAL_FRAME_CLEAN is an assertion about this exact
 *       presentation only. The caller must complete all writes and cache
 *       maintenance before entering this function. Backends must retain their
 *       normal cache maintenance when any condition cannot be proven.
 * @note This function is not ISR-safe.
 */
error_code_t fb_pan_display_ex(fb_handle_t *handle, uint32_t frame_index,
                               uint32_t flags);

/**
 * @brief Read the current DPU input source.
 */
error_code_t fb_get_input_source(fb_handle_t *handle, fb_layer_source_t *source);

/**
 * @brief Read the monotonic count of DPU display-end interrupts.
 *
 * The backend increments this counter once for each DISPLAY_END callback.
 * Take two snapshots to measure an interval; this is a diagnostic API, not a
 * second panel clock.
 */
error_code_t fb_get_frame_end_count(fb_handle_t *handle, uint64_t *count);

#ifdef __cplusplus
}
#endif

#endif /* IM_FB_H */
