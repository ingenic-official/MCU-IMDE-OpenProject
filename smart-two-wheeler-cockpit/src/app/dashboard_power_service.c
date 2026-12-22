/**
 * @file dashboard_power_service.c
 * @brief Product power policy for the smart two-wheeler cockpit.
 *
 * Requests are collapsed to one latest-target mailbox and executed by one
 * worker. The current v219 variant starts dark and uses the palm-presence
 * command service as its wake source; it toggles the same path back off when
 * a palm appears again.
 */
#include "dashboard_power_service.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "dashboard_audio_service.h"
#include "dashboard_link.h"
#include "dashboard_splash.h"
#include "im_config.h"
#include "im_log.h"
#include "im_time.h"
#include "os.h"
#include "os/mutex.h"
#include "os/semaphore.h"
#include "os/thread.h"
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
#include "dashboard_bt_media_service.h"
#endif

#define POWER_DEBOUNCE_US      (350ULL * 1000ULL)
#define POWER_WORKER_STACK     (12U * 1024U)
#define POWER_SPLASH_FIRST_FRAME_TIMEOUT_MS 5000U
#define POWER_SPLASH_WAIT_SLICE_MS 10U

/*
 * These entry points are supplied by the display port and product panel
 * override. Declare the minimal product ABI locally so this service can be
 * compiled before the clean SDK override include directories are applied.
 */
error_code_t lv_port_disp_set_active(bool active);
error_code_t lv_port_panel_backlight_set(bool enabled);

typedef struct {
    bool active;
    uint32_t generation;
} power_target_t;

typedef struct {
    bool started;
    bool desired_active;
    dashboard_power_state_t reported_state;
    dashboard_power_state_t state;
    bool display_on;
    bool audio_active;
    bool bluetooth_active;
    bool turn_output_enabled;
    uint32_t toggle_count;
    uint32_t ignored_toggle_count;
    int32_t last_error;
    uint64_t last_trigger_us;
    uint64_t last_transition_us;
    uint32_t request_generation;
    bool target_pending;
    power_target_t target;
} power_service_t;

static power_service_t s_power;
static DEFINE_MUTEX(s_power_lock);
static semaphore_t s_power_wake;
static bool s_power_wake_ready;
static thread_ptr_t s_power_worker;
static atomic_bool s_power_stop;

static void power_apply_off(void);
static void power_apply_on(uint32_t generation);
static error_code_t power_start_splash_and_resume_display(uint32_t generation);
static error_code_t power_transition_direct(bool active, bool count_toggle,
                                             bool enforce_debounce);
static bool power_target_is_current(uint32_t generation);
static bool power_target_is_current_active(uint32_t generation);

static bool power_error_is_absent(error_code_t ret)
{
    return ret == IM_OK || ret == IM_ERR_NOT_READY ||
           ret == IM_ERR_UNSUPPORTED;
}

static int32_t power_record_error(int32_t first_error, error_code_t ret)
{
    return (first_error != (int32_t)IM_OK) ? first_error : (int32_t)ret;
}

static const char *power_state_name(dashboard_power_state_t state)
{
    switch (state) {
    case DASHBOARD_POWER_OFF:
        return "OFF";
    case DASHBOARD_POWER_BOOTING:
        return "BOOTING";
    case DASHBOARD_POWER_ACTIVE:
        return "ACTIVE";
    case DASHBOARD_POWER_SHUTTING_DOWN:
        return "SHUTTING_DOWN";
    case DASHBOARD_POWER_ERROR:
    default:
        return "ERROR";
    }
}

static bool power_event_is_debounced(uint64_t accepted_us,
                                     uint64_t last_trigger_us)
{
    if (last_trigger_us == 0U) {
        return false;
    }
    return (accepted_us >= last_trigger_us) &&
           ((accepted_us - last_trigger_us) < POWER_DEBOUNCE_US);
}

static bool power_target_is_current(uint32_t generation)
{
    bool current;

    os_mutex_lock(&s_power_lock);
    current = s_power.target.generation == generation;
    os_mutex_unlock(&s_power_lock);
    return current;
}

static bool power_target_is_current_active(uint32_t generation)
{
    bool active;

    os_mutex_lock(&s_power_lock);
    active = (s_power.target.generation == generation) &&
             (s_power.target.generation == s_power.request_generation) &&
             s_power.target.active;
    os_mutex_unlock(&s_power_lock);
    return active;
}

static error_code_t power_start_splash_and_resume_display(uint32_t target_generation)
{
    error_code_t splash_ret;
    error_code_t first_frame_ret;
    error_code_t display_ret;
    uint64_t start_us;
    uint64_t deadline_us;

    /*
     * Publish splash ownership before waking the native refresh path. The UI
     * worker rechecks dashboard_splash_is_active() before every LVGL pass, so
     * it remains parked throughout the external DPU lease. Hold the backlight
     * off until the first animation frame is the committed DPU front image so
     * the previous session's native instrument frame cannot flash through.
     */
    splash_ret = dashboard_splash_start_async();
    if (splash_ret == IM_OK) {
        start_us = sys_time_get_us();
        deadline_us = start_us +
            ((uint64_t)POWER_SPLASH_FIRST_FRAME_TIMEOUT_MS * 1000U);
        for (;;) {
            const uint64_t now_us = sys_time_get_us();
            uint64_t remaining_us;
            uint32_t wait_ms;

            if (!power_target_is_current_active(target_generation)) {
                IM_LOGI("Power: wake superseded while waiting for splash");
                first_frame_ret = IM_ERR_INVALID_STATE;
                break;
            }
            remaining_us = (deadline_us > now_us) ? (deadline_us - now_us) : 0U;
            wait_ms = (uint32_t)((remaining_us + 999U) / 1000U);
            if (wait_ms == 0U) {
                first_frame_ret = IM_ERR_TIMEOUT;
                break;
            }
            if (wait_ms > POWER_SPLASH_WAIT_SLICE_MS) {
                wait_ms = POWER_SPLASH_WAIT_SLICE_MS;
            }
            first_frame_ret =
                dashboard_splash_wait_first_frame(wait_ms);
            if (first_frame_ret != IM_ERR_TIMEOUT) {
                break;
            }
        }
        if (first_frame_ret != IM_OK) {
            const bool cancelled =
                !power_target_is_current_active(target_generation);

            if (!cancelled) {
                IM_LOGW("Power: splash first frame unavailable ret=%d; "
                        "dashboard fallback",
                        (int)first_frame_ret);
                dashboard_splash_cancel();
            }
        } else {
            IM_LOGI("Power: splash first frame settled; enabling backlight");
        }
    } else {
        IM_LOGW("Power: splash unavailable ret=%d; dashboard fallback",
                (int)splash_ret);
    }

    /*
     * A newer OFF target may have completed while this ON pass was waiting
     * for the splash. Never reactivate LVGL after that target invalidated the
     * generation; the worker will execute the newest request next.
     */
    if (!power_target_is_current_active(target_generation)) {
        IM_LOGI("Power: wake superseded before display activation");
        return IM_ERR_INVALID_STATE;
    }
    display_ret = lv_port_disp_set_active(true);
    if (display_ret != IM_OK) {
        return display_ret;
    }
    return IM_OK;
}

static void power_publish_target(bool active, uint32_t generation)
{
    bool current;

    os_mutex_lock(&s_power_lock);
    current = s_power.target.generation == generation;
    if (current) {
        s_power.reported_state =
            active ? DASHBOARD_POWER_ACTIVE : DASHBOARD_POWER_OFF;
        if (!s_power.target_pending) {
            s_power.state = s_power.reported_state;
        }
        s_power.last_transition_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_power_lock);
}

static bool power_enqueue(bool toggle, bool active)
{
    bool accepted = false;
    const uint64_t accepted_us = sys_time_get_us();

    os_mutex_lock(&s_power_lock);
    if (!s_power.started) {
        os_mutex_unlock(&s_power_lock);
        return false;
    }
    if (toggle &&
        power_event_is_debounced(accepted_us, s_power.last_trigger_us)) {
        s_power.ignored_toggle_count++;
        os_mutex_unlock(&s_power_lock);
        IM_LOGI("Power: trigger debounced");
        return true;
    }
    if (toggle) {
        active = s_power.target_pending ? !s_power.target.active :
                                          !s_power.desired_active;
    }
    /* The worker only needs the newest requested target. A target accepted
     * while a transition is running replaces the mailbox entry instead of
     * waiting behind stale work. */
    s_power.request_generation++;
    if (s_power.request_generation == 0U) {
        s_power.request_generation = 1U;
    }
    s_power.target.active = active;
    s_power.target.generation = s_power.request_generation;
    s_power.target_pending = true;
    if (toggle) {
        s_power.toggle_count++;
    }
    s_power.last_trigger_us = accepted_us;
    if (s_power.reported_state != DASHBOARD_POWER_ERROR) {
        s_power.state = active ? DASHBOARD_POWER_BOOTING :
                                 DASHBOARD_POWER_SHUTTING_DOWN;
    }
    accepted = true;
    os_mutex_unlock(&s_power_lock);
    if (accepted && s_power_wake_ready) {
        os_semaphore_post(&s_power_wake);
    }
    return accepted;
}

static bool power_take_latest(power_target_t *target)
{
    bool available;

    os_mutex_lock(&s_power_lock);
    available = s_power.target_pending;
    if (available) {
        *target = s_power.target;
        s_power.target_pending = false;
    }
    os_mutex_unlock(&s_power_lock);
    return available;
}

static void power_worker_entry(void *arg)
{
    (void)arg;
    while (!atomic_load_explicit(&s_power_stop, memory_order_acquire)) {
        power_target_t target;

        if (!power_take_latest(&target)) {
            (void)os_semaphore_wait_timeout(&s_power_wake, 100U);
            continue;
        }
        (void)power_transition_direct(target.active, false, false);
    }
    os_thread_delete(NULL);
}

static void power_apply_off(void)
{
    error_code_t ret;
    int32_t first_error = IM_OK;

    /*
     * Mark the transition immediately and invalidate any in-flight ON pass
     * before touching slow hardware. The worker can still block below, but
     * callers observe SHUTTING_DOWN rather than a false ACTIVE state.
     */
    os_mutex_lock(&s_power_lock);
    if (s_power.target.generation == s_power.request_generation) {
        s_power.desired_active = false;
        s_power.reported_state = DASHBOARD_POWER_SHUTTING_DOWN;
        s_power.state = DASHBOARD_POWER_SHUTTING_DOWN;
        s_power.display_on = false;
        s_power.last_transition_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_power_lock);

    /*
     * Darken the panel and cut producers first. Cancelling a live splash can
     * block while JPEGD/DPU ownership unwinds; audio and turn outputs must not
     * remain active during that interval.
     */
    ret = lv_port_panel_backlight_set(false);
    if (!power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
    ret = lv_port_disp_set_active(false);
    if (!power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
    ret = dashboard_audio_service_set_active(false);
    if (!power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
    ret = dashboard_link_v1_set_output_enabled(false);
    if (!power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
    dashboard_splash_cancel();
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
    dashboard_bt_media_service_cancel_pending();
    /*
     * SKW6621 may spend tens of seconds finishing a profile/ACL teardown.
     * The visible power path must not hold the worker while audio and the
     * panel are already off; queue the latest OFF request and let the BT
     * worker converge asynchronously.
     */
    ret = dashboard_bt_media_service_set_enabled(false);
    if (!power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
#endif

    /* Publish the OFF outcome only if no newer target superseded this pass. */
    os_mutex_lock(&s_power_lock);
    if (s_power.target.generation == s_power.request_generation) {
        s_power.desired_active = 0U;
        s_power.reported_state = (first_error == IM_OK) ?
                                 DASHBOARD_POWER_OFF : DASHBOARD_POWER_ERROR;
        s_power.state = s_power.reported_state;
        s_power.display_on = 0U;
        s_power.audio_active = 0U;
        s_power.bluetooth_active = 0U;
        s_power.turn_output_enabled = 0U;
        s_power.last_error = first_error;
        s_power.last_transition_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_power_lock);
}

static void power_apply_on(uint32_t generation)
{
    error_code_t ret;
    int32_t first_error = IM_OK;
    bool turn_enabled = false;
    bool audio_enabled = false;
    bool display_enabled = true;
    bool backlight_enabled = false;
    bool superseded = false;

    os_mutex_lock(&s_power_lock);
    if (s_power.target.generation == generation &&
        s_power.request_generation == generation) {
        s_power.desired_active = true;
        s_power.reported_state = DASHBOARD_POWER_BOOTING;
        s_power.state = DASHBOARD_POWER_BOOTING;
        s_power.display_on = false;
        s_power.last_transition_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_power_lock);

    /*
     * Enable producers before the panel so the first visible frame contains a
     * coherent telemetry/turn sample. Optional media failures never prevent
     * the instrument from lighting.
     */
    ret = dashboard_link_v1_set_output_enabled(true);
    if (ret == IM_OK) {
        turn_enabled = true;
    } else {
        first_error = power_record_error(first_error, ret);
    }
    /*
     * Bluetooth startup has five asynchronous host/controller stages and can
     * take several seconds. It must not hold the panel in BOOTING or delay
     * the first visible frame. Queue it and let the BT worker complete while
     * the instrument is already active.
     */
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
    ret = dashboard_bt_media_service_set_enabled(true);
    if (!power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
#endif
    /*
     * Keep the native LVGL owner parked until the optional splash has either
     * acquired and released its exclusive DPU lease or failed. Activating
     * LVGL first lets its refresh timer commit frame 0/1 while the splash
     * subsequently swaps the DPU descriptor, producing EOD INVALID_STATE (23)
     * followed by persistent fb_pan_display() BUSY (4).
     */
    ret = lv_port_disp_set_active(false);
    if ((ret != IM_OK) && !power_error_is_absent(ret)) {
        first_error = power_record_error(first_error, ret);
    }
    ret = dashboard_audio_service_set_active(true);
    if (ret == IM_OK) {
        audio_enabled = true;
    } else {
        first_error = power_record_error(first_error, ret);
    }
    ret = power_start_splash_and_resume_display(generation);
    superseded = !power_target_is_current_active(generation);
    if (ret != IM_OK && !superseded) {
        first_error = power_record_error(first_error, ret);
        display_enabled = false;
    }
    if (superseded) {
        /*
         * Do not light a cancelled session. A newer worker pass owns the
         * terminal hardware state, so leave the backlight off and skip the
         * stale ACTIVE publication below.
         */
        (void)lv_port_panel_backlight_set(false);
        (void)lv_port_disp_set_active(false);
        (void)dashboard_audio_service_set_active(false);
        (void)dashboard_splash_cancel();
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
        (void)dashboard_bt_media_service_set_enabled(false);
#endif
        (void)dashboard_link_v1_set_output_enabled(false);
        return;
    }
    ret = lv_port_panel_backlight_set(true);
    if (ret == IM_OK) {
        backlight_enabled = true;
    } else {
        first_error = power_record_error(first_error, ret);
    }
    if (!power_target_is_current_active(generation)) {
        /*
         * A new target can arrive between the last check and the backlight
         * write. Give the terminal state back to the next worker pass rather
         * than publishing a stale ACTIVE result.
         */
        (void)lv_port_panel_backlight_set(false);
        (void)lv_port_disp_set_active(false);
        (void)dashboard_audio_service_set_active(false);
        (void)dashboard_splash_cancel();
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
        (void)dashboard_bt_media_service_set_enabled(false);
#endif
        (void)dashboard_link_v1_set_output_enabled(false);
        return;
    }

    if (!display_enabled || !backlight_enabled) {
        /*
         * The panel is mandatory. Roll every producer back before reporting
         * ERROR so a failed wake cannot leave radio/audio/turn output behind
         * a dark screen.
         */
        (void)lv_port_panel_backlight_set(false);
        (void)lv_port_disp_set_active(false);
        (void)dashboard_audio_service_set_active(false);
        (void)dashboard_splash_cancel();
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
        (void)dashboard_bt_media_service_set_enabled(false);
#endif
        (void)dashboard_link_v1_set_output_enabled(false);
        os_mutex_lock(&s_power_lock);
        if (s_power.target.generation == generation &&
            s_power.request_generation == generation) {
            s_power.desired_active = false;
            s_power.reported_state = DASHBOARD_POWER_ERROR;
            s_power.state = DASHBOARD_POWER_ERROR;
            s_power.display_on = false;
            s_power.audio_active = false;
            s_power.bluetooth_active = false;
            s_power.turn_output_enabled = false;
            s_power.last_error = first_error;
            s_power.last_transition_us = sys_time_get_us();
            s_power.last_trigger_us = s_power.last_transition_us;
        }
        os_mutex_unlock(&s_power_lock);
        return;
    }

    os_mutex_lock(&s_power_lock);
    if (s_power.target.generation == generation &&
        s_power.request_generation == generation) {
        s_power.desired_active = true;
        s_power.reported_state = DASHBOARD_POWER_ACTIVE;
        s_power.state = DASHBOARD_POWER_ACTIVE;
        s_power.display_on = display_enabled;
        s_power.audio_active = audio_enabled;
        s_power.bluetooth_active =
#if defined(CONFIG_WIRELESS_SKW6621_BT) && !G32S105_BT_DISABLE
            true;
#else
            false;
#endif
        s_power.turn_output_enabled = turn_enabled;
        s_power.last_error = first_error;
        s_power.last_transition_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_power_lock);
}

error_code_t dashboard_power_service_start(void)
{
    uint64_t now_us = sys_time_get_us();
    error_code_t off_ret;

    os_mutex_lock(&s_power_lock);
    if (s_power.started) {
        os_mutex_unlock(&s_power_lock);
        return IM_OK;
    }
    s_power = (power_service_t){
        .reported_state = DASHBOARD_POWER_OFF,
        .state = DASHBOARD_POWER_OFF,
        .desired_active = false,
        .display_on = false,
        .audio_active = false,
        .bluetooth_active = false,
        .turn_output_enabled = false,
    };
    os_mutex_unlock(&s_power_lock);

    atomic_store_explicit(&s_power_stop, false, memory_order_release);
    if (os_semaphore_init(&s_power_wake, 0U) != 0) {
        os_mutex_lock(&s_power_lock);
        s_power.started = false;
        s_power.state = DASHBOARD_POWER_ERROR;
        s_power.last_error = IM_ERR_NO_MEMORY;
        os_mutex_unlock(&s_power_lock);
        return IM_ERR_NO_MEMORY;
    }
    s_power_wake_ready = true;
    s_power_worker = os_thread_create("dashboard-power",
                                       POWER_WORKER_STACK,
                                       power_worker_entry, NULL);
    if (s_power_worker == NULL) {
        s_power_wake_ready = false;
        os_semaphore_uninit(&s_power_wake);
        os_mutex_lock(&s_power_lock);
        s_power.started = false;
        s_power.state = DASHBOARD_POWER_ERROR;
        s_power.last_error = IM_ERR_NO_MEMORY;
        os_mutex_unlock(&s_power_lock);
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(s_power_worker, OS_priority_normal);

    power_apply_off();
    off_ret = (error_code_t)s_power.last_error;
    {
        power_target_t discard;

        /* Initial startup is always off; a request accepted during service
         * bring-up must not resurrect the panel before its sources are ready. */
        while (power_take_latest(&discard)) {
        }
    }
    os_mutex_lock(&s_power_lock);
    {
        /* Keep the host/controller timestamps aligned with the initial state. */
        s_power.last_transition_us = now_us;
        s_power.last_trigger_us = now_us;
        s_power.started = true;
        os_mutex_unlock(&s_power_lock);
        if (off_ret != IM_OK) {
            IM_LOGI("Power: service ready state=OFF");
            return off_ret;
        }
    }
    IM_LOGI("Power: service ready state=OFF; waiting for palm trigger");
    return IM_OK;
}

static error_code_t power_transition_direct(bool active,
                                             bool count_toggle,
                                             bool enforce_debounce)
{
    uint64_t now_us = sys_time_get_us();
    uint32_t generation;
    int32_t ret;

    os_mutex_lock(&s_power_lock);
    if (!s_power.started) {
        os_mutex_unlock(&s_power_lock);
        return IM_ERR_NOT_READY;
    }
    if (enforce_debounce &&
        ((now_us - s_power.last_trigger_us) < POWER_DEBOUNCE_US)) {
        s_power.ignored_toggle_count++;
        os_mutex_unlock(&s_power_lock);
        IM_LOGI("Power: trigger debounced");
        return IM_OK;
    }
    if (!s_power.target_pending &&
        (s_power.request_generation == s_power.target.generation) &&
        (active != s_power.target.active)) {
        /*
         * A newer request may have replaced the mailbox with the same target
         * while the prior pass was winding down. Resume that newest request.
         */
        active = s_power.target.active;
    }
    if (s_power.target_pending ||
        (!s_power.target_pending &&
         active == s_power.target.active &&
         s_power.reported_state ==
             (active ? DASHBOARD_POWER_ACTIVE : DASHBOARD_POWER_OFF))) {
        /*
         * A duplicate explicit request can arrive after enqueue has
         * optimistically marked BOOTING/SHUTTING_DOWN. Restore the settled
         * snapshot before coalescing it so diagnostics never stick in a
         * transitional state.
         */
        s_power.state = s_power.reported_state;
        os_mutex_unlock(&s_power_lock);
        return IM_OK;
    }
    generation = s_power.request_generation;
    if ((generation == 0U) || (active != s_power.target.active)) {
        generation = ++s_power.request_generation;
        if (generation == 0U) {
            generation = s_power.request_generation = 1U;
        }
        s_power.target.active = active;
        s_power.target.generation = generation;
    }
    s_power.desired_active = active;
    s_power.state = active ? DASHBOARD_POWER_BOOTING :
                             DASHBOARD_POWER_SHUTTING_DOWN;
    if (count_toggle) {
        s_power.toggle_count++;
    }
    s_power.last_trigger_us = now_us;
    s_power.last_transition_us = now_us;
    os_mutex_unlock(&s_power_lock);

    if (active) {
        power_apply_on(generation);
    } else {
        power_apply_off();
    }

    if (!power_target_is_current(generation)) {
        /* A newer target arrived while this transition was executing. Leave
         * its optimistic pending state untouched; the worker takes it next. */
        return IM_OK;
    }
    power_publish_target(active, generation);
    os_mutex_lock(&s_power_lock);
    ret = (error_code_t)s_power.last_error;
    IM_LOGI("Power: state=%s display=%u audio=%u bt=%u turns=%u ret=%d",
            power_state_name(s_power.state),
            s_power.display_on ? 1U : 0U,
            s_power.audio_active ? 1U : 0U,
            s_power.bluetooth_active ? 1U : 0U,
            s_power.turn_output_enabled ? 1U : 0U,
            (int)ret);
    os_mutex_unlock(&s_power_lock);
    return ret;
}

error_code_t dashboard_power_service_toggle(void)
{
    if (!power_enqueue(true, false)) {
        return IM_ERR_BUSY;
    }
    return IM_OK;
}

error_code_t dashboard_power_service_set_active(bool active)
{
    if (!power_enqueue(false, active)) {
        return IM_ERR_BUSY;
    }
    return IM_OK;
}

void dashboard_power_service_get_status(dashboard_power_status_t *status)
{
    if (status == NULL) {
        return;
    }
    os_mutex_lock(&s_power_lock);
    status->state = s_power.state;
    status->display_on = s_power.display_on;
    status->audio_active = s_power.audio_active;
    status->bluetooth_active = s_power.bluetooth_active;
    status->toggle_count = s_power.toggle_count;
    status->last_error = s_power.last_error;
    os_mutex_unlock(&s_power_lock);
}

void dashboard_power_service_deinit(void)
{
    bool started;

    os_mutex_lock(&s_power_lock);
    started = s_power.started;
    os_mutex_unlock(&s_power_lock);
    if (!started) {
        return;
    }
    atomic_store_explicit(&s_power_stop, true, memory_order_release);
    if (s_power_wake_ready) {
        os_semaphore_post(&s_power_wake);
    }
    if (s_power_worker != NULL) {
        (void)os_thread_join(s_power_worker, NULL);
        s_power_worker = NULL;
    }
    power_apply_off();
    if (s_power_wake_ready) {
        s_power_wake_ready = false;
        os_semaphore_uninit(&s_power_wake);
    }
    os_mutex_lock(&s_power_lock);
    s_power.started = false;
    os_mutex_unlock(&s_power_lock);
}
