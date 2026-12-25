/**
 * @file ogc_gesture_service.h
 * @brief Person/gesture inference, frame handoff, overlay, and TTS API.
 */
#ifndef OPEN_GESTURE_CAM_GESTURE_SERVICE_H
#define OPEN_GESTURE_CAM_GESTURE_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "im_error.h"
#include "im_vf_frame.h"

typedef struct {
    bool person_valid;
    bool hand_valid;
    bool tts_enabled;
    bool overlay_enabled;
    int person_box[4];
    int hand_box[4];
    int gesture_class;
    float confidence;
} ogc_gesture_overlay_t;

typedef struct {
    bool running;
    bool model_ready;
    bool speaking;
    bool tts_enabled;
    bool ok_latched;
    bool stop_latched;
    uint32_t frames;
    uint32_t person_count;
    uint32_t ok_confirmations;
    uint32_t stop_confirmations;
    uint32_t ok_count;
    uint32_t stop_count;
    uint32_t tts_runs;
    int error;
    int gesture_class;
    float confidence;
} ogc_gesture_runtime_t;

typedef enum {
    OGC_GESTURE_TRIGGER_OK = 0,
    OGC_GESTURE_TRIGGER_STOP,
    OGC_GESTURE_TRIGGER_SAY,
} ogc_gesture_trigger_t;

error_code_t ogc_gesture_start(void);
error_code_t ogc_gesture_start_with_tts(void);
error_code_t ogc_gesture_wait_ready(uint32_t timeout_ms);
error_code_t ogc_gesture_wait_tts_ready(uint32_t timeout_ms);
void ogc_gesture_stop(void);
void ogc_gesture_poll(void);
void ogc_gesture_status(char *buffer, size_t capacity);
/*
 * Queue one IMVF-owned frame for inference. The frame is copied before this
 * function returns, so the caller may release its IMVF reference immediately.
 */
bool ogc_gesture_submit_frame(const im_vf_frame_t *frame);
void ogc_gesture_overlay_get(ogc_gesture_overlay_t *overlay);
void ogc_gesture_runtime_get(ogc_gesture_runtime_t *runtime);
bool ogc_gesture_runtime_is_running(void);
bool ogc_gesture_audio_busy(void);
bool ogc_gesture_request_test(ogc_gesture_trigger_t trigger);

/** @brief Run one offline NV12 image through the live person/gesture models. */
error_code_t ogc_gesture_test_image(const char *path);
/** @brief Run one image and confirm a detected gesture without debounce delay. */
error_code_t ogc_gesture_test_image_confirm(const char *path);
bool ogc_gesture_test_image_ready(void);
bool ogc_gesture_request_speak(const char *text);
bool ogc_gesture_get_tts_enabled(void);
void ogc_gesture_set_tts_enabled(bool enabled);
bool ogc_gesture_get_overlay_enabled(void);
void ogc_gesture_set_overlay_enabled(bool enabled);
uint32_t ogc_gesture_get_confirmations(void);
bool ogc_gesture_set_confirmations(uint32_t confirmations);
uint32_t ogc_gesture_get_accumulate_ms(void);
bool ogc_gesture_set_accumulate_ms(uint32_t accumulate_ms);
uint32_t ogc_gesture_get_cooldown_ms(void);
bool ogc_gesture_set_cooldown_ms(uint32_t cooldown_ms);
float ogc_gesture_get_min_confidence(void);
void ogc_gesture_set_min_confidence(float confidence);
uint16_t ogc_gesture_get_voice_id(void);
void ogc_gesture_set_voice_id(uint16_t voice_id);
float ogc_gesture_get_output_gain(void);
void ogc_gesture_set_output_gain(float gain);

#endif /* OPEN_GESTURE_CAM_GESTURE_SERVICE_H */
