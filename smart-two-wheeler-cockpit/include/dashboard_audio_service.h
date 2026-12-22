/**
 * @file dashboard_audio_service.h
 * @brief Product-wide asynchronous audio service for the G32S105 dashboard.
 */
#ifndef G32S105_DASHBOARD_AUDIO_SERVICE_H
#define G32S105_DASHBOARD_AUDIO_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"

typedef enum {
    DASHBOARD_AUDIO_STATE_STOPPED = 0,
    DASHBOARD_AUDIO_STATE_STARTING,
    DASHBOARD_AUDIO_STATE_READY,
    DASHBOARD_AUDIO_STATE_ERROR,
} dashboard_audio_state_t;

typedef struct {
    dashboard_audio_state_t state;
    bool turn_left;
    bool turn_right;
    bool turn_tick_active;
    bool splash_played;
    bool splash_active;
    uint32_t turn_start_count;
    uint32_t turn_complete_count;
    uint32_t splash_start_count;
    uint32_t splash_complete_count;
    uint32_t error_count;
    int32_t last_error;
} dashboard_audio_status_t;

/** Start resource loading and the asynchronous audio worker. */
error_code_t dashboard_audio_service_start(void);

/** Pause product audio playback and ignore turn cues while the panel is off. */
error_code_t dashboard_audio_service_set_active(bool active);

/** Wake the worker so filesystem resources load before video playback begins. */
void dashboard_audio_service_preload_resources(void);

/** Queue the opening sound once, synchronized to the splash video first frame. */
void dashboard_audio_service_splash_request(void);

/** Return true after the shared IMAF Player has initialized. */
bool dashboard_audio_service_player_ready(void);

/** Request Player initialization without requiring a filesystem-backed cue. */
error_code_t dashboard_audio_service_request_player(void);

/** Copy an atomic diagnostic snapshot. */
void dashboard_audio_service_get_status(dashboard_audio_status_t *status);

/** Stop streams, release PSRAM buffers, and join the service worker. */
void dashboard_audio_service_deinit(void);

#endif /* G32S105_DASHBOARD_AUDIO_SERVICE_H */
