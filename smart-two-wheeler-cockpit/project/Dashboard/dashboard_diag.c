/** Project-local shell diagnostics for the G32S105 display path. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fb_dpu.h"
#include "board_audio.h"
#include "im_error.h"
#include "im_shell.h"
#if G32S105_SD_RESOURCE_STORAGE
#include "dashboard_sd.h"
#include "dfs_posix.h"
#include "im_msc.h"
#endif
#include "lv_port_disp.h"
#include "lv_port_panel.h"
#include "lv_port_lvgl_mutex.h"
#include "ldash_dashboard.h"
#include "ldash_internal.h"
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
#include "dashboard_bt_media_service.h"
#endif

static int display_diag_handler(int argc, char *argv[], void *user_ctx)
{
    fb_dpu_diag_t dpu;
    uint32_t i2d_count = 0U;
    uint32_t i2d_errors = 0U;
    uint32_t i2d_average_ms = 0U;
    uint32_t frame_us = 0U;
    uint32_t wait_us = 0U;
    uint32_t cache_us = 0U;
    uint32_t i2d_us = 0U;
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if (argc != 1) {
        im_shell_printf("Usage: display_diag\r\n");
        return -1;
    }

    ret = fb_dpu_diag_get(&dpu);
    if (ret != IM_OK) {
        im_shell_printf("display_diag: fb_dpu_diag_get failed ret=%d\r\n",
                        (int)ret);
        return -1;
    }
    lv_port_disp_i2d_snapshot(&i2d_count, &i2d_errors, &i2d_average_ms);
    lv_port_disp_perf_detail_snapshot(&frame_us, &wait_us,
                                      &cache_us, &i2d_us);
    im_shell_printf("DPU eod=%llu target=%llu frame=%u inflight=%u\r\n",
                    (unsigned long long)dpu.eod_generation,
                    (unsigned long long)dpu.committed_generation,
                    (unsigned)dpu.committed_frame,
                    (unsigned)dpu.frame_in_flight);
    im_shell_printf("DPU status=0x%08x mask=0x%08x irq=0x%08x\r\n",
                    (unsigned)dpu.dpu_status, (unsigned)dpu.irq_mask,
                    (unsigned)dpu.irq_status);
    im_shell_printf("DPU last_irq=0x%08x underrun=%u desc=0x%08x/0x%08x\r\n",
                    (unsigned)dpu.last_irq_status,
                    (unsigned)dpu.underrun_count,
                    (unsigned)dpu.frame_desc_addr,
                    (unsigned)dpu.layer_desc_addr);
    im_shell_printf("I2D count=%u errors=%u avg=%ums\r\n",
                    (unsigned)i2d_count, (unsigned)i2d_errors,
                    (unsigned)i2d_average_ms);
    im_shell_printf("pipeline frame=%uus wait=%uus cache=%uus i2d=%uus\r\n",
                    (unsigned)frame_us, (unsigned)wait_us,
                    (unsigned)cache_us, (unsigned)i2d_us);
    return 0;
}

static int audio_diag_handler(int argc, char *argv[], void *user_ctx)
{
    uint32_t module_clock_hz = 0U;
    uint32_t slope_clock_hz = 0U;
    uint32_t prescaler = 0U;
    uint32_t threshold = 0U;
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if (argc != 1) {
        im_shell_printf("Usage: audio_diag\r\n");
        return -1;
    }
    ret = board_audio_pwma_diag_get(&module_clock_hz, &slope_clock_hz,
                                    &prescaler, &threshold);
    if (ret != IM_OK) {
        im_shell_printf("audio_diag: PWMA state unavailable ret=%d\r\n",
                        (int)ret);
        return -1;
    }
    im_shell_printf("PWMA module=%luHz slope=%luHz prescaler=%lu TH=%lu\r\n",
                    (unsigned long)module_clock_hz,
                    (unsigned long)slope_clock_hz,
                    (unsigned long)prescaler,
                    (unsigned long)threshold);
    if ((slope_clock_hz != 0U) && (threshold != 0U)) {
        const uint32_t actual_hz = slope_clock_hz / threshold;

        im_shell_printf("PWMA carrier=%luHz error=%ldppm mix=960f/20ms\r\n",
                        (unsigned long)actual_hz,
                        (long)(((int64_t)actual_hz - 48000) * 1000000 /
                               48000));
    }
    return 0;
}

#if G32S105_SD_RESOURCE_STORAGE
static int sd_card_handler(int argc, char *argv[], void *user_ctx)
{
    char mount_path[DFS_PATH_MAX];
    im_msc_device_t *device;
    im_msc_card_info_t info;
    im_msc_io_state_t io;
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if (argc != 1) {
        im_shell_printf("Usage: sd_card\r\n");
        return -1;
    }
    if (!dashboard_sd_mount_path(mount_path, sizeof(mount_path))) {
        im_shell_printf("SD ready=0 fs=%u\r\n",
                        dashboard_sd_fs_drive_is_ready() ? 1U : 0U);
        return -1;
    }
    im_shell_printf("SD ready=1 fs=%u mount=%s\r\n",
                    dashboard_sd_fs_drive_is_ready() ? 1U : 0U,
                    mount_path);
    device = im_msc_device_get(0U);
    if (device != NULL) {
        ret = im_msc_card_info_get(device, &info);
        if (ret == IM_OK) {
            im_shell_printf("SD type=%u block=%lu blocks=%llu ro=%u\r\n",
                            (unsigned)info.type,
                            (unsigned long)info.block_size,
                            (unsigned long long)info.block_count,
                            info.read_only ? 1U : 0U);
        } else {
            im_shell_printf("SD card_info ret=%d\r\n", (int)ret);
        }
        ret = im_msc_device_io_state_get(0U, &io);
        if (ret == IM_OK) {
            im_shell_printf("SD mode=%u width=%u actual_hz=%lu voltage=%u\r\n",
                            (unsigned)io.speed_mode,
                            (unsigned)io.bus_width,
                            (unsigned long)io.actual_frequency_hz,
                            (unsigned)io.signal_voltage);
        } else {
            im_shell_printf("SD io_state ret=%d\r\n", (int)ret);
        }
    }
    {
        static const char * const paths[] = {
            "/RAS/media/boot/splash_mjpeg.bin",
            "/RAS/media/boot/mjpeg_index.bin",
            "/RAS/media/boot/manifest.json",
            "/RAS/media/audio/turn_signal_soft_tick.pcm",
            "/RAS/media/audio/ingenic_red_splash_audio.pcm",
            "/RAS/theme-default/background.bin",
            "/RAS/theme-default/needle.bin",
            "/RAS/theme-default/manifest.txt",
            "/RAS/icons/contact-sheet.png",
        };
        for (uint32_t i = 0U; i < sizeof(paths) / sizeof(paths[0]); i++) {
            char full_path[DFS_PATH_MAX];
            struct stat status;

            (void)snprintf(full_path, sizeof(full_path), "%s%s",
                           mount_path, paths[i]);
            if ((stat(full_path, &status) == 0) &&
                S_ISREG(status.st_mode)) {
                im_shell_printf("SD file %s size=%lu\r\n", paths[i],
                                (unsigned long)status.st_size);
            } else {
                im_shell_printf("SD file %s missing\r\n", paths[i]);
            }
        }
    }
    return 0;
}
#endif


static const im_shell_command_t s_display_diag_command = {
    .name = "display_diag",
    .usage = "display_diag",
    .help = "show DPU EOD, IRQ, descriptor and I2D state",
    .handler = display_diag_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_audio_diag_command = {
    .name = "audio_diag",
    .usage = "audio_diag",
    .help = "show PWMA module clock, carrier divider and mixer cadence",
    .handler = audio_diag_handler,
    .user_ctx = NULL,
};

#if G32S105_SD_RESOURCE_STORAGE
static const im_shell_command_t s_sd_card_command = {
    .name = "sd_card",
    .usage = "sd_card",
    .help = "show microSD mount, card, I/O and bundled resource status",
    .handler = sd_card_handler,
    .user_ctx = NULL,
};
#endif

static int display_recover_handler(int argc, char *argv[], void *user_ctx)
{
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if (argc != 1) {
        im_shell_printf("Usage: display_recover\r\n");
        return -1;
    }
    ret = lv_port_disp_i2d_recover();
    im_shell_printf("display_recover: I2D ret=%d\r\n", (int)ret);
    return (ret == IM_OK) ? 0 : -1;
}

static int display_pixel_handler(int argc, char *argv[], void *user_ctx)
{
    static const int32_t points[][2] = {
        {32, 32}, {72, 128}, {250, 180}, {506, 100},
        {760, 100}, {512, 420}, {972, 580},
    };
    const uint8_t *base = NULL;
    uint32_t frame_bytes = 0U;
    uint32_t selected = 0U;
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if ((argc > 2) || ((argc == 2) &&
                       (strcmp(argv[1], "0") != 0) &&
                       (strcmp(argv[1], "1") != 0))) {
        im_shell_printf("Usage: display_pixels [0|1]\r\n");
        return -1;
    }
    if (argc == 2) {
        selected = 1U;
    }
    ret = fb_dpu_memory_get(&base, &frame_bytes);
    if (ret != IM_OK) {
        im_shell_printf("display_pixels: memory failed ret=%d\r\n", (int)ret);
        return -1;
    }
    for (uint32_t frame = 0U; frame < 2U; frame++) {
        const uint32_t *pixels =
            (const uint32_t *)(base + frame_bytes * frame);
        im_shell_printf("fb%u %s\r\n", (unsigned)frame,
                        frame == selected ? "panel-selected-target" :
                                            "other");
        for (uint32_t i = 0U;
             i < sizeof(points) / sizeof(points[0]); i++) {
            const int32_t x = points[i][0];
            const int32_t y = points[i][1];
            const uint32_t value = pixels[(uint32_t)y * 1024U +
                                          (uint32_t)x];
            im_shell_printf("  %4d,%4d = 0x%08x\r\n",
                            (int)x, (int)y, (unsigned)value);
        }
    }
    return 0;
}

static int display_needle_handler(int argc, char *argv[], void *user_ctx)
{
    const uint8_t *base = NULL;
    uint32_t frame_bytes = 0U;
    uint32_t selected = 1U;
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if ((argc > 2) || ((argc == 2) &&
                       (strcmp(argv[1], "0") != 0) &&
                       (strcmp(argv[1], "1") != 0))) {
        im_shell_printf("Usage: display_needle [0|1]\r\n");
        return -1;
    }
    if (argc == 2) {
        selected = (uint32_t)(argv[1][0] - '0');
    }
    ret = fb_dpu_memory_get(&base, &frame_bytes);
    if (ret != IM_OK) {
        im_shell_printf("display_needle: memory failed ret=%d\r\n", (int)ret);
        return -1;
    }

    {
        const uint32_t *frame =
            (const uint32_t *)(base + frame_bytes * selected);
        int32_t min_x = 1024;
        int32_t min_y = 600;
        int32_t max_x = -1;
        int32_t max_y = -1;
        uint32_t samples = 0U;
        int32_t radial_sum_x = 0;
        int32_t radial_sum_y = 0;

        /* Find saturated red pointer pixels inside the dial well only. */
        for (int32_t y = 120; y < 452; y++) {
            for (int32_t x = 335; x < 690; x++) {
                const uint32_t pixel =
                    frame[(uint32_t)y * lv_port_panel_get_bytes_per_line() /
                          sizeof(uint32_t) + (uint32_t)x];
                const int32_t b = (int32_t)(pixel & 0xFFU);
                const int32_t g = (int32_t)((pixel >> 8U) & 0xFFU);
                const int32_t r = (int32_t)((pixel >> 16U) & 0xFFU);

                const int32_t dx = x - 512;
                const int32_t dy = y - 286;
                const int32_t radial2 = dx * dx + dy * dy;

                if ((r >= 170) && (g <= 80) && (b <= 100) &&
                    (r - g >= 120) && (r - b >= 110) &&
                    (radial2 > 110 * 110) && (radial2 < 158 * 158)) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                    samples++;
                    radial_sum_x += dx;
                    radial_sum_y += dy;
                }
            }
        }
        im_shell_printf("NEEDLE fb=%u count=%u bbox=%d,%d..%d,%d center=%d,%d\r\n",
                        (unsigned)selected, (unsigned)samples,
                        (int)min_x, (int)min_y, (int)max_x, (int)max_y,
                        samples ? (int)(radial_sum_x / (int32_t)samples) : 0,
                        samples ? (int)(radial_sum_y / (int32_t)samples) : 0);
    }
    return 0;
}

typedef struct {
    char line[97];
    uint8_t line_len;
    uint8_t pending[3];
    uint8_t pending_len;
} capture_base64_t;

static capture_base64_t s_capture_base64;

static void capture_base64_flush_line(void)
{
    if (s_capture_base64.line_len == 0U) {
        return;
    }
    s_capture_base64.line[s_capture_base64.line_len] = '\0';
    im_shell_printf("%s\r\n", s_capture_base64.line);
    s_capture_base64.line_len = 0U;
}

static void capture_base64_put_char(char value)
{
    s_capture_base64.line[s_capture_base64.line_len++] = value;
    if (s_capture_base64.line_len >= 96U) {
        capture_base64_flush_line();
    }
}

static void capture_base64_put_triplet(const uint8_t *src, uint8_t count)
{
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint32_t value = ((uint32_t)src[0] << 16U) |
        ((count > 1U ? (uint32_t)src[1] : 0U) << 8U) |
        (count > 2U ? (uint32_t)src[2] : 0U);

    capture_base64_put_char(table[(value >> 18U) & 0x3FU]);
    capture_base64_put_char(table[(value >> 12U) & 0x3FU]);
    capture_base64_put_char(count > 1U ? table[(value >> 6U) & 0x3FU] : '=');
    capture_base64_put_char(count > 2U ? table[value & 0x3FU] : '=');
}

static void capture_base64_put_byte(uint8_t value)
{
    s_capture_base64.pending[s_capture_base64.pending_len++] = value;
    if (s_capture_base64.pending_len == 3U) {
        capture_base64_put_triplet(s_capture_base64.pending, 3U);
        s_capture_base64.pending_len = 0U;
    }
}

static void capture_base64_finish(void)
{
    if (s_capture_base64.pending_len != 0U) {
        capture_base64_put_triplet(s_capture_base64.pending,
                                   s_capture_base64.pending_len);
        s_capture_base64.pending_len = 0U;
    }
    capture_base64_flush_line();
}

static int display_capture_handler(int argc, char *argv[], void *user_ctx)
{
    const uint8_t *base = NULL;
    uint32_t frame_bytes = 0U;
    fb_dpu_diag_t dpu;
    uint32_t start_y;
    uint32_t rows;
    char *end = NULL;
    error_code_t ret;

    (void)user_ctx;
    if ((argc != 3) ||
        ((start_y = (uint32_t)strtoul(argv[1], &end, 10)) > 300U) ||
        (end == argv[1]) || (*end != '\0') ||
        ((rows = (uint32_t)strtoul(argv[2], &end, 10)) == 0U) ||
        (end == argv[2]) || (*end != '\0') ||
        (rows > 10U) || ((start_y + rows) > 300U)) {
        im_shell_printf("Usage: display_capture <y0(0..299)> <rows(1..10)>\r\n");
        return -1;
    }
    ret = fb_dpu_memory_get(&base, &frame_bytes);
    if ((ret != IM_OK) || (base == NULL) || (frame_bytes == 0U)) {
        im_shell_printf("display_capture: framebuffer unavailable ret=%d\r\n",
                        (int)ret);
        return -1;
    }
    ret = fb_dpu_diag_get(&dpu);
    if ((ret != IM_OK) || (dpu.committed_frame > 1U)) {
        im_shell_printf("display_capture: DPU state unavailable ret=%d\r\n",
                        (int)ret);
        return -1;
    }

    memset(&s_capture_base64, 0, sizeof(s_capture_base64));
    lv_port_lvgl_mutex_lock();
    im_shell_printf("CAP_BEGIN %u %u %u 512 300 RGB888\r\n",
                    (unsigned)dpu.committed_frame, (unsigned)start_y,
                    (unsigned)rows);

    {
        const uint32_t *frame = (const uint32_t *)
            (base + frame_bytes * dpu.committed_frame);
        const uint32_t stride_pixels =
            lv_port_panel_get_bytes_per_line() / sizeof(uint32_t);
        const uint32_t screen_width = lv_port_panel_get_width();

        for (uint32_t y = start_y; y < start_y + rows; y++) {
            const uint32_t source_y = (y * 600U) / 300U;
            const uint32_t *row = frame + source_y * stride_pixels;

            for (uint32_t x = 0U; x < 512U; x++) {
                const uint32_t source_x =
                    (x * screen_width) / 512U;
                const uint32_t rgb = row[source_x];
                const uint8_t r = (uint8_t)((rgb >> 16U) & 0xFFU);
                const uint8_t g = (uint8_t)((rgb >> 8U) & 0xFFU);
                const uint8_t b = (uint8_t)(rgb & 0xFFU);
                capture_base64_put_byte(r);
                capture_base64_put_byte(g);
                capture_base64_put_byte(b);
            }
        }
    }
    capture_base64_finish();
    lv_port_lvgl_mutex_unlock();
    im_shell_printf("CAP_END %u %u\r\n",
                    (unsigned)start_y, (unsigned)rows);
    return 0;
}

static int display_capture_rect_command(uint32_t x0, uint32_t y0,
                                        uint32_t width, uint32_t height)
{
    const uint8_t *base = NULL;
    uint32_t frame_bytes = 0U;
    fb_dpu_diag_t dpu;
    error_code_t ret;

    if ((x0 > 1023U) || (y0 > 599U) ||
        (width == 0U) || (height == 0U) ||
        ((x0 + width) > 1024U) || ((y0 + height) > 600U) ||
        (width > 256U) || (height > 128U)) {
        im_shell_printf("Usage: display_capture_rect <x> <y> <w<=256> <h<=128>\r\n");
        return -1;
    }
    ret = fb_dpu_memory_get(&base, &frame_bytes);
    if ((ret != IM_OK) || (base == NULL) || (frame_bytes == 0U)) {
        im_shell_printf("display_capture_rect: framebuffer unavailable ret=%d\r\n",
                        (int)ret);
        return -1;
    }
    ret = fb_dpu_diag_get(&dpu);
    if ((ret != IM_OK) || (dpu.committed_frame > 1U)) {
        im_shell_printf("display_capture_rect: DPU state unavailable ret=%d\r\n",
                        (int)ret);
        return -1;
    }

    memset(&s_capture_base64, 0, sizeof(s_capture_base64));
    lv_port_lvgl_mutex_lock();
    im_shell_printf("RCAP_BEGIN %u %u %u %u %u RGB888\r\n",
                    (unsigned)dpu.committed_frame, (unsigned)x0,
                    (unsigned)y0, (unsigned)width, (unsigned)height);
    {
        const uint32_t *frame = (const uint32_t *)
            (base + frame_bytes * dpu.committed_frame);
        const uint32_t stride_pixels =
            lv_port_panel_get_bytes_per_line() / sizeof(uint32_t);

        for (uint32_t y = 0U; y < height; y++) {
            const uint32_t *row = frame + (y0 + y) * stride_pixels + x0;

            for (uint32_t x = 0U; x < width; x++) {
                const uint32_t rgb = row[x];
                capture_base64_put_byte((uint8_t)((rgb >> 16U) & 0xFFU));
                capture_base64_put_byte((uint8_t)((rgb >> 8U) & 0xFFU));
                capture_base64_put_byte((uint8_t)(rgb & 0xFFU));
            }
        }
    }
    capture_base64_finish();
    lv_port_lvgl_mutex_unlock();
    im_shell_printf("RCAP_END %u %u %u %u\r\n", (unsigned)x0,
                    (unsigned)y0, (unsigned)width, (unsigned)height);
    return 0;
}

static int display_capture_rect_handler(int argc, char *argv[], void *user_ctx)
{
    unsigned long values[4];
    char *end = NULL;

    (void)user_ctx;
    if (argc != 5) {
        im_shell_printf("Usage: display_capture_rect <x> <y> <w<=256> <h<=128>\r\n");
        return -1;
    }
    for (size_t i = 0U; i < 4U; i++) {
        values[i] = strtoul(argv[i + 1U], &end, 10);
        if ((end == argv[i + 1U]) || (*end != '\0') ||
            (values[i] > UINT32_MAX)) {
            im_shell_printf("Usage: display_capture_rect <x> <y> <w<=256> <h<=128>\r\n");
            return -1;
        }
    }
    return display_capture_rect_command(
        (uint32_t)values[0], (uint32_t)values[1],
        (uint32_t)values[2], (uint32_t)values[3]);
}

static int display_capture_media_handler(int argc, char *argv[],
                                          void *user_ctx)
{
    static const uint32_t media_x = 684U;
    static const uint32_t media_y = 96U;
    static const uint32_t media_w = 340U;
    static const uint32_t media_h = 224U;
    static const uint32_t tile_w = 64U;
    static const uint32_t tile_h = 16U;
    const uint32_t columns = (media_w + tile_w - 1U) / tile_w;
    const uint32_t rows = (media_h + tile_h - 1U) / tile_h;
    uint32_t tile_index;
    uint32_t tile_x;
    uint32_t tile_y;
    uint32_t tile_width;
    char *end = NULL;

    (void)user_ctx;
    if (argc != 2) {
        im_shell_printf("Usage: display_capture_media <tile-index>\r\n");
        return -1;
    }
    tile_index = (uint32_t)strtoul(argv[1], &end, 10);
    if ((end == argv[1]) || (*end != '\0') ||
        (tile_index >= columns * rows)) {
        im_shell_printf("display_capture_media: tile must be 0..%lu\r\n",
                        (unsigned long)(columns * rows - 1U));
        return -1;
    }
    tile_x = media_x + (tile_index % columns) * tile_w;
    tile_y = media_y + (tile_index / columns) * tile_h;
    tile_width = ((tile_index % columns) == (columns - 1U)) ?
        media_w - (columns - 1U) * tile_w : tile_w;
    im_shell_printf("MEDIA_BEGIN %lu %lu %lu %lu %lu %lu\r\n",
                    (unsigned long)media_x, (unsigned long)media_y,
                    (unsigned long)media_w, (unsigned long)media_h,
                    (unsigned long)tile_w, (unsigned long)tile_h);
    im_shell_printf("MEDIA_TILE %lu %lu %lu %lu %lu\r\n",
                    (unsigned long)tile_index, (unsigned long)tile_x,
                    (unsigned long)tile_y, (unsigned long)tile_width,
                    (unsigned long)tile_h);
    {
        const int ret = display_capture_rect_command(
            tile_x, tile_y, tile_width, tile_h);

        if (ret != 0) {
            return ret;
        }
    }
    im_shell_printf("MEDIA_END\r\n");
    return 0;
}

static int display_shot_handler(int argc, char *argv[], void *user_ctx)
{
    static const char hex[] = "0123456789abcdef";
    const uint8_t *base = NULL;
    uint32_t frame_bytes = 0U;
    uint32_t selected = 0U;
    uint32_t width;
    uint32_t height;
    uint32_t x_step;
    uint32_t y_step;
    char row[65];
    error_code_t ret;

    (void)argv;
    (void)user_ctx;
    if ((argc > 2) || ((argc == 2) &&
                       (strcmp(argv[1], "0") != 0) &&
                       (strcmp(argv[1], "1") != 0))) {
        im_shell_printf("Usage: display_shot [0|1]\r\n");
        return -1;
    }
    if (argc == 2) {
        selected = (uint32_t)(argv[1][0] - '0');
    }
    ret = fb_dpu_memory_get(&base, &frame_bytes);
    if (ret != IM_OK) {
        im_shell_printf("display_shot: memory failed ret=%d\r\n", (int)ret);
        return -1;
    }
    width = lv_port_panel_get_width();
    height = lv_port_panel_get_height();
    if ((width == 0U) || (height == 0U)) {
        im_shell_printf("display_shot: no panel\r\n");
        return -1;
    }

    x_step = (width + 63U) / 64U;
    y_step = (height + 23U) / 24U;
    im_shell_printf("SHOT %u %u %u %u\r\n",
                    (unsigned)selected, (unsigned)width,
                    (unsigned)height, (unsigned)x_step);
    for (uint32_t row_index = 0U; row_index < 24U; row_index++) {
        const uint32_t sy = row_index * y_step;
        row[0] = '\0';
        for (uint32_t col = 0U; col < 64U; col++) {
            const uint32_t sx = col * x_step;
            const uint32_t *frame =
                (const uint32_t *)(base + frame_bytes * selected);
            const uint32_t argb = frame[(sy < height ? sy : height - 1U) *
                                        lv_port_panel_get_bytes_per_line() /
                                        sizeof(uint32_t) +
                                        (sx < width ? sx : width - 1U)];
            const uint32_t rgb =
                ((argb >> 16U) & 0xFFU) * 3U +
                ((argb >> 8U) & 0xFFU) * 6U +
                (argb & 0xFFU);
            const uint32_t glyph =
                rgb > 560U ? 3U :
                rgb > 240U ? 2U :
                rgb > 60U ? 1U : 0U;
            row[col] = hex[glyph];
        }
        row[64] = '\0';
        im_shell_printf("%02u %s\r\n", (unsigned)row_index, row);
    }
    return 0;
}

static const im_shell_command_t s_display_recover_command = {
    .name = "display_recover",
    .usage = "display_recover",
    .help = "recover I2D after a timeout or transfer fault",
    .handler = display_recover_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_display_pixel_command = {
    .name = "display_pixels",
    .usage = "display_pixels [0|1]",
    .help = "sample ARGB pixels from both DPU framebuffers",
    .handler = display_pixel_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_display_needle_command = {
    .name = "display_needle",
    .usage = "display_needle [0|1]",
    .help = "locate saturated red pointer pixels in the selected framebuffer",
    .handler = display_needle_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_display_capture_command = {
    .name = "display_capture",
    .usage = "display_capture <y0> <rows 1..10>",
    .help = "stream a lossless 512x300 RGB888 snapshot of the active DPU frame",
    .handler = display_capture_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_display_capture_rect_command = {
    .name = "display_capture_rect",
    .usage = "display_capture_rect <x> <y> <w<=256> <h<=128>",
    .help = "stream an arbitrary lossless RGB888 framebuffer rectangle",
    .handler = display_capture_rect_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_display_capture_media_command = {
    .name = "display_capture_media",
    .usage = "display_capture_media",
    .help = "stream the complete 340x224 lossless media-region snapshot",
    .handler = display_capture_media_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_display_shot_command = {
    .name = "display_shot",
    .usage = "display_shot [0|1]",
    .help = "print a 64x24 luminance map of one DPU framebuffer",
    .handler = display_shot_handler,
    .user_ctx = NULL,
};

static int warning_effect_handler(int argc, char *argv[], void *user_ctx)
{
    (void)user_ctx;
    if ((argc != 2) ||
        ((strcmp(argv[1], "highbeam") != 0) &&
         (strcmp(argv[1], "abs_tc") != 0))) {
        im_shell_printf("Usage: warning_effect <highbeam|abs_tc>\r\n");
        return -1;
    }
    lv_port_lvgl_mutex_lock();
    if (strcmp(argv[1], "highbeam") == 0) {
        ldash_warning_effect_highbeam();
    } else {
        ldash_warning_effect_abs_tc();
    }
    lv_port_lvgl_mutex_unlock();
    im_shell_printf("warning_effect: %s triggered\r\n", argv[1]);
    return 0;
}

static const im_shell_command_t s_warning_effect_command = {
    .name = "warning_effect",
    .usage = "warning_effect <highbeam|abs_tc>",
    .help = "trigger highbeam or ABS/TC warning animation",
    .handler = warning_effect_handler,
    .user_ctx = NULL,
};

#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
static int bluetooth_recover_handler(int argc, char *argv[], void *user_ctx)
{
    (void)argv;
    (void)user_ctx;
    if (argc != 1) {
        im_shell_printf("Usage: bt_recover\r\n");
        return -1;
    }
    {
        const error_code_t ret = dashboard_bt_media_service_request_recovery();

        if (ret == IM_OK) {
            im_shell_printf("bt_recover: recovery requested\r\n");
        } else {
            im_shell_printf("bt_recover: recovery request failed ret=%d\r\n",
                            (int)ret);
        }
        return (ret == IM_OK) ? 0 : -1;
    }
}

static const im_shell_command_t s_bluetooth_recover_command = {
    .name = "bt_recover",
    .usage = "bt_recover",
    .help = "forget the remembered Classic peer and reopen pairing",
    .handler = bluetooth_recover_handler,
    .user_ctx = NULL,
};

static int bluetooth_media_handler(int argc, char *argv[], void *user_ctx)
{
    static char text[1536];

    (void)argv;
    (void)user_ctx;
    if (argc != 1) {
        im_shell_printf("Usage: bt_media\r\n");
        return -1;
    }
    dashboard_bt_media_service_diag(text, sizeof(text));
    im_shell_printf("%s\r\n", text);
    return 0;
}

static int bluetooth_test_control_handler(int argc, char *argv[], void *user_ctx)
{
    error_code_t ret = IM_ERR_INVALID_PARAM;

    (void)user_ctx;
    if (argc != 2) {
        im_shell_printf("Usage: bt_control <prev|toggle|next>\r\n");
        return -1;
    }
    if (strcmp(argv[1], "prev") == 0) {
        ret = dashboard_bt_media_service_previous();
    } else if (strcmp(argv[1], "toggle") == 0) {
        ret = dashboard_bt_media_service_toggle_play_pause();
    } else if (strcmp(argv[1], "next") == 0) {
        ret = dashboard_bt_media_service_next();
    }
    im_shell_printf("bt_control: %s ret=%d\r\n", argv[1], (int)ret);
    return ret == IM_OK ? 0 : -1;
}

static int bluetooth_log_handler(int argc, char *argv[], void *user_ctx)
{
    bool quiet;

    (void)user_ctx;
    if (argc != 2 ||
        (strcmp(argv[1], "quiet") != 0 && strcmp(argv[1], "normal") != 0)) {
        im_shell_printf("Usage: bt_log <quiet|normal>\r\n");
        return -1;
    }
    quiet = strcmp(argv[1], "quiet") == 0;
    dashboard_bt_media_service_quiet(quiet);
    im_shell_printf("bt_log: %s\r\n", quiet ? "warnings only" : "info enabled");
    return 0;
}

static const im_shell_command_t s_bluetooth_log_command = {
    .name = "bt_log",
    .usage = "bt_log <quiet|normal>",
    .help = "reduce UART noise while preserving warnings and errors",
    .handler = bluetooth_log_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_bluetooth_test_control_command = {
    .name = "bt_control",
    .usage = "bt_control <prev|toggle|next>",
    .help = "send an AVRCP transport command for headless acceptance",
    .handler = bluetooth_test_control_handler,
    .user_ctx = NULL,
};

static const im_shell_command_t s_bluetooth_media_command = {
    .name = "bt_media",
    .usage = "bt_media",
    .help = "show AVRCP, PCM stream and metadata diagnostics",
    .handler = bluetooth_media_handler,
    .user_ctx = NULL,
};
#endif

error_code_t im_shell_custom_commands_register(void)
{
    error_code_t ret = im_shell_register_command(&s_display_diag_command);

    if (ret != IM_OK) {
        return ret;
    }
#if G32S105_SD_RESOURCE_STORAGE
    ret = im_shell_register_command(&s_sd_card_command);
    if (ret != IM_OK) {
        return ret;
    }
#endif
    ret = im_shell_register_command(&s_display_recover_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_audio_diag_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_display_pixel_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_display_needle_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_display_capture_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_display_capture_rect_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_display_capture_media_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_display_shot_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_warning_effect_command);
    if (ret != IM_OK) {
        return ret;
    }
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
    ret = im_shell_register_command(&s_bluetooth_recover_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_bluetooth_media_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_bluetooth_test_control_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_bluetooth_log_command);
    if (ret != IM_OK) {
        return ret;
    }
#endif
    return IM_OK;
}
