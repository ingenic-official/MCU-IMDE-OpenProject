/**
 * @file ogc_uvc_service.c
 * @brief IMVF dual-camera composition, OSD, JPEG encoding, and UVC transport.
 */
#include "ogc_uvc_service.h"

#include "ogc_fast_mem.h"
#include "ogc_gesture_service.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "im_error.h"
#include "im_log.h"
#include "im_time.h"
#include "os/os.h"

#if defined(CONFIG_USB_GADGET_UVC) && \
    defined(CONFIG_DEVICE_SENSOR_GC0308_DVP) && \
    defined(CONFIG_DEVICE_SENSOR_SC035_MIPI) && \
    defined(CONFIG_IMVF) && \
    defined(CONFIG_IMVF_ENABLE_CAMERA) && \
    defined(CONFIG_IMVF_ENABLE_JPEGE) && \
    defined(CONFIG_IMVF_ENABLE_OSD)

#include "im_cache.h"
#include "im_vf_graph.h"
#include "im_vf_jpege.h"
#include "im_vf_osd.h"
#include "ogc_camera.h"
#include "usb/gadget_uvc.h"
#include "usb/usb.h"
#include "usb/usb_errno_compat.h"
#include "v1_cpu.h"

#define UVC_SENSOR_WIDTH 640U
#define UVC_SENSOR_HEIGHT 480U
#define UVC_DUAL_WIDTH (UVC_SENSOR_WIDTH + UVC_SENSOR_HEIGHT)
#define UVC_DUAL_HEIGHT UVC_SENSOR_WIDTH
#define UVC_CIM0_WIDTH UVC_SENSOR_WIDTH
#define UVC_CIM0_HEIGHT UVC_SENSOR_HEIGHT
#define UVC_CIM1_WIDTH UVC_SENSOR_HEIGHT
#define UVC_CIM1_HEIGHT UVC_SENSOR_WIDTH
#define UVC_FPS 30U
#define UVC_JPEG_BUFFER_SIZE (384U * 1024U)
#define UVC_CANVAS_SIZE (UVC_DUAL_WIDTH * UVC_DUAL_HEIGHT * 3U / 2U)
#define UVC_CANVAS_CACHE_PADDING (128U * 1024U)
#define UVC_WAIT_POLL_MS 20U
#define UVC_TX_TIMEOUT_MS 2000U
#define UVC_QP 30U
#define UVC_SLOT_COUNT 2U
/* 30 fps / 2 = 15 Hz (~67 ms), inside the 700 ms confirmation window. */
#define UVC_GESTURE_SUBMIT_EVERY_FRAMES 2U
#define UVC_FPS_WINDOW_US 3000000ULL
#define UVC_US_PER_SECOND 1000000ULL
#define UVC_FPS_TEXT_SCALE 2U
#define UVC_FPS_TEXT_GAP 1U
#define UVC_FPS_TEXT_MARGIN 10U
#define UVC_FPS_TEXT_ROWS 7U
#define UVC_FPS_TEXT_COLOR 150U
#define UVC_FPS_TEXT_U_COLOR 44U
#define UVC_FPS_TEXT_V_COLOR 21U
#define UVC_GRAPH_OPEN_RETRIES 3U
#define UVC_GRAPH_RETRY_DELAY_MS 200U
#define UVC_CAMERA_THREAD_STACK_KB 16U

typedef enum {
    UVC_STATE_OFF = 0,
    UVC_STATE_STARTING,
    UVC_STATE_WAIT_USB,
    UVC_STATE_STREAMING,
    UVC_STATE_PREVIEW,
    UVC_STATE_ERROR,
} ogc_uvc_state_t;

typedef enum {
    UVC_TRANSFORM_NONE = 0,
    UVC_TRANSFORM_MIRROR_H,
} ogc_uvc_transform_t;

typedef struct {
    uint8_t width;
    uint8_t rows[UVC_FPS_TEXT_ROWS];
} ogc_uvc_fps_glyph_t;

typedef struct {
    const char *name;
    uint32_t camera_index;
    uint8_t stream_id;
    uint32_t dst_x;
    uint32_t dst_y;
    ogc_uvc_transform_t transform;
    bool i2d_rotated;
    im_vf_subscriber_t *subscriber;
    uint32_t generation;
    uint32_t consumed_generation;
    volatile bool layout_valid;
} ogc_uvc_slot_t;

static ogc_uvc_slot_t s_slots[UVC_SLOT_COUNT] = {
    {
        .name = "SC035",
        .camera_index = OGC_CAMERA_INDEX_CIM0,
    },
    {
        .name = "GC0308",
        .camera_index = OGC_CAMERA_INDEX_CIM1,
        .i2d_rotated = true,
    },
};

static uint8_t s_canvas_mem[UVC_CANVAS_SIZE + UVC_CANVAS_CACHE_PADDING]
    __attribute__((aligned(256)));
static uint8_t s_jpeg_buffer_mem[UVC_JPEG_BUFFER_SIZE]
    __attribute__((aligned(256)));
static uint8_t *s_canvas;
static uint8_t *s_jpeg_buffer;
static struct uvc_buffer s_uvc_buffer;
static struct mutex s_canvas_mutex;
static bool s_canvas_mutex_ready;
static im_vf_graph_t *s_graph;
static thread_ptr_t s_thread;
static volatile bool s_stop_requested;
static volatile bool s_stream_on;
static volatile bool s_connected;
static volatile bool s_buffer_busy;
static volatile bool s_usb_core_ready;
static volatile bool s_gadget_ready;
static volatile bool s_jpege_ready;
static volatile bool s_accept_frames;
static volatile bool s_preview_mode;
static volatile bool s_format_valid;
static volatile ogc_uvc_state_t s_state = UVC_STATE_OFF;
static volatile ogc_uvc_mode_t s_mode = OGC_UVC_MODE_DUAL;
static volatile ogc_uvc_mode_t s_gadget_mode = OGC_UVC_MODE_DUAL;
static volatile uint32_t s_output_width = UVC_DUAL_WIDTH;
static volatile uint32_t s_output_height = UVC_DUAL_HEIGHT;
static volatile uint32_t s_active_slots = UVC_SLOT_COUNT;
static uint32_t s_active_indices[UVC_SLOT_COUNT];
static volatile uint32_t s_frames;
static volatile int32_t s_error;
static volatile uint32_t s_gesture_submit_frame_count;
static uint64_t s_fps_window_start_us;
static uint32_t s_fps_window_frames;
static uint32_t s_fps_value;

static const unsigned int s_uvc_fps[] = {UVC_FPS};
static struct uvc_frame_config s_frame_config;
static struct uvc_format_config s_formats[1];
static struct uvc_device_config s_uvc_config;
static const struct gadget_id s_usb_id = {
    .vendor_id = 0x1d6bU,
    .product_id = 0x0102U,
};

static void ogc_uvc_blit_image(const ogc_uvc_slot_t *slot,
                               const im_vf_image_t *image);
static void ogc_uvc_blit_mirrored(const ogc_uvc_slot_t *slot,
                                  const im_vf_image_t *image);

static void ogc_uvc_mirror_row(uint8_t *dst, const uint8_t *src,
                               uint32_t width)
{
    const ogc_u32_alias_t *src_words = (const ogc_u32_alias_t *)src;
    ogc_u32_alias_t *dst_words = (ogc_u32_alias_t *)dst;
    uint32_t words = width >> 2U;
    uint32_t i;

    if (((width & 3U) != 0U) ||
        ((((uintptr_t)src | (uintptr_t)dst) & 3U) != 0U)) {
        uint32_t y;

        for (y = 0U; y < width; y++) {
            dst[y] = src[width - 1U - y];
        }
        return;
    }

    i = 0U;
    while (i < (words & ~3U)) {
        uint32_t v0 = src_words[words - 1U - i];
        uint32_t v1 = src_words[words - 2U - i];
        uint32_t v2 = src_words[words - 3U - i];
        uint32_t v3 = src_words[words - 4U - i];

        v0 = ((v0 & 0x000000FFU) << 24) |
             ((v0 & 0x0000FF00U) << 8) |
             ((v0 & 0x00FF0000U) >> 8) |
             ((v0 & 0xFF000000U) >> 24);
        v1 = ((v1 & 0x000000FFU) << 24) |
             ((v1 & 0x0000FF00U) << 8) |
             ((v1 & 0x00FF0000U) >> 8) |
             ((v1 & 0xFF000000U) >> 24);
        v2 = ((v2 & 0x000000FFU) << 24) |
             ((v2 & 0x0000FF00U) << 8) |
             ((v2 & 0x00FF0000U) >> 8) |
             ((v2 & 0xFF000000U) >> 24);
        v3 = ((v3 & 0x000000FFU) << 24) |
             ((v3 & 0x0000FF00U) << 8) |
             ((v3 & 0x00FF0000U) >> 8) |
             ((v3 & 0xFF000000U) >> 24);
        dst_words[0] = v0;
        dst_words[1] = v1;
        dst_words[2] = v2;
        dst_words[3] = v3;
        dst_words += 4U;
        i += 4U;
    }
    while (i < words) {
        uint32_t v = src_words[words - 1U - i];

        v = ((v & 0x000000FFU) << 24) |
            ((v & 0x0000FF00U) << 8) |
            ((v & 0x00FF0000U) >> 8) |
            ((v & 0xFF000000U) >> 24);
        *dst_words++ = v;
        i++;
    }
}

static error_code_t ogc_uvc_allocate_buffers(void)
{
    if (!s_canvas_mutex_ready) {
        os_mutex_init(&s_canvas_mutex);
        s_canvas_mutex_ready = true;
    }
    s_canvas = s_canvas_mem;
    s_jpeg_buffer = s_jpeg_buffer_mem;
    return IM_OK;
}

static void ogc_uvc_free_buffers(void)
{
    s_canvas = NULL;
    s_jpeg_buffer = NULL;
}

static const char *ogc_uvc_mode_name(ogc_uvc_mode_t mode)
{
    switch (mode) {
    case OGC_UVC_MODE_CIM0:
        return "CIM0";
    case OGC_UVC_MODE_CIM1:
        return "CIM1";
    case OGC_UVC_MODE_DUAL:
    default:
        return "DUAL";
    }
}

static void ogc_uvc_configure_mode(ogc_uvc_mode_t mode)
{
    uint32_t index;

    s_mode = mode;
    s_slots[0].dst_x = 0U;
    s_slots[0].dst_y = 0U;
    s_slots[0].transform = UVC_TRANSFORM_MIRROR_H;
    s_slots[1].dst_x = 0U;
    s_slots[1].dst_y = 0U;
    s_slots[1].transform = UVC_TRANSFORM_NONE;

    switch (mode) {
    case OGC_UVC_MODE_CIM0:
        s_output_width = UVC_CIM0_WIDTH;
        s_output_height = UVC_CIM0_HEIGHT;
        s_active_slots = 1U;
        s_active_indices[0] = 0U;
        break;
    case OGC_UVC_MODE_CIM1:
        s_output_width = UVC_CIM1_WIDTH;
        s_output_height = UVC_CIM1_HEIGHT;
        s_active_slots = 1U;
        s_active_indices[0] = 1U;
        break;
    case OGC_UVC_MODE_DUAL:
    default:
        s_output_width = UVC_DUAL_WIDTH;
        s_output_height = UVC_DUAL_HEIGHT;
        s_active_slots = UVC_SLOT_COUNT;
        s_active_indices[0] = 0U;
        s_active_indices[1] = 1U;
        /* SC035 stays 640x480 landscape, centered vertically on the left. */
        s_slots[0].dst_x = 0U;
        s_slots[0].dst_y = (UVC_DUAL_HEIGHT - UVC_SENSOR_HEIGHT) / 2U;
        s_slots[1].dst_x = UVC_SENSOR_WIDTH;
        s_slots[1].dst_y = 0U;
        break;
    }

    for (index = 0U; index < s_active_slots; index++) {
        s_slots[s_active_indices[index]].stream_id = (uint8_t)index;
    }
}

static im_vf_image_t ogc_uvc_canvas_image(void)
{
    im_vf_image_t image;

    memset(&image, 0, sizeof(image));
    image.width = s_output_width;
    image.height = s_output_height;
    image.format = IM_VF_FMT_NV12;
    image.data_size = UVC_CANVAS_SIZE;
    image.stride[0] = s_output_width;
    image.stride[1] = s_output_width;
    image.vaddr[0] = s_canvas;
    image.vaddr[1] = s_canvas + (s_output_width * s_output_height);
    return image;
}

static void ogc_uvc_connect_cb(int connected)
{
    IM_LOGI("uvc: %s host connect=%d",
            ogc_uvc_mode_name(s_mode), connected ? 1 : 0);
    s_connected = (connected != 0);
    if (!s_connected) {
        s_stream_on = false;
    }
    if (s_thread != NULL) {
        os_thread_wakeup(s_thread);
    }
}

static void ogc_uvc_format_cb(const struct uvc_video_format *format)
{
    if (format == NULL) {
        return;
    }
    if ((format->fcc != V4L2_PIX_FMT_MJPEG) ||
        (format->width != s_output_width) ||
        (format->height != s_output_height)) {
        IM_LOGE("uvc: unsupported format fcc=0x%08lx %ux%u fps=%u",
                (unsigned long)format->fcc,
                format->width, format->height, format->fps);
        s_error = IM_ERR_UNSUPPORTED;
        s_format_valid = false;
        s_state = UVC_STATE_ERROR;
        return;
    }

    s_format_valid = true;
    IM_LOGI("uvc: host format MJPEG %ux%u fps=%u",
            format->width, format->height, format->fps);
}

static int ogc_uvc_stream_cb(int enable)
{
    IM_LOGI("uvc: %s host stream=%d",
            ogc_uvc_mode_name(s_mode), enable ? 1 : 0);
    s_stream_on = (enable != 0);
    if (s_thread != NULL) {
        os_thread_wakeup(s_thread);
    }
    return 0;
}

static void ogc_uvc_buffer_complete(struct uvc_buffer *buffer)
{
    if ((buffer != NULL) && (buffer->state == UVC_BUF_STATE_DONE)) {
        s_frames++;
    }
    if ((buffer == NULL) || (buffer->state != UVC_BUF_STATE_DONE)) {
        IM_LOGW("uvc: buffer complete state=%d",
                buffer != NULL ? (int)buffer->state : -1);
    }
    s_buffer_busy = false;
    if (s_thread != NULL) {
        os_thread_wakeup(s_thread);
    }
}

static const struct uvc_callback s_uvc_callbacks = {
    .format_cb = ogc_uvc_format_cb,
    .stream_cb = ogc_uvc_stream_cb,
    .connect_cb = ogc_uvc_connect_cb,
};

static error_code_t ogc_uvc_usb_init(ogc_uvc_mode_t mode)
{
    int ret;

    if (!s_usb_core_ready) {
        ret = usb_core_init();
        if (ret != 0) {
            return IM_ERR_NOT_READY;
        }
        s_usb_core_ready = true;
    }
    if (s_gadget_ready) {
        return (s_gadget_mode == mode) ? IM_OK : IM_ERR_INVALID_STATE;
    }

    s_frame_config.width = s_output_width;
    s_frame_config.height = s_output_height;
    s_frame_config.fps_num = 1U;
    s_frame_config.frame_fps = s_uvc_fps;
    s_formats[0].fcc = V4L2_PIX_FMT_MJPEG;
    s_formats[0].bpp = 8U;
    s_formats[0].frames_num = 1U;
    s_formats[0].frames = &s_frame_config;
    s_uvc_config.format_num = 1U;
    s_uvc_config.camera_feature_config = 0U;
    s_uvc_config.camera_param_config = 0U;
    s_uvc_config.formats = s_formats;

    gadget_uvc_init(&s_usb_id, &s_uvc_config, &s_uvc_callbacks);
    s_gadget_mode = mode;
    s_gadget_ready = true;
    return IM_OK;
}

static int ogc_uvc_frame_cb(const im_vf_frame_t *frame, void *user_data)
{
    ogc_uvc_slot_t *slot = (ogc_uvc_slot_t *)user_data;
    uint32_t expected_width;
    uint32_t expected_height;
    im_vf_frame_type_t expected_type;
    bool submit_gesture = false;

    (void)arch_enable_ingenic_aie_vector();
    if ((slot == NULL) || (frame == NULL) ||
        (frame->image.vaddr[0] == NULL) ||
        (frame->image.vaddr[1] == NULL)) {
        return IM_VF_ERR_INVALID_ARG;
    }

    expected_width = slot->i2d_rotated ?
                     UVC_CIM1_WIDTH : UVC_SENSOR_WIDTH;
    expected_height = slot->i2d_rotated ?
                      UVC_CIM1_HEIGHT : UVC_SENSOR_HEIGHT;
    expected_type = slot->i2d_rotated ?
                    IM_VF_FRAME_I2D : IM_VF_FRAME_CAM_RAW;
    if ((frame->camera_id != slot->camera_index) ||
        (frame->image.format != IM_VF_FMT_NV12) ||
        (frame->frame_type != expected_type) ||
        (frame->image.width != expected_width) ||
        (frame->image.height != expected_height) ||
        (frame->image.stride[0] < expected_width) ||
        (frame->image.stride[1] < expected_width)) {
        IM_LOGE("uvc: %s frame layout mismatch cam=%u type=%d "
                "%lux%lu fmt=%s stride=%lu/%lu",
                slot->name, (unsigned int)frame->camera_id,
                (int)frame->frame_type,
                (unsigned long)frame->image.width,
                (unsigned long)frame->image.height,
                im_vf_format_name(frame->image.format),
                (unsigned long)frame->image.stride[0],
                (unsigned long)frame->image.stride[1]);
        return IM_VF_ERR_NOT_SUPPORTED;
    }

    if (!s_accept_frames || (!s_stream_on && !s_preview_mode)) {
        return IM_VF_OK;
    }

    /*
     * Stop processing immediately if the host closes the stream while this
     * callback is waiting for the canvas lock. Re-checking under the lock
     * prevents a late frame from resurrecting an idle pipeline.
     */
    os_mutex_lock(&s_canvas_mutex);
    if (!s_accept_frames || (!s_stream_on && !s_preview_mode)) {
        os_mutex_unlock(&s_canvas_mutex);
        return IM_VF_OK;
    }
    if (slot->transform == UVC_TRANSFORM_MIRROR_H) {
        ogc_uvc_blit_mirrored(slot, &frame->image);
    } else {
        ogc_uvc_blit_image(slot, &frame->image);
    }
    if (slot->camera_index == OGC_CAMERA_INDEX_CIM0) {
        s_gesture_submit_frame_count++;
        if (s_gesture_submit_frame_count >=
            UVC_GESTURE_SUBMIT_EVERY_FRAMES) {
            s_gesture_submit_frame_count = 0U;
            submit_gesture = true;
        }
    }
    slot->generation++;
    slot->layout_valid = true;
    os_mutex_unlock(&s_canvas_mutex);

    if (s_thread != NULL) {
        os_thread_wakeup(s_thread);
    }
    if (submit_gesture && s_accept_frames &&
        (s_stream_on || s_preview_mode)) {
        (void)ogc_gesture_submit_frame(frame);
    }
    return IM_VF_OK;
}

static bool ogc_uvc_take_pending(const ogc_uvc_slot_t *slot)
{
    return (slot != NULL) &&
           (slot->generation != slot->consumed_generation);
}

static void ogc_uvc_drop_pending(void)
{
    uint32_t index;

    for (index = 0U; index < UVC_SLOT_COUNT; index++) {
        s_slots[index].generation = 0U;
        s_slots[index].consumed_generation = 0U;
        s_slots[index].layout_valid = false;
    }
}

static void ogc_uvc_fill_black_canvas(void)
{
    uint32_t y_size = s_output_width * s_output_height;
    uint32_t uv_size = y_size / 2U;

    ogc_fast_fill(s_canvas, 16U, y_size);
    ogc_fast_fill(s_canvas + y_size, 128U, uv_size);
}

static void ogc_uvc_fill_graph_cfg(im_vf_graph_cfg_t *cfg)
{
    uint32_t index;
    im_vf_stream_cfg_t *stream;

    memset(cfg, 0, sizeof(*cfg));
    cfg->i2d_pool_depth = 1U;
    cfg->scaler_pool_depth = 0U;
    cfg->stream_count = (uint8_t)s_active_slots;
    cfg->display_count = 0U;

    for (index = 0U; index < s_active_slots; index++) {
        ogc_uvc_slot_t *slot = &s_slots[s_active_indices[index]];
        stream = &cfg->streams[index];

        stream->stream_id = slot->stream_id;
        stream->camera.camera_id = (uint8_t)slot->camera_index;
        stream->camera.enable = true;
        stream->camera.expect_width = UVC_SENSOR_WIDTH;
        stream->camera.expect_height = UVC_SENSOR_HEIGHT;
        stream->camera.expect_format = IM_VF_FMT_NV12;
        /*
         * Keep both sensors at their normal capture rate. GC0308 cannot be
         * asked for an arbitrarily low FPS: its 12-bit vertical-blank field
         * rejects the request and makes the second camera fail to open.
         * Idle load is reduced by skipping canvas composition and AI submit.
         */
        stream->camera.fps = UVC_FPS;
        stream->camera.thread_stack_kb = UVC_CAMERA_THREAD_STACK_KB;
        stream->i2d.enable = slot->i2d_rotated;
        stream->i2d.rotation = IM_VF_ROT_270;
        stream->i2d.dst_format = IM_VF_FMT_INVALID;
        stream->scaler.enable = false;
        stream->cache_display_frame = false;
    }

}

static error_code_t ogc_uvc_subscribe_slot(ogc_uvc_slot_t *slot)
{
    im_vf_subscribe_cfg_t cfg;
    int ret;

    memset(&cfg, 0, sizeof(cfg));
    (void)snprintf(cfg.name, sizeof(cfg.name), "ogc_%s",
                   slot->name);
    cfg.stream_id = slot->stream_id;
    cfg.frame_type = slot->i2d_rotated ?
                     IM_VF_FRAME_I2D : IM_VF_FRAME_CAM_RAW;
    cfg.delivery = IM_VF_DELIVERY_REF_SHORT;
    /*
     * The subscription is created before the host opens the UVC stream.
     * Deliver every camera frame so a later SET_INTERFACE is not stuck at an
     * idle throttle copied into the subscriber at startup. Gesture input is
     * decimated independently in ogc_uvc_frame_cb().
     */
    cfg.target_fps = 0U;
    cfg.frame_cb = ogc_uvc_frame_cb;
    cfg.user_data = slot;

    ret = im_vf_subscribe(s_graph, &cfg, &slot->subscriber);
    if (ret != IM_VF_OK) {
        IM_LOGE("uvc: IMVF subscribe %s failed ret=%d",
                slot->name, ret);
        return IM_ERR_NOT_READY;
    }

    return IM_OK;
}

static error_code_t ogc_uvc_graph_start_once(void)
{
    im_vf_graph_cfg_t cfg;
    uint32_t index;
    int ret;

    ogc_uvc_fill_graph_cfg(&cfg);
    ret = im_vf_graph_create(&s_graph);
    if (ret != IM_VF_OK) {
        IM_LOGE("uvc: IMVF graph create failed ret=%d", ret);
        return IM_ERR_NOT_READY;
    }
    ret = im_vf_graph_init(s_graph, &cfg);
    if (ret != IM_VF_OK) {
        IM_LOGE("uvc: IMVF graph init failed ret=%d", ret);
        return IM_ERR_NOT_READY;
    }
    for (index = 0U; index < s_active_slots; index++) {
        if (ogc_uvc_subscribe_slot(
                &s_slots[s_active_indices[index]]) != IM_OK) {
            return IM_ERR_NOT_READY;
        }
    }

    ret = im_vf_graph_start(s_graph);
    if (ret != IM_VF_OK) {
        IM_LOGE("uvc: IMVF graph start failed ret=%d", ret);
        return IM_ERR_NOT_READY;
    }
    s_accept_frames = true;
    return IM_OK;
}

static error_code_t ogc_uvc_close_graph(void)
{
    int ret;

    s_accept_frames = false;
    if (s_graph != NULL) {
        ogc_uvc_drop_pending();
        ret = im_vf_graph_destroy(&s_graph);
        if (ret != IM_VF_OK) {
            IM_LOGE("uvc: IMVF graph destroy failed ret=%d", ret);
            return IM_ERR_IO;
        }
        s_slots[0].subscriber = NULL;
        s_slots[1].subscriber = NULL;
    }
    return IM_OK;
}

static error_code_t ogc_uvc_open_all(void)
{
    error_code_t ret = IM_ERR_NOT_READY;
    int imvf_ret;
    uint32_t index;
    uint32_t attempt;

    ogc_uvc_fill_black_canvas();
    for (index = 0U; index < s_active_slots; index++) {
        ogc_uvc_slot_t *slot =
            &s_slots[s_active_indices[index]];

        ret = ogc_camera_register(slot->camera_index);
        if (ret != IM_OK) {
            IM_LOGE("uvc: board camera register %s failed ret=%d",
                    slot->name, (int)ret);
            return ret;
        }
    }

    if (!s_jpege_ready) {
        imvf_ret = im_vf_jpege_init();
        if (imvf_ret != IM_VF_OK) {
            IM_LOGE("uvc: IMVF JPEGE init failed ret=%d", imvf_ret);
            return (imvf_ret == IM_VF_ERR_NO_MEMORY) ?
                   IM_ERR_NO_MEMORY : IM_ERR_NOT_READY;
        }
        s_jpege_ready = true;
    }

    for (attempt = 1U; attempt <= UVC_GRAPH_OPEN_RETRIES; attempt++) {
        ret = ogc_uvc_graph_start_once();
        if (ret == IM_OK) {
            break;
        }
        (void)ogc_uvc_close_graph();
        if (attempt < UVC_GRAPH_OPEN_RETRIES) {
            IM_LOGW("uvc: IMVF start attempt %u/%u failed, retrying",
                    (unsigned int)attempt,
                    (unsigned int)UVC_GRAPH_OPEN_RETRIES);
            (void)os_thread_wait_timeout(UVC_GRAPH_RETRY_DELAY_MS);
        }
    }
    if (ret != IM_OK) {
        return ret;
    }

    for (index = 0U; index < s_active_slots; index++) {
        const ogc_uvc_slot_t *slot =
            &s_slots[s_active_indices[index]];

        IM_LOGI("uvc: IMVF %s ready %s at (%u,%u) compose=%s",
                slot->name,
                slot->i2d_rotated ?
                "480x640 CCW" : "640x480",
                (unsigned int)slot->dst_x,
                (unsigned int)slot->dst_y,
                slot->i2d_rotated ? "i2d" : "cpu");
    }
    return IM_OK;
}

static void ogc_uvc_blit_image(const ogc_uvc_slot_t *slot,
                               const im_vf_image_t *image)
{
    uint32_t src_width;
    uint32_t src_height;
    uint32_t y;
    const uint8_t *source;
    const uint8_t *source_uv;

    if ((slot == NULL) || (image == NULL) ||
        (image->vaddr[0] == NULL) || (image->vaddr[1] == NULL)) {
        return;
    }
    source = image->vaddr[0];
    source_uv = image->vaddr[1];
    src_width = slot->i2d_rotated ? UVC_CIM1_WIDTH : UVC_SENSOR_WIDTH;
    src_height = slot->i2d_rotated ? UVC_CIM1_HEIGHT : UVC_SENSOR_HEIGHT;

    {
        uint32_t stride_y = image->stride[0];
        uint32_t stride_uv = image->stride[1];
        uint32_t y_plane_bytes = s_output_width * s_output_height;
        uint8_t *dst_y = s_canvas +
            (slot->dst_y * s_output_width) + slot->dst_x;
        uint8_t *dst_uv = s_canvas + y_plane_bytes +
            ((slot->dst_y >> 1U) * s_output_width) + slot->dst_x;
        uint32_t rows_uv = src_height >> 1U;

        for (y = 0U; y < src_height; y++) {
            ogc_fast_copy(dst_y, source, src_width);
            source += stride_y;
            dst_y += s_output_width;
        }
        for (y = 0U; y < rows_uv; y++) {
            ogc_fast_copy(dst_uv, source_uv, src_width);
            source_uv += stride_uv;
            dst_uv += s_output_width;
        }
    }
}

static void ogc_uvc_blit_mirrored(const ogc_uvc_slot_t *slot,
                                  const im_vf_image_t *image)
{
    uint32_t y;
    const uint8_t *source;
    const uint8_t *source_uv;

    if ((slot == NULL) || (image == NULL) ||
        (image->vaddr[0] == NULL) || (image->vaddr[1] == NULL)) {
        return;
    }
    source = image->vaddr[0];
    source_uv = image->vaddr[1];
    {
        uint32_t stride_y = image->stride[0];
        uint32_t stride_uv = image->stride[1];
        uint32_t y_plane_bytes = s_output_width * s_output_height;
        uint8_t *dst_row = s_canvas +
            (slot->dst_y * s_output_width) + slot->dst_x;
        uint8_t *dst_uv = s_canvas + y_plane_bytes +
            ((slot->dst_y >> 1U) * s_output_width) + slot->dst_x;
        uint32_t rows_uv = UVC_SENSOR_HEIGHT >> 1U;

        for (y = 0U; y < UVC_SENSOR_HEIGHT; y++) {
            ogc_uvc_mirror_row(dst_row, source, UVC_SENSOR_WIDTH);
            source += stride_y;
            dst_row += s_output_width;
        }
        for (y = 0U; y < rows_uv; y++) {
            ogc_uvc_mirror_row(dst_uv, source_uv, UVC_SENSOR_WIDTH);
            source_uv += stride_uv;
            dst_uv += s_output_width;
        }
    }
}

static uint32_t ogc_uvc_compose_round(void)
{
    uint32_t index;
    bool all_ready = true;

    os_mutex_lock(&s_canvas_mutex);
    for (index = 0U; index < s_active_slots; index++) {
        ogc_uvc_slot_t *slot =
            &s_slots[s_active_indices[index]];

        if (!ogc_uvc_take_pending(slot)) {
            all_ready = false;
            continue;
        }
    }
    if (all_ready) {
        for (index = 0U; index < s_active_slots; index++) {
            ogc_uvc_slot_t *slot =
                &s_slots[s_active_indices[index]];

            slot->consumed_generation = slot->generation;
        }
    }
    os_mutex_unlock(&s_canvas_mutex);

    return all_ready ? s_active_slots : 0U;
}

static void ogc_uvc_draw_one_box(const ogc_uvc_slot_t *slot,
                                 const int box[4],
                                 im_vf_osd_color_t color,
                                 uint8_t line_width)
{
    im_vf_image_t image;
    im_vf_osd_box_t osd_box;
    int left;
    int right;
    int top;
    int bottom;

    if ((slot == NULL) ||
        (box[2] <= box[0]) || (box[3] <= box[1])) {
        return;
    }

    left = box[0];
    right = box[2];
    top = box[1];
    bottom = box[3];
    if (slot->transform == UVC_TRANSFORM_MIRROR_H) {
        left = (int)UVC_SENSOR_WIDTH - 1 - box[2];
        right = (int)UVC_SENSOR_WIDTH - 1 - box[0];
    }
    osd_box.x = (int)slot->dst_x + left;
    osd_box.y = (int)slot->dst_y + top;
    osd_box.width = right - left + 1;
    osd_box.height = bottom - top + 1;
    osd_box.color = color;
    osd_box.valid = true;

    image = ogc_uvc_canvas_image();
    (void)im_vf_osd_draw_box(&image, &osd_box, line_width);
}

static void ogc_uvc_draw_gesture_overlay(void)
{
    ogc_gesture_overlay_t overlay;
    const ogc_uvc_slot_t *slot = &s_slots[0];

    ogc_gesture_overlay_get(&overlay);
    if (!overlay.overlay_enabled || (s_active_slots == 0U) ||
        !slot->layout_valid ||
        (s_active_indices[0] != 0U)) {
        return;
    }
    if (overlay.person_valid) {
        ogc_uvc_draw_one_box(slot, overlay.person_box,
                             IM_VF_OSD_COLOR_GREEN, 2U);
    }
    if (overlay.hand_valid) {
        ogc_uvc_draw_one_box(slot, overlay.hand_box,
                             IM_VF_OSD_COLOR_RED, 3U);
    }
}

static const ogc_uvc_fps_glyph_t s_uvc_fps_digits[10] = {
    {5U, {0x0EU, 0x11U, 0x13U, 0x15U, 0x19U, 0x11U, 0x0EU}},
    {5U, {0x04U, 0x0CU, 0x04U, 0x04U, 0x04U, 0x04U, 0x0EU}},
    {5U, {0x0EU, 0x11U, 0x01U, 0x02U, 0x04U, 0x08U, 0x1FU}},
    {5U, {0x1EU, 0x01U, 0x01U, 0x0EU, 0x01U, 0x01U, 0x1EU}},
    {5U, {0x02U, 0x06U, 0x0AU, 0x12U, 0x1FU, 0x02U, 0x02U}},
    {5U, {0x1FU, 0x10U, 0x10U, 0x1EU, 0x01U, 0x01U, 0x1EU}},
    {5U, {0x0EU, 0x10U, 0x10U, 0x1EU, 0x11U, 0x11U, 0x0EU}},
    {5U, {0x1FU, 0x01U, 0x02U, 0x04U, 0x08U, 0x08U, 0x08U}},
    {5U, {0x0EU, 0x11U, 0x11U, 0x0EU, 0x11U, 0x11U, 0x0EU}},
    {5U, {0x0EU, 0x11U, 0x11U, 0x0FU, 0x01U, 0x01U, 0x0EU}},
};
static const ogc_uvc_fps_glyph_t s_uvc_fps_f = {
    5U, {0x1FU, 0x10U, 0x10U, 0x1EU, 0x10U, 0x10U, 0x10U},
};
static const ogc_uvc_fps_glyph_t s_uvc_fps_p = {
    5U, {0x1EU, 0x11U, 0x11U, 0x1EU, 0x10U, 0x10U, 0x10U},
};
static const ogc_uvc_fps_glyph_t s_uvc_fps_s = {
    5U, {0x0FU, 0x10U, 0x10U, 0x0EU, 0x01U, 0x01U, 0x1EU},
};
static const ogc_uvc_fps_glyph_t s_uvc_fps_colon = {
    5U, {0x00U, 0x01U, 0x01U, 0x00U, 0x01U, 0x01U, 0x00U},
};

static void ogc_uvc_update_fps(void)
{
    uint64_t now_us = (uint64_t)sys_time_get_us();
    uint32_t elapsed_us;

    if (s_fps_window_start_us == 0U) {
        s_fps_window_start_us = now_us;
        s_fps_window_frames = 0U;
        return;
    }
    elapsed_us = (uint32_t)now_us - (uint32_t)s_fps_window_start_us;
    if (elapsed_us > (UVC_FPS_WINDOW_US * 2U)) {
        s_fps_window_start_us = now_us;
        s_fps_window_frames = 0U;
        s_fps_value = 0U;
        return;
    }
    s_fps_window_frames++;
    if (elapsed_us >= UVC_FPS_WINDOW_US) {
        uint32_t scaled = s_fps_window_frames * UVC_US_PER_SECOND;
        s_fps_value = (scaled + (elapsed_us >> 1U)) / elapsed_us;
        s_fps_window_start_us = now_us;
        s_fps_window_frames = 0U;
    }
}

static void ogc_uvc_draw_fps_glyph(const ogc_uvc_fps_glyph_t *glyph,
                                   uint32_t x, uint32_t y, uint8_t color)
{
    uint32_t color_word = (uint32_t)color * 0x01010101U;
    uint32_t uv_color_word =
        (uint32_t)UVC_FPS_TEXT_U_COLOR |
        ((uint32_t)UVC_FPS_TEXT_V_COLOR << 8U) |
        ((uint32_t)UVC_FPS_TEXT_U_COLOR << 16U) |
        ((uint32_t)UVC_FPS_TEXT_V_COLOR << 24U);
    uint32_t row;
    uint32_t col;
    uint32_t dy;

    for (row = 0U; row < UVC_FPS_TEXT_ROWS; row++) {
        for (col = 0U; col < glyph->width; col++) {
            uint32_t bit = 1U << (glyph->width - 1U - col);

            if ((glyph->rows[row] & bit) == 0U) {
                continue;
            }
            for (dy = 0U; dy < UVC_FPS_TEXT_SCALE; dy += 2U) {
                uint32_t dst_y = y + (row * UVC_FPS_TEXT_SCALE) + dy;
                uint32_t dst_x = x + (col * UVC_FPS_TEXT_SCALE);
                uint32_t uv_dst_y = dst_y / 2U;
                uint32_t uv_dst_x = dst_x & ~1U;

                *(ogc_u32_alias_t *)(s_canvas +
                    (dst_y * s_output_width) + dst_x) = color_word;
                *(ogc_u32_alias_t *)(s_canvas +
                    ((dst_y + 1U) * s_output_width) + dst_x) = color_word;
                *(ogc_u32_alias_t *)(s_canvas +
                    (s_output_width * s_output_height) +
                    (uv_dst_y * s_output_width) + uv_dst_x) = uv_color_word;
            }
        }
    }
}

static void ogc_uvc_draw_fps_overlay(void)
{
    const ogc_uvc_fps_glyph_t *glyphs[6];
    uint32_t fps = s_fps_value;
    uint32_t gap = UVC_FPS_TEXT_GAP * UVC_FPS_TEXT_SCALE;
    uint32_t text_width = 0U;
    uint32_t region_width;
    uint32_t region_x;
    uint32_t region_y = UVC_FPS_TEXT_MARGIN;
    uint32_t index;

    if (fps > 99U) {
        fps = 99U;
    }
    glyphs[0] = &s_uvc_fps_f;
    glyphs[1] = &s_uvc_fps_p;
    glyphs[2] = &s_uvc_fps_s;
    glyphs[3] = &s_uvc_fps_colon;
    glyphs[4] = &s_uvc_fps_digits[(fps / 10U) % 10U];
    glyphs[5] = &s_uvc_fps_digits[fps % 10U];

    for (index = 0U; index < 6U; index++) {
        text_width += glyphs[index]->width * UVC_FPS_TEXT_SCALE;
        if (index != 5U) {
            text_width += gap;
        }
    }
    region_width = ((text_width + 3U) & ~3U) + 4U;
    region_x = (s_output_width - region_width) & ~3U;

    {
        uint32_t text_x = region_x + 2U;

        for (index = 0U; index < 6U; index++) {
            ogc_uvc_draw_fps_glyph(glyphs[index], text_x,
                                   region_y + 1U, UVC_FPS_TEXT_COLOR);
            text_x += (glyphs[index]->width * UVC_FPS_TEXT_SCALE) + gap;
        }
    }
}

static error_code_t ogc_uvc_encode_jpeg(uint32_t *output_size)
{
    im_vf_jpege_encode_cfg_t cfg = {
        .qp = UVC_QP,
    };
    im_vf_jpege_output_t output = {
        .data = s_jpeg_buffer,
        .capacity = UVC_JPEG_BUFFER_SIZE,
        .size = 0U,
    };
    im_vf_image_t image = ogc_uvc_canvas_image();
    int ret;

    ret = im_vf_jpege_encode_frame(&image, &cfg, &output);
    if (ret != IM_VF_OK) {
        return (ret == IM_VF_ERR_NO_MEMORY) ?
               IM_ERR_NO_MEMORY : IM_ERR_IO;
    }
    if ((output.size == 0U) || (output.size > output.capacity)) {
        return IM_ERR_IO;
    }
    *output_size = output.size;
    return IM_OK;
}

static error_code_t ogc_uvc_compose_and_send(void)
{
    uint32_t tx_start_ms;
    uint32_t output_size;
    error_code_t ret;
    int usb_ret;

    while (s_buffer_busy && !s_stop_requested) {
        (void)os_thread_wait_timeout(1U);
    }
    if (s_stop_requested) {
        return IM_ERR_INVALID_STATE;
    }

    if (ogc_uvc_compose_round() == 0U) {
        return IM_ERR_TIMEOUT;
    }
    os_mutex_lock(&s_canvas_mutex);
    if (!s_stream_on && !s_preview_mode) {
        os_mutex_unlock(&s_canvas_mutex);
        return IM_ERR_INVALID_STATE;
    }
    ogc_uvc_update_fps();
    ogc_uvc_draw_gesture_overlay();
    ogc_uvc_draw_fps_overlay();
    ret = ogc_uvc_encode_jpeg(&output_size);
    os_mutex_unlock(&s_canvas_mutex);
    if (ret != IM_OK) {
        return ret;
    }
    if (s_preview_mode) {
        s_frames++;
        IM_LOGI("uvc: preview frame=%lu jpeg=%lu",
                (unsigned long)s_frames,
                (unsigned long)output_size);
        return IM_OK;
    }

    flush_dcache_force((unsigned long)s_jpeg_buffer, output_size);
    INIT_LIST_HEAD(&s_uvc_buffer.queue);
    s_uvc_buffer.mem = s_jpeg_buffer;
    s_uvc_buffer.length = output_size;
    s_uvc_buffer.bytesused = 0U;
    s_uvc_buffer.complete = ogc_uvc_buffer_complete;
    s_uvc_buffer.timestamp = systick_get_time_us();
    s_buffer_busy = true;
    usb_ret = gadget_uvc_write(&s_uvc_buffer, 1U, UINT32_MAX);
    if (usb_ret != 0) {
        s_buffer_busy = false;
        if ((usb_ret == -ENOTCONN) || (usb_ret == -ENOLINK)) {
            return IM_ERR_INVALID_STATE;
        }
        return IM_ERR_IO;
    }

    tx_start_ms = sys_time_get_ms();
    while (s_buffer_busy && s_stream_on && !s_stop_requested) {
        if ((uint32_t)(sys_time_get_ms() - tx_start_ms) >=
            UVC_TX_TIMEOUT_MS) {
            return IM_ERR_TIMEOUT;
        }
        (void)os_thread_wait_timeout(1U);
    }
    return s_stream_on ? IM_OK : IM_ERR_INVALID_STATE;
}

static void ogc_uvc_worker(void *arg)
{
    error_code_t ret;
    uint32_t waited_ms;
    bool stream_was_on = false;

    (void)arg;
    (void)arch_enable_ingenic_aie_vector();
    s_state = UVC_STATE_STARTING;
    s_error = IM_OK;
    s_frames = 0U;
    s_fps_window_start_us = 0U;
    s_fps_window_frames = 0U;
    s_fps_value = 0U;
    s_buffer_busy = false;
    memset(&s_uvc_buffer, 0, sizeof(s_uvc_buffer));
    INIT_LIST_HEAD(&s_uvc_buffer.queue);

    /*
     * Start IMVF before the host sends SET_INTERFACE. Windows camera clients
     * may otherwise abort the first stream while sensors are still opening.
     */
    ret = ogc_uvc_open_all();
    if (ret != IM_OK) {
        s_error = ret;
        s_state = UVC_STATE_ERROR;
        IM_LOGE("uvc: IMVF pre-open failed ret=%d", (int)ret);
        goto out;
    }
    IM_LOGI("uvc: %s IMVF pipeline ready, waiting for host stream",
            ogc_uvc_mode_name(s_mode));

    while (!s_stop_requested) {
        if (!s_stream_on) {
            s_state = UVC_STATE_WAIT_USB;
            s_fps_window_start_us = 0U;
            s_fps_window_frames = 0U;
            s_fps_value = 0U;
            stream_was_on = false;
            (void)os_thread_wait_timeout(UVC_WAIT_POLL_MS);
            continue;
        }
        if (!stream_was_on) {
            s_fps_window_start_us = 0U;
            s_fps_window_frames = 0U;
            s_fps_value = 0U;
            stream_was_on = true;
        }
        if (!s_format_valid && !s_preview_mode) {
            (void)os_thread_wait_timeout(UVC_WAIT_POLL_MS);
            continue;
        }

        s_state = s_preview_mode ? UVC_STATE_PREVIEW :
                  UVC_STATE_STREAMING;
        ret = ogc_uvc_compose_and_send();
        if (ret == IM_ERR_TIMEOUT) {
            (void)os_thread_wait_timeout(5U);
            continue;
        }
        if (ret == IM_ERR_INVALID_STATE) {
            continue;
        }
        if (ret != IM_OK) {
            s_error = ret;
            s_state = UVC_STATE_ERROR;
            IM_LOGE("uvc: compose/send failed ret=%d", (int)ret);
            break;
        }
    }

out:
    s_stream_on = false;
    waited_ms = 0U;
    while (s_buffer_busy && (waited_ms < UVC_TX_TIMEOUT_MS)) {
        (void)os_thread_wait_timeout(10U);
        waited_ms += 10U;
    }
    if (s_buffer_busy) {
        IM_LOGE("uvc: UVC buffer still busy during shutdown");
    }
    if (ogc_uvc_close_graph() == IM_OK && s_jpege_ready) {
        (void)im_vf_jpege_deinit();
        s_jpege_ready = false;
    }
    if (s_state != UVC_STATE_ERROR) {
        s_state = UVC_STATE_OFF;
    }
}

error_code_t ogc_uvc_start(ogc_uvc_mode_t mode)
{
    error_code_t ret;
    uint32_t index;

    if ((mode != OGC_UVC_MODE_DUAL) &&
        (mode != OGC_UVC_MODE_CIM0) &&
        (mode != OGC_UVC_MODE_CIM1)) {
        return IM_ERR_INVALID_PARAM;
    }
    if (s_thread != NULL) {
        return IM_OK;
    }

    ogc_uvc_configure_mode(mode);
    s_stop_requested = false;
    s_stream_on = false;
    s_accept_frames = false;
    s_preview_mode = false;
    s_format_valid = false;
    s_connected = false;
    s_state = UVC_STATE_STARTING;
    s_error = IM_OK;
    s_gesture_submit_frame_count = 0U;
    s_graph = NULL;
    for (index = 0U; index < UVC_SLOT_COUNT; index++) {
        s_slots[index].subscriber = NULL;
        s_slots[index].layout_valid = false;
        s_slots[index].generation = 0U;
        s_slots[index].consumed_generation = 0U;
    }

    ret = (mode == OGC_UVC_MODE_DUAL) ?
          ogc_gesture_start_with_tts() : IM_OK;
    if ((ret == IM_OK) && (mode == OGC_UVC_MODE_DUAL)) {
        /*
         * Reserve the model and TTS blocks before IMVF allocates camera
         * frames. This keeps the large AI allocations from fragmenting the
         * heap needed by video capture.
         */
        (void)ogc_gesture_wait_tts_ready(15000U);
        if (ret == IM_OK) {
            ret = ogc_gesture_wait_ready(10000U);
        }
    }
    if (ret == IM_OK) {
        ret = ogc_uvc_allocate_buffers();
    }
    if (ret == IM_OK) {
        ret = ogc_uvc_usb_init(mode);
    }
    if (ret != IM_OK) {
        s_error = ret;
        s_state = UVC_STATE_ERROR;
        if (s_gadget_ready) {
            gadget_uvc_cleanup();
            s_gadget_ready = false;
        }
        ogc_uvc_free_buffers();
        ogc_gesture_stop();
        return ret;
    }

    s_thread = os_thread_create("uvc-app", 12288U, ogc_uvc_worker, NULL);
    if (s_thread == NULL) {
        s_error = IM_ERR_NO_MEMORY;
        s_state = UVC_STATE_ERROR;
        gadget_uvc_cleanup();
        s_gadget_ready = false;
        ogc_uvc_free_buffers();
        ogc_gesture_stop();
        return IM_ERR_NO_MEMORY;
    }
    return IM_OK;
}

void ogc_uvc_stop(void)
{
    if (s_thread != NULL) {
        s_stop_requested = true;
        s_preview_mode = false;
        s_stream_on = false;
        os_thread_wakeup(s_thread);
        os_thread_join(s_thread, NULL);
        s_thread = NULL;
    }
    if (s_gadget_ready) {
        gadget_uvc_cleanup();
        s_gadget_ready = false;
    }
    if (ogc_uvc_close_graph() == IM_OK) {
        ogc_uvc_drop_pending();
    }
    if ((s_graph == NULL) && s_jpege_ready) {
        (void)im_vf_jpege_deinit();
        s_jpege_ready = false;
    }
    s_connected = false;
    s_stream_on = false;
    s_state = UVC_STATE_OFF;
    ogc_uvc_free_buffers();
    ogc_gesture_stop();
    if (s_canvas_mutex_ready && (s_graph == NULL)) {
        os_mutex_uninit(&s_canvas_mutex);
        s_canvas_mutex_ready = false;
    }
}

bool ogc_uvc_background_active(void)
{
    return s_thread != NULL;
}

bool ogc_uvc_worker_failed(void)
{
    return (s_thread != NULL) && (s_state == UVC_STATE_ERROR);
}

void ogc_uvc_poll(void)
{
    /* UVC state is driven by the worker task and callbacks. */
}

error_code_t ogc_uvc_preview_start(void)
{
    if (s_thread == NULL) {
        return IM_ERR_NOT_READY;
    }
    s_preview_mode = true;
    s_stream_on = true;
    os_thread_wakeup(s_thread);
    return IM_OK;
}

void ogc_uvc_preview_stop(void)
{
    s_preview_mode = false;
    s_stream_on = false;
    if (s_thread != NULL) {
        os_thread_wakeup(s_thread);
    }
}

void ogc_uvc_status(char *buffer, size_t capacity)
{
    const char *state;

    if ((buffer == NULL) || (capacity == 0U)) {
        return;
    }
    switch (s_state) {
    case UVC_STATE_STARTING:
        state = "STARTING";
        break;
    case UVC_STATE_WAIT_USB:
        state = s_connected ? "CONNECTED" : "WAIT USB";
        break;
    case UVC_STATE_STREAMING:
        state = "STREAMING";
        break;
    case UVC_STATE_PREVIEW:
        state = "PREVIEW";
        break;
    case UVC_STATE_ERROR:
        state = "ERROR";
        break;
    default:
        state = s_connected ? "CONNECTED" : "WAIT USB";
        break;
    }

    switch (s_mode) {
    case OGC_UVC_MODE_CIM0:
        (void)snprintf(buffer, capacity,
                       "IMVF UVC CIM0\n640x480\n%s\nFRAMES: %lu",
                       state, (unsigned long)s_frames);
        break;
    case OGC_UVC_MODE_CIM1:
        (void)snprintf(buffer, capacity,
                       "IMVF UVC CIM1\n480x640 CCW\n%s\nFRAMES: %lu",
                       state, (unsigned long)s_frames);
        break;
    case OGC_UVC_MODE_DUAL:
    default: {
        ogc_gesture_overlay_t gesture;

        ogc_gesture_overlay_get(&gesture);
        (void)snprintf(
            buffer, capacity,
            "IMVF UVC DUO + GESTURE\n1120x640\n%s\n"
            "fps=%lu\nclass=%d conf=%.2f\nframes=%lu boxes=%s tts=%s",
            state, (unsigned long)s_fps_value, gesture.gesture_class,
            (double)gesture.confidence,
            (unsigned long)s_frames,
            gesture.overlay_enabled ? "ON" : "OFF",
            gesture.tts_enabled ? "ON" : "OFF");
        break;
    }
    }
}

#else

error_code_t ogc_uvc_start(ogc_uvc_mode_t mode)
{
    (void)mode;
    return IM_ERR_UNSUPPORTED;
}

void ogc_uvc_stop(void)
{
}

bool ogc_uvc_background_active(void)
{
    return false;
}

bool ogc_uvc_worker_failed(void)
{
    return false;
}

void ogc_uvc_poll(void)
{
}

error_code_t ogc_uvc_preview_start(void)
{
    return IM_ERR_UNSUPPORTED;
}

void ogc_uvc_preview_stop(void)
{
}

void ogc_uvc_status(char *buffer, size_t capacity)
{
    if ((buffer != NULL) && (capacity != 0U)) {
        (void)snprintf(buffer, capacity,
                       "IMVF UVC MJPEG\nCAMERA OFF\n\n");
    }
}

#endif
