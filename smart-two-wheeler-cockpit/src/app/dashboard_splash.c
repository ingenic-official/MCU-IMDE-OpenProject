/**
 * @file dashboard_splash.c
 * @brief filesystem-backed MJPEG boot animation using JPEGD and direct DPU scanout.
 *
 * The /fs tree contains a compact index and a concatenation of complete baseline
 * JPEG images. Each JPEG is decoded to an aligned NV12 buffer, and the DPU
 * scans that buffer directly with its YUV-to-RGB conversion. The native LVGL
 * owner is borrowed only while this display consumer is active.
 */
#include "dashboard_splash.h"

#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "dashboard_data_paths.h"
#include "dashboard_audio_service.h"
#include "dfs_posix.h"
#include "fb.h"
#include "fb_dpu.h"
#include "im_cache.h"
#include "im_error.h"
#include "im_jpegd.h"
#include "im_log.h"
#include "im_time.h"
#include "lv_port_lvgl_mutex.h"
#include "lv_port_panel.h"
#include "os/mutex.h"
#include "os/thread.h"

#include "FreeRTOS.h"
#include "task.h"

#define SPLASH_ROOT                  "RAS/media/boot"
#define SPLASH_INDEX_PATH            SPLASH_ROOT "/mjpeg_index.bin"
#define SPLASH_MJPEG_PATH            SPLASH_ROOT "/splash_mjpeg.bin"
#define SPLASH_INDEX_VERSION         1U
#define SPLASH_INDEX_HEADER_BYTES    24U
#define SPLASH_INDEX_ENTRY_BYTES     8U
#define SPLASH_WIDTH                 1024U
#define SPLASH_HEIGHT                600U
#define SPLASH_VERTICAL_ALIGN        16U
#define SPLASH_JPEGD_TIMEOUT_MS      3000U
#define SPLASH_SD_WAIT_MS            3000U
#define SPLASH_DISPLAY_WAIT_MS       300U
#define SPLASH_FIRST_FRAME_DELAY_MS  120U
#define SPLASH_PRESENT_SETTLE_FRAMES 2U
#define SPLASH_MAX_FRAMES            1024U
#define SPLASH_MAX_JPEG_BYTES        (512U * 1024U)
#define SPLASH_MAX_MJPEG_BYTES       (64U * 1024U * 1024U)
#define SPLASH_LOG_INTERVAL_MS       250U
#define SPLASH_TASK_STACK_BYTES      (16U * 1024U)
#define SPLASH_CANCEL_POLL_MS        10U
#define SPLASH_RESULT_CANCELLED       IM_ERR_INVALID_STATE

typedef struct {
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t frames;
    uint32_t duration_ms;
} splash_index_header_t;

typedef struct {
    uint32_t offset;
    uint32_t length;
} splash_frame_entry_t;

typedef struct {
    int mjpeg_fd;
    uint32_t next_mjpeg_offset;
    uint8_t *jpeg;
    uint8_t *nv12[2];
    uint8_t *index;
    splash_frame_entry_t *frames;
    splash_index_header_t header;
    uint32_t displayed;
    uint32_t skipped;
    uint64_t started_us;
    uint64_t decode_total_us;
} splash_state_t;

static splash_state_t s_splash;
static volatile error_code_t s_splash_task_result;
static DEFINE_MUTEX(s_splash_lock);
static thread_ptr_t s_splash_task;
static bool s_splash_task_retiring;
static volatile bool s_splash_cancel_requested;
static volatile bool s_splash_active;
static volatile bool s_splash_first_frame_ready;

/* The generic DPU condition wait has occasionally blocked the boot caller
 * without reaching its timeout. Poll the ISR-published epoch for this one-shot
 * path so a bad shared wait primitive cannot hold the whole system down. */
static error_code_t splash_wait_eod(uint64_t target, uint32_t timeout_ms,
                                    bool cancelable)
{
    const uint64_t deadline_us = sys_time_get_us() +
                                 ((uint64_t)timeout_ms * 1000U);

    for (;;) {
        uint64_t now_eod = 0U;
        const error_code_t ret = fb_dpu_frame_end_count(&now_eod);

        if (ret != IM_OK) {
            return ret;
        }
        if (now_eod >= target) {
            return IM_OK;
        }
        if (cancelable && s_splash_cancel_requested) {
            return SPLASH_RESULT_CANCELLED;
        }
        if (sys_time_get_us() >= deadline_us) {
            return IM_ERR_TIMEOUT;
        }
        os_msleep(1U);
    }
}

static error_code_t splash_wait_pending(uint32_t timeout_ms, bool cancelable)
{
    uint64_t target = 0U;
    const error_code_t ret = fb_dpu_committed_end_count(&target);

    if (ret != IM_OK) {
        return ret;
    }
    return splash_wait_eod(target, timeout_ms, cancelable);
}

static uint32_t splash_aligned_height(uint32_t height)
{
    return (height + SPLASH_VERTICAL_ALIGN - 1U) &
           ~(SPLASH_VERTICAL_ALIGN - 1U);
}

static size_t splash_nv12_bytes(uint32_t width, uint32_t height)
{
    return (size_t)width * splash_aligned_height(height) * 3U / 2U;
}

static uint32_t splash_read_le32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8U) |
           ((uint32_t)data[2] << 16U) |
           ((uint32_t)data[3] << 24U);
}

static uint64_t splash_frame_time_us(uint32_t frame)
{
    uint32_t fps = s_splash.header.fps;

    if (fps == 0U) {
        fps = 60U;
    }
    return ((uint64_t)frame * 1000000ULL) / fps;
}

static void splash_close_files(void)
{
    if (s_splash.mjpeg_fd >= 0) {
        (void)close(s_splash.mjpeg_fd);
        s_splash.mjpeg_fd = -1;
    }
}

static void splash_release(void)
{
    splash_close_files();
    if (s_splash.jpeg != NULL) {
        sys_cache_free(s_splash.jpeg);
        s_splash.jpeg = NULL;
    }
    for (uint32_t i = 0U; i < 2U; i++) {
        if (s_splash.nv12[i] != NULL) {
            sys_cache_free(s_splash.nv12[i]);
            s_splash.nv12[i] = NULL;
        }
    }
    if (s_splash.frames != NULL) {
        sys_cache_free(s_splash.frames);
        s_splash.frames = NULL;
    }
    if (s_splash.index != NULL) {
        sys_cache_free(s_splash.index);
        s_splash.index = NULL;
    }
}

static void splash_release_non_scanout(void)
{
    if (s_splash.jpeg != NULL) {
        sys_cache_free(s_splash.jpeg);
        s_splash.jpeg = NULL;
    }
    if (s_splash.frames != NULL) {
        sys_cache_free(s_splash.frames);
        s_splash.frames = NULL;
    }
    if (s_splash.index != NULL) {
        sys_cache_free(s_splash.index);
        s_splash.index = NULL;
    }
}

static error_code_t splash_read_exact(int fd, void *buffer, size_t size)
{
    uint8_t *cursor = buffer;
    size_t remaining = size;

    while (remaining != 0U) {
        const int result = read(fd, cursor, remaining);

        if (result <= 0) {
            return IM_ERR_IO;
        }
        cursor += (size_t)result;
        remaining -= (size_t)result;
    }
    return IM_OK;
}

static error_code_t splash_open_index(char *full_path, size_t full_path_size,
                                      uint32_t *index_size)
{
    char mount_path[DFS_PATH_MAX];
    uint8_t header[SPLASH_INDEX_HEADER_BYTES];
    uint32_t entries_bytes;
    uint32_t total_bytes;
    int fd;
    error_code_t ret;

    if (!dashboard_fs_build_path(mount_path, sizeof(mount_path), SPLASH_ROOT)) {
        return IM_ERR_NOT_READY;
    }
    if (snprintf(full_path, full_path_size, "%s/mjpeg_index.bin",
                 mount_path) >= (int)full_path_size) {
        return IM_ERR_INVALID_PARAM;
    }
    fd = open(full_path, O_RDONLY);
    if (fd < 0) {
        IM_LOGW("Splash: index missing at %s", full_path);
        return IM_ERR_NOT_FOUND;
    }
    ret = splash_read_exact(fd, header, sizeof(header));
    if (ret != IM_OK) {
        (void)close(fd);
        return ret;
    }
    (void)close(fd);

    s_splash.header.version = splash_read_le32(&header[0]);
    s_splash.header.width = splash_read_le32(&header[4]);
    s_splash.header.height = splash_read_le32(&header[8]);
    s_splash.header.fps = splash_read_le32(&header[12]);
    s_splash.header.frames = splash_read_le32(&header[16]);
    s_splash.header.duration_ms = splash_read_le32(&header[20]);

    if ((s_splash.header.version != SPLASH_INDEX_VERSION) ||
        (s_splash.header.width != SPLASH_WIDTH) ||
        (s_splash.header.height != SPLASH_HEIGHT) ||
        (s_splash.header.fps == 0U) ||
        (s_splash.header.frames == 0U) ||
        (s_splash.header.frames > SPLASH_MAX_FRAMES)) {
        IM_LOGE("Splash: unsupported index v%u %ux%u fps=%u frames=%u",
                (unsigned)s_splash.header.version,
                (unsigned)s_splash.header.width,
                (unsigned)s_splash.header.height,
                (unsigned)s_splash.header.fps,
                (unsigned)s_splash.header.frames);
        return IM_ERR_UNSUPPORTED;
    }
    if (s_splash.header.frames > (UINT32_MAX - SPLASH_INDEX_HEADER_BYTES) /
                                SPLASH_INDEX_ENTRY_BYTES) {
        return IM_ERR_INVALID_PARAM;
    }
    entries_bytes = s_splash.header.frames * SPLASH_INDEX_ENTRY_BYTES;
    total_bytes = SPLASH_INDEX_HEADER_BYTES + entries_bytes;
    *index_size = total_bytes;
    return IM_OK;
}

static error_code_t splash_validate_frames(const char *full_path,
                                           uint32_t container_size,
                                           uint32_t *max_frame_bytes)
{
    uint64_t expected_offset = 0U;
    uint32_t max_length = 0U;
    int fd = -1;
    error_code_t ret = IM_ERR_IO;
    const size_t index_bytes = SPLASH_INDEX_HEADER_BYTES +
        s_splash.header.frames * SPLASH_INDEX_ENTRY_BYTES;

    s_splash.index = sys_cache_aligned_malloc(index_bytes);
    if (s_splash.index == NULL) {
        return IM_ERR_NO_MEMORY;
    }
    s_splash.frames = sys_cache_aligned_malloc(
        s_splash.header.frames * sizeof(s_splash.frames[0]));
    if (s_splash.frames == NULL) {
        return IM_ERR_NO_MEMORY;
    }
    fd = open(full_path, O_RDONLY);
    if (fd < 0) {
        ret = IM_ERR_NOT_FOUND;
        goto out;
    }
    ret = splash_read_exact(fd, s_splash.index, index_bytes);
    if (ret != IM_OK) {
        goto out;
    }
    for (uint32_t i = 0U; i < s_splash.header.frames; i++) {
        const uint8_t *raw_entry =
            s_splash.index +
            SPLASH_INDEX_HEADER_BYTES + i * SPLASH_INDEX_ENTRY_BYTES;
        const uint32_t offset = splash_read_le32(&raw_entry[0]);
        const uint32_t length = splash_read_le32(&raw_entry[4]);

        if ((offset != expected_offset) || (length == 0U) ||
            (length > SPLASH_MAX_JPEG_BYTES) ||
            ((uint64_t)offset + length > container_size)) {
            IM_LOGE("Splash: bad frame %u offset=%u length=%u container=%u",
                    (unsigned)i, (unsigned)offset, (unsigned)length,
                    (unsigned)container_size);
            ret = IM_ERR_INVALID_PARAM;
            goto out;
        }
        s_splash.frames[i].offset = offset;
        s_splash.frames[i].length = length;
        if (length > max_length) {
            max_length = length;
        }
        expected_offset += length;
    }
    if (expected_offset != container_size) {
        IM_LOGE("Splash: indexed=%llu container=%u",
                (unsigned long long)expected_offset,
                (unsigned)container_size);
        ret = IM_ERR_INVALID_PARAM;
    } else {
        *max_frame_bytes = max_length;
    }
out:
    if (fd >= 0) {
        (void)close(fd);
    }
    return ret;
}

static error_code_t splash_decode(uint32_t frame, uint8_t *nv12)
{
    const uint32_t stride = SPLASH_WIDTH;
    const uint32_t aligned_height = splash_aligned_height(SPLASH_HEIGHT);
    const uint32_t uv_offset = stride * aligned_height;
    im_jpegd_job_t job;
    im_jpegd_frame_t decoded;
    uint32_t length = s_splash.frames[frame].length;
    error_code_t ret;

    {
        uint32_t skipped_bytes = 0U;

        while (s_splash.next_mjpeg_offset <
               s_splash.frames[frame].offset) {
            const uint32_t skip =
                s_splash.frames[frame].offset - s_splash.next_mjpeg_offset;
            const uint32_t amount =
                (skip > length) ? length : skip;

            ret = splash_read_exact(s_splash.mjpeg_fd, s_splash.jpeg,
                                    amount);
            if (ret != IM_OK) {
                return ret;
            }
            s_splash.next_mjpeg_offset += amount;
            skipped_bytes += amount;
        }
        if (s_splash.next_mjpeg_offset !=
            s_splash.frames[frame].offset) {
            IM_LOGE("Splash: sequential offset mismatch frame=%u expect=%u got=%u",
                    (unsigned)frame, (unsigned)s_splash.next_mjpeg_offset,
                    (unsigned)s_splash.frames[frame].offset);
            return IM_ERR_INVALID_STATE;
        }
        if (skipped_bytes != 0U) {
            IM_LOGI("Splash: catch-up skipped %u bytes before frame %u",
                    (unsigned)skipped_bytes, (unsigned)frame);
        }
        ret = splash_read_exact(s_splash.mjpeg_fd, s_splash.jpeg, length);
        if (ret != IM_OK) {
            return ret;
        }
        s_splash.next_mjpeg_offset += length;
    }
    if ((length < 4U) ||
        (s_splash.jpeg[0] != 0xFFU) || (s_splash.jpeg[1] != 0xD8U) ||
        (s_splash.jpeg[length - 2U] != 0xFFU) ||
        (s_splash.jpeg[length - 1U] != 0xD9U)) {
        return IM_ERR_INVALID_PARAM;
    }

    im_jpegd_job_struct_init(&job);
    job.out_format = HAL_JPEGD_PIX_FMT_NV12;
    memset(&decoded, 0, sizeof(decoded));
    decoded.jpeg_addr = s_splash.jpeg;
    decoded.jpeg_size = length;
    decoded.dst_y_addr = nv12;
    decoded.dst_uv_addr = nv12 + uv_offset;
    decoded.dst_buf_size = (uint32_t)splash_nv12_bytes(SPLASH_WIDTH,
                                                       SPLASH_HEIGHT);
    ret = im_jpegd_decode(&job, &decoded);
    if (ret != IM_OK) {
        IM_LOGE("Splash: JPEGD frame %u failed ret=%d",
                (unsigned)frame, (int)ret);
        return ret;
    }
    if ((decoded.width != SPLASH_WIDTH) ||
        (decoded.height != SPLASH_HEIGHT)) {
        IM_LOGE("Splash: decoded geometry %ux%u",
                (unsigned)decoded.width, (unsigned)decoded.height);
        return IM_ERR_UNSUPPORTED;
    }
    return IM_OK;
}

static void splash_layer_init(fb_layer_config_t *layer, uint8_t *nv12)
{
    /* JPEGD writes 608 rows. Its UV plane is after the 608-row Y plane. */
    const uint32_t uv_offset =
        SPLASH_WIDTH * splash_aligned_height(SPLASH_HEIGHT);

    memset(layer, 0, sizeof(*layer));
    layer->source = FB_LAYER_SOURCE_MEMORY;
    layer->format = FB_PIXEL_FORMAT_NV12;
    layer->width = SPLASH_WIDTH;
    layer->height = SPLASH_HEIGHT;
    layer->y.addr = nv12;
    layer->y.stride_bytes = SPLASH_WIDTH;
    layer->uv.addr = nv12 + uv_offset;
    layer->uv.stride_bytes = SPLASH_WIDTH;
}

static error_code_t splash_show(fb_handle_t *handle, uint8_t *nv12)
{
    fb_layer_config_t layer;
    error_code_t ret;

    splash_layer_init(&layer, nv12);
    ret = fb_set_config(handle, &layer);
    if (ret == IM_OK) {
        ret = fb_enable_config(handle);
    }
    if (ret == IM_OK) {
        ret = fb_pan_display(handle, 0U);
    }
    return ret;
}

static error_code_t splash_play_frames(fb_handle_t *handle)
{
    const uint32_t frames = s_splash.header.frames;
    const uint64_t first_deadline_us = SPLASH_FIRST_FRAME_DELAY_MS * 1000U;
    uint32_t pending_slot = 0U;
    uint32_t last_log_ms = 0U;
    error_code_t result = IM_OK;

    s_splash.started_us = sys_time_get_us();
    for (uint32_t frame = 1U; frame < frames; frame++) {
        const uint32_t slot_index = pending_slot ^ 1U;
        const uint64_t target_us = first_deadline_us +
                                   splash_frame_time_us(frame);
        const uint64_t frame_period_us = 1000000ULL /
            ((s_splash.header.fps != 0U) ? s_splash.header.fps : 60U);
        uint64_t decode_start_us;

        if (s_splash_cancel_requested) {
            result = SPLASH_RESULT_CANCELLED;
            break;
        }

        /* Decode into the slot that is not currently being scanned. This
         * overlaps JPEGD/storage preparation with the previous frame's scanout. */
        decode_start_us = sys_time_get_us();
        {
            const error_code_t ret =
                splash_decode(frame, s_splash.nv12[slot_index]);
            s_splash.decode_total_us += sys_time_get_us() - decode_start_us;
            if (ret != IM_OK) {
                IM_LOGW("Splash: decode frame %u skipped ret=%d",
                        (unsigned)frame, (int)ret);
                s_splash.skipped++;
                continue;
            }
        }
        if ((frame == 1U) || ((frame % 16U) == 0U)) {
            IM_LOGI("Splash: decoded=%u total_decode=%llums",
                    (unsigned)frame,
                    (unsigned long long)(s_splash.decode_total_us / 1000U));
        }

        {
            const uint64_t scheduled_us =
                s_splash.started_us + target_us;
            const uint64_t now_us = sys_time_get_us();

            if (scheduled_us > now_us) {
                const uint64_t wait_us = scheduled_us - now_us;
                uint32_t remaining_ms =
                    (uint32_t)((wait_us + 999U) / 1000U);

                while ((remaining_ms != 0U) &&
                       !s_splash_cancel_requested) {
                    const uint32_t slice =
                        (remaining_ms > SPLASH_CANCEL_POLL_MS) ?
                        SPLASH_CANCEL_POLL_MS : remaining_ms;

                    os_msleep(slice);
                    remaining_ms -= slice;
                }
            } else if ((now_us - scheduled_us) > (frame_period_us * 3U)) {
                /* The animation runs on its source timeline. If preparation
                 * misses a period, drop this source frame instead of making
                 * the boot sequence permanently lag behind wall time. */
                s_splash.skipped++;
                continue;
            }
        }
        if (s_splash_cancel_requested) {
            result = SPLASH_RESULT_CANCELLED;
            break;
        }
        {
            const uint64_t wait_start_us = sys_time_get_us();
            const error_code_t wait_ret =
                splash_wait_pending(SPLASH_DISPLAY_WAIT_MS, true);
            const uint64_t wait_elapsed_us =
                sys_time_get_us() - wait_start_us;
            if (wait_ret == SPLASH_RESULT_CANCELLED) {
                result = SPLASH_RESULT_CANCELLED;
                break;
            }
            if (wait_ret != IM_OK) {
                IM_LOGE("Splash: pending frame EOD failed before %u ret=%d",
                        (unsigned)frame, (int)wait_ret);
                result = wait_ret;
                break;
            }
            if ((wait_elapsed_us > 50000U) ||
                ((frame % 16U) == 0U)) {
                IM_LOGI("Splash: EOD before %u wait=%lluus",
                        (unsigned)frame,
                        (unsigned long long)wait_elapsed_us);
            }
        }
        {
            const error_code_t ret = splash_show(handle,
                                                 s_splash.nv12[slot_index]);
            if (ret != IM_OK) {
                IM_LOGE("Splash: submit frame %u failed ret=%d",
                        (unsigned)frame, (int)ret);
                result = ret;
                break;
            }
        }
        pending_slot = slot_index;
        s_splash.displayed++;
        {
            const uint32_t now_ms = (uint32_t)((sys_time_get_us() -
                                                s_splash.started_us) / 1000U);
            if ((now_ms - last_log_ms) >= SPLASH_LOG_INTERVAL_MS) {
                IM_LOGI("Splash: frame %u/%u decode=%llums skipped=%u",
                        (unsigned)(frame + 1U), (unsigned)frames,
                        (unsigned long long)(s_splash.decode_total_us / 1000U),
                        (unsigned)s_splash.skipped);
                last_log_ms = now_ms;
            }
        }
    }
    return result;
}

static error_code_t splash_play_body(void)
{
    char index_path[DFS_PATH_MAX];
    char mjpeg_path[DFS_PATH_MAX];
    char mount_path[DFS_PATH_MAX];
    lv_port_panel_lease_t lease = {0};
    uint32_t index_size = 0U;
    uint32_t mjpeg_size = 0U;
    uint32_t max_jpeg_bytes = 0U;
    const size_t nv12_bytes = splash_nv12_bytes(SPLASH_WIDTH, SPLASH_HEIGHT);
    error_code_t ret = IM_ERR_IO;
    bool jpegd_ready = false;
    bool borrowed = false;
    bool native_restored = false;
    bool gui_lock_held = false;
    void *owner = &s_splash;

    /* Backlight ownership belongs exclusively to the power service. */
    memset(&s_splash, 0, sizeof(s_splash));
    s_splash.mjpeg_fd = -1;
    s_splash.started_us = sys_time_get_us();
    if (!dashboard_fs_path_valid()) {
        IM_LOGW("Splash: /fs not ready; continuing to dashboard");
        return IM_ERR_NOT_READY;
    }
    if (!dashboard_fs_build_path(mount_path, sizeof(mount_path), SPLASH_ROOT)) {
        return IM_ERR_NOT_READY;
    }
    ret = splash_open_index(index_path, sizeof(index_path), &index_size);
    if (ret != IM_OK) {
        goto out;
    }
    if (snprintf(mjpeg_path, sizeof(mjpeg_path), "%s/splash_mjpeg.bin",
                 mount_path) >= (int)sizeof(mjpeg_path)) {
        ret = IM_ERR_INVALID_PARAM;
        goto out;
    }
    s_splash.mjpeg_fd = open(mjpeg_path, O_RDONLY);
    if (s_splash.mjpeg_fd < 0) {
        ret = IM_ERR_NOT_FOUND;
        goto out;
    }
    {
        const off_t end = lseek(s_splash.mjpeg_fd, 0, SEEK_END);
        if ((end <= 0) || ((uint64_t)end > SPLASH_MAX_MJPEG_BYTES)) {
            ret = IM_ERR_INVALID_PARAM;
            goto out;
        }
        mjpeg_size = (uint32_t)end;
    }
    if (lseek(s_splash.mjpeg_fd, 0, SEEK_SET) < 0) {
        ret = IM_ERR_IO;
        goto out;
    }
    s_splash.next_mjpeg_offset = 0U;
    ret = splash_validate_frames(index_path, mjpeg_size, &max_jpeg_bytes);
    if (ret != IM_OK || index_size == 0U) {
        goto out;
    }
    if (s_splash_cancel_requested) {
        ret = SPLASH_RESULT_CANCELLED;
        goto out;
    }
    /* The index validator read the frame table; one bounded input buffer is
     * enough because the decoder consumes each complete JPEG synchronously. */
    s_splash.jpeg = sys_cache_aligned_malloc(max_jpeg_bytes);
    if (s_splash.jpeg == NULL) {
        ret = IM_ERR_NO_MEMORY;
        goto out;
    }
    s_splash.nv12[0] = sys_cache_aligned_malloc(nv12_bytes);
    s_splash.nv12[1] = sys_cache_aligned_malloc(nv12_bytes);
    if ((s_splash.nv12[0] == NULL) || (s_splash.nv12[1] == NULL)) {
        ret = IM_ERR_NO_MEMORY;
        goto out;
    }
    ret = im_jpegd_init(SPLASH_JPEGD_TIMEOUT_MS);
    if (ret != IM_OK) {
        goto out;
    }
    jpegd_ready = true;
    (void)im_jpegd_set_clk_rate(0U);

    ret = splash_decode(0U, s_splash.nv12[0]);
    if (ret != IM_OK) {
        goto out;
    }
    if (s_splash_cancel_requested) {
        ret = SPLASH_RESULT_CANCELLED;
        goto out;
    }

    lv_port_lvgl_mutex_lock();
    gui_lock_held = true;
    ret = lv_port_panel_begin_external(owner, &lease);
    if (ret == IM_OK) {
        borrowed = true;
        ret = splash_show(lease.handle, s_splash.nv12[0]);
    }
    if (ret != IM_OK) {
        IM_LOGE("Splash: first frame submit failed ret=%d", (int)ret);
        lv_port_lvgl_mutex_unlock();
        gui_lock_held = false;
        goto out;
    }
    /* No native UI consumer exists yet. Own the display handoff under the GUI
     * mutex, then decode and wait without holding that lock. */
    lv_port_lvgl_mutex_unlock();
    gui_lock_held = false;
    ret = splash_wait_pending(SPLASH_DISPLAY_WAIT_MS, true);
    if (ret == SPLASH_RESULT_CANCELLED) {
        goto out;
    }
    if (ret != IM_OK) {
        IM_LOGE("Splash: first frame EOD timeout ret=%d", (int)ret);
        goto out;
    }
    /*
     * In DSI video mode a descriptor is latched on a frame boundary. The
     * first EOD after commit can still retire the previous frame, so settle
     * over two additional display-end intervals before the power worker is
     * allowed to turn the backlight on.
     */
    {
        uint64_t settle_generation = 0U;
        uint32_t settle;

        ret = fb_dpu_frame_end_count(&settle_generation);
        for (settle = 0U;
             (ret == IM_OK) && (settle < SPLASH_PRESENT_SETTLE_FRAMES);
             settle++) {
            ret = splash_wait_eod(++settle_generation,
                                  SPLASH_DISPLAY_WAIT_MS, true);
            if (ret == SPLASH_RESULT_CANCELLED) {
                goto out;
            }
        }
        if (ret != IM_OK) {
            IM_LOGE("Splash: first frame settle failed ret=%d", (int)ret);
            goto out;
        }
    }
    /*
     * The first frame is now the committed DPU front image. The power worker
     * may enable the panel backlight only after this point; otherwise the
     * stale native instrument frame from the previous session becomes briefly
     * visible while the asynchronous splash task prepares its first frame.
     */
    s_splash_first_frame_ready = true;
    dashboard_audio_service_splash_request();
    s_splash.displayed = 1U;
    ret = splash_play_frames(lease.handle);
    if (s_splash.displayed != 0U) {
        const error_code_t wait_ret =
            splash_wait_pending(SPLASH_DISPLAY_WAIT_MS, true);

        if ((ret == SPLASH_RESULT_CANCELLED) &&
            (wait_ret == SPLASH_RESULT_CANCELLED)) {
            ret = SPLASH_RESULT_CANCELLED;
        } else if ((ret == IM_OK) && (wait_ret != IM_OK)) {
            ret = wait_ret;
        }
    }

out:
    if (!s_splash_first_frame_ready) {
        s_splash_task_result = ret;
    }
    /*
     * restore_native() can have been called at least once; report a retained
     * lease explicitly.  A later power cycle must not silently leave LVGL
     * presenting into a panel it no longer owns.
     */
    if (borrowed && lv_port_panel_external_restore_failed()) {
        IM_LOGE("Splash: display lease retained after restore failure");
    }
    if (borrowed) {
        if (!gui_lock_held) {
            lv_port_lvgl_mutex_lock();
        }
        {
            const error_code_t restore_ret =
                lv_port_panel_restore_native(owner, lease.cookie,
                                             NULL, 0U, 0U, 0U);
            if (restore_ret == IM_OK) {
                const error_code_t drain_ret =
                    splash_wait_pending(SPLASH_DISPLAY_WAIT_MS, false);

                if (drain_ret == IM_OK) {
                    native_restored = true;
                    const error_code_t end_ret =
                        lv_port_panel_end_external(owner, lease.cookie);

                    if ((ret == IM_OK) && (end_ret != IM_OK)) {
                        IM_LOGE("Splash: display owner release failed ret=%d",
                                (int)end_ret);
                        ret = end_ret;
                    }
                } else {
                    /*
                     * restore_native() switches the descriptor, but DSI video
                     * mode latches it at a frame boundary. An EOD timeout means
                     * the DPU may still be reading NV12, so retain the loan and
                     * all scanout buffers for the fault-recovery owner.
                     */
                    IM_LOGE("Splash: native frame drain failed ret=%d",
                            (int)drain_ret);
                    if (ret == IM_OK) {
                        ret = drain_ret;
                    }
                }
            } else {
                IM_LOGE("Splash: native restore failed ret=%d",
                        (int)restore_ret);
                if (ret == IM_OK) {
                    ret = restore_ret;
                }
            }
        }
        lv_port_lvgl_mutex_unlock();
    }
    if (native_restored) {
        if (jpegd_ready) {
            (void)im_jpegd_deinit();
        }
        splash_release();
    } else if (borrowed) {
        /*
         * The DPU may still be scanning NV12 memory and platform/lv_port_panel
         * intentionally retains the external lease on a failed restore. Keep
         * JPEGD bookkeeping and the scan buffers alive as well. A later attempt
         * must report the retained lease instead of assuming cleanup succeeded.
         */
        splash_close_files();
        splash_release_non_scanout();
        IM_LOGE("Splash: display loan retained after restore failure");
    } else {
        if (jpegd_ready) {
            (void)im_jpegd_deinit();
        }
        splash_release();
    }
    if ((ret == SPLASH_RESULT_CANCELLED) && s_splash_cancel_requested) {
        IM_LOGI("Splash: cancelled frames=%u skipped=%u",
                (unsigned)s_splash.displayed,
                (unsigned)s_splash.skipped);
    } else if (ret == IM_OK) {
        IM_LOGI("Splash: complete frames=%u skipped=%u elapsed=%llums "
                "decode=%llums",
                (unsigned)s_splash.displayed,
                (unsigned)s_splash.skipped,
                (unsigned long long)((sys_time_get_us() - s_splash.started_us) /
                                     1000U),
                (unsigned long long)(s_splash.decode_total_us / 1000U));
    } else if ((borrowed && !native_restored)) {
        IM_LOGE("Splash: display recovery required ret=%d", (int)ret);
    } else {
        IM_LOGW("Splash: unavailable ret=%d; dashboard fallback", (int)ret);
    }
    return ret;
}

static void splash_task_entry(void *argument)
{
    (void)argument;
    /*
     * im_jpegd_parse_header() alone needs over 3 KiB of stack. Keep the
     * measurement in the task that owns this stack, before join destroys it.
     */
    s_splash_task_result = splash_play_body();
    os_mutex_lock(&s_splash_lock);
    s_splash_active = false;
    os_mutex_unlock(&s_splash_lock);
    IM_LOGI("Splash: task_stack_free=%u bytes (minimum)",
            (unsigned)(uxTaskGetStackHighWaterMark(NULL) *
                       (UBaseType_t)sizeof(StackType_t)));
}

error_code_t dashboard_splash_play(void)
{
    thread_ptr_t task;
    error_code_t ret;

    /*
     * im_jpegd_parse_header() builds several local hardware tables and alone
     * needs more than 3 KiB of stack. The SDK main task only has 4 KiB, so
     * running the parser directly there corrupts its saved return address.
     */
    os_mutex_lock(&s_splash_lock);
    s_splash_task_result = IM_ERR_IO;
    s_splash_first_frame_ready = false;
    task = os_thread_create("splash", SPLASH_TASK_STACK_BYTES,
                            splash_task_entry, NULL);
    if (task == NULL) {
        IM_LOGE("Splash: task creation failed");
        os_mutex_unlock(&s_splash_lock);
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(task, OS_priority_normal);
    if (os_thread_join(task, NULL) != 0) {
        IM_LOGE("Splash: task join failed; display state is unknown");
        os_mutex_unlock(&s_splash_lock);
        return IM_ERR_INVALID_STATE;
    }
    ret = s_splash_task_result;
    os_mutex_unlock(&s_splash_lock);
    return ret;
}

error_code_t dashboard_splash_start_async(void)
{
    thread_ptr_t task;

    os_mutex_lock(&s_splash_lock);
    if (s_splash_active) {
        os_mutex_unlock(&s_splash_lock);
        return IM_OK;
    }
    if (s_splash_task_retiring) {
        os_mutex_unlock(&s_splash_lock);
        return IM_ERR_BUSY;
    }
    if (s_splash_task != NULL) {
        os_mutex_unlock(&s_splash_lock);
        dashboard_splash_cancel();
        os_mutex_lock(&s_splash_lock);
        if (s_splash_task_retiring) {
            os_mutex_unlock(&s_splash_lock);
            return IM_ERR_BUSY;
        }
    }
    s_splash_cancel_requested = false;
    s_splash_first_frame_ready = false;
    s_splash_active = true;
    s_splash_task_retiring = false;
    task = os_thread_create("splash", SPLASH_TASK_STACK_BYTES,
                            splash_task_entry, NULL);
    if (task == NULL) {
        s_splash_active = false;
        os_mutex_unlock(&s_splash_lock);
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(task, OS_priority_normal);
    s_splash_task = task;
    os_mutex_unlock(&s_splash_lock);
    return IM_OK;
}

error_code_t dashboard_splash_wait_first_frame(uint32_t timeout_ms)
{
    const uint64_t deadline_us = sys_time_get_us() +
        ((uint64_t)timeout_ms * 1000ULL);

    for (;;) {
        if (s_splash_first_frame_ready) {
            return IM_OK;
        }
        if (!s_splash_active) {
            const error_code_t result = s_splash_task_result;

            return (result != IM_OK) ? result : IM_ERR_NOT_READY;
        }
        if (sys_time_get_us() >= deadline_us) {
            return IM_ERR_TIMEOUT;
        }
        if (timeout_ms > SPLASH_CANCEL_POLL_MS) {
            os_msleep(SPLASH_CANCEL_POLL_MS);
        } else {
            os_msleep(1U);
        }
    }
}

void dashboard_splash_cancel(void)
{
    thread_ptr_t task = NULL;

    os_mutex_lock(&s_splash_lock);
    s_splash_cancel_requested = true;
    task = s_splash_task;
    s_splash_task = NULL;
    s_splash_task_retiring = (task != NULL) || s_splash_active;
    os_mutex_unlock(&s_splash_lock);
    if (task != NULL) {
        if (os_thread_join(task, NULL) == 0) {
            os_mutex_lock(&s_splash_lock);
            s_splash_active = false;
            s_splash_task_retiring = false;
            os_mutex_unlock(&s_splash_lock);
        } else {
            os_mutex_lock(&s_splash_lock);
            if (s_splash_task == NULL) {
                s_splash_task = task;
            }
            os_mutex_unlock(&s_splash_lock);
        }
    } else {
        os_mutex_lock(&s_splash_lock);
        if (!s_splash_active) {
            s_splash_cancel_requested = false;
            s_splash_task_retiring = false;
        }
        os_mutex_unlock(&s_splash_lock);
    }
}

bool dashboard_splash_is_active(void)
{
    return s_splash_active;
}
