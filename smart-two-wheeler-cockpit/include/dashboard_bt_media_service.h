/**
 * @file dashboard_bt_media_service.h
 * @brief Asynchronous Bluetooth A2DP Sink service for the dashboard.
 */
#ifndef DASHBOARD_BT_MEDIA_SERVICE_H
#define DASHBOARD_BT_MEDIA_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "im_bt.h"
#include "im_error.h"

#define DASHBOARD_BT_MEDIA_TEXT_MAX 128U

typedef enum {
    DASHBOARD_BT_LIFECYCLE_STOPPED = 0,
    DASHBOARD_BT_LIFECYCLE_STARTING,
    DASHBOARD_BT_LIFECYCLE_READY,
    DASHBOARD_BT_LIFECYCLE_ERROR,
} dashboard_bt_lifecycle_t;

typedef struct {
    dashboard_bt_lifecycle_t lifecycle;
    im_bt_state_t state;
    bool enabled;
    bool discoverable;
    bool connected;
    bool streaming;
    bool peer_valid;
    uint8_t peer[IM_BT_ADDR_LEN];
    uint32_t sample_rate_hz;
    uint8_t channels;
    uint8_t volume_0_127;
    uint32_t packets;
    uint32_t pcm_frames;
    uint32_t dropped_frames;
    uint32_t sink_dropped_frames;
    uint32_t xruns;
    uint32_t pcm_fps;
    uint32_t ring_full;
    uint32_t errors;
    uint32_t init_count;
    int32_t last_error;
    uint8_t disconnect_reason;
} dashboard_bt_media_status_t;

typedef enum {
    DASHBOARD_BT_PLAYBACK_UNKNOWN = 0,
    DASHBOARD_BT_PLAYBACK_STOPPED,
    DASHBOARD_BT_PLAYBACK_PLAYING,
    DASHBOARD_BT_PLAYBACK_PAUSED,
} dashboard_bt_playback_t;

typedef struct {
    bool controller_connected;
    bool status_known;
    bool position_known;
    bool duration_known;
    bool metadata_known;
    bool media_input_ready;
    dashboard_bt_playback_t playback;
    uint32_t position_ms;
    uint32_t duration_ms;
    uint32_t revision;
    uint32_t track_generation;
    uint8_t in_flight_operation;
    uint8_t control_state;
    uint8_t last_control_operation;
    uint8_t last_control_response;
    uint8_t last_control_status;
    uint32_t control_enqueue_count;
    uint32_t control_sent_count;
    uint32_t control_accepted_count;
    uint32_t control_rejected_count;
    uint32_t control_busy_count;
    uint32_t control_timeout_count;
    char title[DASHBOARD_BT_MEDIA_TEXT_MAX];
    char artist[DASHBOARD_BT_MEDIA_TEXT_MAX];
    char album[DASHBOARD_BT_MEDIA_TEXT_MAX];
} dashboard_bt_player_snapshot_t;

error_code_t dashboard_bt_media_service_start(void);
error_code_t dashboard_bt_media_service_set_name(const char *name);
error_code_t dashboard_bt_media_service_set_enabled(bool enabled);
error_code_t dashboard_bt_media_service_set_enabled_sync(bool enabled,
                                                         uint32_t timeout_ms);
void dashboard_bt_media_service_get_status(dashboard_bt_media_status_t *status);
void dashboard_bt_media_service_get_player(
    dashboard_bt_player_snapshot_t *snapshot);
error_code_t dashboard_bt_media_service_previous(void);
error_code_t dashboard_bt_media_service_toggle_play_pause(void);
error_code_t dashboard_bt_media_service_next(void);
error_code_t dashboard_bt_media_service_request_recovery(void);
void dashboard_bt_media_service_diag(char *text, size_t size);
void dashboard_bt_media_service_cancel_pending(void);
void dashboard_bt_media_service_quiet(bool quiet);
void dashboard_bt_media_service_deinit(void);
#endif /* DASHBOARD_BT_MEDIA_SERVICE_H */
