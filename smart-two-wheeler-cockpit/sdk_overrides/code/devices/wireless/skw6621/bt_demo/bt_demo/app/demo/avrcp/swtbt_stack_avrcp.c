/* One-speaker AVRCP Controller + Target test. All protocol state and APIs run
 * on the Host; the serial shell only posts copied requests to demo_dispatch. */
#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "demo/a2dp_sink/swtbt_stack_a2dp_sink.h"
#include "demo/a2dp_source/swtbt_stack_a2dp_source.h"
#include "demo/classic/swtbt_stack_classic.h"
#include "demo/common/swtbt_stack_demo_dispatch.h"
#include "im_bt_skw6621.h"
#include "os/mutex.h"
#include "shell_macro.h"
#include "swtbt_stack_avrcp.h"

#define IM_BT_AVRCP_SETUP_TIMEOUT_MS 45000U
#define IM_BT_AVRCP_CLOSE_TIMEOUT_MS 10000U
#define IM_BT_AVRCP_MEDIA_TIMEOUT_MS 3000U
#define IM_BT_AVRCP_METADATA_RETRY_MS 500U
#define IM_BT_AVRCP_METADATA_RETRY_MAX 12U
#define IM_BT_AVRCP_METADATA_TIMEOUT_MS 2000U
#define IM_BT_AVRCP_METADATA_COMMIT_MS 750U
#define IM_BT_AVRCP_METADATA_PERIOD_MS 15000U
#define IM_BT_AVRCP_STATUS_SETTLE_MS 350U
#define IM_BT_AVRCP_STATUS_PERIOD_MS 10000U

typedef enum {
    REMOTE_IDLE,
    REMOTE_CONNECTING,
    REMOTE_CONNECTED,
    REMOTE_DISCONNECTING,
    REMOTE_FAULT
} remote_state_t;

typedef enum {
    REQ_CONNECT,
    REQ_DISCONNECT,
    REQ_STATUS,
    REQ_METADATA_REFRESH,
    REQ_VOLUME,
    REQ_UP,
    REQ_DOWN,
    REQ_MEDIA_OPERATION
} request_type_t;

typedef struct {
    request_type_t type;
    uint8_t volume;
    uint8_t operation;
    uint8_t reserved[2];
    uint32_t generation;
    uint32_t sequence;
} remote_request_t;

typedef char
    remote_request_fits_queue[sizeof(remote_request_t) <= BTSTACK_DEMO_REQUEST_BYTES ? 1 : -1];

static DEFINE_MUTEX(media_snapshot_lock);
static swtbt_stack_avrcp_media_snapshot_t media_snapshot;
static uint8_t media_snapshot_ready;

#define MEDIA_PENDING_TITLE  (1U << 0)
#define MEDIA_PENDING_ARTIST (1U << 1)
#define MEDIA_PENDING_ALBUM  (1U << 2)
#define MEDIA_PENDING_LENGTH (1U << 3)

static struct {
    remote_state_t state;
    bd_addr_t peer;
    hci_con_handle_t handle;
    uint16_t cid;
    uint8_t initialized, protocol_initialized, target_registered, controller_registered;
    uint8_t channel_open, disconnect_requested;
    uint8_t volume_valid, actual_volume, last_status;
    uint32_t event_capabilities;
    uint32_t request_generation;
    uint32_t control_sequence;
    uint32_t control_busy;
    uint8_t in_flight_operation;
    swtbt_stack_avrcp_control_state_t control_state;
    uint8_t last_control_operation;
    uint8_t last_control_response;
    uint8_t last_control_status;
    uint32_t control_enqueue_count;
    uint32_t control_sent_count;
    uint32_t control_accepted_count;
    uint32_t control_rejected_count;
    uint32_t control_busy_count;
    uint32_t control_timeout_count;
    swtbt_stack_avrcp_media_snapshot_t media_pending;
    uint8_t media_pending_fields;
    uint8_t track_change_notification_seen;
    uint32_t track_change_local_asserted_ms;
    uint8_t last_track_identifier[8];
    uint8_t last_track_identifier_valid;
    avrcp_playback_status_t playback;
    uint8_t metadata_request_pending;
    uint8_t metadata_inflight;
    uint8_t metadata_fields_seen;
    uint8_t metadata_retry_count;
    uint8_t last_status_position_known;
    uint8_t last_status_duration_known;
    uint32_t last_status_position_ms;
    uint32_t last_status_duration_ms;
    uint16_t metadata_attempts;
    uint16_t metadata_done_count;
    uint16_t metadata_error_count;
} remote;

static void request_on_host(const void *data, uint16_t size);
static void media_control_on_host(avrcp_operation_id_t operation,
                                  uint32_t generation,
                                  uint32_t sequence);
static void media_metadata_timer(swtbt_stack_timer_source_t *timer);
static void media_metadata_start_on_host(void *context);
static void media_metadata_retry_timer(swtbt_stack_timer_source_t *timer);
static void media_metadata_watchdog_timer(swtbt_stack_timer_source_t *timer);
static void media_metadata_period_timer(swtbt_stack_timer_source_t *timer);
static void media_metadata_complete(bool success);
static void media_track_generation_advance(void);
static void media_play_status_timer(swtbt_stack_timer_source_t *timer);
static void media_play_status_arm(uint32_t delay_ms);
static bool selected_link(void);

static swtbt_stack_timer_source_t operation_timer;
static swtbt_stack_timer_source_t media_timer;
static swtbt_stack_timer_source_t metadata_timer;
static swtbt_stack_timer_source_t metadata_retry_timer;
static swtbt_stack_timer_source_t metadata_watchdog_timer;
static swtbt_stack_timer_source_t metadata_period_timer;
static swtbt_stack_timer_source_t play_status_timer;
static swtbt_stack_context_callback_registration_t metadata_start_registration;
static uint8_t target_record[256];
static uint8_t controller_record[256];
/* File metadata/position are not exposed yet. Never advertise the removed
 * test melody as the selected track; strings must outlive the Host. */
static const avrcp_track_t file_track = {
    {0, 0, 0, 0, 0, 0, 0, 1}, 1, "Local audio file", "G32S10", "Bluetooth audio", "", 0, 0};

static const char *state_name(void)
{
    static const char *names[] = {"idle", "connecting", "connected", "disconnecting", "fault"};
    return names[remote.state];
}

static void media_diagnostics_publish(void)
{
    os_mutex_lock(&media_snapshot_lock);
    media_snapshot.control_sequence = remote.control_sequence;
    media_snapshot.in_flight_operation = remote.in_flight_operation;
    media_snapshot.control_state = remote.control_state;
    media_snapshot.last_control_operation = remote.last_control_operation;
    media_snapshot.last_control_response = remote.last_control_response;
    media_snapshot.last_control_status = remote.last_control_status;
    media_snapshot.control_enqueue_count = remote.control_enqueue_count;
    media_snapshot.control_sent_count = remote.control_sent_count;
    media_snapshot.control_accepted_count = remote.control_accepted_count;
    media_snapshot.control_rejected_count = remote.control_rejected_count;
    media_snapshot.control_busy_count = remote.control_busy_count;
    media_snapshot.control_timeout_count = remote.control_timeout_count;
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
}

static void media_control_busy_clear(void)
{
    __atomic_store_n(&remote.control_busy, 0U, __ATOMIC_RELEASE);
}

static void media_control_clear_locked(swtbt_stack_avrcp_control_state_t state)
{
    media_control_busy_clear();
    remote.control_state = state;
    remote.in_flight_operation = AVRCP_OPERATION_ID_INVALID;
    swtbt_stack_run_loop_remove_timer(&media_timer);
    media_snapshot.control_sequence = remote.control_sequence;
    media_snapshot.in_flight_operation = remote.in_flight_operation;
    media_snapshot.control_state = remote.control_state;
    media_snapshot.last_control_operation = remote.last_control_operation;
    media_snapshot.last_control_response = remote.last_control_response;
    media_snapshot.last_control_status = remote.last_control_status;
    media_snapshot.control_enqueue_count = remote.control_enqueue_count;
    media_snapshot.control_sent_count = remote.control_sent_count;
    media_snapshot.control_accepted_count = remote.control_accepted_count;
    media_snapshot.control_rejected_count = remote.control_rejected_count;
    media_snapshot.control_busy_count = remote.control_busy_count;
    media_snapshot.control_timeout_count = remote.control_timeout_count;
    media_snapshot.revision++;
}

static void media_reset(bool connected)
{
    os_mutex_lock(&media_snapshot_lock);
    media_snapshot.controller_connected = connected;
    media_snapshot.status_known = false;
    media_snapshot.position_known = false;
    media_snapshot.duration_known = false;
    media_snapshot.metadata_known = false;
    /* Channel establishment is sufficient for transport commands. Optional
     * play-status and metadata responses affect presentation only. */
    media_snapshot.media_input_ready = connected;
    media_snapshot.playback_status = AVRCP_PLAYBACK_STATUS_STOPPED;
    media_snapshot.position_ms = 0U;
    media_snapshot.duration_ms = 0U;
    media_snapshot.track_generation = 0U;
    media_snapshot.title[0] = '\0';
    media_snapshot.artist[0] = '\0';
    media_snapshot.album[0] = '\0';
    remote.media_pending.title[0] = '\0';
    remote.media_pending.artist[0] = '\0';
    remote.media_pending.album[0] = '\0';
    remote.media_pending.duration_ms = 0U;
    remote.media_pending.duration_known = false;
    remote.media_pending_fields = 0U;
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
    remote.metadata_request_pending = 0U;
    remote.metadata_inflight = 0U;
    remote.metadata_fields_seen = 0U;
    remote.metadata_retry_count = 0U;
    remote.metadata_attempts = 0U;
    remote.metadata_done_count = 0U;
    remote.metadata_error_count = 0U;
    remote.track_change_local_asserted_ms = 0U;
    remote.track_change_notification_seen = 0U;
    memset(remote.last_track_identifier, 0, sizeof(remote.last_track_identifier));
    remote.last_track_identifier_valid = 0U;
    remote.last_status_position_known = 0U;
    remote.last_status_duration_known = 0U;
    remote.last_status_position_ms = 0U;
    remote.last_status_duration_ms = 0U;
    swtbt_stack_run_loop_remove_timer(&metadata_timer);
    swtbt_stack_run_loop_remove_timer(&metadata_retry_timer);
    swtbt_stack_run_loop_remove_timer(&metadata_watchdog_timer);
    swtbt_stack_run_loop_remove_timer(&metadata_period_timer);
    swtbt_stack_run_loop_remove_timer(&play_status_timer);
    media_control_clear_locked(SWTBT_STACK_AVRCP_CONTROL_IDLE);
}

void swtbt_stack_avrcp_get_media_snapshot(swtbt_stack_avrcp_media_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    if (__atomic_load_n(&media_snapshot_ready, __ATOMIC_ACQUIRE)) {
        os_mutex_lock(&media_snapshot_lock);
        *snapshot = media_snapshot;
        os_mutex_unlock(&media_snapshot_lock);
    } else {
        memset(snapshot, 0, sizeof(*snapshot));
    }
}

static bool duration_available(uint32_t duration_ms)
{
    return duration_ms != 0U && duration_ms != 0xFFFFFFFFU;
}

static bool position_available(uint32_t position_ms)
{
    return position_ms != 0xFFFFFFFFU;
}

static bool media_update_status(avrcp_playback_status_t playback,
                                uint32_t position_ms, uint32_t duration_ms)
{
    bool duration_change_suspected = false;

    os_mutex_lock(&media_snapshot_lock);
    if (remote.last_status_position_known &&
        remote.last_status_duration_known &&
        position_available(position_ms) &&
        duration_available(duration_ms) &&
        (duration_ms > remote.last_status_duration_ms + 500U ||
         remote.last_status_duration_ms > duration_ms + 500U) &&
        remote.last_status_position_ms > position_ms + 3000U &&
        (remote.track_change_local_asserted_ms == 0U ||
         (uint32_t)(swtbt_stack_run_loop_get_time_ms() -
                    remote.track_change_local_asserted_ms) >= 5000U)) {
        duration_change_suspected = true;
    }
    media_snapshot.controller_connected = true;
    media_snapshot.media_input_ready = true;
    media_snapshot.status_known = true;
    media_snapshot.playback_status = playback;
    if (position_available(position_ms)) {
        media_snapshot.position_ms = position_ms;
        media_snapshot.position_known = true;
    }
    if (duration_available(duration_ms)) {
        media_snapshot.duration_ms = duration_ms;
        media_snapshot.duration_known = true;
    }
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
    if (duration_change_suspected) {
        media_track_generation_advance();
    }
    if (position_available(position_ms)) {
        remote.last_status_position_ms = position_ms;
        remote.last_status_position_known = 1U;
    }
    if (duration_available(duration_ms)) {
        remote.last_status_duration_ms = duration_ms;
        remote.last_status_duration_known = 1U;
    }
    return duration_change_suspected;
}

static void media_update_position(uint32_t position_ms)
{
    if (!position_available(position_ms)) {
        return;
    }
    os_mutex_lock(&media_snapshot_lock);
    media_snapshot.position_ms = position_ms;
    media_snapshot.position_known = true;
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
}

static void media_update_duration(uint32_t duration_ms)
{
    if (!duration_available(duration_ms)) {
        return;
    }
    os_mutex_lock(&media_snapshot_lock);
    remote.media_pending.duration_ms = duration_ms;
    remote.media_pending.duration_known = true;
    remote.media_pending_fields &= ~MEDIA_PENDING_LENGTH;
    media_snapshot.duration_ms = duration_ms;
    media_snapshot.duration_known = true;
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
}

static void media_track_generation_advance(void)
{
    os_mutex_lock(&media_snapshot_lock);
    media_snapshot.track_generation++;
    media_snapshot.position_ms = 0U;
    media_snapshot.position_known = false;
    media_snapshot.duration_ms = 0U;
    media_snapshot.duration_known = false;
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
}

static bool media_track_change_is_distinct(
    bool capability_known, bool capability_periodic)
{
    if (capability_known && capability_periodic) {
        return true;
    }
    /*
     * A repeated CHANGED_STABLE without a local NEXT/PREV command proves that
     * the source changed tracks. The first source-initiated change may arrive
     * close to an old local assertion, so allow it when enough time passed for
     * the later metadata refresh to be a genuinely new revision.
     */
    return remote.track_change_notification_seen != 0U ||
        remote.track_change_local_asserted_ms == 0U ||
        (uint32_t)(swtbt_stack_run_loop_get_time_ms() -
                   remote.track_change_local_asserted_ms) >= 5000U;
}

static bool media_track_identifier_advance(const uint8_t identifier[8])
{
    bool changed;

    if (identifier == NULL) {
        return false;
    }
    changed = remote.last_track_identifier_valid == 0U ||
              memcmp(remote.last_track_identifier, identifier,
                     sizeof(remote.last_track_identifier)) != 0;
    memcpy(remote.last_track_identifier, identifier,
           sizeof(remote.last_track_identifier));
    remote.last_track_identifier_valid = 1U;
    return changed;
}

static void media_copy_text(char destination[SWTBT_STACK_AVRCP_TEXT_MAX], const uint8_t *value,
                            uint16_t value_len)
{
    uint16_t length = 0U;
    if (destination == NULL || value == NULL) {
        return;
    }
    if (value_len > SWTBT_STACK_AVRCP_TEXT_MAX - 1U) {
        length = SWTBT_STACK_AVRCP_TEXT_MAX - 1U;
    } else {
        length = value_len;
    }
    /* Skip an optional AVRCP character-set prefix. The SDK exposes the decoded
     * UTF-8 bytes after that prefix; taking the tail here is not safe, so only
     * remove a leading 3-byte MIB-106 marker when it is present. */
    if (length >= 3U && value[0] == 0x00U && value[1] == 0x00U && value[2] == 0x6AU) {
        value += 3;
        length -= 3U;
    }
    memcpy(destination, value, length);
    destination[length] = '\0';
}

static void media_commit_text(
    char destination[SWTBT_STACK_AVRCP_TEXT_MAX], uint8_t field,
    const uint8_t *value, uint16_t value_len)
{
    char text[SWTBT_STACK_AVRCP_TEXT_MAX];

    media_copy_text(text, value, value_len);
    os_mutex_lock(&media_snapshot_lock);
    memcpy(destination, text, sizeof(text));
    remote.media_pending_fields &= ~field;
    media_snapshot.metadata_known = media_snapshot.title[0] != '\0' ||
                                    media_snapshot.artist[0] != '\0' ||
                                    media_snapshot.album[0] != '\0';
    media_snapshot.revision++;
    os_mutex_unlock(&media_snapshot_lock);
}

static void media_commit_metadata(void)
{
    os_mutex_lock(&media_snapshot_lock);
    if ((remote.media_pending_fields & MEDIA_PENDING_TITLE) != 0U) {
        memcpy(media_snapshot.title, remote.media_pending.title, sizeof(media_snapshot.title));
    }
    if ((remote.media_pending_fields & MEDIA_PENDING_ARTIST) != 0U) {
        memcpy(media_snapshot.artist, remote.media_pending.artist, sizeof(media_snapshot.artist));
    }
    if ((remote.media_pending_fields & MEDIA_PENDING_ALBUM) != 0U) {
        memcpy(media_snapshot.album, remote.media_pending.album, sizeof(media_snapshot.album));
    }
    if ((remote.media_pending_fields & MEDIA_PENDING_LENGTH) != 0U) {
        media_snapshot.duration_ms = remote.media_pending.duration_ms;
        media_snapshot.duration_known = true;
    }
    media_snapshot.metadata_known = media_snapshot.title[0] != '\0' ||
                                    media_snapshot.artist[0] != '\0' ||
                                    media_snapshot.album[0] != '\0';
    media_snapshot.revision++;
    remote.media_pending_fields = 0U;
    os_mutex_unlock(&media_snapshot_lock);
}

static void media_mark_input_ready(void)
{
    os_mutex_lock(&media_snapshot_lock);
    if (!media_snapshot.media_input_ready) {
        media_snapshot.media_input_ready = true;
        media_snapshot.revision++;
    }
    os_mutex_unlock(&media_snapshot_lock);
}

static void metadata_retry_arm(void)
{
    if (remote.metadata_inflight) {
        remote.metadata_request_pending = 1U;
        return;
    }
    if (remote.metadata_retry_count >=
        IM_BT_AVRCP_METADATA_RETRY_MAX) {
        printf("[swtbt_stack_avrcp] metadata retry exhausted\n");
        return;
    }
    remote.metadata_retry_count++;
    swtbt_stack_run_loop_remove_timer(&metadata_retry_timer);
    swtbt_stack_run_loop_set_timer_handler(
        &metadata_retry_timer, media_metadata_retry_timer);
    swtbt_stack_run_loop_set_timer(
        &metadata_retry_timer, IM_BT_AVRCP_METADATA_RETRY_MS);
    swtbt_stack_run_loop_add_timer(&metadata_retry_timer);
}

static void media_metadata_timer(swtbt_stack_timer_source_t *timer)
{
    uint8_t status;

    (void)timer;
    if (!remote.metadata_request_pending ||
        remote.state != REMOTE_CONNECTED ||
        !remote.channel_open || !selected_link()) {
        return;
    }
    if (remote.metadata_inflight ||
        remote.in_flight_operation != AVRCP_OPERATION_ID_INVALID ||
        remote.control_busy) {
        return;
    }
    remote.metadata_request_pending = 0U;
    remote.metadata_attempts++;
    printf("[swtbt_stack_avrcp] title query begin n=%u retry=%u\n",
           (unsigned)remote.metadata_attempts, (unsigned)remote.metadata_retry_count);
    /*
     * The title is the only required field. Keep this transaction independent
     * of capability discovery and notification registration: this BTstack build
     * exposes one Controller transaction at a time, and phones can reject the
     * capability PDU even though GetElementAttributes remains usable.
     */
    /* Probe the standard all-attributes form first. Several phone stacks do
     * not complete the otherwise-valid single-Title request even though they
     * accept it locally. All-attributes is also the shortest transaction. */
    status = avrcp_controller_get_now_playing_info(remote.cid);
    if (status == ERROR_CODE_SUCCESS) {
        remote.metadata_inflight = 1U;
        remote.metadata_fields_seen = 0U;
        swtbt_stack_run_loop_remove_timer(&metadata_watchdog_timer);
        swtbt_stack_run_loop_set_timer_handler(
            &metadata_watchdog_timer, media_metadata_watchdog_timer);
        swtbt_stack_run_loop_set_timer(
            &metadata_watchdog_timer, IM_BT_AVRCP_METADATA_TIMEOUT_MS);
        swtbt_stack_run_loop_add_timer(&metadata_watchdog_timer);
        printf("[swtbt_stack_avrcp] title query accepted n=%u\n",
               (unsigned)remote.metadata_attempts);
        return;
    }
    remote.metadata_error_count++;
    printf("[swtbt_stack_avrcp] title request retry=%u status=0x%02x\n",
           (unsigned)remote.metadata_retry_count, status);
    remote.metadata_request_pending = 1U;
    metadata_retry_arm();
}

static void media_metadata_retry_timer(swtbt_stack_timer_source_t *timer)
{
    (void)timer;
    media_metadata_timer(NULL);
}

static void media_metadata_watchdog_timer(swtbt_stack_timer_source_t *timer)
{
    (void)timer;
    if (!remote.metadata_inflight) {
        return;
    }
        if (remote.metadata_fields_seen != 0U) {
        const bool have_title =
            (remote.metadata_fields_seen & MEDIA_PENDING_TITLE) != 0U;
        const bool have_length =
            (remote.metadata_fields_seen & MEDIA_PENDING_LENGTH) != 0U;

        if (have_title && have_length) {
            media_commit_metadata();
            printf("[swtbt_stack_avrcp] metadata transaction complete without DONE\n");
            media_metadata_complete(true);
            return;
        }
    }
    remote.metadata_error_count++;
    remote.metadata_inflight = 0U;
    remote.metadata_fields_seen = 0U;
    remote.media_pending_fields = 0U;
    remote.metadata_request_pending = 1U;
    printf("[swtbt_stack_avrcp] metadata transaction timeout\n");
    metadata_retry_arm();
}

static void media_metadata_complete(bool success)
{
    const uint8_t completed_fields = remote.metadata_fields_seen;

    swtbt_stack_run_loop_remove_timer(&metadata_watchdog_timer);
    remote.metadata_inflight = 0U;
    remote.metadata_fields_seen = 0U;
    if (success) {
        remote.metadata_done_count++;
        remote.metadata_retry_count = 0U;
        remote.media_pending_fields = 0U;
        remote.metadata_request_pending = 0U;
    } else {
        remote.media_pending_fields &= completed_fields;
        remote.metadata_request_pending = 1U;
        if (remote.state != REMOTE_CONNECTED) {
            return;
        }
        metadata_retry_arm();
    }
}

static void media_metadata_period_arm(uint32_t delay_ms)
{
    swtbt_stack_run_loop_remove_timer(&metadata_period_timer);
    swtbt_stack_run_loop_set_timer_handler(
        &metadata_period_timer, media_metadata_period_timer);
    swtbt_stack_run_loop_set_timer(&metadata_period_timer, delay_ms);
    swtbt_stack_run_loop_add_timer(&metadata_period_timer);
}

static void media_metadata_period_timer(swtbt_stack_timer_source_t *timer)
{
    (void)timer;
    if (remote.state != REMOTE_CONNECTED || !remote.channel_open ||
        !selected_link()) {
        return;
    }
    if (remote.in_flight_operation == AVRCP_OPERATION_ID_INVALID &&
        !remote.control_busy && !remote.metadata_inflight) {
        remote.metadata_retry_count = 0U;
        remote.metadata_request_pending = 1U;
        media_metadata_timer(NULL);
    }
    media_metadata_period_arm(IM_BT_AVRCP_METADATA_PERIOD_MS);
}

static void media_play_status_arm(uint32_t delay_ms)
{
    swtbt_stack_run_loop_remove_timer(&play_status_timer);
    swtbt_stack_run_loop_set_timer_handler(&play_status_timer,
                                           media_play_status_timer);
    swtbt_stack_run_loop_set_timer(&play_status_timer, delay_ms);
    swtbt_stack_run_loop_add_timer(&play_status_timer);
}

static void media_play_status_timer(swtbt_stack_timer_source_t *timer)
{
    uint8_t status;
    bool retry;

    (void)timer;
    if (remote.state != REMOTE_CONNECTED || !remote.channel_open ||
        !selected_link()) {
        return;
    }
    status = avrcp_controller_get_play_status(remote.cid);
    printf("[swtbt_stack_avrcp] play-status query status=0x%02x\n", status);
    os_mutex_lock(&media_snapshot_lock);
    retry = !media_snapshot.status_known ||
            !media_snapshot.position_known ||
            !media_snapshot.duration_known;
    os_mutex_unlock(&media_snapshot_lock);
    if (status == ERROR_CODE_SUCCESS && !retry) {
        media_play_status_arm(IM_BT_AVRCP_STATUS_PERIOD_MS);
    } else {
        media_play_status_arm(500U);
    }
}

static void media_metadata_start_on_host(void *context)
{
    (void)context;
    if (remote.metadata_request_pending && remote.state == REMOTE_CONNECTED &&
        remote.channel_open) {
        remote.metadata_retry_count = 0U;
        media_metadata_timer(NULL);
    }
}

static void media_begin_subscriptions(void)
{
    uint8_t notify_status;

    media_mark_input_ready();
    /*
     * AVCTP reports the L2CAP channel before the controller transaction
     * parser is ready. Query PLAY_STATUS first from the run loop. Besides
     * restoring the real playing/paused state, its response marks the point
     * where the Controller transaction is available for metadata.
     */
    remote.metadata_request_pending = 1U;
    remote.metadata_retry_count = 0U;
    remote.metadata_inflight = 0U;
    remote.metadata_fields_seen = 0U;
    swtbt_stack_run_loop_remove_timer(&metadata_timer);
    swtbt_stack_run_loop_remove_timer(&metadata_retry_timer);
    swtbt_stack_run_loop_remove_timer(&metadata_period_timer);
    media_play_status_arm(250U);
    media_metadata_period_arm(IM_BT_AVRCP_METADATA_PERIOD_MS);
    /*
     * Register one persistent target notification. BTstack serializes this
     * with other Controller requests; once it is active, every source-side
     * track change triggers a fresh NowPlaying refresh even when the phone
     * uses its own media controls.
     */
    notify_status = avrcp_controller_enable_notification(
        remote.cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
    printf("[swtbt_stack_avrcp] track-notification request status=0x%02x\n",
           notify_status);
    notify_status = avrcp_controller_enable_notification(
        remote.cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
    printf("[swtbt_stack_avrcp] playback-notification request status=0x%02x\n",
           notify_status);
}

static bool secure_link(bd_addr_t peer, hci_con_handle_t *handle)
{
    return hci_get_state() == HCI_STATE_WORKING && im_bt_skw6621_accept_on_host() &&
           swtbt_stack_classic_get_link_on_host(peer, handle) &&
           gap_security_level(*handle) >= LEVEL_2;
}

static bool selected_link(void)
{
    bd_addr_t peer;
    hci_con_handle_t handle;
    return secure_link(peer, &handle) && handle == remote.handle &&
           bd_addr_cmp(peer, remote.peer) == 0;
}

static void clear_pending_media_requests(void)
{
    media_control_busy_clear();
    remote.in_flight_operation = AVRCP_OPERATION_ID_INVALID;
    remote.control_state = SWTBT_STACK_AVRCP_CONTROL_IDLE;
    swtbt_stack_run_loop_remove_timer(&media_timer);
    __atomic_add_fetch(&remote.request_generation, 1U, __ATOMIC_ACQ_REL);
    media_diagnostics_publish();
}

static bool media_operation_supported(avrcp_operation_id_t operation)
{
    return operation == AVRCP_OPERATION_ID_PLAY ||
           operation == AVRCP_OPERATION_ID_PAUSE ||
           operation == AVRCP_OPERATION_ID_BACKWARD ||
           operation == AVRCP_OPERATION_ID_FORWARD;
}

static bool media_request_is_current(uint32_t generation)
{
    return generation == __atomic_load_n(&remote.request_generation, __ATOMIC_ACQUIRE);
}

static void complete_media_operation(avrcp_operation_id_t operation,
                                     swtbt_stack_avrcp_control_state_t state)
{
    if (remote.in_flight_operation == operation) {
        remote.last_control_operation = (uint8_t)operation;
        remote.in_flight_operation = AVRCP_OPERATION_ID_INVALID;
        remote.control_state = state;
        swtbt_stack_run_loop_remove_timer(&media_timer);
        media_control_busy_clear();
        media_diagnostics_publish();
    }
}

static int post_media_operation(avrcp_operation_id_t operation)
{
    uint32_t generation;
    uint32_t sequence;
    bool connected;
    uint32_t expected = 0U;

    if (!media_operation_supported(operation)) {
        return BTSTACK_DEMO_POST_INVALID;
    }
    if (!__atomic_load_n(&media_snapshot_ready, __ATOMIC_ACQUIRE)) {
        return BTSTACK_DEMO_POST_NOT_READY;
    }
    os_mutex_lock(&media_snapshot_lock);
    connected = media_snapshot.controller_connected;
    os_mutex_unlock(&media_snapshot_lock);
    if (!connected) {
        printf("[swtbt_stack_avrcp] media enqueue rejected: AVRCP controller not connected\n");
        return BTSTACK_DEMO_POST_NOT_READY;
    }
    if (!__atomic_compare_exchange_n(&remote.control_busy, &expected, 1U,
                                     false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        remote.control_busy_count++;
        printf("[swtbt_stack_avrcp] media enqueue busy inflight=0x%02x state=%d\n",
               remote.in_flight_operation, (int)remote.control_state);
        media_diagnostics_publish();
        return BTSTACK_DEMO_POST_QUEUE_FULL;
    }
    generation = __atomic_load_n(&remote.request_generation, __ATOMIC_ACQUIRE);
    sequence = __atomic_add_fetch(&remote.control_sequence, 1U, __ATOMIC_ACQ_REL);
    remote.in_flight_operation = operation;
    remote.control_state = SWTBT_STACK_AVRCP_CONTROL_QUEUED;
    remote.control_enqueue_count++;
    printf("[swtbt_stack_avrcp] media enqueue op=0x%02x seq=%lu state=%d\n",
           operation, (unsigned long)sequence, (int)remote.control_state);
    media_diagnostics_publish();
    {
        const remote_request_t request = {
            .type = REQ_MEDIA_OPERATION,
            .operation = (uint8_t)operation,
            .generation = generation,
            .sequence = sequence,
        };
        const int result =
            swtbt_stack_demo_dispatch_post_classic(request_on_host, &request, sizeof(request));
        if (result != BTSTACK_DEMO_POST_OK) {
            printf("[swtbt_stack_avrcp] media enqueue dispatch failed op=0x%02x result=%d\n",
                   operation, result);
            remote.control_enqueue_count--;
            complete_media_operation(
                operation, SWTBT_STACK_AVRCP_CONTROL_LOCAL_ERROR);
        }
        return result;
    }
}

static void arm_timer(uint32_t timeout)
{
    swtbt_stack_run_loop_remove_timer(&operation_timer);
    swtbt_stack_run_loop_set_timer(&operation_timer, timeout);
    swtbt_stack_run_loop_add_timer(&operation_timer);
}

static void become_idle(uint8_t status)
{
    swtbt_stack_run_loop_remove_timer(&operation_timer);
    swtbt_stack_run_loop_remove_timer(&metadata_period_timer);
    remote.state = REMOTE_IDLE;
    remote.cid = 0;
    remote.handle = HCI_CON_HANDLE_INVALID;
    memset(remote.peer, 0, sizeof(remote.peer));
    remote.channel_open = remote.disconnect_requested = remote.volume_valid = 0;
    remote.last_status = status;
    remote.event_capabilities = 0U;
    clear_pending_media_requests();
    media_reset(false);
}

void swtbt_stack_avrcp_reset_on_host(void)
{
    become_idle(ERROR_CODE_SUCCESS);
    remote.playback = AVRCP_PLAYBACK_STATUS_STOPPED;
}

bool swtbt_stack_avrcp_active_on_host(void)
{
    return remote.state != REMOTE_IDLE;
}

void swtbt_stack_avrcp_get_snapshot_on_host(swtbt_stack_demo_link_snapshot_t *snapshot)
{
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->initialized = remote.initialized;
    bd_addr_copy(snapshot->peer, remote.peer);
    snapshot->handle = remote.handle;
    snapshot->last_status = remote.last_status;
    if (remote.state == REMOTE_IDLE) {
        snapshot->phase = BTSTACK_DEMO_LINK_IDLE;
    } else if (remote.state == REMOTE_FAULT) {
        snapshot->phase = BTSTACK_DEMO_LINK_FAULT;
    } else if (remote.state == REMOTE_DISCONNECTING) {
        snapshot->phase = BTSTACK_DEMO_LINK_CLOSING;
    } else if (remote.state == REMOTE_CONNECTED && remote.channel_open) {
        snapshot->phase = BTSTACK_DEMO_LINK_READY;
    } else {
        snapshot->phase = BTSTACK_DEMO_LINK_PENDING;
    }
}

static void operation_timeout(swtbt_stack_timer_source_t *timer)
{
    (void)timer;
    remote.last_status = ERROR_CODE_CONNECTION_TIMEOUT;
    /*
     * AVRCP is auxiliary to the A2DP audio link. A slow AVRCP SDP/channel
     * setup must not tear down the shared Classic ACL or poison the media UI.
     * Leave a late channel to the established event path, or restore idle if
     * no channel ever arrives, then retry profile setup without disrupting
     * audio.
     */
    if (remote.state == REMOTE_CONNECTING) {
        become_idle(ERROR_CODE_CONNECTION_TIMEOUT);
        printf("[swtbt_stack_avrcp] setup timeout; transport control unavailable, ACL retained\n");
    } else if (remote.state == REMOTE_FAULT) {
        become_idle(remote.last_status);
        printf("[swtbt_stack_avrcp] fault timer; reset to idle without ACL teardown\n");
    }
}

static void media_operation_timeout(swtbt_stack_timer_source_t *timer)
{
    const avrcp_operation_id_t operation = remote.in_flight_operation;

    (void)timer;
    if (operation == AVRCP_OPERATION_ID_INVALID ||
        remote.control_state != SWTBT_STACK_AVRCP_CONTROL_SENT) {
        return;
    }
    remote.control_timeout_count++;
    remote.last_control_response = AVRCP_CTYPE_RESPONSE_REJECTED;
    remote.last_control_status = ERROR_CODE_CONNECTION_TIMEOUT;
    printf("[swtbt_stack_avrcp] media op=0x%02x timeout\n", operation);
    complete_media_operation(operation, SWTBT_STACK_AVRCP_CONTROL_TIMEOUT);
    /* The command is complete regardless of the phone's response. Resume the
     * metadata refresh deferred while the pass-through transaction was open. */
    if (remote.metadata_request_pending &&
        remote.state == REMOTE_CONNECTED && selected_link()) {
        metadata_retry_arm();
    }
    if (remote.state == REMOTE_CONNECTED && selected_link()) {
        media_play_status_arm(IM_BT_AVRCP_STATUS_SETTLE_MS);
    }
}

static uint8_t close_channel(void)
{
    uint8_t status;
    remote.state = REMOTE_DISCONNECTING;
    arm_timer(IM_BT_AVRCP_CLOSE_TIMEOUT_MS);
    status = avrcp_disconnect(remote.cid);
    /* Some transports may synchronously deliver the release callback. */
    if (remote.state == REMOTE_IDLE) {
        return status;
    }
    if (status != ERROR_CODE_SUCCESS) {
        remote.last_status = status;
        remote.state = REMOTE_FAULT;
        printf("[swtbt_stack_avrcp] disconnect rejected status=0x%02x; awaiting cleanup\n", status);
    }
    return status;
}

void swtbt_stack_avrcp_disconnect_on_host(void)
{
    if (remote.state == REMOTE_IDLE || remote.state == REMOTE_DISCONNECTING) {
        return;
    }
    remote.disconnect_requested = 1;
    if (remote.channel_open) {
        (void)close_channel();
        return;
    }
    if (remote.state != REMOTE_FAULT) {
        remote.state = REMOTE_DISCONNECTING;
        arm_timer(IM_BT_AVRCP_CLOSE_TIMEOUT_MS);
    }
    printf("[swtbt_stack_avrcp] cancellation queued; late connection will be closed\n");
}

uint8_t swtbt_stack_avrcp_connect_on_host(const bd_addr_t address)
{
    bd_addr_t peer;
    hci_con_handle_t handle;
    uint16_t cid = 0;
    uint8_t status;
    if (!remote.initialized || address == NULL || !secure_link(peer, &handle) ||
        bd_addr_cmp(address, peer) != 0 || remote.state != REMOTE_IDLE) {
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    bd_addr_copy(remote.peer, peer);
    remote.handle = handle;
    remote.cid = 0;
    remote.channel_open = remote.disconnect_requested = remote.volume_valid = 0;
    remote.last_status = ERROR_CODE_SUCCESS;
    remote.state = REMOTE_CONNECTING;
    arm_timer(IM_BT_AVRCP_SETUP_TIMEOUT_MS);
    status = avrcp_connect(remote.peer, &cid);
    if (status != ERROR_CODE_SUCCESS) {
        if (remote.state == REMOTE_CONNECTING) {
            become_idle(status);
        }
        return status;
    }
    if (remote.state == REMOTE_CONNECTING && remote.cid == 0) {
        remote.cid = cid;
    }
    printf("[swtbt_stack_avrcp] connecting peer=%s cid=0x%04x\n", bd_addr_to_str(peer), remote.cid);
    return status;
}

uint8_t swtbt_stack_avrcp_volume_on_host(uint8_t volume)
{
    uint8_t status;
    if (volume > 127U) {
        return ERROR_CODE_INVALID_HCI_COMMAND_PARAMETERS;
    }
    if (remote.state != REMOTE_CONNECTED || !selected_link()) {
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    status = avrcp_controller_set_absolute_volume(remote.cid, volume);
    remote.last_status = status;
    /* Never claim the requested level is the actual level before the response. */
    return status;
}

uint8_t swtbt_stack_avrcp_volume_step_on_host(bool up)
{
    uint8_t status;
    if (remote.state != REMOTE_CONNECTED || !selected_link()) {
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    status = up ? avrcp_controller_volume_up(remote.cid) : avrcp_controller_volume_down(remote.cid);
    remote.last_status = status;
    return status;
}

void swtbt_stack_avrcp_set_playback_on_host(avrcp_playback_status_t status)
{
    if ((unsigned int)status > AVRCP_PLAYBACK_STATUS_REV_SEEK &&
        status != AVRCP_PLAYBACK_STATUS_ERROR) {
        return;
    }
    remote.playback = status;
    if (remote.state == REMOTE_CONNECTED && selected_link()) {
        (void)avrcp_target_set_playback_status(remote.cid, status);
    }
}

static void media_control_on_host(avrcp_operation_id_t operation,
                                  uint32_t generation,
                                  uint32_t sequence)
{
    uint8_t status;

    if (!media_request_is_current(generation) ||
        sequence == 0U || sequence != remote.control_sequence ||
        remote.in_flight_operation != operation ||
        remote.control_state != SWTBT_STACK_AVRCP_CONTROL_QUEUED) {
        return;
    }
    if (remote.state != REMOTE_CONNECTED || !remote.channel_open || !selected_link()) {
        remote.last_control_response = AVRCP_CTYPE_RESPONSE_REJECTED;
        remote.last_control_status = ERROR_CODE_COMMAND_DISALLOWED;
        complete_media_operation(
            operation, SWTBT_STACK_AVRCP_CONTROL_LOCAL_ERROR);
        remote.last_status = ERROR_CODE_COMMAND_DISALLOWED;
        return;
    }
    status = avrcp_controller_send_pass_through_cmd(remote.cid, operation);
    printf("[swtbt_stack_avrcp] media send op=0x%02x seq=%lu status=0x%02x\n",
           operation, (unsigned long)remote.control_sequence, status);
    remote.last_status = status;
    remote.last_control_response = AVRCP_CTYPE_RESPONSE_INTERIM;
    remote.last_control_status = status;
    if (status != ERROR_CODE_SUCCESS) {
        complete_media_operation(
            operation, SWTBT_STACK_AVRCP_CONTROL_LOCAL_ERROR);
        return;
    }
    remote.control_state = SWTBT_STACK_AVRCP_CONTROL_SENT;
    remote.control_sent_count++;
    media_diagnostics_publish();
    swtbt_stack_run_loop_remove_timer(&media_timer);
    swtbt_stack_run_loop_set_timer_handler(
        &media_timer, media_operation_timeout);
    swtbt_stack_run_loop_set_timer(
        &media_timer, IM_BT_AVRCP_MEDIA_TIMEOUT_MS);
    swtbt_stack_run_loop_add_timer(&media_timer);
}

int swtbt_stack_avrcp_media_previous(void)
{
    return post_media_operation(AVRCP_OPERATION_ID_BACKWARD);
}

int swtbt_stack_avrcp_media_toggle_play_pause(void)
{
    avrcp_playback_status_t playback;
    bool status_known;
    swtbt_stack_avrcp_media_snapshot_t snapshot;
    swtbt_stack_avrcp_get_media_snapshot(&snapshot);
    status_known = snapshot.status_known;
    playback = snapshot.playback_status;
    if (status_known) {
        return post_media_operation(
            playback == AVRCP_PLAYBACK_STATUS_PLAYING
                ? AVRCP_OPERATION_ID_PAUSE
                : AVRCP_OPERATION_ID_PLAY);
    }
    /*
     * AVRCP has no single atomic toggle key. The initial PLAY_STATUS query is
     * usually in flight at channel setup; give it one bounded opportunity to
     * replace the unknown state before choosing a direction. The fallback is
     * PLAY because it is a useful command for an idle/stopped source and does
     * not leave the button semantically coupled to a local icon guess.
     */
    for (uint8_t i = 0U; i < 5U; i++) {
        mdelay(50U);
        swtbt_stack_avrcp_get_media_snapshot(&snapshot);
        if (snapshot.status_known) {
            return post_media_operation(
                snapshot.playback_status == AVRCP_PLAYBACK_STATUS_PLAYING
                    ? AVRCP_OPERATION_ID_PAUSE
                    : AVRCP_OPERATION_ID_PLAY);
        }
    }
    printf("[swtbt_stack_avrcp] toggle status unknown; fallback PLAY\n");
    return post_media_operation(AVRCP_OPERATION_ID_PLAY);
}

int swtbt_stack_avrcp_media_next(void)
{
    return post_media_operation(AVRCP_OPERATION_ID_FORWARD);
}

void swtbt_stack_avrcp_media_cancel_pending(void)
{
    if (remote.control_state == SWTBT_STACK_AVRCP_CONTROL_QUEUED ||
        remote.control_state == SWTBT_STACK_AVRCP_CONTROL_SENT) {
        complete_media_operation(remote.in_flight_operation,
                                 SWTBT_STACK_AVRCP_CONTROL_LOCAL_ERROR);
    }
}

void swtbt_stack_avrcp_media_refresh(void)
{
    if (!__atomic_load_n(&media_snapshot_ready, __ATOMIC_ACQUIRE)) {
        return;
    }
    if (remote.metadata_inflight) {
        remote.metadata_request_pending = 1U;
        return;
    }
    remote.metadata_request_pending = 1U;
    remote.metadata_retry_count = 0U;
    metadata_retry_arm();
}

void swtbt_stack_avrcp_metadata_diag(uint16_t *attempts, uint16_t *done_count,
                                     uint16_t *error_count, uint8_t *state,
                                     uint8_t *pending, uint8_t *retry_count)
{
    if (attempts != NULL) *attempts = remote.metadata_attempts;
    if (done_count != NULL) *done_count = remote.metadata_done_count;
    if (error_count != NULL) *error_count = remote.metadata_error_count;
    if (state != NULL) *state = (uint8_t)remote.state;
    if (pending != NULL) *pending = remote.metadata_request_pending;
    if (retry_count != NULL) *retry_count = remote.metadata_retry_count;
}

void swtbt_stack_avrcp_status_on_host(void)
{
    printf("[swtbt_stack_avrcp] state=%s peer=%s cid=0x%04x handle=0x%04x "
           "playback=%s last_status=0x%02x\n",
           state_name(), bd_addr_to_str(remote.peer), remote.cid, remote.handle,
           avrcp_play_status2str((uint8_t)remote.playback), remote.last_status);
    if (remote.volume_valid) {
        printf("[swtbt_stack_avrcp] actual_volume=%u/127 (last remote response)\n",
               remote.actual_volume);
    } else {
        printf("[swtbt_stack_avrcp] actual_volume=unknown\n");
    }
}

static bool valid_meta(uint8_t packet_type, const uint8_t *packet, uint16_t size)
{
    return packet_type == HCI_EVENT_PACKET && packet != NULL && size >= 3U &&
           packet[0] == HCI_EVENT_AVRCP_META && (uint16_t)(packet[1] + 2U) == size;
}

static void initialize_channel(void)
{
    uint8_t status;
    avrcp_target_support_event(remote.cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
    avrcp_target_support_event(remote.cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
    avrcp_target_support_event(remote.cid, AVRCP_NOTIFICATION_EVENT_NOW_PLAYING_CONTENT_CHANGED);
    avrcp_target_set_now_playing_info(remote.cid, &file_track, 1);
    avrcp_target_set_playback_status(remote.cid, remote.playback);
    if (im_bt_skw6621_role_on_host() == IM_BT_ROLE_SINK) {
        /* Advertise absolute-volume support so the phone delegates its volume
         * slider to the speaker gain instead of attenuating the source stream. */
        avrcp_target_support_event(remote.cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
        /* Start at the maximum so phones that mirror the sink volume use the
         * phone's full output level. */
        status = avrcp_target_volume_changed(remote.cid, 127U);
        if (status != ERROR_CODE_SUCCESS) {
            printf("[swtbt_stack_avrcp] initial volume report status=0x%02x\n", status);
        }
    }
    /* Keep the title request's first transaction uncontended.  The phone can
     * reject Controller-side capability/notification setup even while metadata
     * and transport controls work, so it is not a prerequisite for the title. */
    remote.event_capabilities = 0U;
    media_reset(true);
    media_begin_subscriptions();
}

static void connection_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet,
                               uint16_t size)
{
    bd_addr_t peer, current_peer;
    hci_con_handle_t handle, current_handle;
    uint16_t cid;
    uint8_t status;
    (void)channel;
    if (!valid_meta(packet_type, packet, size)) {
        return;
    }
    switch (packet[2]) {
    case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
        if (size < 14U) {
            return;
        }
        cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
        status = avrcp_subevent_connection_established_get_status(packet);
        if (cid == 0) {
            return;
        }
        avrcp_subevent_connection_established_get_bd_addr(packet, peer);
        handle = avrcp_subevent_connection_established_get_con_handle(packet);
        if (!remote.initialized) {
            if (status == ERROR_CODE_SUCCESS) {
                (void)avrcp_disconnect(cid);
            }
            return;
        }
        if (remote.state == REMOTE_IDLE) {
            /* A paired speaker may initiate AVRCP on the retained ACL. */
            if (status != ERROR_CODE_SUCCESS) {
                return;
            }
            if (!secure_link(current_peer, &current_handle) || handle != current_handle ||
                bd_addr_cmp(peer, current_peer) != 0) {
                printf("[swtbt_stack_avrcp] rejecting AVRCP outside the selected secure ACL\n");
                (void)avrcp_disconnect(cid);
                return;
            }
            bd_addr_copy(remote.peer, peer);
            remote.handle = handle;
            remote.cid = cid;
        } else if (bd_addr_cmp(peer, remote.peer) != 0 || (remote.cid != 0 && cid != remote.cid)) {
            printf("[swtbt_stack_avrcp] ignoring unrelated connection event cid=0x%04x\n", cid);
            if (status == ERROR_CODE_SUCCESS) {
                (void)avrcp_disconnect(cid);
            }
            return;
        }
        if (status != ERROR_CODE_SUCCESS) {
            if (!remote.channel_open) {
                become_idle(status);
                printf("[swtbt_stack_avrcp] connection failed status=0x%02x\n", status);
            }
            return;
        }
        if (remote.channel_open &&
            (remote.state == REMOTE_CONNECTED || remote.state == REMOTE_DISCONNECTING)) {
            return;
        }
        remote.cid = cid;
        remote.channel_open = 1;
        if (handle != remote.handle || !selected_link() || remote.disconnect_requested ||
            remote.state == REMOTE_FAULT || remote.state == REMOTE_DISCONNECTING) {
            remote.disconnect_requested = 1;
            (void)close_channel();
            return;
        }
        swtbt_stack_run_loop_remove_timer(&operation_timer);
        swtbt_stack_run_loop_remove_timer(&metadata_timer);
        swtbt_stack_run_loop_remove_timer(&metadata_retry_timer);
        swtbt_stack_run_loop_remove_timer(&metadata_period_timer);
        remote.state = REMOTE_CONNECTED;
        remote.last_status = ERROR_CODE_SUCCESS;
        remote.volume_valid = 0;
        printf("[swtbt_stack_avrcp] connected peer=%s cid=0x%04x\n", bd_addr_to_str(remote.peer),
               cid);
        initialize_channel();
        break;
    case AVRCP_SUBEVENT_CONNECTION_RELEASED:
        if (size < 5U || remote.state == REMOTE_IDLE) {
            return;
        }
        cid = avrcp_subevent_connection_released_get_avrcp_cid(packet);
        if (cid != remote.cid) {
            return;
        }
        become_idle(ERROR_CODE_SUCCESS);
        printf("[swtbt_stack_avrcp] released cid=0x%04x\n", cid);
        break;
    default:
        break;
    }
}

static void controller_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet,
                               uint16_t size)
{
    uint8_t command_type, event_id, volume, status, playback;
    uint32_t position_ms, duration_ms;
    uint16_t value_len;
    const uint8_t *value;
    (void)channel;
    if (packet_type == HCI_EVENT_PACKET && packet != NULL && size >= 3U &&
        packet[0] == HCI_EVENT_AVRCP_META) {
        printf("[swtbt_stack_avrcp] controller event=0x%02x size=%u declared=%u\n",
               packet[2], (unsigned)size, (unsigned)(packet[1] + 2U));
    }
    if (!valid_meta(packet_type, packet, size) || size < 5U || remote.state != REMOTE_CONNECTED ||
        !selected_link() || little_endian_read_16(packet, 3) != remote.cid) {
        return;
    }
    switch (packet[2]) {
    case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
        if (size < 7U) {
            return;
        }
        command_type = avrcp_subevent_notification_volume_changed_get_command_type(packet);
        volume = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet);
        if ((command_type == AVRCP_CTYPE_RESPONSE_INTERIM ||
             command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) &&
            volume <= 127U) {
            remote.actual_volume = volume;
            remote.volume_valid = 1;
            printf("[swtbt_stack_avrcp] remote volume=%u/127 notification=0x%02x\n", volume,
                   command_type);
        } else {
            printf("[swtbt_stack_avrcp] volume notification response=0x%02x\n", command_type);
        }
        break;
    case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE:
        if (size < 7U) {
            return;
        }
        command_type = avrcp_subevent_set_absolute_volume_response_get_command_type(packet);
        volume = avrcp_subevent_set_absolute_volume_response_get_absolute_volume(packet);
        if (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED && volume <= 127U) {
            remote.actual_volume = volume;
            remote.volume_valid = 1;
            printf("[swtbt_stack_avrcp] set-volume accepted actual=%u/127\n", volume);
        } else {
            printf("[swtbt_stack_avrcp] set-volume response=0x%02x payload=0x%02x\n", command_type,
                   volume);
        }
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_STATE:
        if (size < 8U) {
            return;
        }
        status = avrcp_subevent_notification_state_get_status(packet);
        event_id = avrcp_subevent_notification_state_get_event_id(packet);
        printf("[swtbt_stack_avrcp] notification state id=0x%02x status=0x%02x\n",
               event_id, status);
        if (status == ERROR_CODE_SUCCESS &&
            event_id == AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED &&
            remote.metadata_request_pending) {
            metadata_retry_arm();
        }
        break;
    case AVRCP_SUBEVENT_GET_CAPABILITY_EVENT_ID:
        if (size < 8U) {
            return;
        }
        command_type = avrcp_subevent_get_capability_event_id_get_command_type(packet);
        status = avrcp_subevent_get_capability_event_id_get_status(packet);
        event_id = avrcp_subevent_get_capability_event_id_get_event_id(packet);
        if (status == ERROR_CODE_SUCCESS && event_id <= AVRCP_NOTIFICATION_EVENT_MAX_VALUE) {
            remote.event_capabilities |= 1UL << event_id;
        }
        if (command_type != AVRCP_CTYPE_RESPONSE_ACCEPTED &&
            command_type != AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE) {
            printf("[swtbt_stack_avrcp] event-capability item id=0x%02x response=0x%02x\n",
                   event_id, command_type);
        }
        break;
    case AVRCP_SUBEVENT_GET_CAPABILITY_EVENT_ID_DONE:
        if (size < 7U) {
            return;
        }
        command_type = avrcp_subevent_get_capability_event_id_done_get_command_type(packet);
        status = avrcp_subevent_get_capability_event_id_done_get_status(packet);
        if ((command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
             command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
             command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) &&
            status == ERROR_CODE_SUCCESS) {
            event_id = (uint8_t)AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED;
            if ((remote.event_capabilities & (1UL << event_id)) != 0U) {
                status = avrcp_controller_enable_notification(
                    remote.cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
                if (status != ERROR_CODE_SUCCESS) {
                    printf("[swtbt_stack_avrcp] notification 0x%02x request status=0x%02x\n",
                           event_id, status);
                }
            }
            remote.metadata_request_pending = 1U;
            metadata_retry_arm();
        } else {
            /* Keep the core playback state usable on phones with a partial or
             * non-standard capability response. */
            remote.metadata_request_pending = 1U;
            metadata_retry_arm();
        }
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_PLAYBACK_STATUS_CHANGED:
        if (size < 7U) {
            return;
        }
        command_type =
            avrcp_subevent_notification_playback_status_changed_get_command_type(packet);
        playback = avrcp_subevent_notification_playback_status_changed_get_play_status(packet);
        printf("[swtbt_stack_avrcp] playback notification ctype=0x%02x status=%u\n",
               command_type, (unsigned)playback);
        if ((command_type == AVRCP_CTYPE_RESPONSE_INTERIM ||
             command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) &&
            playback <= AVRCP_PLAYBACK_STATUS_REV_SEEK) {
            media_update_status((avrcp_playback_status_t)playback, 0xFFFFFFFFU, 0xFFFFFFFFU);
            if (command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
                media_play_status_arm(250U);
            }
        }
        break;
    case AVRCP_SUBEVENT_PLAY_STATUS:
        if (size < 15U) {
            return;
        }
        command_type = avrcp_subevent_play_status_get_command_type(packet);
        duration_ms = avrcp_subevent_play_status_get_song_length(packet);
        position_ms = avrcp_subevent_play_status_get_song_position(packet);
        playback = avrcp_subevent_play_status_get_play_status(packet);
        printf("[swtbt_stack_avrcp] play-status response ctype=0x%02x "
               "status=%u pos=%lu dur=%lu\n",
               command_type, (unsigned)playback,
               (unsigned long)position_ms, (unsigned long)duration_ms);
        if ((command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
             command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
             command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) &&
            playback <= AVRCP_PLAYBACK_STATUS_REV_SEEK) {
            bool metadata_stale;

            if (media_update_status((avrcp_playback_status_t)playback,
                                    position_ms, duration_ms)) {
                remote.metadata_request_pending = 1U;
            }
            media_mark_input_ready();
            /*
             * PLAY_STATUS and every notification may report duration=0 on
             * some phones even while TRACK_CHANGED is implemented. Re-query
             * the item attributes shown by the UI on a sparse cadence.
             */
            os_mutex_lock(&media_snapshot_lock);
            metadata_stale =
                !media_snapshot.metadata_known ||
                media_snapshot.title[0] == '\0' ||
                media_snapshot.artist[0] == '\0' ||
                !media_snapshot.duration_known;
            os_mutex_unlock(&media_snapshot_lock);
            if (metadata_stale) {
                remote.metadata_request_pending = 1U;
            }
            if (remote.metadata_request_pending) {
                metadata_retry_arm();
            }
        }
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_PLAYBACK_POS_CHANGED:
        if (size < 10U) {
            return;
        }
        command_type = avrcp_subevent_notification_playback_pos_changed_get_command_type(packet);
        position_ms =
            avrcp_subevent_notification_playback_pos_changed_get_playback_position_ms(packet);
        if (command_type == AVRCP_CTYPE_RESPONSE_INTERIM ||
            command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
            media_update_position(position_ms);
        }
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_EVENT_PLAYBACK_POS_CHANGED:
        if (size < 10U) {
            return;
        }
        command_type =
            avrcp_subevent_notification_event_playback_pos_changed_get_command_type(packet);
        position_ms =
            avrcp_subevent_notification_event_playback_pos_changed_get_playback_position(packet);
        if (command_type == AVRCP_CTYPE_RESPONSE_INTERIM ||
            command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
            media_update_position(position_ms);
        }
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_TRACK_CHANGED:
    case AVRCP_SUBEVENT_NOTIFICATION_NOW_PLAYING_CONTENT_CHANGED:
        if (size < 6U) {
            return;
        }
        command_type = packet[2] == AVRCP_SUBEVENT_NOTIFICATION_TRACK_CHANGED
                           ? avrcp_subevent_notification_track_changed_get_command_type(packet)
                           : avrcp_subevent_notification_now_playing_content_changed_get_command_type(
                                 packet);
        printf("[swtbt_stack_avrcp] track notification id=0x%02x ctype=0x%02x\n",
               packet[2], command_type);
        if (packet[2] == AVRCP_SUBEVENT_NOTIFICATION_TRACK_CHANGED &&
            command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
            if (size >= 14U) {
                const uint8_t *identifier =
                    avrcp_subevent_notification_track_changed_get_identifier(packet);
                const bool identifier_baseline =
                    remote.last_track_identifier_valid == 0U;
                const bool identifier_changed =
                    !identifier_baseline &&
                    memcmp(remote.last_track_identifier, identifier,
                           sizeof(remote.last_track_identifier)) != 0;
                const bool follows_local_control =
                    remote.track_change_local_asserted_ms != 0U &&
                    (uint32_t)(swtbt_stack_run_loop_get_time_ms() -
                               remote.track_change_local_asserted_ms) < 5000U;

                printf("[swtbt_stack_avrcp] track uid="
                       "%02x%02x%02x%02x%02x%02x%02x%02x changed=%u local=%u\n",
                       identifier[0], identifier[1], identifier[2], identifier[3],
                       identifier[4], identifier[5], identifier[6], identifier[7],
                       (unsigned)identifier_changed, (unsigned)follows_local_control);
                if (identifier_changed && !follows_local_control) {
                    media_track_generation_advance();
                }
                if (follows_local_control) {
                    remote.track_change_local_asserted_ms = 0U;
                }
                (void)media_track_identifier_advance(identifier);
            } else if (media_track_change_is_distinct(false, false)) {
                media_track_generation_advance();
            } else {
                remote.track_change_notification_seen = 1U;
            }
        }
        if (command_type == AVRCP_CTYPE_RESPONSE_INTERIM ||
            command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE ||
            command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED) {
            if (remote.in_flight_operation == AVRCP_OPERATION_ID_INVALID &&
                !remote.control_busy) {
                remote.metadata_request_pending = 1U;
                if (!remote.metadata_inflight) {
                    metadata_retry_arm();
                }
            }
        }
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_SONG_LENGTH_MS_INFO:
        if (size < 10U) {
            return;
        }
        command_type =
            avrcp_subevent_now_playing_song_length_ms_info_get_command_type(packet);
        if (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
            command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
            command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
            media_update_duration(
                avrcp_subevent_now_playing_song_length_ms_info_get_song_length(packet));
            remote.metadata_fields_seen |= MEDIA_PENDING_LENGTH;
            if (remote.metadata_inflight) {
                swtbt_stack_run_loop_remove_timer(&metadata_watchdog_timer);
                swtbt_stack_run_loop_set_timer_handler(
                    &metadata_watchdog_timer, media_metadata_watchdog_timer);
                swtbt_stack_run_loop_set_timer(
                    &metadata_watchdog_timer, IM_BT_AVRCP_METADATA_COMMIT_MS);
                swtbt_stack_run_loop_add_timer(&metadata_watchdog_timer);
            }
        }
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_TITLE_INFO:
    case AVRCP_SUBEVENT_NOW_PLAYING_ARTIST_INFO:
    case AVRCP_SUBEVENT_NOW_PLAYING_ALBUM_INFO:
        if (size < 7U) {
            return;
        }
        printf("[swtbt_stack_avrcp] now-playing attr=0x%02x ctype=0x%02x len=%u raw=%02x %02x %02x %02x\n",
               packet[2], packet[5], packet[6],
               size > 7U ? packet[7] : 0U,
               size > 8U ? packet[8] : 0U,
               size > 9U ? packet[9] : 0U,
               size > 10U ? packet[10] : 0U);
        if (packet[2] == AVRCP_SUBEVENT_NOW_PLAYING_TITLE_INFO) {
            command_type =
                avrcp_subevent_now_playing_title_info_get_command_type(packet);
            value_len = avrcp_subevent_now_playing_title_info_get_value_len(packet);
            value = avrcp_subevent_now_playing_title_info_get_value(packet);
            /*
             * The version-matched vendor object copies the string into its
             * stack event buffer but mistakenly leaves the event length at 7.
             * The callback view therefore ends before the string although the
             * bytes are present at packet[7..]. Trust the field length here.
             */
            if (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
                command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
                command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
                media_commit_text(media_snapshot.title, MEDIA_PENDING_TITLE,
                                  value, value_len);
            } else {
                return;
            }
            /*
             * The vendor object copies complete field values after a seven-byte
             * event header but never emits NOW_PLAYING_INFO_DONE. Commit each
             * valid attribute as it arrives so one malformed completion cannot
             * leave the UI stuck on "unknown audio".
             */
            media_mark_input_ready();
            remote.metadata_fields_seen |= MEDIA_PENDING_TITLE;
        } else if (packet[2] == AVRCP_SUBEVENT_NOW_PLAYING_ARTIST_INFO) {
            command_type =
                avrcp_subevent_now_playing_artist_info_get_command_type(packet);
            value_len = avrcp_subevent_now_playing_artist_info_get_value_len(packet);
            value = avrcp_subevent_now_playing_artist_info_get_value(packet);
            if (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
                command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
                command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
                media_commit_text(media_snapshot.artist, MEDIA_PENDING_ARTIST,
                                  value, value_len);
                remote.metadata_fields_seen |= MEDIA_PENDING_ARTIST;
            } else {
                return;
            }
        } else {
            command_type = avrcp_subevent_now_playing_album_info_get_command_type(packet);
            value_len = avrcp_subevent_now_playing_album_info_get_value_len(packet);
            value = avrcp_subevent_now_playing_album_info_get_value(packet);
            if (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
                command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
                command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) {
                media_commit_text(media_snapshot.album, MEDIA_PENDING_ALBUM,
                                  value, value_len);
                remote.metadata_fields_seen |= MEDIA_PENDING_ALBUM;
            } else {
                return;
            }
        }
        if (remote.metadata_inflight) {
            swtbt_stack_run_loop_remove_timer(&metadata_watchdog_timer);
            swtbt_stack_run_loop_set_timer_handler(
                &metadata_watchdog_timer, media_metadata_watchdog_timer);
            swtbt_stack_run_loop_set_timer(
                &metadata_watchdog_timer, IM_BT_AVRCP_METADATA_COMMIT_MS);
            swtbt_stack_run_loop_add_timer(&metadata_watchdog_timer);
        }
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_INFO_DONE:
        if (size < 7U) {
            return;
        }
        command_type = avrcp_subevent_now_playing_info_done_get_command_type(packet);
        status = avrcp_subevent_now_playing_info_done_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            remote.metadata_error_count++;
        }
        printf("[swtbt_stack_avrcp] now-playing response ctype=0x%02x status=0x%02x fields=0x%02x\n",
               command_type, status, remote.media_pending_fields);
        if (status == ERROR_CODE_SUCCESS &&
            (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED ||
             command_type == AVRCP_CTYPE_RESPONSE_IMPLEMENTED_STABLE ||
             command_type == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE)) {
            media_commit_metadata();
            media_mark_input_ready();
            media_metadata_complete(true);
        } else {
            media_metadata_complete(false);
        }
        break;
    case AVRCP_SUBEVENT_OPERATION_COMPLETE:
        if (size < 10U) {
            return;
        }
        command_type =
            avrcp_subevent_operation_complete_get_command_type(packet);
        event_id =
            avrcp_subevent_operation_complete_get_operation_id(packet);
        status = avrcp_subevent_operation_complete_get_status(packet);
        remote.last_status = status;
        remote.last_control_operation = event_id;
        remote.last_control_response = command_type;
        remote.last_control_status = status;
        printf("[swtbt_stack_avrcp] remote operation=0x%02x response=0x%02x status=0x%02x\n",
               event_id, command_type, status);
        if ((avrcp_operation_id_t)event_id != remote.in_flight_operation) {
            media_diagnostics_publish();
            return;
        }
        if (command_type == AVRCP_CTYPE_RESPONSE_ACCEPTED &&
            status == ERROR_CODE_SUCCESS) {
            remote.control_accepted_count++;
            complete_media_operation(
                (avrcp_operation_id_t)event_id,
                SWTBT_STACK_AVRCP_CONTROL_ACCEPTED);
            if (event_id == AVRCP_OPERATION_ID_FORWARD ||
                event_id == AVRCP_OPERATION_ID_BACKWARD) {
                remote.metadata_retry_count = 0U;
                remote.metadata_request_pending = 1U;
                remote.track_change_notification_seen = 0U;
                remote.track_change_local_asserted_ms =
                    swtbt_stack_run_loop_get_time_ms();
                media_track_generation_advance();
                metadata_retry_arm();
            }
            /*
             * The Target acknowledges the pass-through before the source
             * reader's composed state is necessarily visible. Let the phone
             * settle, then obtain a fresh status through the run loop.
             */
            media_play_status_arm(IM_BT_AVRCP_STATUS_SETTLE_MS);
        } else {
            remote.control_rejected_count++;
            complete_media_operation(
                (avrcp_operation_id_t)event_id,
                SWTBT_STACK_AVRCP_CONTROL_REJECTED);
        }
        if (remote.metadata_request_pending &&
            remote.state == REMOTE_CONNECTED && selected_link()) {
            if (!remote.metadata_inflight) {
                metadata_retry_arm();
            }
        }
        break;
    default:
        break;
    }
}

static void target_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    uint8_t operation, status;
    uint8_t volume;
    (void)channel;
    if (packet_type != HCI_EVENT_PACKET || packet == NULL || size < 5U ||
        packet[0] != HCI_EVENT_AVRCP_META) {
        return;
    }
    /* Local avrcp_target.c:avrcp_target_emit_operation sets event[1] from its
     * maximum-sized array, but passes only 8 + operands_length to the callback.
     * For this event use the actual callback size and operand bounds below. */
    if ((packet[2] != AVRCP_SUBEVENT_OPERATION && !valid_meta(packet_type, packet, size)) ||
        remote.state != REMOTE_CONNECTED || !selected_link() ||
        little_endian_read_16(packet, 3) != remote.cid) {
        return;
    }
    switch (packet[2]) {
    case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
        if (im_bt_skw6621_role_on_host() != IM_BT_ROLE_SINK) {
            break;
        }
        volume = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet);
        status = avrcp_target_adjust_absolute_volume(remote.cid, volume);
        if (status != ERROR_CODE_SUCCESS) {
            printf("[swtbt_stack_avrcp] adjust-volume response status=0x%02x\n", status);
        }
        swtbt_stack_a2dp_sink_set_volume(volume);
        break;
    case AVRCP_SUBEVENT_PLAY_STATUS_QUERY:
        status = avrcp_target_play_status(remote.cid, 0xFFFFFFFFU, 0xFFFFFFFFU, remote.playback);
        if (status != ERROR_CODE_SUCCESS) {
            printf("[swtbt_stack_avrcp] play-status response status=0x%02x\n", status);
        }
        break;
    case AVRCP_SUBEVENT_OPERATION:
        if (size < 8U ||
            avrcp_subevent_operation_get_operands_length(packet) >
                AVRCP_MAX_COMMAND_PARAMETER_LENGTH ||
            (uint16_t)(8U + avrcp_subevent_operation_get_operands_length(packet)) > size ||
            !avrcp_subevent_operation_get_button_pressed(packet)) {
            return;
        }
        if (im_bt_skw6621_role_on_host() != IM_BT_ROLE_SOURCE || !im_bt_skw6621_accept_on_host()) {
            return;
        }
        operation = avrcp_subevent_operation_get_operation_id(packet);
        /* The stack has already sent the AV/C pass-through response. */
        switch (operation) {
        case AVRCP_OPERATION_ID_PLAY:
            status = swtbt_stack_a2dp_play_on_host();
            break;
        case AVRCP_OPERATION_ID_PAUSE:
            status = swtbt_stack_a2dp_pause_on_host();
            break;
        case AVRCP_OPERATION_ID_STOP:
            status = swtbt_stack_a2dp_stop_on_host();
            break;
        default:
            return;
        }
        printf("[swtbt_stack_avrcp] speaker key=0x%02x A2DP status=0x%02x\n", operation, status);
        break;
    default:
        break;
    }
}

void swtbt_stack_avrcp_init(void)
{
    uint8_t status;
    if (remote.initialized) {
        return;
    }
    os_mutex_init(&media_snapshot_lock);
    __atomic_store_n(&media_snapshot_ready, 1U, __ATOMIC_RELEASE);
    if (!remote.protocol_initialized) {
        swtbt_stack_run_loop_set_timer_handler(&operation_timer, operation_timeout);
        swtbt_stack_run_loop_set_timer_handler(
            &media_timer, media_operation_timeout);
        swtbt_stack_avrcp_reset_on_host();
        avrcp_init();
        avrcp_register_packet_handler(connection_handler);
        avrcp_target_init();
        avrcp_target_register_packet_handler(target_handler);
        avrcp_controller_init();
        avrcp_controller_register_packet_handler(controller_handler);
        avrcp_target_create_sdp_record(target_record, sdp_create_service_record_handle(),
                                       AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER, NULL, NULL);
        swtbt_stack_assert(de_get_len(target_record) <= sizeof(target_record));
        avrcp_controller_create_sdp_record(controller_record, sdp_create_service_record_handle(),
                                           AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER, NULL,
                                           NULL);
        swtbt_stack_assert(de_get_len(controller_record) <= sizeof(controller_record));
        remote.protocol_initialized = 1;
    }
    if (!remote.target_registered) {
        status = sdp_register_service(target_record);
        if (status == ERROR_CODE_SUCCESS) {
            remote.target_registered = 1;
        } else {
            remote.last_status = status;
            printf("[swtbt_stack_avrcp] Target SDP registration failed status=0x%02x\n", status);
        }
    }
    if (!remote.controller_registered) {
        status = sdp_register_service(controller_record);
        if (status == ERROR_CODE_SUCCESS) {
            remote.controller_registered = 1;
        } else {
            remote.last_status = status;
            printf("[swtbt_stack_avrcp] Controller SDP registration failed status=0x%02x\n",
                   status);
        }
    }
    remote.initialized = remote.target_registered && remote.controller_registered;
}

static void request_on_host(const void *data, uint16_t size)
{
    const remote_request_t *request = (const remote_request_t *)data;
    bd_addr_t peer;
    hci_con_handle_t handle;
    uint8_t status = ERROR_CODE_SUCCESS;
    if (data == NULL || size != sizeof(*request)) {
        return;
    }
    switch (request->type) {
    case REQ_CONNECT:
        if (!secure_link(peer, &handle)) {
            printf("[swtbt_stack_avrcp] requires paired/encrypted Classic ACL; pair and wait for "
                   "security=2\n");
            return;
        }
        status = swtbt_stack_avrcp_connect_on_host(peer);
        break;
    case REQ_DISCONNECT:
        swtbt_stack_avrcp_disconnect_on_host();
        break;
    case REQ_STATUS:
        swtbt_stack_avrcp_status_on_host();
        break;
    case REQ_METADATA_REFRESH:
        swtbt_stack_avrcp_media_refresh();
        printf("[swtbt_stack_avrcp] metadata query queued\n");
        break;
    case REQ_VOLUME:
        status = swtbt_stack_avrcp_volume_on_host(request->volume);
        break;
    case REQ_UP:
        status = swtbt_stack_avrcp_volume_step_on_host(true);
        break;
    case REQ_DOWN:
        status = swtbt_stack_avrcp_volume_step_on_host(false);
        break;
    case REQ_MEDIA_OPERATION:
        media_control_on_host((avrcp_operation_id_t)request->operation,
                              request->generation,
                              request->sequence);
        break;
    default:
        return;
    }
    if (status != ERROR_CODE_SUCCESS) {
        printf("[swtbt_stack_avrcp] command rejected status=0x%02x state=%s\n", status,
               state_name());
    }
}

static bool parse_volume(const char *text, uint8_t *volume)
{
    unsigned int value = 0, i;
    if (text == NULL || text[0] == '\0') {
        return false;
    }
    for (i = 0; text[i] != '\0'; i++) {
        if (i >= 3U || text[i] < '0' || text[i] > '9') {
            return false;
        }
        value = value * 10U + (unsigned int)(text[i] - '0');
        if (value > 127U) {
            return false;
        }
    }
    *volume = (uint8_t)value;
    return true;
}

static BT_CMD_SIG(cmd_swtbt_stack_avrcp)
{
    remote_request_t request;
    int result;
#ifndef CONFIG_OS_RTT
    (void)arg;
#endif
    memset(&request, 0, sizeof(request));
    if (argc == 2 && strcmp(argv[1], "connect") == 0) {
        request.type = REQ_CONNECT;
    } else if (argc == 2 && strcmp(argv[1], "disconnect") == 0) {
        request.type = REQ_DISCONNECT;
    } else if (argc == 2 && strcmp(argv[1], "status") == 0) {
        request.type = REQ_STATUS;
    } else if (argc == 2 && strcmp(argv[1], "metadata") == 0) {
        request.type = REQ_METADATA_REFRESH;
    } else if (argc == 2 && strcmp(argv[1], "up") == 0) {
        request.type = REQ_UP;
    } else if (argc == 2 && strcmp(argv[1], "down") == 0) {
        request.type = REQ_DOWN;
    } else if (argc == 2 && strcmp(argv[1], "previous") == 0) {
        request.type = REQ_MEDIA_OPERATION;
        request.operation = AVRCP_OPERATION_ID_BACKWARD;
        request.generation = __atomic_load_n(&remote.request_generation, __ATOMIC_ACQUIRE);
    } else if (argc == 2 && strcmp(argv[1], "toggle") == 0) {
        request.type = REQ_MEDIA_OPERATION;
        os_mutex_lock(&media_snapshot_lock);
        request.operation = media_snapshot.playback_status == AVRCP_PLAYBACK_STATUS_PLAYING
                                ? AVRCP_OPERATION_ID_PAUSE
                                : AVRCP_OPERATION_ID_PLAY;
        os_mutex_unlock(&media_snapshot_lock);
        request.generation = __atomic_load_n(&remote.request_generation, __ATOMIC_ACQUIRE);
    } else if (argc == 2 && strcmp(argv[1], "next") == 0) {
        request.type = REQ_MEDIA_OPERATION;
        request.operation = AVRCP_OPERATION_ID_FORWARD;
        request.generation = __atomic_load_n(&remote.request_generation, __ATOMIC_ACQUIRE);
    } else if (argc == 3 && strcmp(argv[1], "volume") == 0 &&
               parse_volume(argv[2], &request.volume)) {
        request.type = REQ_VOLUME;
    } else {
        bt_shell_printf("Usage: %s connect | disconnect | status | metadata | volume <0..127> | up | down | "
                        "previous | toggle | next\n",
                        argv[0]);
        BT_CMD_RETURN();
    }
    if (request.type == REQ_MEDIA_OPERATION) {
        result = post_media_operation((avrcp_operation_id_t)request.operation);
    } else {
        result = swtbt_stack_demo_dispatch_post_classic(request_on_host, &request, sizeof(request));
    }
    if (result == BTSTACK_DEMO_POST_NOT_READY) {
        bt_shell_printf("[swtbt_stack_avrcp] Host not ready; run swtbt_stack_app_start first\n");
    } else if (result == BTSTACK_DEMO_POST_QUEUE_FULL) {
        bt_shell_printf("[swtbt_stack_avrcp] request queue full; retry later\n");
    } else if (result != BTSTACK_DEMO_POST_OK) {
        bt_shell_printf("[swtbt_stack_avrcp] queue rejected request (%d)\n", result);
    }
    BT_CMD_RETURN();
}

BT_CMD_EXPORT(cmd_swtbt_stack_avrcp, swtbt_stack_avrcp,
              "connect|disconnect|status|metadata|volume <0..127>|up|down|previous|toggle|next",
              "AVRCP speaker and media controls");

void cmd_swtbt_stack_avrcp_init(void)
{
    BT_CMD_INIT(cmd_swtbt_stack_avrcp, swtbt_stack_avrcp,
                "connect|disconnect|status|metadata|volume <0..127>|up|down|previous|toggle|next",
                "AVRCP speaker and media controls");
}
