/**
 * @file dashboard_app.c
 * @brief G32S105 dashboard application entry point.
 *
 * LVGL, the 1024x600 panel and the direct DPU framebuffers are initialized
 * here. Product UI is owned by the LDASH dashboard component.
 */
#include "ldash_dashboard.h"
#include "dashboard_audio_service.h"
#include "dashboard_command_service.h"
#include "im_config.h"
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
#include "dashboard_bt_media_service.h"
#endif
#include "dashboard_link.h"
#include "dashboard_data_paths.h"
#include "dashboard_power_service.h"
#include "dashboard_splash.h"
#include "ldash_internal.h"

#include <stdint.h>
#include <string.h>

#include "board_lcd.h"
#include "board_pins.h"
#include "hal_cpm.h"
#include "im_error.h"
#include "fb.h"
#include "im_log.h"
#include "im_time.h"
#include "lcd_fw070tft_v40m12.h"
#include "lv_port_disp.h"
#include "lv_port_lvgl_mutex.h"
#include "lvgl.h"
#include "lds_symbol.h"

#include "os/thread.h"

#define UI_STACK_BYTES       (24U * 1024U)
#define UI_IDLE_SLEEP_MS     1U
#define UI_DATA_PERIOD_MS    10U
#define UI_MEDIA_PERIOD_MS   250U
#define MEDIA_BACKWARD_REJECT_MS 2000U
#define MEDIA_END_RESTART_GUARD_MS 3000U

typedef enum {
    MEDIA_CLOCK_NONE = 0,
    MEDIA_CLOCK_PHONE,
    MEDIA_CLOCK_ZERO_FALLBACK,
} media_clock_mode_t;

error_code_t dashboard_run(void);

static lcd_panel_t s_panel;
static lv_obj_t *s_ldash;
static uint32_t s_last_applied_sequence;
static bool s_has_applied_sequence;
static bool s_link_was_fresh;
static bool s_link_has_data;
static bool s_christmas_mode_active;
static uint32_t s_last_media_revision;
static bool s_media_revision_initialized;
static bool s_media_controls_enabled;
static bool s_media_controls_initialized;
static bool s_media_position_known;
static uint32_t s_media_duration_ms;
static bool s_media_duration_valid;
static uint32_t s_media_position_base_ms;
static uint64_t s_media_position_base_us;
static media_clock_mode_t s_media_clock_mode;
static bool s_media_clock_running;
static uint32_t s_media_last_reported_position_ms;
static bool s_media_last_reported_position_valid;
static uint32_t s_media_clock_revision;
static bool s_media_clock_revision_valid;
static dashboard_bt_playback_t s_media_stable_playback;
static bool s_media_stable_playback_valid;
static char s_media_track_title[DASHBOARD_BT_MEDIA_TEXT_MAX];
static bool s_media_track_valid;
static uint32_t s_media_track_generation;
static bool s_media_track_generation_valid;
static uint32_t s_media_zero_run;
static bool s_bluetooth_connected;
static bool s_media_connection_initialized;
static bool s_media_connection_connected;
static volatile bool s_dashboard_active;
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
static bool s_bluetooth_boot_started;

static void media_poll_timer_cb(lv_timer_t *timer);

static void media_action_cb(ldash_media_action_t action, void *user_data)
{
    error_code_t ret = IM_OK;

    (void)user_data;
    switch (action) {
    case LDASH_MEDIA_ACTION_PREVIOUS:
        ret = dashboard_bt_media_service_previous();
        break;
    case LDASH_MEDIA_ACTION_TOGGLE:
        ret = dashboard_bt_media_service_toggle_play_pause();
        break;
    case LDASH_MEDIA_ACTION_NEXT:
        ret = dashboard_bt_media_service_next();
        break;
    default:
        ret = IM_ERR_UNSUPPORTED;
        break;
    }
    if (ret != IM_OK) {
        IM_LOGW("media control rejected action=%d ret=%d",
                (int)action, (int)ret);
    }
}

static uint32_t media_clock_read(uint64_t now_us)
{
    uint64_t elapsed_ms;

    if (!s_media_position_known) {
        return 0U;
    }
    elapsed_ms = s_media_clock_running ?
        (now_us - s_media_position_base_us) / 1000ULL : 0ULL;
    return (uint32_t)((uint64_t)s_media_position_base_ms + elapsed_ms);
}

static void media_clock_anchor(uint32_t position_ms, uint64_t now_us,
                               media_clock_mode_t mode, bool running)
{
    s_media_position_base_ms = position_ms;
    s_media_position_base_us = now_us;
    s_media_clock_mode = mode;
    s_media_clock_running = running;
    s_media_position_known = true;
}

static void media_clock_progress_from_phone(
    uint32_t position_ms, uint64_t now_us, bool running)
{
    /*
     * A new absolute phone position is the authoritative base. Keep the
     * existing local anchor when the source merely repeats its last sample;
     * replaying the old base time there would make identical snapshots look
     * like backward jumps.
     */
    if (s_media_position_known && (s_media_position_base_ms == position_ms)) {
        if (running) {
            s_media_position_base_ms = position_ms;
            s_media_position_base_us = now_us;
            s_media_clock_mode = MEDIA_CLOCK_PHONE;
            s_media_clock_running = true;
        }
        return;
    }
    media_clock_anchor(position_ms, now_us,
                       position_ms == 0U ? MEDIA_CLOCK_ZERO_FALLBACK :
                                           MEDIA_CLOCK_PHONE,
                       running);
}

static bool media_track_generation_apply(
    const dashboard_bt_player_snapshot_t *player)
{
    bool changed;

    if (!s_media_track_generation_valid) {
        s_media_track_generation = player->track_generation;
        s_media_track_generation_valid = true;
        return false;
    }
    changed = player->track_generation != s_media_track_generation;
    s_media_track_generation = player->track_generation;
    return changed;
}

static void media_track_title_refresh(
    const dashboard_bt_player_snapshot_t *player)
{
    if (!player->metadata_known || player->title[0] == '\0') {
        return;
    }
    (void)snprintf(s_media_track_title, sizeof(s_media_track_title), "%s",
                   player->title);
    s_media_track_valid = true;
}

static void media_poll_timer_cb(lv_timer_t *timer)
{
    dashboard_bt_media_status_t bt;
    dashboard_bt_player_snapshot_t player;
    ldash_media_state_t state;
    ldash_media_playback_t playback;
    dashboard_bt_playback_t stable_playback;
    uint64_t now_us;
    uint32_t interpolated_position_ms;
    bool playback_transition;
    bool track_changed;
    bool resume_from_nonplaying;
    bool new_sample;

    (void)timer;
    dashboard_bt_media_service_get_status(&bt);
    dashboard_bt_media_service_get_player(&player);
    s_bluetooth_connected = bt.connected;
    const bool connection_changed =
        !s_media_connection_initialized ||
        (bt.connected != s_media_connection_connected);
    s_media_connection_connected = bt.connected;
    s_media_connection_initialized = true;
    {
        /*
         * The AVRCP channel is usable as soon as it is connected. Some phones
         * do not answer PLAY_STATUS or metadata queries while idle, so gating
         * transport controls on those optional responses makes the UI buttons
         * look dead even though the peer accepts AVRCP operations.
         */
        const bool controls_enabled = player.controller_connected;

        if (!s_media_controls_initialized ||
            (controls_enabled != s_media_controls_enabled)) {
            s_media_controls_enabled = controls_enabled;
            s_media_controls_initialized = true;
            ldash_set_media_interactive(controls_enabled);
        }
    }
    if (player.controller_connected && player.status_known) {
        /*
         * AVRCP is authoritative once it has supplied a stable play state.
         * A2DP can continue draining its local buffer briefly after PAUSE,
         * so packet flow alone must not mask a real phone-side pause.
         */
        stable_playback = player.playback;
    } else if (bt.streaming) {
        /*
         * A2DP becomes authoritative as soon as real media packets flow.
         * Phones do not always answer GetPlayStatus while their player is
         * active, so an older AVRCP STOPPED value must not leave the UI on
         * "waiting to play" during actual playback.
         */
        stable_playback = DASHBOARD_BT_PLAYBACK_PLAYING;
    } else if (player.controller_connected &&
               s_media_stable_playback_valid) {
        stable_playback = s_media_stable_playback;
    } else if (player.controller_connected) {
        stable_playback = bt.streaming ?
            DASHBOARD_BT_PLAYBACK_PLAYING :
            DASHBOARD_BT_PLAYBACK_STOPPED;
    } else {
        stable_playback = DASHBOARD_BT_PLAYBACK_UNKNOWN;
    }
    now_us = sys_time_get_us();
    if (player.status_known && player.position_known) {
        /*
         * metadata and status are independent AVRCP responses. Once a fresh
         * status reply carries position, use it immediately even when its
         * generic revision happens to match a prior metadata-only publish.
         */
        s_media_clock_revision_valid = false;
    }
    media_track_title_refresh(&player);
    track_changed = media_track_generation_apply(&player);
    if (!bt.connected) {
        s_media_clock_revision_valid = false;
        s_media_last_reported_position_valid = false;
        s_media_clock_mode = MEDIA_CLOCK_NONE;
        s_media_position_known = false;
        s_media_clock_running = false;
        s_media_duration_ms = 0U;
        s_media_duration_valid = false;
        s_media_track_valid = false;
        s_media_track_generation_valid = false;
        s_media_stable_playback_valid = false;
        s_media_zero_run = 0U;
        interpolated_position_ms = 0U;
        playback = LDASH_MEDIA_DISCONNECTED;
        goto publish_media_state;
    } else if (track_changed) {
        s_media_last_reported_position_valid = false;
        s_media_zero_run = 0U;
        s_media_duration_ms = 0U;
        s_media_duration_valid = false;
        media_clock_anchor(
            0U, now_us, MEDIA_CLOCK_ZERO_FALLBACK,
            stable_playback == DASHBOARD_BT_PLAYBACK_PLAYING);
        s_media_clock_revision_valid = false;
    }

    playback_transition = !s_media_stable_playback_valid ||
        (stable_playback != s_media_stable_playback);
    interpolated_position_ms = media_clock_read(now_us);
    resume_from_nonplaying =
        s_media_stable_playback_valid &&
        (s_media_stable_playback != DASHBOARD_BT_PLAYBACK_PLAYING) &&
        (stable_playback == DASHBOARD_BT_PLAYBACK_PLAYING);
    if (playback_transition) {
        if (stable_playback != DASHBOARD_BT_PLAYBACK_PLAYING) {
            if (s_media_position_known) {
                s_media_position_base_ms = interpolated_position_ms;
                s_media_position_base_us = now_us;
            }
            s_media_clock_running = false;
        } else if (!s_media_position_known) {
            media_clock_anchor(0U, now_us, MEDIA_CLOCK_ZERO_FALLBACK, true);
        } else {
            s_media_position_base_us = now_us;
            s_media_clock_running = true;
        }
        s_media_stable_playback = stable_playback;
        s_media_stable_playback_valid = true;
    }

    new_sample = !s_media_clock_revision_valid ||
        (player.revision != s_media_clock_revision);
    if (new_sample) {
        s_media_clock_revision = player.revision;
        s_media_clock_revision_valid = true;
        if (player.position_known) {
            const uint32_t raw_position_ms = player.position_ms;

            interpolated_position_ms = media_clock_read(now_us);
            if (raw_position_ms == 0U) {
                s_media_zero_run++;
                if ((s_media_clock_mode == MEDIA_CLOCK_NONE) ||
                    !s_media_position_known) {
                    media_clock_anchor(
                        0U, now_us, MEDIA_CLOCK_ZERO_FALLBACK,
                        stable_playback == DASHBOARD_BT_PLAYBACK_PLAYING);
                } else if (resume_from_nonplaying &&
                           (s_media_zero_run >= 2U) &&
                           s_media_duration_valid &&
                           (interpolated_position_ms +
                            MEDIA_END_RESTART_GUARD_MS >=
                            s_media_duration_ms)) {
                    media_clock_anchor(0U, now_us,
                                       MEDIA_CLOCK_ZERO_FALLBACK, true);
                }
            } else {
                s_media_zero_run = 0U;
                const bool duration_changed =
                    player.duration_known &&
                    (!s_media_duration_valid ||
                     ((player.duration_ms + 500U) < s_media_duration_ms) ||
                     (player.duration_ms > (s_media_duration_ms + 500U)));
                const bool abrupt_backward =
                    s_media_last_reported_position_valid &&
                    (raw_position_ms + MEDIA_BACKWARD_REJECT_MS <
                     s_media_last_reported_position_ms);

                if (abrupt_backward && !track_changed && !duration_changed) {
                    /* A stale source sample must not rewind the presentation
                     * clock between confirmed track generations. */
                } else if (!s_media_last_reported_position_valid ||
                    (raw_position_ms != s_media_last_reported_position_ms) ||
                    (s_media_clock_mode == MEDIA_CLOCK_NONE) ||
                    !s_media_position_known) {
                    media_clock_progress_from_phone(
                        raw_position_ms, now_us,
                        stable_playback == DASHBOARD_BT_PLAYBACK_PLAYING);
                    s_media_last_reported_position_ms = raw_position_ms;
                    s_media_last_reported_position_valid = true;
                }
            }
        }
    }
    if (!s_media_position_known &&
        (stable_playback == DASHBOARD_BT_PLAYBACK_PLAYING)) {
        media_clock_anchor(0U, now_us, MEDIA_CLOCK_ZERO_FALLBACK, true);
    }
    if (player.duration_known &&
        (player.duration_ms != 0U) &&
        (player.duration_ms != 0xffffffffU)) {
        s_media_duration_ms = player.duration_ms;
        s_media_duration_valid = true;
    }
    interpolated_position_ms = media_clock_read(now_us);
    if (s_media_duration_valid &&
        (interpolated_position_ms > s_media_duration_ms)) {
        interpolated_position_ms = s_media_duration_ms;
    }
    switch (stable_playback) {
    case DASHBOARD_BT_PLAYBACK_PLAYING:
        playback = LDASH_MEDIA_PLAYING;
        break;
    case DASHBOARD_BT_PLAYBACK_PAUSED:
        playback = LDASH_MEDIA_PAUSED;
        break;
    default:
        playback = LDASH_MEDIA_CONNECTED_IDLE;
        break;
    }

publish_media_state:
    if ((playback == LDASH_MEDIA_DISCONNECTED) &&
        !connection_changed &&
        s_media_revision_initialized &&
        (s_last_media_revision == player.revision) &&
        !bt.connected && !bt.streaming) {
        return;
    }
    /*
     * Keep a valid AVRCP title sticky across partially populated metadata
     * replies. Phones commonly send an empty Title for a poll while updating
     * artist or album; forwarding that empty field used to flash the layout
     * back to "Unknown audio" and made long titles appear to disappear.
     */
    state = (ldash_media_state_t){
        .playback = playback,
        .title = player.title[0] != '\0' ? player.title :
                 s_media_track_title,
        .artist = player.artist,
        .position_ms = interpolated_position_ms,
        .duration_ms = s_media_duration_ms,
        .title_known = (player.metadata_known && player.title[0] != '\0') ||
            (s_media_track_valid && s_media_track_title[0] != '\0'),
        .artist_known = player.metadata_known && player.artist[0] != '\0',
        .position_known = s_media_position_known,
        .duration_known = s_media_duration_valid,
    };
    s_last_media_revision = player.revision;
    s_media_revision_initialized = true;
    ldash_set_media_state(s_ldash, &state);
}
#endif

static uint32_t lv_tick_get_ms_cb(void)
{
    return (uint32_t)(sys_time_get_us() / 1000U);
}

static const lcd_panel_t *prepare_lvgl_panel(void)
{
    const lcd_panel_t *source = lcd_fw070tft_v40m12_get_panel();
    error_code_t ret;

    if (source == NULL) {
        return NULL;
    }
    ret = lcd_fw070tft_v40m12_set_pins(&(lcd_fw070tft_v40m12_pin_config_t){
        .rst = BOARD_LCD_RST,
        .pwr = BOARD_LCD_PWREN,
    });
    if ((ret != IM_OK) && (ret != IM_ERR_ALREADY_EXISTS)) {
        IM_LOGE("Dashboard: LCD pin setup failed ret=%d", (int)ret);
        return NULL;
    }

    s_panel = *source;
    s_panel.timing.refresh_hz = G32S105_PANEL_REFRESH_HZ;
    s_panel.default_fb_format = FB_PIXEL_FORMAT_ARGB8888;
    return &s_panel;
}

static void link_poll_timer_cb(lv_timer_t *timer)
{
    dashboard_link_telemetry_t sample;

    (void)timer;
    if (dashboard_link_v1_is_fresh()) {
        if (!s_link_was_fresh) {
            /*
             * A reconnect must apply the latest V0 snapshot even when V0 has
             * restarted from sequence zero. The UI resets its transient state
             * here before the snapshot is applied.
             */
            if (s_link_has_data) {
                ldash_recover_from_stale(s_ldash);
            }
            s_has_applied_sequence = false;
        }
        s_link_was_fresh = true;
        if (dashboard_link_v1_latest(&sample)) {
            if (s_has_applied_sequence &&
                (sample.sequence == s_last_applied_sequence)) {
                return;
            }
            s_last_applied_sequence = sample.sequence;
            s_has_applied_sequence = true;
            s_link_has_data = true;
            s_christmas_mode_active =
                (sample.status_flags &
                 DASHBOARD_STATUS_CHRISTMAS_MODE) != 0U;
            ldash_set_christmas_mode(s_christmas_mode_active);
            /*
             * V6 rejects snapshots without VALID in the receive callback.
             * Dashboard rendering consumes only samples returned by
             * dashboard_link_v1_latest() while the receive age is fresh.
             */
            const ldash_telemetry_t telemetry = {
                .speed_deci_kmh = (sample.speed_mmps * 10 + 139) / 278,
                .speed_mmps = sample.speed_mmps,
                .power_w = sample.power_w,
                .top_speed_deci_kmh =
                    (sample.maximum_speed_mmps * 10 + 139) / 278,
                .average_speed_deci_kmh =
                    (sample.average_speed_mmps * 10 + 139) / 278,
                .odometer_dm = (sample.odometer_cm + 5U) / 10U,
                .range_100m = (sample.range_m + 50U) / 100U,
                .peak_power_w = sample.peak_power_w,
                .voltage_mv = sample.pack_voltage_mv,
                .battery_permille = sample.battery_permille,
                .tire_f_bar_x100 = sample.tire_f_bar_x100,
                .tire_r_bar_x100 = sample.tire_r_bar_x100,
                .tire_f_temp_c = sample.tire_f_temp_c,
                .tire_r_temp_c = sample.tire_r_temp_c,
                .hour = sample.hour,
                .minute = sample.minute,
                .turn_left =
                    (sample.status_flags & DASHBOARD_STATUS_TURN_LEFT) != 0U,
                .turn_right =
                    (sample.status_flags & DASHBOARD_STATUS_TURN_RIGHT) != 0U,
                .bluetooth_connected = s_bluetooth_connected,
                .gps_fix =
                    (sample.status_flags & DASHBOARD_STATUS_GPS_FIX) != 0U,
                .battery_alert =
                    (sample.status_flags & DASHBOARD_STATUS_BATTERY_ALERT) != 0U,
                .abs_fault =
                    (sample.status_flags & DASHBOARD_STATUS_ABS_FAULT) != 0U,
                .abs_off =
                    (sample.status_flags & DASHBOARD_STATUS_ABS_OFF) != 0U,
                .tyre_alert =
                    (sample.status_flags & DASHBOARD_STATUS_TYRE_ALERT) != 0U,
                .warning =
                    (sample.status_flags & DASHBOARD_STATUS_WARNING) != 0U,
                .lowbeam =
                    (sample.status_flags & DASHBOARD_STATUS_LOWBEAM) != 0U,
                .christmas =
                    (sample.status_flags & DASHBOARD_STATUS_CHRISTMAS_MODE) != 0U,
                .status_flags_high = (uint8_t)(sample.status_flags >> 8U),
                .christmas_aux = (uint8_t)
                    (sample.flags & DASHBOARD_CHRISTMAS_AUX_MASK),
                .turn_phase_ms =
                    ((sample.status_flags &
                      (DASHBOARD_STATUS_TURN_LEFT |
                       DASHBOARD_STATUS_TURN_RIGHT)) != 0U) ?
                    sample.turn_phase_ms : DASHBOARD_TURN_PHASE_IDLE,
                .turn_phase_present =
                    ((sample.status_flags &
                      (DASHBOARD_STATUS_TURN_LEFT |
                       DASHBOARD_STATUS_TURN_RIGHT)) != 0U) ? 1U : 0U,
            };
            ldash_set_telemetry(s_ldash, &telemetry);
        }
    } else if (s_link_was_fresh) {
        s_link_was_fresh = false;
        s_christmas_mode_active = false;
        ldash_set_christmas_mode(false);
        ldash_set_link_state(s_ldash, s_link_has_data, true);
    }
}

static void ui_thread(void *data)
{
    (void)data;
    for (;;) {
        uint32_t idle_ms;
        dashboard_power_status_t status;

        /*
         * Re-evaluate the display owner on every loop. A previous active
         * session must not keep this latch set while the display is dark:
         * after wake, LVGL would otherwise run between set_active(true) and
         * the splash acquiring its exclusive DPU lease, causing EOD waits to
         * race and fb_pan_display() to return BUSY for the whole animation.
         */
        dashboard_power_service_get_status(&status);
        s_dashboard_active =
            (status.state == DASHBOARD_POWER_ACTIVE) &&
            !dashboard_splash_is_active();
        if (!s_dashboard_active) {
            os_msleep(20U);
            continue;
        }
        /*
         * A splash may be started immediately after the power state becomes
         * ACTIVE, after the status snapshot above was taken. Re-check before
         * running LVGL so this loop can never commit a native frame while the
         * splash owns the DPU.
         */
        if (dashboard_splash_is_active()) {
            s_dashboard_active = false;
            os_msleep(20U);
            continue;
        }
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
        /*
         * Keep SKW6621/SDIO bring-up out of the splash and opening-audio
         * window. Its high-priority firmware download and BT host startup
         * otherwise preempt the final PWMA periods while the splash PCM is
         * ending, producing audible corruption.
         */
        if (!s_bluetooth_boot_started) {
            const error_code_t bt_ret = dashboard_bt_media_service_start();

            if (bt_ret != IM_OK) {
                IM_LOGW("Dashboard: deferred Bluetooth start failed ret=%d",
                        (int)bt_ret);
                os_msleep(500U);
                continue;
            }
            s_bluetooth_boot_started = true;
            {
                dashboard_power_status_t power;

                dashboard_power_service_get_status(&power);
                if (power.state == DASHBOARD_POWER_ACTIVE) {
                    const error_code_t enable_ret =
                        dashboard_bt_media_service_set_enabled(true);

                    if (enable_ret != IM_OK) {
                        IM_LOGW("Dashboard: deferred Bluetooth enable failed "
                                "ret=%d", (int)enable_ret);
                    }
                }
            }
        }
#endif
        lv_port_lvgl_mutex_lock();
        idle_ms = lv_timer_handler();
        lv_port_lvgl_mutex_unlock();
        os_msleep(idle_ms < UI_IDLE_SLEEP_MS ? UI_IDLE_SLEEP_MS :
                  idle_ms);
    }
}

error_code_t dashboard_run(void)
{
    uint32_t cclk_hz = 0U;
    uint32_t apll_hz = 0U;
    uint32_t mpll_hz = 0U;
    uint32_t psram_cgu_hz = 0U;
    const lcd_panel_t *panel = prepare_lvgl_panel();
    lv_obj_t *screen;
    thread_ptr_t ui;
    error_code_t ret = (panel != NULL) ? IM_OK : IM_ERR_UNSUPPORTED;

    (void)hal_cpm_clk_get_rate_hz(HAL_CPM_ID_CLK_CCLK, &cclk_hz);
    (void)hal_cpm_clk_get_rate_hz(HAL_CPM_ID_CLK_APLL, &apll_hz);
    (void)hal_cpm_clk_get_rate_hz(HAL_CPM_ID_CLK_MPLL, &mpll_hz);
    (void)hal_cpm_clk_get_rate_hz(HAL_CPM_ID_CLK_CGU_PSRAM, &psram_cgu_hz);
    IM_LOGI("G32S105 clocks: CCLK=%u Hz (%u MHz) APLL=%u Hz MPLL=%u Hz "
            "PSRAM_CGU=%u Hz",
            (unsigned)cclk_hz,
            (unsigned)((cclk_hz + 500000U) / 1000000U),
            (unsigned)apll_hz, (unsigned)mpll_hz, (unsigned)psram_cgu_hz);
    if (ret != IM_OK) {
        return ret;
    }
    s_dashboard_active = false;

    lv_init();
    lv_tick_set_cb(lv_tick_get_ms_cb);
    ret = lv_port_disp_init(panel);
    if (ret != IM_OK) {
        IM_LOGE("Dashboard: display init failed ret=%d", (int)ret);
        return ret;
    }
    /*
     * Start the product audio service before splash playback. Resource loading
     * stays asynchronous; the worker initializes audio hardware only when the
     * MJPEG first frame requests the opening sound or a turn becomes active.
     */
    {
        const error_code_t audio_ret = dashboard_audio_service_start();

        if (audio_ret != IM_OK) {
            IM_LOGW("Dashboard: audio service unavailable ret=%d",
                    (int)audio_ret);
        } else {
            (void)dashboard_audio_service_set_active(false);
            dashboard_audio_service_preload_resources();
        }
    }
    /*
     * /fs is mounted by DFS before the UI is created. The splash is started
     * asynchronously only after the power worker accepts the palm/voice wake
     * request, so cold boot always starts dark.
     */
    {
        lv_timer_t *refr_timer =
            lv_display_get_refr_timer(lv_display_get_default());
        const uint32_t refresh_period_ms =
            (G32S105_PANEL_REFRESH_HZ == 0U) ? 20U :
            (1000U + G32S105_PANEL_REFRESH_HZ / 2U) /
                G32S105_PANEL_REFRESH_HZ;

        if (refr_timer != NULL) {
            lv_timer_set_period(refr_timer, refresh_period_ms);
            IM_LOGI("Dashboard: LVGL refresh timer=%ums panel=%uHz",
                    (unsigned)refresh_period_ms,
                    (unsigned)G32S105_PANEL_REFRESH_HZ);
        }
    }
    screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    s_ldash = ldash_dashboard_create(screen);
    if (s_ldash == NULL) {
        IM_LOGE("Dashboard: UI assets unavailable");
        return IM_ERR_NOT_READY;
    }
    ldash_set_link_state(s_ldash, false, false);
    (void)ldash_start_turn_indicator();
    (void)lv_timer_create(link_poll_timer_cb, UI_DATA_PERIOD_MS, NULL);
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
    ldash_set_media_action_cb(media_action_cb, NULL);
    ldash_set_media_interactive(true);
    (void)lv_timer_create(media_poll_timer_cb, UI_MEDIA_PERIOD_MS, NULL);
#endif

    ret = dashboard_link_v1_start();
    if (ret != IM_OK) {
        IM_LOGW("Dashboard: V1 IPC setup failed ret=%d", (int)ret);
    }
    if (!dashboard_fs_path_valid()) {
        IM_LOGW("Dashboard: /fs resource root unavailable");
    }
    {
        ret = dashboard_power_service_start();
        if (ret != IM_OK) {
            IM_LOGE("Dashboard: power service unavailable ret=%d",
                    (int)ret);
            return ret;
        }
    }
    ui = os_thread_create("dashboard-ui", UI_STACK_BYTES, ui_thread, NULL);
    if (ui == NULL) {
        return IM_ERR_NO_MEMORY;
    }
    /*
     * LVGL owns the DPU descriptor handoff and MUST retire each pending frame
     * before the next inference batch. Keep the UI above the ordinary-priority
     * TNPU consumers while the TNPU IRQ worker remains above both.
     */
    os_thread_set_priority(ui, OS_priority_high);

    ret = dashboard_command_service_start();
    if (ret != IM_OK) {
        IM_LOGW("Dashboard: palm command service unavailable ret=%d",
                (int)ret);
    }
    return IM_OK;
}
