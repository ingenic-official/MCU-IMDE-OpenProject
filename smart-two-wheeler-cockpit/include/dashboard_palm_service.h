/**
 * @file dashboard_palm_service.h
 * @brief Low-rate palm-presence trigger service for dashboard power on/off.
 *
 * The service uses the SC035 MIPI camera and the multiobjectDet v1.0.2
 * gesture network as a stand-in for palm-vein detection. A stable OK gesture
 * (the model's business class 18) is reported as a palm hit. The detection
 * worker only delivers events through the registered callback; it never
 * changes display, audio, Bluetooth, or vehicle state itself.
 */
#include "dashboard_data_paths.h"
#ifndef DASHBOARD_PALM_SERVICE_H
#define DASHBOARD_PALM_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"

#define DASHBOARD_PALM_CAMERA_INDEX      0U
#define DASHBOARD_PALM_TARGET_FPS        8U
#define DASHBOARD_PALM_STABLE_FRAMES     3U
#define DASHBOARD_PALM_RELEASE_FRAMES    3U
#define DASHBOARD_PALM_GESTURE_STOP      14
#define DASHBOARD_PALM_GESTURE_OK        18
#define DASHBOARD_PALM_GESTURE_ACTIVE    DASHBOARD_PALM_GESTURE_OK
#define DASHBOARD_PALM_MODEL_PATH        DASHBOARD_FS_MODEL_PATH "/s10_multi_person_ges_reid.mgk"

typedef enum {
    DASHBOARD_PALM_STOPPED = 0,
    DASHBOARD_PALM_STARTING,
    DASHBOARD_PALM_RUNNING,
    DASHBOARD_PALM_ERROR,
} dashboard_palm_state_t;

typedef enum {
    DASHBOARD_PALM_HIT_NONE = 0,
    DASHBOARD_PALM_HIT_PRESENT,
} dashboard_palm_hit_t;

typedef struct {
    dashboard_palm_state_t state;
    bool palm_present;
    uint32_t frames;
    uint32_t detections;
    uint32_t present_events;
    uint32_t release_events;
    uint32_t frame_timeouts;
    uint32_t recoveries;
    uint32_t errors;
    uint32_t stable_frames_required;
    uint32_t release_frames_required;
    uint32_t target_fps;
    int32_t last_error;
    float last_confidence;
} dashboard_palm_status_t;

/**
 * Callback invoked when a stable OK presence gesture is detected.
 *
 * The callback runs on the detection worker and must only enqueue or post a
 * power request. It must not block or perform I/O.
 */
typedef void (*dashboard_palm_hit_callback_t)(dashboard_palm_hit_t hit,
                                              void *user_data);

/** Start the low-rate SC035 + gestureDet palm-presence worker. */
error_code_t dashboard_palm_service_start(void);

/** Stop the worker and release camera, model and inference resources. */
void dashboard_palm_service_stop(void);

/** Register the event sink. Safe before or after start; NULL disables delivery. */
void dashboard_palm_service_set_callback(
    dashboard_palm_hit_callback_t callback, void *user_data);

/** Copy an atomic diagnostic snapshot. */
void dashboard_palm_service_get_status(dashboard_palm_status_t *status);

/** Stop and release all service state, including synchronization primitives. */
void dashboard_palm_service_deinit(void);

#endif /* DASHBOARD_PALM_SERVICE_H */
