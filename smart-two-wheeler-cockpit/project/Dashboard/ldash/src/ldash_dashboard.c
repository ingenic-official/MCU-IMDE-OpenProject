#include "lvgl.h"
#include "ldash_dashboard.h"
#include "ldash_internal.h"
#include "dashboard_link.h"
#include "im_log.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    lv_obj_t *root;
    lv_obj_t *background;
    lv_obj_t *speed_value;
    lv_obj_t *power_value;
    lv_obj_t *top_value;
    lv_obj_t *average_value;
    lv_obj_t *odometer_value;
    lv_obj_t *battery_value;
    lv_obj_t *voltage_value;
    lv_obj_t *range_value;
    lv_obj_t *peak_value;
    lv_obj_t *tire_f_value;
    lv_obj_t *tire_r_value;
    lv_obj_t *temp_f_tens;
    lv_obj_t *temp_f_ones;
    lv_obj_t *temp_r_tens;
    lv_obj_t *temp_r_ones;
    lv_obj_t *clock;
    lv_obj_t *needle;
    lv_obj_t *power_arc;
    lv_obj_t *left_glow;
    lv_obj_t *right_glow;
    lv_obj_t *highbeam_flash;
    lv_obj_t *abs_flash;
    lv_obj_t *tc_flash;
    lv_obj_t *christmas_lowbeam;
    lv_obj_t *christmas_front_fog;
    lv_obj_t *christmas_rear_fog;
    lv_obj_t *christmas_engine;
    lv_obj_t *christmas_motorcycle;
    lv_obj_t *christmas_bluetooth;
    lv_obj_t *christmas_battery;
    lv_obj_t *media_card;
    lv_obj_t *media_status;
    lv_obj_t *media_status_dot;
    lv_obj_t *media_codec;
    lv_obj_t *media_cover;
    lv_obj_t *media_cover_art;
    lv_obj_t *media_spectrum;
    lv_obj_t *media_title;
    lv_obj_t *media_artist;
    lv_obj_t *media_progress_track;
    lv_obj_t *media_elapsed;
    lv_obj_t *media_total;
    lv_obj_t *media_progress;
    lv_obj_t *media_previous;
    lv_obj_t *media_toggle;
    lv_obj_t *media_toggle_icon;
    lv_obj_t *media_next;
    lv_obj_t *christmas_button;
    lv_obj_t *christmas_label;
} ldash_ui_t;

typedef enum {
    LDASH_EDGE_OFF = 0,
    LDASH_EDGE_WARNING,
    LDASH_EDGE_TURN,
} ldash_edge_mode_t;

typedef struct {
    lv_obj_t *obj;
    uint32_t target_color;
    uint32_t applied_color;
    bool target_visible;
    bool applied_visible;
} edge_glow_state_t;

static ldash_ui_t s_ui;
/*
 * The title slot is fixed at 20 px. media_ui_20 carries Latin, digits and
 * punctuation at the intended size; the existing media font supplies common
 * CJK title characters without embedding a second large Chinese font.
 */
static lv_font_t s_media_title_runtime;
static lv_font_t s_media_title_cjk_runtime;
static void media_title_font_prepare(void)
{
    if (s_media_title_runtime.get_glyph_dsc == NULL) {
        s_media_title_cjk_runtime = media_font_20;
        s_media_title_cjk_runtime.fallback = &media_font_14;
        s_media_title_runtime = media_ui_20;
        s_media_title_runtime.fallback = &s_media_title_cjk_runtime;
    }
}

static lv_font_t s_media_text_runtime;
static void media_text_font_prepare(void)
{
    if (s_media_text_runtime.get_glyph_dsc == NULL) {
        s_media_text_runtime = media_ui_14;
        s_media_text_runtime.fallback = &media_font_14;
    }
}

static void media_cover_art_set(const void *image)
{
    if (s_ui.media_cover_art == NULL) {
        return;
    }
    if (image == NULL) {
        lv_obj_add_flag(s_ui.media_cover_art, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_image_set_src(s_ui.media_cover_art, image);
    lv_obj_remove_flag(s_ui.media_cover_art, LV_OBJ_FLAG_HIDDEN);
}

static lv_timer_t *s_turn_blink_timer;
static lv_timer_t *s_speed_warning_timer;
static bool s_turn_blink_visible;
static bool s_bluetooth_connected;
static bool s_warning_left_visible;
static bool s_warning_right_visible;
static ldash_edge_mode_t s_edge_mode;
static bool s_warning_active;
static int32_t s_last_speed_deci = -1;
static int32_t s_last_speed_label = -1;
static int32_t s_last_power = -1;
static int32_t s_last_power_arc = -1;
static int32_t s_last_power_label = -1;
static int32_t s_last_top = -1;
static int32_t s_last_average = -1;
static int32_t s_last_odometer_decikm = -1;
static int32_t s_last_battery = -1;
static int32_t s_last_voltage_dv = -1;
static int32_t s_last_range = -1;
static int32_t s_last_peak = -1;
static int32_t s_last_tire_f = -1;
static int32_t s_last_tire_r = -1;
static int32_t s_last_temp_f = -1;
static int32_t s_last_temp_r = -1;
static int32_t s_last_minute = -1;
static bool s_placeholder_visible;
static bool s_turn_left_active;
static bool s_turn_right_active;
static int32_t s_last_needle_angle_x10 = -1;
/*
 * Deceleration warnings consume the unquantized V0 rate. V0 currently runs
 * at 50 Hz, so 25 samples span about 500 ms. Comparing only three samples
 * (60 ms) cannot reach the 2 km/h threshold at the simulated accel limit.
 */
#define LDASH_DECEL_HISTORY_SAMPLES 25U
#define LDASH_DECEL_TRIGGER_MMPS \
    (LDASH_DECEL_TRIGGER_KMH * LDASH_MMPS_PER_KPH)
static int32_t s_speed_history_mmps[LDASH_DECEL_HISTORY_SAMPLES];
static uint8_t s_speed_history_count;
static bool s_highbeam_armed;
static bool s_decel_cycle_active;
static bool s_decel_window_active;
static uint32_t s_decel_cycle_deadline_ms;
static uint8_t s_highbeam_tick;
static uint8_t s_decel_tick;
static edge_glow_state_t s_left_glow_state;
static edge_glow_state_t s_right_glow_state;
static uint64_t s_decel_window_start_ms;
static lv_timer_t *s_highbeam_timer;
static lv_timer_t *s_decel_timer;
static int32_t s_pending_needle_angle_x10 = -1;
static lv_timer_t *s_needle_settle_timer;
static bool s_highbeam_visible;
static bool s_abs_visible;
static bool s_tc_visible;
static ldash_media_playback_t s_media_playback = LDASH_MEDIA_DISCONNECTED;
static bool s_media_title_rendered;
static bool s_media_artist_rendered;
static bool s_media_controls_rendered;
static bool s_media_position_known;
static bool s_media_duration_known;
static uint32_t s_media_position_ms;
static uint32_t s_media_duration_ms;
static uint32_t s_media_elapsed_seconds;
static uint32_t s_media_remaining_seconds = UINT32_MAX;
static uint32_t s_media_progress_width;
static uint32_t s_media_progress_width_applied = UINT32_MAX;
typedef struct {
    ldash_media_action_t action;
    lv_obj_t *button;
} media_button_context_t;
static media_button_context_t s_media_button_context[3];
static ldash_media_action_cb_t s_media_action_cb;
static void *s_media_action_user_data;
static ldash_christmas_mode_cb_t s_christmas_mode_cb;
static void *s_christmas_mode_user_data;
static bool s_christmas_mode_enabled;
static bool s_christmas_mode_pending;
static char s_speed_text[12];
static char s_power_text[12];
static char s_top_text[8];
static char s_average_text[8];
static char s_odometer_text[12];
static char s_battery_text[8];
static char s_voltage_text[12];
static char s_range_text[12];
static char s_peak_text[12];
static char s_tire_f_text[8];
static char s_tire_r_text[8];
static char s_clock_text[8];
static char s_media_title_text[64];
static char s_media_artist_text[64];
static char s_media_elapsed_text[12];
static char s_media_total_text[12];
static char s_placeholder_text[] = "--";
static char s_clock_placeholder_text[] = "--:--";

#define LDASH_SPEED_WARNING_KMH 60
#define LDASH_MMPS_PER_KPH 278
#define LDASH_SPEED_WARNING_FLASH_MS 400U
#define LDASH_TURN_BLINK_MS 350U
#define LDASH_HIGHBEAM_TRIGGER_KMH 50
#define LDASH_HIGHBEAM_REARM_KMH 47
#define LDASH_HIGHBEAM_FLASH_MS 240U
#define LDASH_DECEL_TRIGGER_KMH 2
#define LDASH_DECEL_CYCLE_MS 250U
#define LDASH_DECEL_WINDOW_MS 1800U
static void reset_visual_history(void)
{
    s_last_speed_deci = -1;
    s_last_speed_label = -1;
    s_last_power = -1;
    s_last_power_arc = -1;
    s_last_power_label = -1;
    s_last_top = -1;
    s_last_average = -1;
    s_last_odometer_decikm = -1;
    s_last_battery = -1;
    s_last_voltage_dv = -1;
    s_last_range = -1;
    s_last_peak = -1;
    s_last_tire_f = -1;
    s_last_tire_r = -1;
    s_last_temp_f = -1;
    s_last_temp_r = -1;
    s_last_minute = -1;
}

static void peak_shed_reset(void)
{
}

static void reset_speed_effect_windows(void)
{
    s_speed_history_count = 0U;
    memset(s_speed_history_mmps, 0, sizeof(s_speed_history_mmps));
    s_decel_cycle_active = false;
    s_decel_window_active = false;
    s_decel_window_start_ms = 0U;
    s_pending_needle_angle_x10 = -1;
}

static void reset_speed_effects(void)
{
    reset_speed_effect_windows();
    s_highbeam_armed = true;
}

static void set_temp_placeholder(lv_obj_t *tens, lv_obj_t *ones)
{
    lv_obj_add_flag(tens, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(ones, LV_OBJ_FLAG_HIDDEN);
}

static void set_temp_digits(lv_obj_t *tens, lv_obj_t *ones, int32_t value)
{
    value = value < 0 ? 0 : (value > 99 ? 99 : value);
    lv_obj_remove_flag(tens, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(ones, LV_OBJ_FLAG_HIDDEN);
    lv_image_set_src(tens, temp_digit_images[value / 10]);
    lv_image_set_src(ones, temp_digit_images[value % 10]);
}

static void paint_solid(lv_obj_t *obj, uint32_t color, lv_opa_t opacity)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, opacity, LV_PART_MAIN);
    lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(obj, 0, LV_PART_MAIN);
}

static lv_obj_t *make_glow(lv_obj_t *parent, int32_t x,
                           const lv_image_dsc_t *mask)
{
    lv_obj_t *glow = lv_image_create(parent);
    lv_image_set_src(glow, mask);
    lv_obj_set_pos(glow, x, 0);
    lv_obj_set_style_image_recolor(glow, lv_color_hex(0x66ff48),
                                   LV_PART_MAIN);
    lv_obj_set_style_image_recolor_opa(glow, LV_OPA_COVER,
                                      LV_PART_MAIN);
    lv_obj_set_style_image_opa(glow, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_remove_flag(glow,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return glow;
}

static void edge_glow_state_apply(edge_glow_state_t *state)
{
    if ((state == NULL) || (state->obj == NULL) ||
        ((state->target_visible == state->applied_visible) &&
         (!state->target_visible ||
          (state->target_color == state->applied_color)))) {
        return;
    }
    if (state->target_color != state->applied_color) {
        lv_obj_set_style_image_recolor(
            state->obj, lv_color_hex(state->target_color), LV_PART_MAIN);
        state->applied_color = state->target_color;
    }
    lv_obj_set_style_image_opa(
        state->obj,
        state->target_visible ? LV_OPA_COVER : LV_OPA_TRANSP,
        LV_PART_MAIN);
    state->applied_visible = state->target_visible;
}

static void edge_glow_state_apply_all(void)
{
    edge_glow_state_apply(&s_left_glow_state);
    edge_glow_state_apply(&s_right_glow_state);
}

static void edge_glow_states_init(void)
{
    const uint32_t green = 0x66ff48;

    memset(&s_left_glow_state, 0, sizeof(s_left_glow_state));
    memset(&s_right_glow_state, 0, sizeof(s_right_glow_state));
    s_left_glow_state.obj = s_ui.left_glow;
    s_right_glow_state.obj = s_ui.right_glow;
    s_left_glow_state.target_color = green;
    s_left_glow_state.applied_color = green;
    s_right_glow_state.target_color = green;
    s_right_glow_state.applied_color = green;
    s_left_glow_state.target_visible = false;
    s_right_glow_state.target_visible = false;
    s_left_glow_state.applied_visible = false;
    s_right_glow_state.applied_visible = false;
}

static void edge_glow_commit(void)
{
    /*
     * Turn entry must suppress both red edges in the same LVGL commit.
     * Deferring one edge can expose a stale red scanout frame.
     */
    edge_glow_state_apply_all();
}

static lv_obj_t *make_value_label(lv_obj_t *parent, const lv_font_t *font,
                                  int32_t x, int32_t y, int32_t width,
                                  int32_t height, uint32_t color,
                                  lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_remove_style_all(label);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_text_line_space(label, 0, 0);
    lv_obj_set_style_pad_all(label, 0, 0);
    lv_obj_set_style_border_width(label, 0, 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, 0);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_size(label, width, height);
    return label;
}

static lv_obj_t *make_temp_digit(lv_obj_t *parent, int32_t x, int32_t y)
{
    lv_obj_t *digit = lv_image_create(parent);
    lv_obj_remove_style_all(digit);
    lv_image_set_src(digit, temp_digit_images[0]);
    lv_obj_set_pos(digit, x, y);
    lv_obj_set_style_image_recolor(digit, lv_color_hex(0xcbd1d7), 0);
    lv_obj_set_style_image_recolor_opa(digit, LV_OPA_COVER, 0);
    lv_obj_remove_flag(digit, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return digit;
}

static void make_needle(lv_obj_t *parent)
{
    s_ui.needle = lv_image_create(parent);
    lv_obj_remove_style_all(s_ui.needle);
    lv_image_set_src(s_ui.needle, &needle_user_cropped);
    lv_obj_set_pos(s_ui.needle, LDASH_NEEDLE_X, LDASH_NEEDLE_Y);
    lv_image_set_pivot(s_ui.needle, LDASH_NEEDLE_PIVOT_X,
                       LDASH_NEEDLE_PIVOT_Y);
    lv_image_set_antialias(s_ui.needle, true);
    lv_obj_remove_flag(s_ui.needle,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
}



static void highbeam_flash_timer_cb(lv_timer_t *timer);
static void decel_alternate_timer_cb(lv_timer_t *timer);

static lv_obj_t *make_warning_icon(lv_obj_t *parent, int32_t x, int32_t y,
                                  const lv_image_dsc_t *image)
{
    lv_obj_t *icon = lv_image_create(parent);
    lv_obj_remove_style_all(icon);
    lv_image_set_src(icon, image);
    lv_obj_set_pos(icon, x, y);
    lv_obj_set_size(icon, image->header.w, image->header.h);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return icon;
}

static lv_obj_t *make_christmas_icon(lv_obj_t *parent, int32_t x, int32_t y,
                                    uint32_t color,
                                    const lv_image_dsc_t *image,
                                    bool visible)
{
    lv_obj_t *icon = make_warning_icon(parent, x, y, image);

    lv_obj_set_style_image_recolor(icon, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
    if (!visible) {
        lv_obj_add_flag(icon, LV_OBJ_FLAG_HIDDEN);
    }
    return icon;
}

static lv_obj_t *make_media_label(lv_obj_t *parent, const lv_font_t *font,
                                  int32_t x, int32_t y, int32_t width,
                                  int32_t height, uint32_t color,
                                  lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);

    lv_obj_remove_style_all(label);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(label, 0, 0);
    lv_obj_set_style_border_width(label, 0, 0);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_size(label, width, height);
    lv_obj_remove_flag(label,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return label;
}

static void copy_media_text(char *destination, size_t capacity,
                            const char *source, bool known,
                            const char *fallback)
{
    const char *value = known && source != NULL && source[0] != '\0' ?
        source : fallback;
    size_t length;

    if (capacity == 0U) {
        return;
    }
    if (value == NULL) {
        value = "";
    }
    length = strlen(value);
    if (length >= capacity) {
        length = capacity - 1U;
        while ((length > 0U) &&
               (((uint8_t)value[length] & 0xC0U) == 0x80U)) {
            length--;
        }
    }
    memcpy(destination, value, length);
    destination[length] = '\0';
}

static uint32_t media_progress_display_ms(void)
{
    if (!s_media_position_known) {
        return 0U;
    }
    if (!s_media_duration_known || s_media_duration_ms == 0U) {
        return s_media_position_ms;
    }
    return s_media_position_ms > s_media_duration_ms ?
        s_media_duration_ms : s_media_position_ms;
}

static void media_progress_render(uint32_t position_ms)
{
    uint32_t width = 0U;

    if (s_media_duration_known && s_media_duration_ms != 0U) {
        width = (uint32_t)(
            ((uint64_t)position_ms * LDASH_MEDIA_PROGRESS_WIDTH +
             s_media_duration_ms / 2U) /
            s_media_duration_ms);
        if (width > LDASH_MEDIA_PROGRESS_WIDTH) {
            width = LDASH_MEDIA_PROGRESS_WIDTH;
        }
    } else if (s_media_position_known) {
        /*
         * Phones that answer PLAY_STATUS without song length still provide a
         * meaningful position. Use a one-minute presentation window so the
         * line moves instead of freezing at the origin.
         */
        width = (position_ms % 60000U) * LDASH_MEDIA_PROGRESS_WIDTH / 60000U;
    }
    s_media_progress_width = width;
    if (s_media_progress_width != s_media_progress_width_applied) {
        lv_obj_set_width(s_ui.media_progress, s_media_progress_width);
        s_media_progress_width_applied = s_media_progress_width;
    }
}

static void media_button_event_cb(lv_event_t *event)
{
    const media_button_context_t *context =
        lv_event_get_user_data(event);

    if ((context != NULL) && (s_media_action_cb != NULL)) {
        s_media_action_cb(context->action, s_media_action_user_data);
    }
}

static lv_obj_t *make_media_button(lv_obj_t *parent, int32_t x,
                                   ldash_media_action_t action)
{
    lv_obj_t *button = lv_obj_create(parent);
    media_button_context_t *context;

    if ((unsigned)action >=
        sizeof(s_media_button_context) / sizeof(s_media_button_context[0])) {
        return NULL;
    }
    context = &s_media_button_context[action];
    *context = (media_button_context_t) {
        .action = action,
        .button = button,
    };

    lv_obj_remove_style_all(button);
    lv_obj_set_pos(button, x - LDASH_MEDIA_CARD_X, LDASH_MEDIA_BUTTON_Y);
    lv_obj_set_size(button, LDASH_MEDIA_BUTTON_SIZE,
                    LDASH_MEDIA_BUTTON_SIZE);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_outline_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, media_button_event_cb, LV_EVENT_CLICKED,
                        context);

    /* Compact A8 masks are centered within the 42 px transparent touch box. */
    if (action == LDASH_MEDIA_ACTION_PREVIOUS) {
        lv_obj_t *icon = lv_image_create(button);
        lv_obj_remove_style_all(icon);
        lv_image_set_src(icon, &media_icon_previous_28_a8);
        lv_obj_set_style_image_recolor(icon, lv_color_white(), 0);
        lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
        lv_obj_center(icon);
        lv_obj_remove_flag(icon,
                           LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    } else if (action == LDASH_MEDIA_ACTION_TOGGLE) {
        lv_obj_t *icon = lv_image_create(button);
        lv_obj_remove_style_all(icon);
        lv_image_set_src(icon, s_media_playback == LDASH_MEDIA_PLAYING ?
                         &media_icon_pause_28_a8 : &media_icon_play_28_a8);
        lv_obj_set_style_image_recolor(icon, lv_color_white(), 0);
        lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
        lv_obj_center(icon);
        lv_obj_remove_flag(icon,
                           LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        s_ui.media_toggle_icon = icon;
    } else {
        lv_obj_t *icon = lv_image_create(button);
        lv_obj_remove_style_all(icon);
        lv_image_set_src(icon, &media_icon_next_28_a8);
        lv_obj_set_style_image_recolor(icon, lv_color_white(), 0);
        lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
        lv_obj_center(icon);
        lv_obj_remove_flag(icon,
                           LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    return button;
}

static void christmas_button_event_cb(lv_event_t *event)
{
    if (s_christmas_mode_pending) {
        return;
    }
    const bool enabled = !s_christmas_mode_enabled;

    (void)event;
    if (s_christmas_mode_cb != NULL) {
        s_christmas_mode_cb(enabled, s_christmas_mode_user_data);
        s_christmas_mode_pending = true;
    }
}

static void christmas_button_apply(bool enabled)
{
    if ((s_ui.christmas_button == NULL) ||
        (enabled == s_christmas_mode_enabled)) {
        return;
    }
    s_christmas_mode_enabled = enabled;
    s_christmas_mode_pending = false;
    lv_obj_set_style_bg_opa(s_ui.christmas_button,
                            enabled ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_set_style_bg_color(s_ui.christmas_button,
                              lv_color_hex(enabled ? 0xe43343 :
                                           0x22262d), 0);
    lv_obj_set_style_border_color(s_ui.christmas_button,
                                  lv_color_hex(enabled ? 0xff6a76 :
                                               0x6f7884), 0);
    lv_obj_set_style_text_color(s_ui.christmas_label,
                                lv_color_hex(enabled ? 0xffffff :
                                             0x8d949e), 0);
}

static void christmas_button_create(lv_obj_t *parent)
{
    s_ui.christmas_button = lv_obj_create(parent);
    lv_obj_remove_style_all(s_ui.christmas_button);
    /* Keep the control in the clear above the centre dial, not on its rim. */
    lv_obj_set_pos(s_ui.christmas_button, 444, 42);
    lv_obj_set_size(s_ui.christmas_button, 136, 30);
    lv_obj_set_style_radius(s_ui.christmas_button, 15, 0);
    lv_obj_set_style_bg_color(s_ui.christmas_button,
                              lv_color_hex(0x22262d), 0);
    lv_obj_set_style_bg_opa(s_ui.christmas_button, LV_OPA_40, 0);
    lv_obj_set_style_border_color(s_ui.christmas_button,
                                  lv_color_hex(0x6f7884), 0);
    lv_obj_set_style_border_width(s_ui.christmas_button, 1, 0);
    lv_obj_set_style_shadow_width(s_ui.christmas_button, 0, 0);
    lv_obj_set_style_pad_all(s_ui.christmas_button, 0, 0);
    lv_obj_add_flag(s_ui.christmas_button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_ui.christmas_button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_ext_click_area(s_ui.christmas_button, 8);
    lv_obj_add_event_cb(s_ui.christmas_button, christmas_button_event_cb,
                        LV_EVENT_PRESSED, NULL);

    s_ui.christmas_label = lv_label_create(s_ui.christmas_button);
    lv_obj_remove_style_all(s_ui.christmas_label);
    lv_label_set_text_static(s_ui.christmas_label, "圣诞树模式");
    lv_label_set_long_mode(s_ui.christmas_label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(s_ui.christmas_label, &media_font_14, 0);
    lv_obj_set_style_text_color(s_ui.christmas_label,
                                lv_color_hex(0x8d949e), 0);
    lv_obj_center(s_ui.christmas_label);
    lv_obj_remove_flag(s_ui.christmas_label,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
}

static void media_time_render(uint32_t position_ms, bool force)
{
    const uint32_t elapsed_seconds = position_ms / 1000U;
    const uint32_t total_seconds =
        (s_media_duration_known && s_media_duration_ms != 0U) ?
        s_media_duration_ms / 1000U : 0U;

    if (force || (elapsed_seconds != s_media_elapsed_seconds)) {
        s_media_elapsed_seconds = elapsed_seconds;
        (void)snprintf(s_media_elapsed_text, sizeof(s_media_elapsed_text),
                       "%02lu:%02lu",
                       (unsigned long)(elapsed_seconds / 60U),
                       (unsigned long)(elapsed_seconds % 60U));
        lv_label_set_text_static(s_ui.media_elapsed, s_media_elapsed_text);
    }
    if (force || (total_seconds != s_media_remaining_seconds)) {
        s_media_remaining_seconds = total_seconds;
        if (total_seconds != 0U) {
            (void)snprintf(s_media_total_text, sizeof(s_media_total_text),
                           "%02lu:%02lu",
                           (unsigned long)(total_seconds / 60U),
                           (unsigned long)(total_seconds % 60U));
        } else {
            (void)snprintf(s_media_total_text, sizeof(s_media_total_text),
                           "--:--");
        }
        lv_label_set_text_static(s_ui.media_total, s_media_total_text);
    }
}

/*
 * The right-hand timeline value is the track's total duration. A source that
 * does not expose song length keeps the explicit "--:--" placeholder.
 */

static void media_create(lv_obj_t *root)
{
    media_title_font_prepare();
    media_text_font_prepare();
    lv_obj_t *card = lv_obj_create(root);

    s_ui.media_card = card;
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, LDASH_MEDIA_CARD_X, LDASH_MEDIA_CARD_Y);
    lv_obj_set_size(card, LDASH_MEDIA_CARD_W, LDASH_MEDIA_CARD_H);
    lv_obj_set_style_radius(card, 0, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    /*
     * A fixed grid owns every media object. Status and metadata availability
     * changes only text/color/opacity, so the player never reflows.
     */
    s_ui.media_status_dot = lv_obj_create(card);
    lv_obj_remove_style_all(s_ui.media_status_dot);
    lv_obj_set_pos(s_ui.media_status_dot, LDASH_MEDIA_STATUS_X,
                   LDASH_MEDIA_STATUS_Y + 6);
    lv_obj_set_size(s_ui.media_status_dot, 4, 4);
    lv_obj_set_style_radius(s_ui.media_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_ui.media_status_dot,
                              lv_color_hex(0x6f7884), 0);
    lv_obj_set_style_bg_opa(s_ui.media_status_dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_ui.media_status_dot,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_ui.media_status = make_media_label(
        card, &s_media_text_runtime, LDASH_MEDIA_STATUS_X + 9,
        LDASH_MEDIA_STATUS_Y, LDASH_MEDIA_STATUS_W - 9,
        LDASH_MEDIA_STATUS_H, 0xa9b0ba, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(s_ui.media_status, "未连接");

    s_ui.media_codec = make_media_label(
        card, &media_ui_12, LDASH_MEDIA_CODEC_X, LDASH_MEDIA_CODEC_Y,
        LDASH_MEDIA_CODEC_W, LDASH_MEDIA_CODEC_H, 0xa9b0ba,
        LV_TEXT_ALIGN_RIGHT);
    lv_label_set_text_static(s_ui.media_codec, "BT");

    s_ui.media_cover = lv_obj_create(card);
    lv_obj_remove_style_all(s_ui.media_cover);
    lv_obj_set_pos(s_ui.media_cover, LDASH_MEDIA_COVER_X,
                   LDASH_MEDIA_COVER_Y);
    lv_obj_set_size(s_ui.media_cover, LDASH_MEDIA_COVER_W,
                    LDASH_MEDIA_COVER_H);
    lv_obj_set_style_radius(s_ui.media_cover, 10, 0);
    lv_obj_set_style_clip_corner(s_ui.media_cover, true, 0);
    lv_obj_set_style_bg_opa(s_ui.media_cover, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.media_cover, 0, 0);
    lv_obj_set_style_shadow_width(s_ui.media_cover, 0, 0);
    lv_obj_remove_flag(s_ui.media_cover,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_ui.media_cover_art = lv_image_create(s_ui.media_cover);
    lv_obj_remove_style_all(s_ui.media_cover_art);
    lv_obj_set_pos(s_ui.media_cover_art, 0, 0);
    lv_obj_set_size(s_ui.media_cover_art, LDASH_MEDIA_COVER_W,
                    LDASH_MEDIA_COVER_H);
    lv_image_set_inner_align(s_ui.media_cover_art,
                             LV_IMAGE_ALIGN_CONTAIN);
    lv_image_set_src(s_ui.media_cover_art, &media_cover_placeholder_a8);
    lv_obj_remove_flag(s_ui.media_cover_art, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.media_cover_art,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_ui.media_title = make_media_label(
        card, &s_media_title_runtime, LDASH_MEDIA_TITLE_X, LDASH_MEDIA_TITLE_Y,
        LDASH_MEDIA_TITLE_W, LDASH_MEDIA_TITLE_H,
        0xf5f7fa, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_ui.media_title, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text_static(s_ui.media_title, "未知音频");

    s_ui.media_artist = make_media_label(
        card, &s_media_text_runtime, LDASH_MEDIA_ARTIST_X,
        LDASH_MEDIA_ARTIST_Y, LDASH_MEDIA_ARTIST_W,
        LDASH_MEDIA_ARTIST_H, 0x8d949e, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(s_ui.media_artist, "等待连接 IMSPEED");
    lv_obj_add_flag(s_ui.media_artist, LV_OBJ_FLAG_HIDDEN);

    s_ui.media_spectrum = lv_obj_create(card);
    lv_obj_remove_style_all(s_ui.media_spectrum);
    lv_obj_set_pos(s_ui.media_spectrum, LDASH_MEDIA_SPECTRUM_X,
                   LDASH_MEDIA_SPECTRUM_Y);
    lv_obj_set_size(s_ui.media_spectrum,
                    LDASH_MEDIA_SPECTRUM_W, LDASH_MEDIA_SPECTRUM_H);
    lv_obj_set_style_bg_opa(s_ui.media_spectrum, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.media_spectrum, 0, 0);
    lv_obj_set_style_pad_all(s_ui.media_spectrum, 0, 0);
    for (uint32_t i = 0; i < 24U; i++) {
        lv_obj_t *bar = lv_obj_create(s_ui.media_spectrum);
        lv_obj_remove_style_all(bar);
        lv_obj_set_pos(bar, (int32_t)(i * 7U + 2U),
                       20 - media_spectrum_a8[i][0]);
        lv_obj_set_size(bar, 3, media_spectrum_a8[i][0]);
        lv_obj_set_style_radius(bar, 1, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0xff4353), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_remove_flag(bar,
                           LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_add_flag(s_ui.media_spectrum, LV_OBJ_FLAG_HIDDEN);

    s_ui.media_progress_track = lv_obj_create(card);
    lv_obj_remove_style_all(s_ui.media_progress_track);
    lv_obj_set_pos(s_ui.media_progress_track, LDASH_MEDIA_PROGRESS_X,
                   LDASH_MEDIA_PROGRESS_Y);
    lv_obj_set_size(s_ui.media_progress_track,
                    LDASH_MEDIA_PROGRESS_WIDTH, LDASH_MEDIA_PROGRESS_H);
    lv_obj_set_style_radius(s_ui.media_progress_track, 1, 0);
    lv_obj_set_style_bg_color(s_ui.media_progress_track,
                              lv_color_hex(0x343941), 0);
    lv_obj_set_style_bg_opa(s_ui.media_progress_track, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_ui.media_progress_track,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_ui.media_progress = lv_obj_create(card);
    lv_obj_remove_style_all(s_ui.media_progress);
    lv_obj_set_pos(s_ui.media_progress, LDASH_MEDIA_PROGRESS_X,
                   LDASH_MEDIA_PROGRESS_Y);
    lv_obj_set_size(s_ui.media_progress, 0, LDASH_MEDIA_PROGRESS_H);
    lv_obj_set_style_radius(s_ui.media_progress, 1, 0);
    lv_obj_set_style_bg_color(s_ui.media_progress,
                              lv_color_hex(0x38d6de), 0);
    lv_obj_set_style_bg_opa(s_ui.media_progress, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_ui.media_progress,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_ui.media_elapsed = make_media_label(
        card, &media_ui_12, LDASH_MEDIA_ELAPSED_X, LDASH_MEDIA_ELAPSED_Y,
        LDASH_MEDIA_ELAPSED_W, LDASH_MEDIA_ELAPSED_H,
        0x6f7884, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(s_ui.media_elapsed, "00:00");
    s_ui.media_total = make_media_label(
        card, &media_ui_12, LDASH_MEDIA_TOTAL_X, LDASH_MEDIA_TOTAL_Y,
        LDASH_MEDIA_TOTAL_W, LDASH_MEDIA_TOTAL_H,
        0x6f7884, LV_TEXT_ALIGN_RIGHT);
    lv_label_set_text_static(s_ui.media_total, "--:--");

    s_ui.media_previous = make_media_button(
        card, LDASH_MEDIA_CARD_X + LDASH_MEDIA_PREVIOUS_X,
        LDASH_MEDIA_ACTION_PREVIOUS);
    s_ui.media_toggle = make_media_button(
        card, LDASH_MEDIA_CARD_X + LDASH_MEDIA_TOGGLE_X,
        LDASH_MEDIA_ACTION_TOGGLE);
    s_ui.media_next = make_media_button(
        card, LDASH_MEDIA_CARD_X + LDASH_MEDIA_NEXT_X,
        LDASH_MEDIA_ACTION_NEXT);
    lv_obj_set_style_border_color(s_ui.media_toggle,
                                  lv_color_hex(0xc62a3a), 0);
    lv_obj_set_style_border_width(s_ui.media_toggle, 1, 0);
    lv_obj_set_style_radius(s_ui.media_toggle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_opa(s_ui.media_toggle, LV_OPA_COVER, 0);
}

void ldash_set_media_action_cb(ldash_media_action_cb_t callback,
                               void *user_data)
{
    s_media_action_cb = callback;
    s_media_action_user_data = user_data;
}

void ldash_set_christmas_mode_cb(ldash_christmas_mode_cb_t callback,
                                 void *user_data)
{
    s_christmas_mode_cb = callback;
    s_christmas_mode_user_data = user_data;
}

bool ldash_set_christmas_mode(bool enabled)
{
    christmas_button_apply(enabled);
    return s_christmas_mode_enabled;
}

void ldash_christmas_mode_request_failed(void)
{
    s_christmas_mode_pending = false;
}

void ldash_set_media_interactive(bool enabled)
{
    lv_obj_t *buttons[] = {
        s_ui.media_previous, s_ui.media_toggle, s_ui.media_next
    };

    if (s_ui.media_card == NULL) {
        return;
    }
    for (size_t i = 0U; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
        if (buttons[i] == NULL) {
            continue;
        }
        if (enabled) {
            lv_obj_add_flag(buttons[i], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_opa(buttons[i], LV_OPA_COVER, 0);
        } else {
            lv_obj_remove_flag(buttons[i], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_opa(buttons[i], LV_OPA_COVER, 0);
        }
    }
}

void ldash_set_media_state(lv_obj_t *dashboard,
                           const ldash_media_state_t *state)
{
    const bool previous_position_known = s_media_position_known;
    const bool previous_duration_known = s_media_duration_known;
    const uint32_t previous_position_ms = s_media_position_ms;
    const uint32_t previous_duration_ms = s_media_duration_ms;
    const ldash_media_playback_t previous_playback = s_media_playback;
    const bool playback_changed = state->playback != previous_playback;
    bool title_changed = false;
    bool spectrum_visible;
    char title_candidate[64];
    char artist_candidate[64];
    const char *status_text;
    const char *title_fallback;
    const char *artist_fallback;
    uint32_t status_color;
    uint32_t title_color;
    uint32_t artist_color;

    (void)dashboard;
    if ((s_ui.media_card == NULL) || (state == NULL)) {
        return;
    }

    switch (state->playback) {
    case LDASH_MEDIA_PLAYING:
        status_text = "正在播放";
        title_fallback = "未知音频";
        artist_fallback = "BT AUDIO";
        status_color = 0x38d6de;
        title_color = 0xf5f7fa;
        artist_color = 0xa9b0ba;
        break;
    case LDASH_MEDIA_PAUSED:
        status_text = "已暂停";
        title_fallback = "未知音频";
        artist_fallback = "BT AUDIO";
        status_color = 0xffffff;
        title_color = 0xf5f7fa;
        artist_color = 0xa9b0ba;
        break;
    case LDASH_MEDIA_CONNECTED_IDLE:
        status_text = "已连接";
        title_fallback = "等待播放";
        artist_fallback = "PHONE CONNECTED";
        status_color = 0x38d6de;
        title_color = 0xf5f7fa;
        artist_color = 0xa9b0ba;
        break;
    default:
        status_text = "未连接";
        title_fallback = "未知音频";
        artist_fallback = "等待连接 IMSPEED";
        status_color = 0x6f7884;
        title_color = 0xc2c7ce;
        artist_color = 0x777f89;
        break;
    }

    copy_media_text(title_candidate, sizeof(title_candidate),
                    state->title, state->title_known, title_fallback);
    copy_media_text(artist_candidate, sizeof(artist_candidate),
                    state->artist, state->artist_known, artist_fallback);
    if (playback_changed) {
        lv_label_set_text_static(s_ui.media_status, status_text);
        lv_obj_set_style_text_color(s_ui.media_status,
                                    lv_color_hex(status_color), 0);
        lv_obj_set_style_bg_color(s_ui.media_status_dot,
                                  lv_color_hex(status_color), 0);
        lv_label_set_text_static(
            s_ui.media_codec,
            state->playback == LDASH_MEDIA_DISCONNECTED ? "BT" : "SBC");
        lv_obj_set_style_text_color(
            s_ui.media_codec,
            lv_color_hex(state->playback == LDASH_MEDIA_DISCONNECTED ?
                         0x6f7884 : 0xa9b0ba), 0);
        if (s_ui.media_toggle_icon != NULL) {
            lv_image_set_src(
                s_ui.media_toggle_icon,
                state->playback == LDASH_MEDIA_PLAYING ?
                &media_icon_pause_28_a8 : &media_icon_play_28_a8);
        }
        s_media_playback = state->playback;
    }

    lv_obj_set_style_text_color(s_ui.media_title,
                                lv_color_hex(title_color), 0);
    lv_obj_set_style_text_color(s_ui.media_artist,
                                lv_color_hex(artist_color), 0);
    media_cover_art_set(state->cover_art != NULL ? state->cover_art :
                        &media_cover_placeholder_a8);
    if ((state->playback != LDASH_MEDIA_DISCONNECTED) &&
        state->artist_known && artist_candidate[0] != '\0') {
        lv_obj_remove_flag(s_ui.media_artist, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.media_artist, LV_OBJ_FLAG_HIDDEN);
    }

    spectrum_visible = state->playback == LDASH_MEDIA_PLAYING;
    if (spectrum_visible) {
        lv_obj_remove_flag(s_ui.media_spectrum, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.media_spectrum, LV_OBJ_FLAG_HIDDEN);
    }

    if (!s_media_title_rendered ||
        (strcmp(s_media_title_text, title_candidate) != 0)) {
        memcpy(s_media_title_text, title_candidate,
               sizeof(s_media_title_text));
        lv_label_set_text_static(s_ui.media_title, s_media_title_text);
        s_media_title_rendered = true;
        title_changed = true;
    }
    if (!s_media_artist_rendered ||
        (strcmp(s_media_artist_text, artist_candidate) != 0)) {
        memcpy(s_media_artist_text, artist_candidate,
               sizeof(s_media_artist_text));
        lv_label_set_text_static(s_ui.media_artist, s_media_artist_text);
        s_media_artist_rendered = true;
    }
    s_media_controls_rendered = true;
    s_media_position_known = state->position_known;
    s_media_duration_known = state->duration_known;
    s_media_position_ms = state->position_ms;
    s_media_duration_ms = state->duration_ms;
    if (playback_changed || title_changed ||
        (previous_playback == LDASH_MEDIA_PAUSED &&
         state->playback == LDASH_MEDIA_PLAYING) ||
        (previous_position_known != s_media_position_known) ||
        (previous_duration_known != s_media_duration_known) ||
        (previous_position_ms != s_media_position_ms) ||
        (previous_duration_ms != s_media_duration_ms)) {
        media_time_render(media_progress_display_ms(),
                          playback_changed || title_changed);
        media_progress_render(media_progress_display_ms());
    }
}

static void warning_highbeam_set(bool visible)
{
    if (s_ui.highbeam_flash == NULL) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(s_ui.highbeam_flash, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_ui.highbeam_flash, LV_OBJ_FLAG_HIDDEN);
    }
    s_highbeam_visible = visible;
    lv_obj_set_style_image_recolor(
        s_ui.highbeam_flash,
        lv_color_hex(0xf4f8ff), 0);
}

static void warning_abs_tc_set(bool abs_visible, bool tc_visible)
{
    if (s_ui.abs_flash != NULL) {
        if (abs_visible) {
            lv_obj_remove_flag(s_ui.abs_flash, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_ui.abs_flash, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_image_recolor(
            s_ui.abs_flash, lv_color_hex(0xffb21f), 0);
    }
    if (s_ui.tc_flash != NULL) {
        if (tc_visible) {
            lv_obj_remove_flag(s_ui.tc_flash, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_ui.tc_flash, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_image_recolor(
            s_ui.tc_flash, lv_color_hex(0xffb21f), 0);
    }
    s_abs_visible = abs_visible;
    s_tc_visible = tc_visible;
}

static void christmas_tell_tale_set(lv_obj_t *object, bool visible)
{
    if (object == NULL) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    }
}

void ldash_set_christmas_tell_tales(bool enabled, bool lowbeam,
                                    uint8_t aux)
{
    christmas_tell_tale_set(s_ui.christmas_lowbeam,
                            enabled && lowbeam);
    christmas_tell_tale_set(s_ui.christmas_front_fog,
                            enabled &&
                            (aux & DASHBOARD_CHRISTMAS_AUX_FRONT_FOG));
    christmas_tell_tale_set(s_ui.christmas_rear_fog,
                            enabled &&
                            (aux & DASHBOARD_CHRISTMAS_AUX_REAR_FOG));
    christmas_tell_tale_set(s_ui.christmas_engine,
                            enabled &&
                            (aux & DASHBOARD_CHRISTMAS_AUX_ENGINE));
    christmas_tell_tale_set(s_ui.christmas_motorcycle,
                            enabled &&
                            (aux & DASHBOARD_CHRISTMAS_AUX_MOTORCYCLE));
    christmas_tell_tale_set(s_ui.christmas_bluetooth,
                            enabled &&
                            (aux & DASHBOARD_CHRISTMAS_AUX_BLUETOOTH));
    christmas_tell_tale_set(s_ui.christmas_battery,
                            enabled &&
                            (aux & DASHBOARD_CHRISTMAS_AUX_BATTERY));
}

static void christmas_tell_tales_native(void)
{
    /*
     * The runtime background has no baked copies of these seven icons, so
     * physical mode keeps the same native appearance by mirroring the
     * original static tell-tale bank.
     */
    christmas_tell_tale_set(s_ui.christmas_lowbeam, true);
    christmas_tell_tale_set(s_ui.christmas_front_fog, true);
    christmas_tell_tale_set(s_ui.christmas_rear_fog, true);
    christmas_tell_tale_set(s_ui.christmas_engine, true);
    christmas_tell_tale_set(s_ui.christmas_motorcycle, true);
    christmas_tell_tale_set(s_ui.christmas_bluetooth,
                            s_bluetooth_connected);
    christmas_tell_tale_set(s_ui.christmas_battery, true);
}

static void highbeam_flash_timer_cb(lv_timer_t *timer)
{
    if (s_highbeam_tick >= 4U) {
        warning_highbeam_set(false);
        IM_LOGI("warning effect: highbeam finished");
        s_highbeam_timer = NULL;
        lv_timer_delete(timer);
        return;
    }
    IM_LOGI("warning effect: highbeam state=%s tick=%u",
            ((s_highbeam_tick % 2U) == 0U) ? "off" : "on",
            (unsigned)s_highbeam_tick);
    warning_highbeam_set((s_highbeam_tick % 2U) != 0U);
    s_highbeam_tick++;
}

static void warning_flash_begin(void)
{
    if (!s_highbeam_armed || (s_highbeam_timer != NULL)) {
        return;
    }
    s_highbeam_armed = false;
    s_highbeam_tick = 0U;
    IM_LOGI("warning effect: highbeam double flash at 50 km/h");
    s_highbeam_timer = lv_timer_create(
        highbeam_flash_timer_cb, LDASH_HIGHBEAM_FLASH_MS, NULL);
    if (s_highbeam_timer != NULL) {
        lv_timer_ready(s_highbeam_timer);
    }
}

static void decel_alternate_timer_cb(lv_timer_t *timer)
{
    if (s_decel_tick >= 4U) {
        warning_abs_tc_set(false, false);
        IM_LOGI("warning effect: ABS/TC finished");
        s_decel_cycle_active = false;
        lv_timer_pause(timer);
        return;
    }
    IM_LOGI("warning effect: ABS/TC state=%s tick=%u",
            ((s_decel_tick % 2U) == 0U) ? "abs" : "tc",
            (unsigned)s_decel_tick);
    warning_abs_tc_set((s_decel_tick % 2U) == 0U,
                       (s_decel_tick % 2U) != 0U);
    s_decel_tick++;
}

static void decel_alternate_begin(void)
{
    if (s_decel_cycle_active) {
        /* Preserve the running one-shot sequence under dense decel samples. */
        return;
    }
    s_decel_cycle_active = true;
    s_decel_tick = 0U;
    s_decel_cycle_deadline_ms = lv_tick_get() +
        LDASH_DECEL_CYCLE_MS * 6U;
    warning_abs_tc_set(false, false);
    IM_LOGI("warning effect: ABS/TC alternate on deceleration");
    if (s_decel_timer == NULL) {
        s_decel_timer = lv_timer_create(
            decel_alternate_timer_cb, LDASH_DECEL_CYCLE_MS, NULL);
        if (s_decel_timer != NULL) {
            lv_timer_set_repeat_count(s_decel_timer, -1);
        }
    }
    if (s_decel_timer != NULL) {
        lv_timer_set_period(s_decel_timer, LDASH_DECEL_CYCLE_MS);
        lv_timer_resume(s_decel_timer);
        lv_timer_ready(s_decel_timer);
    }
}

static void decel_alternate_stop(void)
{
    s_decel_cycle_active = false;
    s_decel_tick = 0U;
    s_decel_window_active = false;
    s_decel_cycle_deadline_ms = 0U;
    warning_abs_tc_set(false, false);
    if (s_decel_timer != NULL) {
        lv_timer_pause(s_decel_timer);
    }
}

static void update_speed_effects(int32_t speed_mmps, uint64_t now_ms)
{
    int32_t mean_before_mmps;
    int32_t history_sum_mmps = 0;
    int32_t speed_deci = (speed_mmps * 10 + LDASH_MMPS_PER_KPH / 2) /
                         LDASH_MMPS_PER_KPH;
    uint8_t index;

    if (s_speed_history_count < LDASH_DECEL_HISTORY_SAMPLES) {
        s_speed_history_mmps[s_speed_history_count++] = speed_mmps;
        if (speed_deci < LDASH_HIGHBEAM_REARM_KMH * 10) {
            s_highbeam_armed = true;
        }
        return;
    }

    for (index = 0U; index < LDASH_DECEL_HISTORY_SAMPLES; index++) {
        history_sum_mmps += s_speed_history_mmps[index];
    }
    mean_before_mmps = history_sum_mmps /
                       (int32_t)LDASH_DECEL_HISTORY_SAMPLES;
    for (index = 0U; index + 1U < LDASH_DECEL_HISTORY_SAMPLES; index++) {
        s_speed_history_mmps[index] = s_speed_history_mmps[index + 1U];
    }
    s_speed_history_mmps[LDASH_DECEL_HISTORY_SAMPLES - 1U] = speed_mmps;

    if (s_highbeam_armed &&
        (speed_deci >= LDASH_HIGHBEAM_TRIGGER_KMH * 10)) {
        warning_flash_begin();
    }
    if (speed_deci < LDASH_HIGHBEAM_REARM_KMH * 10) {
        s_highbeam_armed = true;
    }

    if ((!s_decel_window_active ||
         ((now_ms - s_decel_window_start_ms) >= LDASH_DECEL_WINDOW_MS)) &&
        ((mean_before_mmps - speed_mmps) >= LDASH_DECEL_TRIGGER_MMPS) &&
        (speed_deci >= 150)) {
        s_decel_window_active = true;
        s_decel_window_start_ms = now_ms;
        decel_alternate_begin();
    }
}

void ldash_warning_effect_highbeam(void)
{
    s_highbeam_armed = true;
    warning_flash_begin();
}

void ldash_warning_effect_abs_tc(void)
{
    decel_alternate_begin();
}

static void set_needle_angle(int32_t speed_deci)
{
    const int32_t max_speed_deci = LDASH_SPEED_MAX_KMH * 10;
    const int32_t angle_x10 = LDASH_SPEED_START_DEG * 10 +
        LDASH_SPEED_SWEEP_DEG * 10 * speed_deci / max_speed_deci;
    if (angle_x10 == s_last_needle_angle_x10) {
        return;
    }
    s_last_needle_angle_x10 = angle_x10;
    s_pending_needle_angle_x10 = -1;
    lv_image_set_rotation(s_ui.needle, angle_x10);
}

/*
 * One transformed needle invalidation creates a roughly 196x196 composite
 * area. Keep the current visual state and publish at most one queued angle per
 * display period. The timer is demand-driven, so it costs nothing while speed
 * stays constant. The sampled V0 rate is millimetres per second, not a 0.1
 * km/h display value, so a slow coast still produces continuously changing
 * needle angles instead of waiting for the integer speed label.
 */
static void needle_settle_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_pending_needle_angle_x10 < 0) {
        lv_timer_pause(s_needle_settle_timer);
        return;
    }
    const int32_t angle_x10 = s_pending_needle_angle_x10;
    s_pending_needle_angle_x10 = -1;
    if (angle_x10 == s_last_needle_angle_x10) {
        lv_timer_pause(s_needle_settle_timer);
        return;
    }
    s_last_needle_angle_x10 = angle_x10;
    lv_image_set_rotation(s_ui.needle, angle_x10);
    if (s_pending_needle_angle_x10 < 0) {
        lv_timer_pause(s_needle_settle_timer);
    }
}

static void queue_needle_rate(int32_t speed_mmps)
{
    const int32_t max_speed_mmps =
        LDASH_SPEED_MAX_KMH * LDASH_MMPS_PER_KPH;
    const int32_t bounded_speed_mmps = speed_mmps < 0 ? 0 :
        (speed_mmps > max_speed_mmps ? max_speed_mmps : speed_mmps);
    const int32_t angle_x10 = LDASH_SPEED_START_DEG * 10 +
        LDASH_SPEED_SWEEP_DEG * 10 * bounded_speed_mmps /
            max_speed_mmps;

    if ((angle_x10 == s_last_needle_angle_x10) ||
        (angle_x10 == s_pending_needle_angle_x10)) {
        return;
    }
    s_pending_needle_angle_x10 = angle_x10;
    if (s_needle_settle_timer == NULL) {
        s_needle_settle_timer = lv_timer_create(
            needle_settle_timer_cb, LV_DEF_REFR_PERIOD, NULL);
        if (s_needle_settle_timer == NULL) {
            s_last_needle_angle_x10 = angle_x10;
            lv_image_set_rotation(s_ui.needle, angle_x10);
            s_pending_needle_angle_x10 = -1;
        }
    } else {
        lv_timer_resume(s_needle_settle_timer);
        lv_timer_ready(s_needle_settle_timer);
    }
}

static void static_background_cover_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_COVER_CHECK) {
        return;
    }
    const lv_area_t *area = lv_event_get_cover_area(event);
    if ((area != NULL) &&
        (area->x1 >= 0) && (area->y1 >= 0) &&
        (area->x2 < LDASH_CANVAS_W) && (area->y2 < LDASH_CANVAS_H)) {
        /*
         * The packaged default and SD theme backgrounds are opaque ARGB8888.
         * Their alpha is checked by the asset generator. Advertising this
         * invariant prevents LVGL from drawing the root and screen fills again
         * underneath every damaged rectangle.
         */
        lv_event_set_cover_res(event, LV_COVER_RES_COVER);
    }
}

lv_obj_t *ldash_dashboard_create(lv_obj_t *parent)
{
    lv_obj_t *root = lv_obj_create(parent);
    s_ui.root = root;
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LDASH_CANVAS_W, LDASH_CANVAS_H);
    paint_solid(root, 0x05070a, LV_OPA_COVER);
    lv_obj_set_style_radius(root, 0, LV_PART_MAIN);
    lv_obj_remove_flag(root,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE |
                       LV_OBJ_FLAG_GESTURE_BUBBLE);

    s_ui.background = lv_image_create(root);
    lv_image_set_src(s_ui.background, &dashboard_bg_1024x600);
    lv_obj_set_pos(s_ui.background, 0, 0);
    lv_obj_remove_flag(s_ui.background, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_ui.background, static_background_cover_cb,
                        LV_EVENT_COVER_CHECK, NULL);


    s_ui.left_glow = make_glow(root, 0, &ldash_glow_left_a8);
    s_ui.right_glow = make_glow(root, LDASH_CANVAS_W - 64,
                                &ldash_glow_right_a8);
    edge_glow_states_init();
    /*
     * The development monitor is a sibling object above the dashboard root.
     * Put transient tell-tales on the LVGL top layer so the high-beam warning
     * remains visible instead of being covered by that monitor.
     */
    s_ui.christmas_lowbeam = make_christmas_icon(
        root, 82, 8, 0x36f45a, &ldash_christmas_lowbeam_a8, true);
    s_ui.highbeam_flash = make_warning_icon(
        root, 118, 8, &ldash_warning_highbeam_a8);
    s_ui.christmas_front_fog = make_christmas_icon(
        root, 880, 5, 0x36f45a, &ldash_christmas_front_fog_a8, true);
    s_ui.christmas_rear_fog = make_christmas_icon(
        root, 918, 5, 0xffb21f, &ldash_christmas_rear_fog_a8, true);
    s_ui.christmas_engine = make_christmas_icon(
        root, 117, 549, 0xffb21f, &ldash_christmas_engine_a8, true);
    s_ui.christmas_motorcycle = make_christmas_icon(
        root, 154, 549, 0x5de7e8, &ldash_christmas_motorcycle_a8, true);
    s_ui.christmas_bluetooth = make_christmas_icon(
        root, 916, 549, 0x5de7e8, &ldash_christmas_bluetooth_a8, false);
    s_ui.christmas_battery = make_christmas_icon(
        root, 948, 549, 0xff4353, &ldash_christmas_battery_a8, true);
    s_ui.abs_flash = make_warning_icon(
        root, 47, 552, &ldash_warning_abs_a8);
    s_ui.tc_flash = make_warning_icon(
        root, 83, 552, &ldash_warning_tc_a8);
    lv_obj_set_style_image_recolor(s_ui.highbeam_flash,
        lv_color_hex(0xf4f8ff), 0);
    lv_obj_set_style_image_recolor_opa(s_ui.highbeam_flash,
        LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(s_ui.abs_flash,
        lv_color_hex(0xffb21f), 0);
    lv_obj_set_style_image_recolor_opa(s_ui.abs_flash,
        LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(s_ui.tc_flash,
        lv_color_hex(0xffb21f), 0);
    lv_obj_set_style_image_recolor_opa(s_ui.tc_flash,
        LV_OPA_COVER, 0);
    lv_obj_add_flag(s_ui.highbeam_flash, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ui.abs_flash, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ui.tc_flash, LV_OBJ_FLAG_HIDDEN);
    s_highbeam_visible = false;
    s_abs_visible = false;
    s_tc_visible = false;

    /*
     * The runtime background has these seven lamps erased. Keep their native
     * physical appearance visible until Christmas mode explicitly owns them.
     */
    lv_obj_remove_flag(s_ui.christmas_lowbeam, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.christmas_front_fog, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.christmas_rear_fog, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.christmas_engine, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.christmas_motorcycle, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ui.christmas_bluetooth, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.christmas_battery, LV_OBJ_FLAG_HIDDEN);

    /*
     * The immutable reference already contains the ABS/TC/ECU/vehicle,
     * Bluetooth, and battery tell-tales. Do not instantiate duplicate status
     * images over those baked pixels. Telemetry remains available for future
     * animated or luminance-changing indicators.
     */
    s_ui.speed_value = make_value_label(
        root, &hack_72,
        LDASH_SPEED_VALUE_X, LDASH_SPEED_VALUE_Y,
        140, 72, 0xf2f4f7, LV_TEXT_ALIGN_CENTER);

    s_ui.power_value = lv_label_create(root);
    lv_obj_remove_style_all(s_ui.power_value);
    memcpy(s_power_text, "0", 2U);
    lv_label_set_text_static(s_ui.power_value, s_power_text);
    lv_label_set_long_mode(s_ui.power_value, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(s_ui.power_value, &hack_34, 0);
    lv_obj_set_style_text_letter_space(s_ui.power_value, -1, 0);
    lv_obj_set_style_text_color(s_ui.power_value,
                                lv_color_hex(0xf7f9fb), 0);
    lv_obj_set_pos(s_ui.power_value, 132, LDASH_POWER_VALUE_Y);
    lv_obj_set_size(s_ui.power_value, 104, 32);
    lv_obj_set_style_text_align(s_ui.power_value,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_left(s_ui.power_value, 0, 0);
    lv_obj_set_style_pad_right(s_ui.power_value, 0, 0);
    lv_obj_set_style_pad_top(s_ui.power_value, 0, 0);
    lv_obj_set_style_pad_bottom(s_ui.power_value, 0, 0);

    s_ui.clock = lv_label_create(root);
    lv_obj_remove_style_all(s_ui.clock);
    lv_label_set_text_static(s_ui.clock, s_clock_placeholder_text);
    lv_label_set_long_mode(s_ui.clock, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(s_ui.clock, &hack_34, 0);
    lv_obj_set_style_text_color(s_ui.clock,
                                lv_color_hex(0xf2f4f6), 0);
    lv_obj_set_pos(s_ui.clock, LDASH_CLOCK_X, LDASH_CLOCK_Y);
    lv_obj_set_size(s_ui.clock, LDASH_CLOCK_W, LDASH_CLOCK_H);
    lv_obj_set_style_text_align(s_ui.clock,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_left(s_ui.clock, 0, 0);
    lv_obj_set_style_pad_right(s_ui.clock, 0, 0);
    lv_obj_set_style_pad_top(s_ui.clock, 0, 0);
    lv_obj_set_style_pad_bottom(s_ui.clock, 0, 0);

    make_needle(root);
    set_needle_angle(0);

    s_ui.power_arc = lv_arc_create(root);
    lv_obj_remove_style_all(s_ui.power_arc);
    /* 83 px centreline + 8 px half-width = the SVG's 91 px outer edge. */
    lv_obj_set_size(s_ui.power_arc, 166, 166);
    lv_obj_set_pos(s_ui.power_arc, 101, 122);
    lv_arc_set_rotation(s_ui.power_arc, 135);
    lv_arc_set_bg_angles(s_ui.power_arc, 0, 270);
    lv_arc_set_range(s_ui.power_arc, 0, 3500);
    lv_arc_set_value(s_ui.power_arc, 0);
    lv_obj_set_style_arc_width(s_ui.power_arc, 16, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(s_ui.power_arc, 0, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ui.power_arc,
                               lv_color_hex(0xf4f7fa),
                               LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_ui.power_arc,
                             LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_ui.power_arc, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ui.power_arc, LV_OPA_TRANSP,
                            LV_PART_KNOB);
    lv_obj_set_style_border_width(s_ui.power_arc, 0, LV_PART_KNOB);
    lv_obj_remove_flag(s_ui.power_arc,
                       LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_ui.top_value = make_value_label(
        root, &hack_34,
        LDASH_TOP_VALUE_X, LDASH_TOP_VALUE_Y,
        LDASH_TOP_VALUE_W, LDASH_TOP_VALUE_H,
        0xf1f4f6, LV_TEXT_ALIGN_CENTER);
    s_ui.average_value = make_value_label(
        root, &hack_34,
        LDASH_AVERAGE_VALUE_X, LDASH_AVERAGE_VALUE_Y,
        LDASH_AVERAGE_VALUE_W, LDASH_AVERAGE_VALUE_H,
        0xf1f4f6, LV_TEXT_ALIGN_CENTER);
    s_ui.odometer_value = make_value_label(
        root, &hack_34,
        LDASH_ODOMETER_VALUE_X, LDASH_ODOMETER_VALUE_Y,
        LDASH_ODOMETER_VALUE_W, LDASH_ODOMETER_VALUE_H,
        0xeef2f4, LV_TEXT_ALIGN_CENTER);
    s_ui.battery_value = make_value_label(
        root, &hack_34,
        LDASH_BATTERY_VALUE_X, LDASH_BATTERY_VALUE_Y,
        LDASH_BATTERY_VALUE_W, LDASH_BATTERY_VALUE_H,
        0xf1f4f6, LV_TEXT_ALIGN_CENTER);
    s_ui.voltage_value = make_value_label(
        root, &hack_34,
        LDASH_VOLTAGE_VALUE_X, LDASH_VOLTAGE_VALUE_Y,
        LDASH_VOLTAGE_VALUE_W, LDASH_VOLTAGE_VALUE_H,
        0xf1f4f6, LV_TEXT_ALIGN_CENTER);
    s_ui.range_value = make_value_label(
        root, &hack_34,
        LDASH_RANGE_VALUE_X, LDASH_RANGE_VALUE_Y,
        LDASH_RANGE_VALUE_W, LDASH_RANGE_VALUE_H,
        0xea4d5a, LV_TEXT_ALIGN_CENTER);
    s_ui.peak_value = make_value_label(
        root, &hack_34,
        LDASH_PEAK_VALUE_X, LDASH_PEAK_VALUE_Y,
        LDASH_PEAK_VALUE_W, LDASH_PEAK_VALUE_H,
        0xeb4f5d, LV_TEXT_ALIGN_CENTER);
    s_ui.tire_f_value = make_value_label(
        root, &hack_17,
        LDASH_TIRE_F_VALUE_X, LDASH_TIRE_F_VALUE_Y,
        LDASH_TIRE_F_VALUE_W, LDASH_TIRE_F_VALUE_H,
        0xf2f5f7, LV_TEXT_ALIGN_CENTER);
    s_ui.tire_r_value = make_value_label(
        root, &hack_17,
        LDASH_TIRE_R_VALUE_X, LDASH_TIRE_R_VALUE_Y,
        LDASH_TIRE_R_VALUE_W, LDASH_TIRE_R_VALUE_H,
        0xf2f5f7, LV_TEXT_ALIGN_CENTER);
    s_ui.temp_f_tens = make_temp_digit(
        root, LDASH_TEMP_F_TENS_X, LDASH_TEMP_F_TENS_Y);
    s_ui.temp_f_ones = make_temp_digit(
        root, LDASH_TEMP_F_ONES_X, LDASH_TEMP_F_ONES_Y);
    s_ui.temp_r_tens = make_temp_digit(
        root, LDASH_TEMP_R_TENS_X, LDASH_TEMP_R_TENS_Y);
    s_ui.temp_r_ones = make_temp_digit(
        root, LDASH_TEMP_R_ONES_X, LDASH_TEMP_R_ONES_Y);
    set_temp_placeholder(s_ui.temp_f_tens, s_ui.temp_f_ones);
    set_temp_placeholder(s_ui.temp_r_tens, s_ui.temp_r_ones);

    media_create(root);
    christmas_button_create(root);

    lv_obj_move_foreground(s_ui.left_glow);
    lv_obj_move_foreground(s_ui.right_glow);
    lv_obj_move_foreground(s_ui.power_arc);
    lv_obj_move_foreground(s_ui.needle);
    lv_obj_move_foreground(s_ui.speed_value);
    lv_obj_move_foreground(s_ui.power_value);
    lv_obj_move_foreground(s_ui.top_value);
    lv_obj_move_foreground(s_ui.average_value);
    lv_obj_move_foreground(s_ui.odometer_value);
    lv_obj_move_foreground(s_ui.battery_value);
    lv_obj_move_foreground(s_ui.voltage_value);
    lv_obj_move_foreground(s_ui.range_value);
    lv_obj_move_foreground(s_ui.peak_value);
    lv_obj_move_foreground(s_ui.tire_f_value);
    lv_obj_move_foreground(s_ui.tire_r_value);
    lv_obj_move_foreground(s_ui.temp_f_tens);
    lv_obj_move_foreground(s_ui.temp_f_ones);
    lv_obj_move_foreground(s_ui.temp_r_tens);
    lv_obj_move_foreground(s_ui.temp_r_ones);
    lv_obj_move_foreground(s_ui.media_card);
    lv_obj_move_foreground(s_ui.clock);
    lv_obj_move_foreground(s_ui.christmas_button);
    lv_obj_move_foreground(s_ui.abs_flash);
    lv_obj_move_foreground(s_ui.tc_flash);
    lv_obj_move_foreground(s_ui.highbeam_flash);
    return root;
}

bool ldash_set_theme_images(const lv_image_dsc_t *background,
                            const lv_image_dsc_t *needle)
{
    if ((background == NULL) || (needle == NULL) ||
        (s_ui.background == NULL) || (s_ui.needle == NULL)) {
        return false;
    }
    lv_image_set_src(s_ui.background, background);
    lv_image_set_src(s_ui.needle, needle);
    if ((needle->header.w == 62U) && (needle->header.h == 208U)) {
        /* Older SD cards remain usable while the trimmed asset rolls out. */
        lv_obj_set_pos(s_ui.needle, 481, 104);
        lv_image_set_pivot(s_ui.needle, 31, 182);
    } else {
        lv_obj_set_pos(s_ui.needle, LDASH_NEEDLE_X, LDASH_NEEDLE_Y);
        lv_image_set_pivot(s_ui.needle,
                           LDASH_NEEDLE_PIVOT_X,
                           LDASH_NEEDLE_PIVOT_Y);
    }
    lv_obj_invalidate(s_ui.root);
    return true;
}

static void edge_glow_refresh(void)
{
    if (s_turn_left_active || s_turn_right_active) {
        /*
         * Turn indication owns both edge zones. The requested side blinks
         * green; the opposite side stays dark. No red high-speed warning may
         * appear on either edge until the turn completes.
         */
        s_edge_mode = LDASH_EDGE_TURN;
        s_warning_left_visible = false;
        s_warning_right_visible = false;
        s_left_glow_state.target_color = 0x66ff48;
        s_right_glow_state.target_color = 0x66ff48;
        s_left_glow_state.target_visible =
            s_turn_left_active && s_turn_blink_visible;
        s_right_glow_state.target_visible =
            s_turn_right_active && s_turn_blink_visible;
    } else if (s_warning_active) {
        if (s_edge_mode != LDASH_EDGE_WARNING) {
            s_warning_left_visible = true;
            s_warning_right_visible = true;
        }
        s_edge_mode = LDASH_EDGE_WARNING;
        s_left_glow_state.target_color = 0xff2038;
        s_right_glow_state.target_color = 0xff2038;
        s_left_glow_state.target_visible = s_warning_left_visible;
        s_right_glow_state.target_visible = s_warning_right_visible;
    } else {
        s_edge_mode = LDASH_EDGE_OFF;
        s_warning_left_visible = false;
        s_warning_right_visible = false;
        s_left_glow_state.target_color = 0x66ff48;
        s_right_glow_state.target_color = 0x66ff48;
        s_left_glow_state.target_visible = false;
        s_right_glow_state.target_visible = false;
    }
    edge_glow_commit();
}

static void warning_flash_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_warning_active) {
        return;
    }
    if (s_turn_left_active || s_turn_right_active) {
        edge_glow_refresh();
        return;
    }
    if (s_edge_mode != LDASH_EDGE_WARNING) {
        edge_glow_refresh();
        return;
    }
    s_warning_left_visible = !s_warning_left_visible;
    s_warning_right_visible = !s_warning_right_visible;
    edge_glow_refresh();
}

static void turn_blink_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    s_turn_blink_visible = !s_turn_blink_visible;
    edge_glow_refresh();
}

void ldash_set_values_deci(lv_obj_t *dashboard, int speed_deci, int power)
{
    const int32_t max_speed_deci = LDASH_SPEED_MAX_KMH * 10;
    const int32_t bounded_speed_deci = speed_deci < 0 ? 0 :
        (speed_deci > max_speed_deci ? max_speed_deci : speed_deci);
    const int32_t bounded_power = power < 0 ? 0 :
        (power > 3500 ? 3500 : power);
    (void)dashboard;
    if (bounded_speed_deci != s_last_speed_deci) {
        const int32_t bounded_speed = bounded_speed_deci / 10;
        if (bounded_speed != s_last_speed_label) {
            snprintf(s_speed_text, sizeof(s_speed_text), "%ld",
                     (long)bounded_speed);
            lv_label_set_text_static(s_ui.speed_value, s_speed_text);
            s_last_speed_label = bounded_speed;
        }
        s_last_speed_deci = bounded_speed_deci;
    }

    const bool warning_active =
        bounded_speed_deci > LDASH_SPEED_WARNING_KMH * 10;
    if (warning_active != s_warning_active) {
        s_warning_active = warning_active;
        edge_glow_refresh();
    }
    if (bounded_power != s_last_power) {
        const int32_t display_power = bounded_power - bounded_power % 10;

        if (display_power != s_last_power_arc) {
            lv_arc_set_value(s_ui.power_arc, display_power);
            s_last_power_arc = display_power;
        }
        if (display_power != s_last_power_label) {
            snprintf(s_power_text, sizeof(s_power_text), "%ld",
                     (long)display_power);
            lv_label_set_text_static(s_ui.power_value, s_power_text);
            s_last_power_label = display_power;
        }
        s_last_power = bounded_power;
    }
}

void ldash_set_values(lv_obj_t *dashboard, int speed, int power)
{
    const int32_t speed_mmps = speed * LDASH_MMPS_PER_KPH;

    ldash_set_values_deci(dashboard, speed * 10, power);
    queue_needle_rate(speed_mmps);
    update_speed_effects(speed_mmps, lv_tick_get());
}

void ldash_set_clock(lv_obj_t *dashboard, int hour, int minute)
{
    const int32_t current_minute = hour * 60 + minute;

    (void)dashboard;
    if (current_minute == s_last_minute) {
        return;
    }
    s_last_minute = current_minute;
    snprintf(s_clock_text, sizeof(s_clock_text), "%02d:%02d", hour, minute);
    lv_label_set_text_static(s_ui.clock, s_clock_text);
}


void ldash_set_turn_signals(lv_obj_t *dashboard, bool left, bool right)
{
    if (left && right) {
        /* The V0 protocol rejects simultaneous turn intents. */
        left = false;
        right = false;
    }
    const bool changed = (left != s_turn_left_active) ||
                         (right != s_turn_right_active);
    const bool left_rising = left && !s_turn_left_active;
    const bool right_rising = right && !s_turn_right_active;
    (void)dashboard;
    s_turn_left_active = left;
    s_turn_right_active = right;
    if (!changed) {
        return;
    }
    if ((left || right) && (s_turn_blink_timer != NULL)) {
        if (left_rising) {
            s_turn_blink_visible = true;
        }
        if (right_rising) {
            s_turn_blink_visible = true;
        }
        lv_timer_set_period(s_turn_blink_timer, LDASH_TURN_BLINK_MS);
        lv_timer_resume(s_turn_blink_timer);
        lv_timer_ready(s_turn_blink_timer);
    }
    if (!left && !right && (s_turn_blink_timer != NULL)) {
        lv_timer_pause(s_turn_blink_timer);
    }
    edge_glow_refresh();
}

void ldash_set_link_state(lv_obj_t *dashboard, bool data_present, bool stale)
{
    (void)dashboard;
    if (data_present && !stale) {
        return;
    }

    decel_alternate_stop();
    if (!data_present && !s_placeholder_visible) {
        lv_label_set_text_static(s_ui.speed_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.power_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.top_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.average_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.odometer_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.battery_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.voltage_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.range_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.peak_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.tire_f_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.tire_r_value, s_placeholder_text);
        lv_label_set_text_static(s_ui.clock, s_clock_placeholder_text);
        set_temp_placeholder(s_ui.temp_f_tens, s_ui.temp_f_ones);
        set_temp_placeholder(s_ui.temp_r_tens, s_ui.temp_r_ones);
        reset_speed_effect_windows();
        s_last_speed_deci = -1;
        s_last_speed_label = -1;
        s_placeholder_visible = true;
        reset_visual_history();
        set_needle_angle(0);
        lv_arc_set_value(s_ui.power_arc, 0);
    }

    s_turn_left_active = false;
    s_turn_right_active = false;
    s_turn_blink_visible = false;
    s_warning_active = false;
    s_warning_left_visible = false;
    s_warning_right_visible = false;
    s_edge_mode = LDASH_EDGE_OFF;
    s_highbeam_armed = true;
    reset_speed_effects();

    if (s_turn_blink_timer != NULL) {
        lv_timer_pause(s_turn_blink_timer);
    }
    if (s_speed_warning_timer != NULL) {
        lv_timer_pause(s_speed_warning_timer);
    }
    if (s_needle_settle_timer != NULL) {
        lv_timer_pause(s_needle_settle_timer);
    }
    if (s_decel_timer != NULL) {
        lv_timer_pause(s_decel_timer);
    }
    if (s_highbeam_timer != NULL) {
        lv_timer_delete(s_highbeam_timer);
        s_highbeam_timer = NULL;
    }

    peak_shed_reset();
    s_left_glow_state.target_color = 0x66ff48;
    s_right_glow_state.target_color = 0x66ff48;
    s_left_glow_state.target_visible = false;
    s_right_glow_state.target_visible = false;
    edge_glow_state_apply_all();
    warning_highbeam_set(false);
    warning_abs_tc_set(false, false);
    christmas_tell_tales_native();
    s_christmas_mode_pending = false;
    s_christmas_mode_enabled = false;
}

void ldash_recover_from_stale(lv_obj_t *dashboard)
{
    (void)dashboard;
    decel_alternate_stop();
    if ((s_speed_warning_timer != NULL) &&
        lv_timer_get_paused(s_speed_warning_timer)) {
        lv_timer_resume(s_speed_warning_timer);
        lv_timer_ready(s_speed_warning_timer);
    }
    reset_speed_effect_windows();
    /* Reconnects at high speed wait for a sub-47 km/h fall before flashing. */
    s_highbeam_armed = false;
}

void ldash_set_telemetry(lv_obj_t *dashboard,
                         const ldash_telemetry_t *telemetry)
{
    lv_timer_t *speed_warning_timer;
    const uint32_t now_ms = lv_tick_get();

    if (telemetry == NULL) {
        return;
    }
    s_bluetooth_connected = telemetry->bluetooth_connected != 0U;
    if (s_decel_cycle_active &&
        (int32_t)(now_ms - s_decel_cycle_deadline_ms) >= 0) {
        warning_abs_tc_set(false, false);
        s_decel_cycle_active = false;
        s_decel_tick = 0U;
        if (s_decel_timer != NULL) {
            lv_timer_pause(s_decel_timer);
        }
    }
    if (s_placeholder_visible) {
        reset_visual_history();
        s_needle_settle_timer = NULL;
        s_placeholder_visible = false;
    }
    speed_warning_timer = s_speed_warning_timer;
    if ((speed_warning_timer != NULL) &&
        lv_timer_get_paused(speed_warning_timer)) {
        lv_timer_resume(speed_warning_timer);
        lv_timer_ready(speed_warning_timer);
    }
    ldash_set_values_deci(dashboard, telemetry->speed_deci_kmh,
                          telemetry->power_w);
    queue_needle_rate(telemetry->speed_mmps);
    if (telemetry->christmas != 0U) {
        /*
         * Christmas mode owns the tell-tales. Derive independent phases from
         * the V0 sequence so the lamps visibly chatter instead of sharing one
         * global tick pattern.
         */
        warning_highbeam_set(false);
        /*
         * Keep the two ABS/TC indicators active in Christmas mode, using the
         * same 250 ms alternation and bright-amber masks as the normal
         * deceleration warning.
         */
        if (s_decel_timer == NULL) {
            decel_alternate_begin();
        } else {
            if (!s_decel_cycle_active || (s_decel_tick >= 4U)) {
                s_decel_tick = 0U;
                lv_timer_ready(s_decel_timer);
            }
            s_decel_cycle_active = true;
            s_decel_cycle_deadline_ms = UINT32_MAX;
            lv_timer_resume(s_decel_timer);
        }
        s_speed_history_count = 0U;
        memset(s_speed_history_mmps, 0, sizeof(s_speed_history_mmps));
        s_decel_window_active = false;
        s_highbeam_armed = false;
        if (s_highbeam_timer != NULL) {
            lv_timer_delete(s_highbeam_timer);
            s_highbeam_timer = NULL;
        }
        s_warning_active = false;
        edge_glow_refresh();
        ldash_set_christmas_tell_tales(true, telemetry->lowbeam != 0U,
                                       telemetry->christmas_aux);
    } else {
        if (s_highbeam_timer != NULL) {
            lv_timer_delete(s_highbeam_timer);
            s_highbeam_timer = NULL;
        }
        s_highbeam_armed = false;
        update_speed_effects(telemetry->speed_mmps, lv_tick_get());
        if (telemetry->warning && !s_warning_active) {
            s_warning_active = true;
            edge_glow_refresh();
        } else if (!telemetry->warning &&
                   (telemetry->speed_deci_kmh <=
                    LDASH_SPEED_WARNING_KMH * 10)) {
            s_warning_active = false;
            edge_glow_refresh();
        }
        christmas_tell_tales_native();
        warning_highbeam_set(telemetry->warning && !s_turn_left_active &&
                             !s_turn_right_active &&
                             (lv_tick_get() & 0x180U) != 0U);
        /*
         * A 250 ms deceleration state must own the two masks until its
         * four-state sequence completes. Telemetry arrives every 10 ms and
         * otherwise immediately overwrites each newly shown warning.
         */
        if (!s_decel_cycle_active) {
            if (telemetry->abs_fault) {
                warning_abs_tc_set((lv_tick_get() & 0x100U) == 0U,
                                   (lv_tick_get() & 0x100U) != 0U);
            } else if (telemetry->tyre_alert) {
                warning_abs_tc_set((lv_tick_get() & 0x080U) == 0U,
                                   (lv_tick_get() & 0x080U) != 0U);
            } else {
                warning_abs_tc_set(false, false);
            }
        }
    }
    ldash_set_turn_signals(dashboard,
                           telemetry->turn_left != 0U,
                           telemetry->turn_right != 0U);

    /*
     * Every label owns an independent, permanent text buffer. Passing a
     * shared stack buffer to lv_label_set_text_static() leaves dangling text
     * pointers after this function returns.
     */
    if (telemetry->top_speed_deci_kmh / 10 != s_last_top) {
        s_last_top = telemetry->top_speed_deci_kmh / 10;
        snprintf(s_top_text, sizeof(s_top_text), "%ld", (long)s_last_top);
        lv_label_set_text_static(s_ui.top_value, s_top_text);
    }
    if (telemetry->average_speed_deci_kmh / 10 != s_last_average) {
        s_last_average = telemetry->average_speed_deci_kmh / 10;
        snprintf(s_average_text, sizeof(s_average_text), "%ld",
                 (long)s_last_average);
        lv_label_set_text_static(s_ui.average_value, s_average_text);
    }
    if ((int32_t)(telemetry->odometer_dm / 1000U) !=
        s_last_odometer_decikm) {
        s_last_odometer_decikm = (int32_t)(telemetry->odometer_dm / 1000U);
        snprintf(s_odometer_text, sizeof(s_odometer_text), "%lu.%01lu",
                 (unsigned long)(telemetry->odometer_dm / 10000U),
                 (unsigned long)((telemetry->odometer_dm % 10000U) /
                                 1000U));
        lv_label_set_text_static(s_ui.odometer_value, s_odometer_text);
    }
    if ((int32_t)((telemetry->battery_permille + 5U) / 10U) !=
        s_last_battery) {
        s_last_battery =
            (int32_t)((telemetry->battery_permille + 5U) / 10U);
        snprintf(s_battery_text, sizeof(s_battery_text), "%ld",
                 (long)s_last_battery);
        lv_label_set_text_static(s_ui.battery_value, s_battery_text);
    }
    if ((int32_t)(telemetry->voltage_mv / 100U) !=
        s_last_voltage_dv) {
        s_last_voltage_dv = (int32_t)(telemetry->voltage_mv / 100U);
        snprintf(s_voltage_text, sizeof(s_voltage_text), "%lu.%01lu",
                 (unsigned long)(telemetry->voltage_mv / 1000U),
                 (unsigned long)((telemetry->voltage_mv % 1000U) / 100U));
        lv_label_set_text_static(s_ui.voltage_value, s_voltage_text);
    }
    if ((int32_t)telemetry->range_100m != s_last_range) {
        s_last_range = (int32_t)telemetry->range_100m;
        snprintf(s_range_text, sizeof(s_range_text), "%lu.%01lu",
                 (unsigned long)(telemetry->range_100m / 10U),
                 (unsigned long)(telemetry->range_100m % 10U));
        lv_label_set_text_static(s_ui.range_value, s_range_text);
    }
    if ((int32_t)telemetry->peak_power_w != s_last_peak) {
        s_last_peak = (int32_t)telemetry->peak_power_w;
        snprintf(s_peak_text, sizeof(s_peak_text), "%ld",
                 (long)s_last_peak);
        lv_label_set_text_static(s_ui.peak_value, s_peak_text);
    }
    if ((int32_t)((telemetry->tire_f_bar_x100 + 5U) / 10U) !=
        s_last_tire_f) {
        s_last_tire_f =
            (int32_t)((telemetry->tire_f_bar_x100 + 5U) / 10U);
        snprintf(s_tire_f_text, sizeof(s_tire_f_text), "%lu.%01lu",
                 (unsigned long)(s_last_tire_f / 10),
                 (unsigned long)(s_last_tire_f % 10));
        lv_label_set_text_static(s_ui.tire_f_value, s_tire_f_text);
    }
    if ((int32_t)((telemetry->tire_r_bar_x100 + 5U) / 10U) !=
        s_last_tire_r) {
        s_last_tire_r =
            (int32_t)((telemetry->tire_r_bar_x100 + 5U) / 10U);
        snprintf(s_tire_r_text, sizeof(s_tire_r_text), "%lu.%01lu",
                 (unsigned long)(s_last_tire_r / 10),
                 (unsigned long)(s_last_tire_r % 10));
        lv_label_set_text_static(s_ui.tire_r_value, s_tire_r_text);
    }
    if ((int32_t)telemetry->tire_f_temp_c != s_last_temp_f) {
        s_last_temp_f = telemetry->tire_f_temp_c;
        if (s_last_temp_f < 0) {
            set_temp_placeholder(s_ui.temp_f_tens, s_ui.temp_f_ones);
        } else {
            set_temp_digits(s_ui.temp_f_tens, s_ui.temp_f_ones,
                            s_last_temp_f);
        }
    }
    if ((int32_t)telemetry->tire_r_temp_c != s_last_temp_r) {
        s_last_temp_r = telemetry->tire_r_temp_c;
        if (s_last_temp_r < 0) {
            set_temp_placeholder(s_ui.temp_r_tens, s_ui.temp_r_ones);
        } else {
            set_temp_digits(s_ui.temp_r_tens, s_ui.temp_r_ones,
                            s_last_temp_r);
        }
    }
    ldash_set_clock(dashboard, telemetry->hour, telemetry->minute);
}

lv_timer_t *ldash_start_turn_indicator(void)
{
    static bool warning_timer_started;

    if (!warning_timer_started) {
        warning_timer_started = true;
        s_speed_warning_timer = lv_timer_create(
            warning_flash_timer_cb, LDASH_SPEED_WARNING_FLASH_MS, NULL);
    }
    if (s_turn_blink_timer == NULL) {
        s_turn_blink_timer = lv_timer_create(turn_blink_timer_cb,
                                             LDASH_TURN_BLINK_MS, NULL);
        if (s_turn_blink_timer != NULL) {
            lv_timer_set_repeat_count(s_turn_blink_timer, -1);
            lv_timer_pause(s_turn_blink_timer);
        }
    }
    return s_turn_blink_timer;
}

lv_obj_t *ldash_load_screen(void)
{
    lv_obj_t *screen = lv_obj_create(NULL);
    paint_solid(screen, 0x05070a, LV_OPA_COVER);
    lv_obj_set_style_radius(screen, 0, LV_PART_MAIN);
    ldash_dashboard_create(screen);
    (void)ldash_start_turn_indicator();
    lv_screen_load(screen);
    return screen;
}
