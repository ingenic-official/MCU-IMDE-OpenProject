#ifndef LDASH_INTERNAL_H
#define LDASH_INTERNAL_H

#include "ldash_layout.h"

extern const lv_font_t hack_17;
extern const lv_font_t hack_34;
extern const lv_font_t hack_72;
extern const lv_font_t media_font_14;
extern const lv_font_t media_font_20;
extern const lv_font_t media_ui_12;
extern const lv_font_t media_ui_14;
extern const lv_font_t media_ui_20;
extern const lv_image_dsc_t media_icon_play_28_a8;
extern const lv_image_dsc_t media_icon_pause_28_a8;
extern const lv_image_dsc_t media_icon_previous_28_a8;
extern const lv_image_dsc_t media_icon_next_28_a8;
extern const lv_image_dsc_t media_cover_placeholder_a8;
extern const uint8_t media_spectrum_a8[24][4];
extern const lv_image_dsc_t dashboard_bg_1024x600;
extern const lv_image_dsc_t ldash_glow_left_a8;
extern const lv_image_dsc_t ldash_glow_right_a8;
extern const lv_image_dsc_t needle_user_cropped;
extern const lv_image_dsc_t * const temp_digit_images[10];
extern const lv_image_dsc_t ldash_warning_highbeam_a8;
extern const lv_image_dsc_t ldash_warning_abs_a8;
extern const lv_image_dsc_t ldash_warning_tc_a8;
extern const lv_image_dsc_t ldash_christmas_lowbeam_a8;
extern const lv_image_dsc_t ldash_christmas_front_fog_a8;
extern const lv_image_dsc_t ldash_christmas_rear_fog_a8;
extern const lv_image_dsc_t ldash_christmas_engine_a8;
extern const lv_image_dsc_t ldash_christmas_motorcycle_a8;
extern const lv_image_dsc_t ldash_christmas_bluetooth_a8;
extern const lv_image_dsc_t ldash_christmas_battery_a8;

/** Try to preload the active LVGL 9 SD theme without blocking UI startup. */
void dashboard_theme_sd_start(void);
bool ldash_set_theme_images(const lv_image_dsc_t *background,
                            const lv_image_dsc_t *needle);

/** Trigger warning animations from pull-based shell diagnostics. */
void ldash_warning_effect_highbeam(void);
void ldash_warning_effect_abs_tc(void);
void ldash_set_christmas_tell_tales(bool enabled, bool lowbeam,
                                    uint8_t aux);

#endif
