#ifndef LDASH_DASHBOARD_H
#define LDASH_DASHBOARD_H

#include "lvgl.h"

#ifndef LV_VERSION_CHECK
#error "Include this component after lvgl.h / lv_conf.h is available."
#endif

typedef struct {
    /* The label uses deci-km/h; the needle consumes the unquantized V0 rate. */
    int32_t speed_deci_kmh;
    int32_t speed_mmps;
    int32_t power_w;
    int32_t top_speed_deci_kmh;
    int32_t average_speed_deci_kmh;
    uint32_t odometer_dm;
    uint32_t range_100m;
    uint32_t peak_power_w;
    uint32_t voltage_mv;
    uint16_t battery_permille;
    uint16_t tire_f_bar_x100;
    uint16_t tire_r_bar_x100;
    int8_t tire_f_temp_c;
    int8_t tire_r_temp_c;
    uint8_t hour;
    uint8_t minute;
    uint8_t turn_left;
    uint8_t turn_right;
    uint8_t bluetooth_connected;
    uint8_t gps_fix;
    uint8_t battery_alert;
    uint8_t abs_fault;
    uint8_t abs_off;
    uint8_t tyre_alert;
    uint8_t warning;
    uint8_t lowbeam;
    uint8_t christmas;
    uint8_t status_flags_high;
    uint8_t christmas_aux;
    uint16_t turn_phase_ms;
    uint8_t turn_phase_present;
} ldash_telemetry_t;

typedef enum {
    LDASH_MEDIA_DISCONNECTED = 0,
    LDASH_MEDIA_CONNECTED_IDLE,
    LDASH_MEDIA_PLAYING,
    LDASH_MEDIA_PAUSED,
} ldash_media_playback_t;

typedef struct {
    ldash_media_playback_t playback;
    const char *title;
    const char *artist;
    const void *cover_art;
    uint32_t position_ms;
    uint32_t duration_ms;
    bool title_known;
    bool artist_known;
    bool position_known;
    bool duration_known;
} ldash_media_state_t;

typedef enum {
    LDASH_MEDIA_ACTION_PREVIOUS = 0,
    LDASH_MEDIA_ACTION_TOGGLE,
    LDASH_MEDIA_ACTION_NEXT,
} ldash_media_action_t;

typedef void (*ldash_christmas_mode_cb_t)(bool enabled, void *user_data);

typedef void (*ldash_media_action_cb_t)(ldash_media_action_t action,
                                        void *user_data);

lv_obj_t *ldash_dashboard_create(lv_obj_t *parent);
lv_obj_t *ldash_load_screen(void);
lv_timer_t *ldash_start_turn_indicator(void);
void ldash_set_turn_signals(lv_obj_t *dashboard, bool left, bool right);
void ldash_set_link_state(lv_obj_t *dashboard, bool data_present, bool stale);
void ldash_recover_from_stale(lv_obj_t *dashboard);
void ldash_set_telemetry(lv_obj_t *dashboard,
                         const ldash_telemetry_t *telemetry);
void ldash_set_values(lv_obj_t *dashboard, int speed_kmh, int power_w);
void ldash_set_values_deci(lv_obj_t *dashboard, int speed_deci_kmh,
                           int power_w);
void ldash_set_clock(lv_obj_t *dashboard, int hour, int minute);
void ldash_set_media_state(lv_obj_t *dashboard,
                           const ldash_media_state_t *state);
void ldash_set_media_interactive(bool enabled);
void ldash_set_media_action_cb(ldash_media_action_cb_t callback,
                               void *user_data);
void ldash_set_christmas_mode_cb(ldash_christmas_mode_cb_t callback,
                                 void *user_data);
bool ldash_set_christmas_mode(bool enabled);
void ldash_christmas_mode_request_failed(void);

#endif
