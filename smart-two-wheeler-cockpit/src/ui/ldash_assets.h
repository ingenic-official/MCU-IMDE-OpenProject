#ifndef LDASH_ASSETS_H
#define LDASH_ASSETS_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef enum {
    LDASH_IMAGE_THEME_BG = 0,
    LDASH_IMAGE_NEEDLE,
    LDASH_IMAGE_GLOW_LEFT,
    LDASH_IMAGE_GLOW_RIGHT,
    LDASH_IMAGE_HIGHBEAM,
    LDASH_IMAGE_ABS,
    LDASH_IMAGE_TC,
    LDASH_IMAGE_CHRISTMAS_LOWBEAM,
    LDASH_IMAGE_CHRISTMAS_FRONT_FOG,
    LDASH_IMAGE_CHRISTMAS_REAR_FOG,
    LDASH_IMAGE_CHRISTMAS_ENGINE,
    LDASH_IMAGE_CHRISTMAS_MOTORCYCLE,
    LDASH_IMAGE_CHRISTMAS_BLUETOOTH,
    LDASH_IMAGE_CHRISTMAS_BATTERY,
    LDASH_IMAGE_MEDIA_PREVIOUS,
    LDASH_IMAGE_MEDIA_PLAY,
    LDASH_IMAGE_MEDIA_PAUSE,
    LDASH_IMAGE_MEDIA_NEXT,
    LDASH_IMAGE_MEDIA_COVER,
    LDASH_IMAGE_TEMP_DIGIT_0,
    LDASH_IMAGE_TEMP_DIGIT_1,
    LDASH_IMAGE_TEMP_DIGIT_2,
    LDASH_IMAGE_TEMP_DIGIT_3,
    LDASH_IMAGE_TEMP_DIGIT_4,
    LDASH_IMAGE_TEMP_DIGIT_5,
    LDASH_IMAGE_TEMP_DIGIT_6,
    LDASH_IMAGE_TEMP_DIGIT_7,
    LDASH_IMAGE_TEMP_DIGIT_8,
    LDASH_IMAGE_TEMP_DIGIT_9,
    LDASH_IMAGE_COUNT,
} ldash_image_id_t;

typedef struct {
    lv_image_dsc_t descriptor;
    uint8_t *storage;
} ldash_loaded_image_t;

typedef struct {
    bool loaded;
    ldash_loaded_image_t images[LDASH_IMAGE_COUNT];
    lv_font_t *time;
    lv_font_t *value;
    lv_font_t *speed;
    lv_font_t *tire;
    lv_font_t *media_cover;
    lv_font_t *media_ui_12;
    lv_font_t *media_ui_14;
    lv_font_t *media_ui_20;
    lv_font_t *media_text_cjk;
    lv_font_t media_title;
    lv_font_t media_text;
} ldash_asset_fonts_t;

bool ldash_assets_load(ldash_asset_fonts_t *assets);
void ldash_assets_unload(ldash_asset_fonts_t *assets);
const lv_image_dsc_t *ldash_assets_image(const ldash_asset_fonts_t *assets,
                                         ldash_image_id_t id);
uint32_t ldash_assets_preloaded_image_count(void);

#endif /* LDASH_ASSETS_H */
