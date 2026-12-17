/**
 * @file dashboard_theme_sd.c
 * @brief Cached, optional LVGL 9 theme images from the dashboard microSD card.
 */
#include "lvgl.h"
#include "ldash_internal.h"
#include "dashboard_sd.h"
#include "dashboard_fs_sd.h"
#include "im_log.h"
#include "os/thread.h"

#include <stdint.h>
#include <string.h>

#include "lv_port_lvgl_mutex.h"

#define DASHBOARD_THEME_SD_STACK    (8U * 1024U)
#define DASHBOARD_THEME_BG_PATH     "S:/RAS/theme-default/background.bin"
#define DASHBOARD_THEME_NEEDLE_PATH "S:/RAS/theme-default/needle.bin"
#define DASHBOARD_THEME_MANIFEST_PATH "S:/RAS/theme-default/manifest.txt"
#define DASHBOARD_THEME_MIN_FORMAT  2U
#define DASHBOARD_THEME_BG_SIZE     2457612U
#define DASHBOARD_THEME_NEEDLE_SIZE 39212U
#define DASHBOARD_THEME_NEEDLE_LEGACY_SIZE 51596U

typedef struct {
    lv_image_dsc_t descriptor;
    void *storage;
} cached_image_t;

static thread_ptr_t s_theme_thread;
static volatile bool s_theme_published;
static cached_image_t s_sd_background;
static cached_image_t s_sd_needle;

static bool theme_manifest_supported(void)
{
    lv_fs_file_t file;
    char buffer[512];
    uint32_t br = 0U;
    uint32_t format = 0U;

    if (lv_fs_open(&file, DASHBOARD_THEME_MANIFEST_PATH,
                   LV_FS_MODE_RD) != LV_FS_RES_OK) {
        return false;
    }
    if ((lv_fs_read(&file, buffer, sizeof(buffer) - 1U, &br) !=
         LV_FS_RES_OK) || (br == 0U)) {
        (void)lv_fs_close(&file);
        return false;
    }
    (void)lv_fs_close(&file);
    buffer[br] = '\0';
    {
        const char *cursor = strstr(buffer, "format=");
        if (cursor == NULL) {
            return false;
        }
        cursor += sizeof("format=") - 1U;
        while ((*cursor >= '0') && (*cursor <= '9')) {
            format = format * 10U + (uint32_t)(*cursor - '0');
            cursor++;
        }
    }
    if (format < DASHBOARD_THEME_MIN_FORMAT) {
        IM_LOGW("SD theme: legacy format=%u ignored (requires %u)",
                (unsigned)format, (unsigned)DASHBOARD_THEME_MIN_FORMAT);
        return false;
    }
    return true;
}

static bool theme_image_load(cached_image_t *image, const char *path,
                             uint32_t expected_size, uint16_t width,
                             uint16_t height, bool allow_legacy_needle)
{
    lv_fs_file_t file;
    lv_image_header_t header;
    uint32_t br;
    uint32_t remaining;
    uint8_t *cursor;
    void *storage;

    if (lv_fs_open(&file, path, LV_FS_MODE_RD) != LV_FS_RES_OK) {
        IM_LOGW("SD theme: open failed %s", path);
        return false;
    }
    if ((lv_fs_read(&file, &header, sizeof(header), &br) !=
         LV_FS_RES_OK) || (br != sizeof(header)) ||
        (header.magic != LV_IMAGE_HEADER_MAGIC) ||
        (header.cf != LV_COLOR_FORMAT_ARGB8888)) {
        IM_LOGW("SD theme: invalid header %s", path);
        (void)lv_fs_close(&file);
        return false;
    }
    if (allow_legacy_needle &&
        (header.w == 62U) && (header.h == 208U)) {
        expected_size = DASHBOARD_THEME_NEEDLE_LEGACY_SIZE;
    } else if ((header.w != width) || (header.h != height)) {
        IM_LOGW("SD theme: unexpected geometry %s", path);
        (void)lv_fs_close(&file);
        return false;
    }
    storage = lv_malloc(expected_size);
    if (storage == NULL) {
        IM_LOGW("SD theme: no memory for %s", path);
        (void)lv_fs_close(&file);
        return false;
    }
    if (lv_fs_seek(&file, 0U, LV_FS_SEEK_SET) != LV_FS_RES_OK) {
        lv_free(storage);
        (void)lv_fs_close(&file);
        return false;
    }
    cursor = storage;
    remaining = expected_size;
    while (remaining != 0U) {
        if ((lv_fs_read(&file, cursor, remaining, &br) != LV_FS_RES_OK) ||
            (br == 0U) || (br > remaining)) {
            IM_LOGW("SD theme: short read %s", path);
            lv_free(storage);
            (void)lv_fs_close(&file);
            return false;
        }
        cursor += br;
        remaining -= br;
    }
    (void)lv_fs_close(&file);
    memcpy(&header, storage, sizeof(header));
    image->storage = storage;
    image->descriptor.header = header;
    image->descriptor.data_size = expected_size;
    image->descriptor.data = (const uint8_t *)storage + sizeof(header);
    image->descriptor.reserved = NULL;
    image->descriptor.reserved_2 = NULL;
    return true;
}

static void theme_publish(void)
{
    lv_port_lvgl_mutex_lock();
    if (ldash_set_theme_images(&s_sd_background.descriptor,
                               &s_sd_needle.descriptor)) {
        s_theme_published = true;
        IM_LOGI("SD theme: background and needle switched");
    } else {
        IM_LOGW("SD theme: active UI is not ready");
    }
    lv_port_lvgl_mutex_unlock();
}

static void dashboard_theme_sd_task(void *argument)
{
    (void)argument;
    while (!dashboard_sd_is_ready()) {
        os_msleep(250U);
    }
    while (!dashboard_sd_fs_drive_is_ready()) {
        os_msleep(50U);
    }
    if (!theme_manifest_supported()) {
        IM_LOGW("SD theme: manifest is missing or incompatible; using firmware asset");
        return;
    }
    if (!theme_image_load(&s_sd_background, DASHBOARD_THEME_BG_PATH,
                          DASHBOARD_THEME_BG_SIZE, 1024U, 600U, false)) {
        return;
    }
    if (!theme_image_load(&s_sd_needle, DASHBOARD_THEME_NEEDLE_PATH,
                          DASHBOARD_THEME_NEEDLE_SIZE, 50U, 196U, true)) {
        lv_free(s_sd_background.storage);
        s_sd_background.storage = NULL;
        return;
    }
    for (;;) {
        theme_publish();
        if (s_theme_published) {
            break;
        }
        os_msleep(100U);
    }
}

void dashboard_theme_sd_start(void)
{
    if (s_theme_thread != NULL) {
        return;
    }
    s_theme_thread = os_thread_create("dashboard-theme-sd",
                                      DASHBOARD_THEME_SD_STACK,
                                      dashboard_theme_sd_task, NULL);
    if (s_theme_thread != NULL) {
        os_thread_set_priority(s_theme_thread, OS_priority_low);
    }
}
