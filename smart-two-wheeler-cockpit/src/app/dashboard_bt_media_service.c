/**
 * @file dashboard_bt_media_service.c
 * @brief Product-owned SKW6621 Bluetooth A2DP Sink lifecycle.
 */
#include "dashboard_bt_media_service.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "board_wifi.h"
#include "dashboard_audio_service.h"
#include "dashboard_bt_audio_sink.h"
#include "dashboard_data_paths.h"
#include "dfs_posix.h"
#include "demo/common/swtbt_stack_demo_dispatch.h"
#include "im_bt_config.h"
#include "im_bt_service.h"
#include "im_log.h"
#include "im_net_wifi.h"
#include "im_time.h"
#include "os/mutex.h"
#include "os/semaphore.h"
#include "os/thread.h"
#include "demo/avrcp/swtbt_stack_avrcp.h"

#define BT_MEDIA_STACK_BYTES 16384U
#define BT_MEDIA_POLL_MS 250U
#define BT_MEDIA_INIT_RETRY_MS 1000U
#define BT_MEDIA_NAME "IMSPEED"
#define BT_MEDIA_INIT_STAGE_RETRY_MS 4000U
#define BT_MEDIA_RECOVERY_TIMEOUT_MS 20000U

static uint32_t s_bt_enable_generation;

typedef enum {
    BT_RECOVERY_NONE = 0,
    BT_RECOVERY_REQUESTED,
    BT_RECOVERY_DISCONNECTING,
    BT_RECOVERY_VERIFYING,
    BT_RECOVERY_REOPENING,
} bt_recovery_phase_t;

typedef struct {
    mutex_t lock;
    semaphore_t wake;
    thread_ptr_t thread;
    bool lock_ready;
    bool wake_ready;
    bool running;
    bool enable_requested;
    bool initialized;
    bool enabled;
    bool cancel_media_pending;
    uint32_t init_stage;
    uint64_t next_init_retry_us;
    uint64_t rate_sample_time_us;
    uint32_t rate_sample_pcm_frames;
    uint8_t reconnect_peer[IM_BT_ADDR_LEN];
    bool reconnect_peer_valid;
    bt_recovery_phase_t recovery_phase;
    uint64_t recovery_deadline_us;
    uint8_t recovery_peer[IM_BT_ADDR_LEN];
    bool recovery_peer_valid;
    bool recovery_forget_queued;
    dashboard_bt_media_status_t status;
} bt_media_service_t;

static bt_media_service_t s_bt;
static DEFINE_MUTEX(s_bt_start_lock);

static void wake_worker(void)
{
    if (s_bt.lock_ready && s_bt.wake_ready) {
        os_semaphore_post(&s_bt.wake);
    }
}

static void set_initialized(bool initialized)
{
    os_mutex_lock(&s_bt.lock);
    s_bt.initialized = initialized;
    s_bt.status.lifecycle = initialized ? DASHBOARD_BT_LIFECYCLE_READY :
                                          DASHBOARD_BT_LIFECYCLE_ERROR;
    if (initialized) {
        s_bt.status.init_count++;
    }
    os_mutex_unlock(&s_bt.lock);
}

static error_code_t prepare_default_config(void)
{
    im_bt_config_t config;
    error_code_t ret;

    /* The dashboard stores its Bluetooth configuration under /data/config. */
    ret = im_bt_config_init(DASHBOARD_DATA_CONFIG_PATH "/bt_config.json");
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_bt_get_config(&config);
    if (ret != IM_OK) {
        return ret;
    }
    config.bt_enable = true;
    config.bt_role = IM_BT_ROLE_SINK;
    (void)snprintf(config.bt_name, sizeof(config.bt_name), "%s", BT_MEDIA_NAME);
    {
        im_bt_config_t current;
        memset(&current, 0, sizeof(current));
        bool changed = true;

        if (im_bt_config_init(DASHBOARD_DATA_CONFIG_PATH
                              "/bt_config.json") == IM_OK &&
            im_bt_get_config(&current) == IM_OK) {
            changed = current.bt_enable != config.bt_enable ||
                      current.bt_role != config.bt_role ||
                      memcmp(current.bt_name, config.bt_name,
                             sizeof(current.bt_name)) != 0;
        }
        if (!changed) {
            IM_LOGI("BT: config unchanged path=%s",
                    DASHBOARD_DATA_CONFIG_PATH "/bt_config.json");
            return IM_OK;
        }
    }
    ret = im_bt_update_config(&config);
    if (ret != IM_OK) {
        return ret;
    }
    /*
     * Materialize the factory file on first boot. The SDK config loader can
     * start from an empty document, but later save/read paths expect a real
     * file under /data, and cache-only defaults disappear after a cold reset.
     */
    ret = im_bt_save_config();
    if (ret != IM_OK) {
        IM_LOGW("BT: default config could not be saved ret=%d", (int)ret);
        return ret;
    }
    IM_LOGI("BT: config ready path=%s", DASHBOARD_DATA_CONFIG_PATH
            "/bt_config.json");
    return IM_OK;
}

static bool peer_has_bond(const uint8_t peer[IM_BT_ADDR_LEN])
{
    for (uint8_t i = 0U; i < IM_BT_SERVICE_BONDED_MAX; i++) {
        uint8_t bonded[IM_BT_ADDR_LEN];

        if ((im_bt_service_bonded_addr_get(i, bonded) == IM_OK) &&
            (memcmp(bonded, peer, sizeof(bonded)) == 0)) {
            return true;
        }
    }
    return false;
}

static bool recovery_peer_select(const uint8_t current[IM_BT_ADDR_LEN],
                                 bool current_valid,
                                 const uint8_t remembered[IM_BT_ADDR_LEN],
                                 bool remembered_valid,
                                 uint8_t selected[IM_BT_ADDR_LEN])
{
    uint8_t current_bond[IM_BT_ADDR_LEN];
    uint8_t remembered_bond[IM_BT_ADDR_LEN];
    uint8_t first_bond[IM_BT_ADDR_LEN];
    bool current_bond_valid = false;
    bool remembered_bond_valid = false;
    bool first_bond_valid = false;

    for (uint8_t i = 0U; i < IM_BT_SERVICE_BONDED_MAX; i++) {
        uint8_t bonded[IM_BT_ADDR_LEN];

        if (im_bt_service_bonded_addr_get(i, bonded) != IM_OK) {
            continue;
        }
        if (!first_bond_valid) {
            memcpy(first_bond, bonded, sizeof(first_bond));
            first_bond_valid = true;
        }
        if (current_valid &&
            (memcmp(bonded, current, sizeof(bonded)) == 0)) {
            memcpy(current_bond, bonded, sizeof(current_bond));
            current_bond_valid = true;
        }
        if (remembered_valid &&
            (memcmp(bonded, remembered, sizeof(bonded)) == 0)) {
            memcpy(remembered_bond, bonded, sizeof(remembered_bond));
            remembered_bond_valid = true;
        }
    }
    if (current_bond_valid) {
        memcpy(selected, current_bond, IM_BT_ADDR_LEN);
    } else if (remembered_bond_valid) {
        memcpy(selected, remembered_bond, IM_BT_ADDR_LEN);
    } else if (first_bond_valid) {
        memcpy(selected, first_bond, IM_BT_ADDR_LEN);
    }
    return current_bond_valid || remembered_bond_valid || first_bond_valid;
}

error_code_t dashboard_bt_media_service_request_recovery(void)
{
    uint8_t remembered[IM_BT_ADDR_LEN];
    uint8_t selected[IM_BT_ADDR_LEN];
    bool remembered_valid;
    bool selected_valid;
    im_bt_status_t status;

    if (!s_bt.lock_ready) {
        return IM_ERR_NOT_READY;
    }
    if (im_bt_service_get_status(&status) != IM_OK) {
        return IM_ERR_NOT_READY;
    }
    os_mutex_lock(&s_bt.lock);
    if (s_bt.recovery_phase != BT_RECOVERY_NONE) {
        os_mutex_unlock(&s_bt.lock);
        return IM_ERR_BUSY;
    }
    remembered_valid = s_bt.reconnect_peer_valid;
    memcpy(remembered, s_bt.reconnect_peer, sizeof(remembered));
    os_mutex_unlock(&s_bt.lock);

    selected_valid = recovery_peer_select(status.peer, status.peer_valid,
                                          remembered, remembered_valid,
                                          selected);

    os_mutex_lock(&s_bt.lock);
    if (s_bt.recovery_phase != BT_RECOVERY_NONE) {
        os_mutex_unlock(&s_bt.lock);
        return IM_ERR_BUSY;
    }
    s_bt.recovery_forget_queued = false;
    if (status.peer_valid) {
        memcpy(s_bt.reconnect_peer, status.peer,
               sizeof(s_bt.reconnect_peer));
        s_bt.reconnect_peer_valid = true;
    }
    if (selected_valid) {
        memcpy(s_bt.recovery_peer, selected, sizeof(s_bt.recovery_peer));
    }
    s_bt.recovery_peer_valid = selected_valid;
    s_bt.recovery_phase = BT_RECOVERY_REQUESTED;
    s_bt.recovery_deadline_us = sys_time_get_us() +
        (uint64_t)BT_MEDIA_RECOVERY_TIMEOUT_MS * 1000ULL;
    os_mutex_unlock(&s_bt.lock);
    wake_worker();
    return IM_OK;
}

void dashboard_bt_media_service_diag(char *text, size_t size)
{
    dashboard_bt_media_status_t status;
    dashboard_bt_player_snapshot_t player;
    swtbt_stack_avrcp_media_snapshot_t avrcp;
    uint16_t avrcp_attempts = 0U;
    uint16_t avrcp_done = 0U;
    uint16_t avrcp_errors = 0U;
    uint8_t avrcp_state = 0U;
    uint8_t avrcp_pending = 0U;
    uint8_t avrcp_retries = 0U;
    uint32_t handoff_queued;
    uint32_t handoff_written;
    uint32_t handoff_dropped;
    uint32_t handoff_ok;
    uint32_t handoff_busy;
    uint32_t write_waits;

    if ((text == NULL) || (size == 0U)) {
        return;
    }
    dashboard_bt_media_service_get_status(&status);
    dashboard_bt_media_service_get_player(&player);
    swtbt_stack_avrcp_get_media_snapshot(&avrcp);
    swtbt_stack_avrcp_metadata_diag(&avrcp_attempts, &avrcp_done,
                                    &avrcp_errors, &avrcp_state,
                                    &avrcp_pending, &avrcp_retries);
    dashboard_bt_audio_sink_handoff_get(&handoff_queued,
                                        &handoff_written,
                                        &handoff_dropped,
                                        &handoff_ok,
                                        &handoff_busy,
                                        &write_waits);
    (void)snprintf(
        text, size,
        "bt=%d state=%d connected=%u streaming=%u peer=%u disc=0x%02x "
        "lifecycle=%d pkt=%lu pcm=%lu fps=%lu drop=%lu/%lu xrun=%lu "
        "avrcp=%u input=%u status=%u playing=%d track=%lu pos=%lu dur=%lu/%u "
        "meta=%u ctl=%u flow=0x%02x inflight=0x%02x last=0x%02x/%u/%u "
        "enq=%lu tx=%lu ok=%lu rej=%lu busy=%lu to=%lu "
        "ho_q=%lu ho_wr=%lu ho_drop=%lu ho_ok=%lu ho_busy=%lu "
        "ho_wait=%lu av_tx=%u/%u/%u av_st=%u/%u/%u "
        "track_len=%u/%lu title=\"%s\" artist=\"%s\"",
        (int)status.enabled, (int)status.state,
        (unsigned)status.connected, (unsigned)status.streaming,
        (unsigned)status.peer_valid, (unsigned)status.disconnect_reason,
        (int)status.lifecycle,
        (unsigned long)status.packets, (unsigned long)status.pcm_frames,
        (unsigned long)status.pcm_fps,
        (unsigned long)status.dropped_frames,
        (unsigned long)status.sink_dropped_frames,
        (unsigned long)status.xruns,
        (unsigned)avrcp.controller_connected,
        (unsigned)avrcp.media_input_ready,
        (unsigned)avrcp.status_known,
        (int)avrcp.playback_status,
        (unsigned long)avrcp.track_generation,
        (unsigned long)player.position_ms,
        (unsigned long)player.duration_ms,
        (unsigned)player.duration_known,
        (unsigned)avrcp.metadata_known,
        (unsigned)avrcp.control_state,
        (unsigned)avrcp.control_sequence,
        (unsigned)avrcp.in_flight_operation,
        (unsigned)avrcp.last_control_operation,
        (unsigned)avrcp.last_control_response,
        (unsigned)avrcp.last_control_status,
        (unsigned long)avrcp.control_enqueue_count,
        (unsigned long)avrcp.control_sent_count,
        (unsigned long)avrcp.control_accepted_count,
        (unsigned long)avrcp.control_rejected_count,
        (unsigned long)avrcp.control_busy_count,
        (unsigned long)avrcp.control_timeout_count,
        (unsigned long)handoff_queued,
        (unsigned long)handoff_written,
        (unsigned long)handoff_dropped,
        (unsigned long)handoff_ok,
        (unsigned long)handoff_busy,
        (unsigned long)write_waits,
        (unsigned)avrcp_done, (unsigned)avrcp_errors, (unsigned)avrcp_attempts,
        (unsigned)avrcp_state, (unsigned)avrcp_pending, (unsigned)avrcp_retries,
        (unsigned)strlen(avrcp.title), (unsigned long)player.revision,
        player.title, player.artist);
}

static void recovery_finish(bool bond_removed)
{
    os_mutex_lock(&s_bt.lock);
    s_bt.recovery_phase = BT_RECOVERY_NONE;
    s_bt.recovery_peer_valid = false;
    s_bt.recovery_forget_queued = false;
    s_bt.recovery_deadline_us = 0U;
    os_mutex_unlock(&s_bt.lock);
    if (bond_removed) {
        IM_LOGI("BT: stale bond removed; pairing reopened");
    } else {
        IM_LOGW("BT: recovery stopped without removing the bond");
    }
}

static void recovery_step(const im_bt_status_t *status)
{
    bt_recovery_phase_t phase;
    uint8_t peer[IM_BT_ADDR_LEN];
    bool peer_valid;
    bool forget_queued;
    uint64_t deadline_us;

    os_mutex_lock(&s_bt.lock);
    phase = s_bt.recovery_phase;
    peer_valid = s_bt.recovery_peer_valid;
    forget_queued = s_bt.recovery_forget_queued;
    memcpy(peer, s_bt.recovery_peer, sizeof(peer));
    deadline_us = s_bt.recovery_deadline_us;
    os_mutex_unlock(&s_bt.lock);
    if (phase == BT_RECOVERY_NONE) {
        return;
    }
    if (sys_time_get_us() >= deadline_us) {
        IM_LOGW("BT: recovery timed out phase=%d", (int)phase);
        recovery_finish(false);
        return;
    }
    switch (phase) {
    case BT_RECOVERY_REQUESTED:
        if (!status->connected && !status->link_busy) {
            os_mutex_lock(&s_bt.lock);
            s_bt.recovery_phase = BT_RECOVERY_VERIFYING;
            os_mutex_unlock(&s_bt.lock);
            return;
        }
        if (im_bt_service_disconnect() == IM_OK) {
            os_mutex_lock(&s_bt.lock);
            s_bt.recovery_phase = BT_RECOVERY_DISCONNECTING;
            os_mutex_unlock(&s_bt.lock);
        }
        break;
    case BT_RECOVERY_DISCONNECTING:
        if (!status->link_busy) {
            os_mutex_lock(&s_bt.lock);
            s_bt.recovery_phase = BT_RECOVERY_VERIFYING;
            os_mutex_unlock(&s_bt.lock);
        }
        break;
    case BT_RECOVERY_VERIFYING:
        if (forget_queued) {
            os_mutex_lock(&s_bt.lock);
            s_bt.recovery_phase = BT_RECOVERY_REOPENING;
            os_mutex_unlock(&s_bt.lock);
            return;
        }
        if (!peer_valid) {
            (void)im_bt_discoverable_set(true);
            recovery_finish(true);
            return;
        }
        if (peer_has_bond(peer)) {
            /*
             * im_bt_forget only queues work. Record that transition so later
             * polls wait for the bond store instead of queueing it again.
             */
            if (im_bt_service_forget(peer) == IM_OK) {
                os_mutex_lock(&s_bt.lock);
                s_bt.recovery_forget_queued = true;
                s_bt.recovery_phase = BT_RECOVERY_REOPENING;
                os_mutex_unlock(&s_bt.lock);
            }
            return;
        }
        (void)im_bt_discoverable_set(true);
        recovery_finish(true);
        break;
    case BT_RECOVERY_REOPENING:
        if (!peer_valid || !peer_has_bond(peer)) {
            (void)im_bt_discoverable_set(true);
            recovery_finish(true);
        }
        break;
    default:
        recovery_finish(false);
        break;
    }
}

static error_code_t prepare_link_key_store(void)
{
    /*
     * The product firmware uses /data for its persistent configuration.
     * Leaving the capability layer on its sample default would silently
     * discard every bond each boot and make the phone retain a stale key.
     */
    if (!dashboard_data_path_valid()) {
        return IM_ERR_NOT_READY;
    }
    return IM_OK;
}

static error_code_t try_initialize(void)
{
    error_code_t ret;

    /*
     * Initialization runs in the product worker and is restartable. The
     * hotplug sample will log one stage after it completes so a cold-start
     * failure is attributable without enabling the vendor packet trace.
     */
    if (s_bt.init_stage < 1U) {
        IM_LOGI("BT: init stage 1/5 config");
        ret = prepare_default_config();
        if (ret != IM_OK) {
            IM_LOGW("BT: config stage failed ret=%d", (int)ret);
            return ret;
        }
        s_bt.init_stage = 1U;
    }
    if (s_bt.init_stage < 2U) {
        ret = prepare_link_key_store();
        if (ret != IM_OK) {
            IM_LOGW("BT: link-key storage unavailable ret=%d", (int)ret);
            return ret;
        }
        IM_LOGI("BT: init stage 2/5 wireless power and SDIO");
        ret = im_net_wifi_init();
        if (ret != IM_OK) {
            IM_LOGW("BT: wireless stage failed ret=%d", (int)ret);
            return ret;
        }
        s_bt.init_stage = 2U;
    }
    if (s_bt.init_stage < 3U) {
        IM_LOGI("BT: init stage 3/5 BT service");
        /*
         * Apply the product identity before A2DP Sink registration. The sink
         * uses this value in both GAP and its SDP ServiceName attribute, so
         * phones no longer discover a stale vendor/default name in a later
         * profile query.
         */
        ret = im_bt_service_prepare();
        if (ret != IM_OK) {
            IM_LOGW("BT: service stage failed ret=%d", (int)ret);
            return ret;
        }
        s_bt.init_stage = 3U;
    }
    if (s_bt.init_stage < 4U) {
        IM_LOGI("BT: init stage 4/5 product sink");
        ret = dashboard_bt_audio_sink_register();
        if (ret != IM_OK) {
            IM_LOGW("BT: sink stage failed ret=%d", (int)ret);
            return ret;
        }
        s_bt.init_stage = 4U;
    }
    if (s_bt.init_stage < 6U) {
        IM_LOGI("BT: init stage 5/5 A2DP Sink role");
        ret = im_bt_service_set_role(IM_BT_ROLE_SINK);
        if (ret == IM_ERR_IO) {
            im_bt_status_t status;

            if (im_bt_service_get_status(&status) == IM_OK &&
                status.role == IM_BT_ROLE_SINK) {
                IM_LOGW("BT: sink active but role could not be persisted");
                ret = IM_OK;
            }
        }
        if (ret != IM_OK) {
            IM_LOGW("BT: role stage failed ret=%d", (int)ret);
            return ret;
        }
        s_bt.init_stage = 6U;
    }
    set_initialized(true);
    IM_LOGI("BT: IMSPEED A2DP Sink ready");
    return IM_OK;
}

static error_code_t apply_enabled(bool enabled)
{
    error_code_t ret = im_bt_service_set_enabled(enabled);
    im_bt_status_t status;

    if (ret != IM_OK &&
        im_bt_service_get_status(&status) == IM_OK &&
        status.enabled == enabled) {
        if (ret == IM_ERR_IO) {
            IM_LOGW("BT: state changed, persistence failed");
        } else {
            IM_LOGW("BT: operation returned %d after reaching target state",
                    (int)ret);
        }
        ret = IM_OK;
    }
    if (ret == IM_OK) {
        os_mutex_lock(&s_bt.lock);
        s_bt.enabled = enabled;
        s_bt.status.enabled = enabled;
        os_mutex_unlock(&s_bt.lock);
        IM_LOGI("BT: %s", enabled ? "enabled" : "disabled");
    }
    return ret;
}

static void publish_status(void)
{
    im_bt_status_t bt_status;
    uint32_t dropped = 0U;
    uint32_t errors = 0U;
    dashboard_bt_media_status_t snapshot;

    if (im_bt_service_get_status(&bt_status) != IM_OK) {
        return;
    }
    dashboard_bt_audio_sink_get_counters(NULL, &dropped, &errors);
    os_mutex_lock(&s_bt.lock);
    snapshot = s_bt.status;
    snapshot.lifecycle = s_bt.initialized ? DASHBOARD_BT_LIFECYCLE_READY :
                                            s_bt.status.lifecycle;
    snapshot.state = bt_status.state;
    snapshot.enabled = bt_status.enabled;
    snapshot.discoverable = bt_status.discoverable;
    snapshot.connected = bt_status.connected;
    snapshot.streaming = bt_status.streaming;
    snapshot.peer_valid = bt_status.peer_valid;
    memcpy(snapshot.peer, bt_status.peer, sizeof(snapshot.peer));
    snapshot.sample_rate_hz = bt_status.sample_rate_hz;
    snapshot.channels = bt_status.channels;
    snapshot.volume_0_127 = bt_status.volume_0_127;
    snapshot.packets = dashboard_bt_audio_sink_packets_get();
    snapshot.pcm_frames = dashboard_bt_audio_sink_pcm_frames_get();
    snapshot.dropped_frames = dropped;
    snapshot.sink_dropped_frames = bt_status.dropped_frames;
    snapshot.xruns = bt_status.xruns;
    snapshot.ring_full = dashboard_bt_audio_sink_ring_full_get();
    snapshot.errors = errors;
    snapshot.last_error = bt_status.last_error;
    snapshot.disconnect_reason = bt_status.disconnect_reason;
    s_bt.status = snapshot;

    /*
     * A2DP packets are bursty, so instantaneous packet counts do not expose
     * sustained supply. PCM frames are the clock-independent unit and let us
     * verify that 48 kHz mono reaches the Player at the expected rate.
     */
    {
        uint64_t now_us = sys_time_get_us();
        uint32_t frames = snapshot.pcm_frames;

        if (s_bt.rate_sample_time_us == 0U) {
            s_bt.rate_sample_time_us = now_us;
            s_bt.rate_sample_pcm_frames = frames;
        } else if (now_us - s_bt.rate_sample_time_us >= 1000000ULL) {
            uint64_t elapsed_us = now_us - s_bt.rate_sample_time_us;
            uint32_t delta_frames = frames - s_bt.rate_sample_pcm_frames;

            s_bt.status.pcm_fps = (uint32_t)(
                ((uint64_t)delta_frames * 1000000ULL + elapsed_us / 2U) /
                elapsed_us);
            s_bt.rate_sample_time_us = now_us;
            s_bt.rate_sample_pcm_frames = frames;
        }
    }
    os_mutex_unlock(&s_bt.lock);
}

static void reconnect_state_update(const im_bt_status_t *status)
{
    if (status == NULL || !status->connected || !status->peer_valid) {
        return;
    }
    os_mutex_lock(&s_bt.lock);
    memcpy(s_bt.reconnect_peer, status->peer, sizeof(s_bt.reconnect_peer));
    s_bt.reconnect_peer_valid = true;
    os_mutex_unlock(&s_bt.lock);
}

static void worker(void *argument)
{
    (void)argument;
    for (;;) {
        bool running;
        bool initialized;
        bool requested;
        uint32_t enable_generation;
        uint64_t now_us;
        uint64_t next_init_retry_us;
        int ret;

        os_mutex_lock(&s_bt.lock);
        running = s_bt.running;
        initialized = s_bt.initialized;
        requested = s_bt.enable_requested;
        enable_generation = s_bt_enable_generation;
        next_init_retry_us = s_bt.next_init_retry_us;
        now_us = sys_time_get_us();
        os_mutex_unlock(&s_bt.lock);
        if (!running) {
            break;
        }
        if (!initialized && requested &&
            now_us >= next_init_retry_us) {
            (void)dashboard_audio_service_request_player();
            ret = try_initialize();
            if (ret != IM_OK) {
                os_mutex_lock(&s_bt.lock);
                s_bt.status.lifecycle = DASHBOARD_BT_LIFECYCLE_ERROR;
                s_bt.status.last_error = ret;
                s_bt.next_init_retry_us = now_us +
                    ((uint64_t)(ret == IM_ERR_NOT_READY ?
                        BT_MEDIA_INIT_RETRY_MS :
                        BT_MEDIA_INIT_STAGE_RETRY_MS) * 1000ULL);
                os_mutex_unlock(&s_bt.lock);
                IM_LOGW("BT: init retry pending ret=%d", (int)ret);
            } else {
                /*
                 * Initialization can take several seconds. Power-off may
                 * arrive while it runs; apply the newest requested state and
                 * skip the stale pass if another request arrives during it.
                 */
                os_mutex_lock(&s_bt.lock);
                initialized = s_bt.initialized && s_bt.running;
                requested = s_bt.enable_requested;
                enable_generation = s_bt_enable_generation;
                os_mutex_unlock(&s_bt.lock);
                if (!initialized) {
                    continue;
                }
                (void)apply_enabled(requested);
                os_mutex_lock(&s_bt.lock);
                if (s_bt_enable_generation != enable_generation) {
                    os_mutex_unlock(&s_bt.lock);
                    continue;
                }
                os_mutex_unlock(&s_bt.lock);
            }
        }
        if (initialized) {
            bool enabled;
            im_bt_status_t status;

            os_mutex_lock(&s_bt.lock);
            enabled = s_bt.enabled;
            os_mutex_unlock(&s_bt.lock);
            if (enabled != requested) {
                ret = apply_enabled(requested);
                if (ret != IM_OK) {
                    os_mutex_lock(&s_bt.lock);
                    s_bt.status.last_error = ret;
                    os_mutex_unlock(&s_bt.lock);
                }
                /* Re-read the target after the potentially long BT operation;
                 * a new power request must win without waiting one poll period. */
                os_mutex_lock(&s_bt.lock);
                requested = s_bt.enable_requested;
                enabled = s_bt.enabled;
                initialized = s_bt.initialized && s_bt.running;
                os_mutex_unlock(&s_bt.lock);
                if (!initialized) {
                    continue;
                }
            }
            if (!enabled && !requested) {
                /* Do not drive reconnect/recovery while a requested OFF is
                 * pending, but still publish the true driver state below. */
                if (im_bt_service_get_status(&status) == IM_OK) {
                    s_bt.status.enabled = status.enabled;
                }
            } else if (im_bt_service_get_status(&status) == IM_OK) {
                recovery_step(&status);
                reconnect_state_update(&status);
            }
            publish_status();
        }
        {
            bool cancel_media;
            bool immediate_retire;
            bool requested_now;

            os_mutex_lock(&s_bt.lock);
            cancel_media = s_bt.cancel_media_pending;
            s_bt.cancel_media_pending = false;
            requested_now = s_bt.enable_requested;
            immediate_retire = !requested_now;
            os_mutex_unlock(&s_bt.lock);
            if (cancel_media) {
                swtbt_stack_avrcp_media_cancel_pending();
            }
            dashboard_bt_audio_sink_service_retire(cancel_media ||
                                                   immediate_retire);
        }
        if (initialized) {
            bool requested_now;

            os_mutex_lock(&s_bt.lock);
            requested_now = s_bt.enable_requested;
            os_mutex_unlock(&s_bt.lock);
            if (requested_now != requested) {
                continue;
            }
        }
        (void)os_semaphore_wait_timeout(&s_bt.wake, BT_MEDIA_POLL_MS);
    }
    os_thread_delete(NULL);
}

error_code_t dashboard_bt_media_service_start(void)
{
    error_code_t ret;

    os_mutex_lock(&s_bt_start_lock);
    if (s_bt.lock_ready) {
        os_mutex_unlock(&s_bt_start_lock);
        return IM_OK;
    }

    /*
     * Register MSC1 before the wireless worker starts. Bluetooth uses the
     * shared SDIO controller; removable microSD is not part of the product.
     */
    ret = board_wifi_init();
    if (ret != IM_OK) {
        IM_LOGW("BT: board transport init failed ret=%d", (int)ret);
        os_mutex_unlock(&s_bt_start_lock);
        return ret;
    }

    s_bt.status.lifecycle = DASHBOARD_BT_LIFECYCLE_STARTING;
    s_bt.status.state = IM_BT_STATE_OFF;
    s_bt.status.volume_0_127 = 127U;
    s_bt.enable_requested = false;
    s_bt.enabled = false;
    s_bt.initialized = false;
    s_bt.init_stage = 0U;
    s_bt.next_init_retry_us = 0U;
    s_bt.recovery_phase = BT_RECOVERY_NONE;
    s_bt.cancel_media_pending = false;
    memset(s_bt.reconnect_peer, 0, sizeof(s_bt.reconnect_peer));
    s_bt.reconnect_peer_valid = false;
    os_mutex_init(&s_bt.lock);
    s_bt.lock_ready = true;
    (void)im_bt_config_init(DASHBOARD_DATA_CONFIG_PATH "/bt_config.json");
    if (os_semaphore_init(&s_bt.wake, 0U) != 0) {
        os_mutex_uninit(&s_bt.lock);
        s_bt.lock_ready = false;
        os_mutex_unlock(&s_bt_start_lock);
        return IM_ERR_NO_MEMORY;
    }
    s_bt.wake_ready = true;
    s_bt_enable_generation = 0U;
    s_bt.running = true;
    s_bt.thread = os_thread_create("dashboard-bt", BT_MEDIA_STACK_BYTES,
                                   worker, NULL);
    if (s_bt.thread == NULL) {
        s_bt.running = false;
        os_semaphore_uninit(&s_bt.wake);
        s_bt.wake_ready = false;
        os_mutex_uninit(&s_bt.lock);
        s_bt.lock_ready = false;
        os_mutex_unlock(&s_bt_start_lock);
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(s_bt.thread, OS_priority_normal);
    {
        error_code_t name_ret = dashboard_bt_media_service_set_name(BT_MEDIA_NAME);

        if (name_ret != IM_OK && name_ret != IM_ERR_NOT_READY) {
            IM_LOGW("BT: pre-service name setup failed ret=%d", (int)name_ret);
        }
    }
    os_mutex_unlock(&s_bt_start_lock);
    IM_LOGI("BT: media service starting in OFF state");
    return IM_OK;
}

error_code_t dashboard_bt_media_service_set_name(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return IM_ERR_INVALID_PARAM;
    }
    return im_bt_service_name_set(name);
}

error_code_t dashboard_bt_media_service_set_enabled(bool enabled)
{
    if (!s_bt.lock_ready) {
        return IM_ERR_NOT_READY;
    }
    os_mutex_lock(&s_bt.lock);
    s_bt.enable_requested = enabled;
    s_bt_enable_generation++;
    if (s_bt_enable_generation == 0U) {
        s_bt_enable_generation = 1U;
    }
    os_mutex_unlock(&s_bt.lock);
    wake_worker();
    return IM_OK;
}

error_code_t dashboard_bt_media_service_set_enabled_sync(bool enabled,
                                                         uint32_t timeout_ms)
{
    uint64_t deadline_us;

    if (!s_bt.lock_ready) {
        return IM_ERR_NOT_READY;
    }
    os_mutex_lock(&s_bt.lock);
    s_bt.enable_requested = enabled;
    s_bt_enable_generation++;
    if (s_bt_enable_generation == 0U) {
        s_bt_enable_generation = 1U;
    }
    os_mutex_unlock(&s_bt.lock);
    wake_worker();
    deadline_us = sys_time_get_us() +
                  (uint64_t)((timeout_ms == 0U ? 5000U : timeout_ms) * 1000ULL);
    for (;;) {
        bool enabled_now;
        bool requested;
        bool initialized;

        os_mutex_lock(&s_bt.lock);
        enabled_now = s_bt.enabled;
        requested = s_bt.enable_requested;
        initialized = s_bt.initialized;
        os_mutex_unlock(&s_bt.lock);
        if (!enabled && !initialized) {
            /*
             * Cold boot stays radio-off. If initialization has not started,
             * an OFF request is already complete and must not wait for the
             * five-second timeout or trigger a later Bluetooth startup.
             */
            return IM_OK;
        }
        if (initialized && enabled_now == enabled &&
            requested == enabled) {
            return IM_OK;
        }
        if (sys_time_get_us() >= deadline_us) {
            return IM_ERR_TIMEOUT;
        }
        os_msleep(10U);
    }
}

void dashboard_bt_media_service_get_status(dashboard_bt_media_status_t *status)
{
    if (status == NULL) {
        return;
    }
    if (!s_bt.lock_ready) {
        memset(status, 0, sizeof(*status));
        status->lifecycle = DASHBOARD_BT_LIFECYCLE_STOPPED;
        return;
    }
    os_mutex_lock(&s_bt.lock);
    *status = s_bt.status;
    os_mutex_unlock(&s_bt.lock);
}

void dashboard_bt_media_service_get_player(
    dashboard_bt_player_snapshot_t *snapshot)
{
    swtbt_stack_avrcp_media_snapshot_t avrcp;

    if (snapshot == NULL) {
        return;
    }
    memset(snapshot, 0, sizeof(*snapshot));
    swtbt_stack_avrcp_get_media_snapshot(&avrcp);
    snapshot->controller_connected = avrcp.controller_connected;
    snapshot->status_known = avrcp.status_known;
    snapshot->position_known = avrcp.position_known;
    snapshot->duration_known = avrcp.duration_known;
    snapshot->metadata_known = avrcp.metadata_known;
    snapshot->media_input_ready = avrcp.media_input_ready;
    switch (avrcp.playback_status) {
    case AVRCP_PLAYBACK_STATUS_PLAYING:
        snapshot->playback = DASHBOARD_BT_PLAYBACK_PLAYING;
        break;
    case AVRCP_PLAYBACK_STATUS_PAUSED:
        snapshot->playback = DASHBOARD_BT_PLAYBACK_PAUSED;
        break;
    case AVRCP_PLAYBACK_STATUS_STOPPED:
        snapshot->playback = DASHBOARD_BT_PLAYBACK_STOPPED;
        break;
    default:
        snapshot->playback = DASHBOARD_BT_PLAYBACK_UNKNOWN;
        break;
    }
    snapshot->position_ms = avrcp.position_ms;
    snapshot->duration_ms = avrcp.duration_ms;
    snapshot->revision = avrcp.revision;
    snapshot->track_generation = avrcp.track_generation;
    snapshot->in_flight_operation = avrcp.in_flight_operation;
    snapshot->control_state = (uint8_t)avrcp.control_state;
    snapshot->last_control_operation = avrcp.last_control_operation;
    snapshot->last_control_response = avrcp.last_control_response;
    snapshot->last_control_status = avrcp.last_control_status;
    snapshot->control_enqueue_count = avrcp.control_enqueue_count;
    snapshot->control_sent_count = avrcp.control_sent_count;
    snapshot->control_accepted_count = avrcp.control_accepted_count;
    snapshot->control_rejected_count = avrcp.control_rejected_count;
    snapshot->control_busy_count = avrcp.control_busy_count;
    snapshot->control_timeout_count = avrcp.control_timeout_count;
    memcpy(snapshot->title, avrcp.title, sizeof(snapshot->title));
    memcpy(snapshot->artist, avrcp.artist, sizeof(snapshot->artist));
    memcpy(snapshot->album, avrcp.album, sizeof(snapshot->album));
}

error_code_t dashboard_bt_media_service_previous(void)
{
    const int result = swtbt_stack_avrcp_media_previous();
    const error_code_t mapped =
        result == BTSTACK_DEMO_POST_QUEUE_FULL ? IM_ERR_BUSY :
        result == BTSTACK_DEMO_POST_OK ? IM_OK : IM_ERR_NOT_READY;

    IM_LOGI("media control previous result=%d mapped=%d", result, (int)mapped);
    if (mapped == IM_OK) {
        IM_LOGI("media control enqueue previous");
    }
    return mapped;
}

error_code_t dashboard_bt_media_service_toggle_play_pause(void)
{
    const int result = swtbt_stack_avrcp_media_toggle_play_pause();
    const error_code_t mapped =
        result == BTSTACK_DEMO_POST_QUEUE_FULL ? IM_ERR_BUSY :
        result == BTSTACK_DEMO_POST_OK ? IM_OK : IM_ERR_NOT_READY;

    IM_LOGI("media control toggle result=%d mapped=%d", result, (int)mapped);
    if (mapped == IM_OK) {
        IM_LOGI("media control enqueue play_pause");
    }
    return mapped;
}

error_code_t dashboard_bt_media_service_next(void)
{
    const int result = swtbt_stack_avrcp_media_next();
    const error_code_t mapped =
        result == BTSTACK_DEMO_POST_QUEUE_FULL ? IM_ERR_BUSY :
        result == BTSTACK_DEMO_POST_OK ? IM_OK : IM_ERR_NOT_READY;

    IM_LOGI("media control next result=%d mapped=%d", result, (int)mapped);
    if (mapped == IM_OK) {
        IM_LOGI("media control enqueue next");
    }
    return mapped;
}

void dashboard_bt_media_service_deinit(void)
{
    bool initialized;

    os_mutex_lock(&s_bt_start_lock);
    if (!s_bt.lock_ready) {
        os_mutex_unlock(&s_bt_start_lock);
        return;
    }
    os_mutex_lock(&s_bt.lock);
    s_bt.running = false;
    os_mutex_unlock(&s_bt.lock);
    wake_worker();
    if (s_bt.thread != NULL) {
        (void)os_thread_join(s_bt.thread, NULL);
        s_bt.thread = NULL;
    }
    os_mutex_lock(&s_bt.lock);
    initialized = s_bt.initialized;
    os_mutex_unlock(&s_bt.lock);
    if (initialized) {
        (void)im_bt_service_set_enabled(false);
    }
    dashboard_bt_audio_sink_deinit();
    os_semaphore_uninit(&s_bt.wake);
    os_mutex_uninit(&s_bt.lock);
    memset(&s_bt, 0, sizeof(s_bt));
    os_mutex_unlock(&s_bt_start_lock);
}

void dashboard_bt_media_service_quiet(bool quiet)
{
    im_log_set_level(quiet ? IM_LOG_LEVEL_WARN : IM_LOG_LEVEL_INFO);
}

void dashboard_bt_media_service_cancel_pending(void)
{
    if (!s_bt.lock_ready) {
        return;
    }
    os_mutex_lock(&s_bt.lock);
    s_bt.recovery_phase = BT_RECOVERY_NONE;
    s_bt.recovery_peer_valid = false;
    s_bt.recovery_forget_queued = false;
    s_bt.recovery_deadline_us = 0U;
    s_bt.cancel_media_pending = true;
    os_mutex_unlock(&s_bt.lock);
    wake_worker();
}
