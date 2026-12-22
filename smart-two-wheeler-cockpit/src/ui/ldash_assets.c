#include "ldash_assets.h"

#include <string.h>

#include "dashboard_data_paths.h"
#include "dfs_posix.h"
#include "im_log.h"

#define LDASH_IMAGE_HEADER_SIZE 12U

static const char * const s_image_paths[LDASH_IMAGE_COUNT] = {
    [LDASH_IMAGE_THEME_BG] = "RAS/theme-default/background.bin",
    [LDASH_IMAGE_NEEDLE] = "RAS/theme-default/needle.bin",
    [LDASH_IMAGE_GLOW_LEFT] = "RAS/media/images/glow_left.bin",
    [LDASH_IMAGE_GLOW_RIGHT] = "RAS/media/images/glow_right.bin",
    [LDASH_IMAGE_HIGHBEAM] = "RAS/media/images/warning_highbeam.bin",
    [LDASH_IMAGE_ABS] = "RAS/media/images/warning_abs.bin",
    [LDASH_IMAGE_TC] = "RAS/media/images/warning_tc.bin",
    [LDASH_IMAGE_CHRISTMAS_LOWBEAM] =
        "RAS/media/images/christmas_lowbeam.bin",
    [LDASH_IMAGE_CHRISTMAS_FRONT_FOG] =
        "RAS/media/images/christmas_front_fog.bin",
    [LDASH_IMAGE_CHRISTMAS_REAR_FOG] =
        "RAS/media/images/christmas_rear_fog.bin",
    [LDASH_IMAGE_CHRISTMAS_ENGINE] =
        "RAS/media/images/christmas_engine.bin",
    [LDASH_IMAGE_CHRISTMAS_MOTORCYCLE] =
        "RAS/media/images/christmas_motorcycle.bin",
    [LDASH_IMAGE_CHRISTMAS_BLUETOOTH] =
        "RAS/media/images/christmas_bluetooth.bin",
    [LDASH_IMAGE_CHRISTMAS_BATTERY] =
        "RAS/media/images/christmas_battery.bin",
    [LDASH_IMAGE_MEDIA_PREVIOUS] =
        "RAS/media/images/media_previous_28.bin",
    [LDASH_IMAGE_MEDIA_PLAY] = "RAS/media/images/media_play_28.bin",
    [LDASH_IMAGE_MEDIA_PAUSE] = "RAS/media/images/media_pause_28.bin",
    [LDASH_IMAGE_MEDIA_NEXT] = "RAS/media/images/media_next_28.bin",
    [LDASH_IMAGE_MEDIA_COVER] =
        "RAS/media/images/media_cover_placeholder.bin",
    [LDASH_IMAGE_TEMP_DIGIT_0] = "RAS/media/images/temp_digit_0.bin",
    [LDASH_IMAGE_TEMP_DIGIT_1] = "RAS/media/images/temp_digit_1.bin",
    [LDASH_IMAGE_TEMP_DIGIT_2] = "RAS/media/images/temp_digit_2.bin",
    [LDASH_IMAGE_TEMP_DIGIT_3] = "RAS/media/images/temp_digit_3.bin",
    [LDASH_IMAGE_TEMP_DIGIT_4] = "RAS/media/images/temp_digit_4.bin",
    [LDASH_IMAGE_TEMP_DIGIT_5] = "RAS/media/images/temp_digit_5.bin",
    [LDASH_IMAGE_TEMP_DIGIT_6] = "RAS/media/images/temp_digit_6.bin",
    [LDASH_IMAGE_TEMP_DIGIT_7] = "RAS/media/images/temp_digit_7.bin",
    [LDASH_IMAGE_TEMP_DIGIT_8] = "RAS/media/images/temp_digit_8.bin",
    [LDASH_IMAGE_TEMP_DIGIT_9] = "RAS/media/images/temp_digit_9.bin",
};

static uint32_t s_preloaded_image_count;

static lv_font_t *load_font(const char *relative)
{
    char path[96];
    lv_font_t *font;

    /* LVGL file sources require a registered drive letter. The project's
     * POSIX bridge maps R:/... to /fs/RAS/... through SDK DFS. */
    (void)lv_snprintf(path, sizeof(path), "R:/media/fonts/%s", relative);
    font = lv_binfont_create(path);
    if (font == NULL) {
        IM_LOGE("Assets: font load failed %s", path);
    }
    return font;
}

static bool load_image(ldash_loaded_image_t *image, const char *relative)
{
    char path[DFS_PATH_MAX];
    struct stat status;
    uint8_t *storage;
    int fd;
    size_t done = 0U;
    size_t total;

    if (!dashboard_fs_build_path(path, sizeof(path), relative) ||
        (stat(path, &status) != 0) || !S_ISREG(status.st_mode) ||
        (status.st_size < (off_t)LDASH_IMAGE_HEADER_SIZE)) {
        IM_LOGE("Assets: required image missing or invalid: /fs/%s", relative);
        return false;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        IM_LOGE("Assets: open failed: %s", path);
        return false;
    }
    total = (size_t)status.st_size;
    storage = lv_malloc(total);
    if (storage == NULL) {
        IM_LOGE("Assets: out of memory for %s (%lu bytes)",
                path, (unsigned long)total);
        close(fd);
        return false;
    }
    while (done < total) {
        const ssize_t read_size = read(fd, storage + done, total - done);

        if (read_size <= 0) {
            IM_LOGE("Assets: short read %s at %lu/%lu",
                    path, (unsigned long)done, (unsigned long)total);
            close(fd);
            lv_free(storage);
            return false;
        }
        done += (size_t)read_size;
    }
    (void)close(fd);

    memcpy(&image->descriptor.header, storage, LDASH_IMAGE_HEADER_SIZE);
    if ((image->descriptor.header.magic != LV_IMAGE_HEADER_MAGIC) ||
        (image->descriptor.header.cf != LV_COLOR_FORMAT_A8 &&
         image->descriptor.header.cf != LV_COLOR_FORMAT_ARGB8888) ||
        (image->descriptor.header.w == 0U) ||
        (image->descriptor.header.h == 0U) ||
        ((image->descriptor.header.cf == LV_COLOR_FORMAT_A8) &&
         (image->descriptor.header.stride != image->descriptor.header.w)) ||
        ((image->descriptor.header.cf == LV_COLOR_FORMAT_ARGB8888) &&
         (image->descriptor.header.stride !=
          (image->descriptor.header.w * 4U))) ||
        (((size_t)image->descriptor.header.stride *
          image->descriptor.header.h) !=
         (total - LDASH_IMAGE_HEADER_SIZE))) {
        IM_LOGE("Assets: invalid LVGL image: %s", path);
        lv_free(storage);
        return false;
    }
    image->descriptor.data = storage + LDASH_IMAGE_HEADER_SIZE;
    image->descriptor.data_size =
        (uint32_t)(total - LDASH_IMAGE_HEADER_SIZE);
    image->descriptor.header.flags = 0;
    image->storage = storage;
    return true;
}

bool ldash_assets_load(ldash_asset_fonts_t *assets)
{
    uint32_t i;
    uint32_t loaded_images = 0U;
    uint32_t loaded_bytes = 0U;

    if (assets == NULL) {
        return false;
    }
    if (assets->loaded) {
        return true;
    }
    if (!dashboard_fs_path_valid()) {
        IM_LOGE("Assets: /fs is unavailable");
        return false;
    }
    for (i = 0U; i < (uint32_t)LDASH_IMAGE_COUNT; i++) {
        if (!load_image(&assets->images[i], s_image_paths[i])) {
            ldash_assets_unload(assets);
            return false;
        }
        /* Validate known payload sizes so malformed files fail at startup. */
        if ((assets->images[i].descriptor.header.w == 0U) ||
            (assets->images[i].descriptor.header.h == 0U)) {
            ldash_assets_unload(assets);
            return false;
        }
        loaded_images++;
        loaded_bytes += assets->images[i].descriptor.data_size + 12U;
    }
    assets->time = load_font("hack_34.bin");
    assets->value = load_font("hack_34.bin");
    assets->speed = load_font("hack_72.bin");
    assets->tire = load_font("hack_17.bin");
    assets->media_ui_12 = load_font("media_ui_12.bin");
    assets->media_ui_14 = load_font("media_ui_14.bin");
    assets->media_ui_20 = load_font("media_ui_20.bin");
    assets->media_text_cjk = load_font("media_font_14.bin");
    assets->media_cover = load_font("media_font_20.bin");
    if ((assets->time == NULL) || (assets->value == NULL) ||
        (assets->speed == NULL) || (assets->tire == NULL) ||
        (assets->media_ui_12 == NULL) || (assets->media_ui_14 == NULL) ||
        (assets->media_ui_20 == NULL) ||
        (assets->media_text_cjk == NULL)) {
        ldash_assets_unload(assets);
        return false;
    }
    assets->media_title = *assets->media_ui_20;
    assets->media_title.fallback = assets->media_cover;
    if (assets->media_cover != NULL) {
        assets->media_cover->fallback = assets->media_text_cjk;
    }
    assets->media_text = *assets->media_ui_14;
    assets->media_text.fallback = assets->media_text_cjk;
    assets->loaded = true;
    s_preloaded_image_count = (uint32_t)LDASH_IMAGE_COUNT;
    IM_LOGI("Assets: %lu images (%lu bytes) loaded from /fs into RAM; "
            "fonts loaded",
            (unsigned long)loaded_images, (unsigned long)loaded_bytes);
    return true;
}

void ldash_assets_unload(ldash_asset_fonts_t *assets)
{
    uint32_t i;

    if (assets == NULL) {
        return;
    }
    s_preloaded_image_count = 0U;
    lv_binfont_destroy(assets->time);
    lv_binfont_destroy(assets->value);
    lv_binfont_destroy(assets->speed);
    lv_binfont_destroy(assets->tire);
    lv_binfont_destroy(assets->media_cover);
    lv_binfont_destroy(assets->media_ui_12);
    lv_binfont_destroy(assets->media_ui_14);
    lv_binfont_destroy(assets->media_ui_20);
    lv_binfont_destroy(assets->media_text_cjk);
    for (i = 0U; i < (uint32_t)LDASH_IMAGE_COUNT; i++) {
        lv_free(assets->images[i].storage);
    }
    memset(assets, 0, sizeof(*assets));
}

uint32_t ldash_assets_preloaded_image_count(void)
{
    return s_preloaded_image_count;
}

const lv_image_dsc_t *ldash_assets_image(const ldash_asset_fonts_t *assets,
                                         ldash_image_id_t id)
{
    if ((assets == NULL) || ((unsigned)id >= (unsigned)LDASH_IMAGE_COUNT)) {
        return NULL;
    }
    return &assets->images[id].descriptor;
}
