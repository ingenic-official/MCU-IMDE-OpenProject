/**
 * @file ogc_gesture_service.c
 * @brief Live person/gesture detection with on-device TTS through PWMA.
 */
#include "ogc_gesture_service.h"

#include <stdbool.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ogc_fast_mem.h"
#include "im_error.h"
#include "im_include_bin.h"
#include "im_log.h"
#include "im_time.h"
#include "os/os.h"
#include "os/mutex.h"

#if defined(CONFIG_COMPONENT_ALGORITHM_MULTI_OBJ) && \
    defined(CONFIG_COMPONENT_ALGORITHM_TTS) && \
    defined(CONFIG_MIDDLEWARE_TNPU) && defined(CONFIG_MIDDLEWARE_CAMERA) && \
    defined(CONFIG_MIDDLEWARE_AUDIO_CORE) && \
    defined(CONFIG_DEVICE_SENSOR_SC035_MIPI) && \
    defined(CONFIG_DFS_YAFFS)

#include "audio/audio.h"
#include "board_audio.h"
#include "csr.h"
#include "ivs_common.h"
#include "ivs_inf_multiobjectDet.h"
#include "ivs_interface.h"
#include "tnpu_base.h"
#include "tts.h"
#include "v1_cpu.h"
#include "dfs_posix.h"

#define GESTURE_WIDTH 640
#define GESTURE_HEIGHT 480
#define GESTURE_NV12_BYTES (GESTURE_WIDTH * GESTURE_HEIGHT * 3 / 2)
#define GESTURE_THREAD_STACK (128U * 1024U)
#define GESTURE_OK_CLASS_ID 18
#define GESTURE_STOP_CLASS_ID 14
#define GESTURE_OK_MIN_CONFIDENCE 0.50f
#define GESTURE_OK_CONFIRMATIONS 1U
#define GESTURE_OK_ACCUMULATE_MS 100U
#define GESTURE_OK_RELEASE_MS 700U
#define GESTURE_OK_COOLDOWN_MS 0U
#define GESTURE_OK_CONFIRMATIONS_MIN 1U
#define GESTURE_OK_CONFIRMATIONS_MAX 5U
#define GESTURE_OK_ACCUMULATE_MIN_MS 100U
#define GESTURE_OK_ACCUMULATE_MAX_MS 3000U
#define GESTURE_OK_COOLDOWN_MAX_MS 10000U
#define GESTURE_MAX_PERSON_ROIS 3U
#define GESTURE_ROI_MIN_WIDTH 8
#define GESTURE_ROI_MIN_HEIGHT 8
#define GESTURE_STATUS_LOG_INTERVAL 30U

#define GESTURE_MODEL_DIR "/data/ai"
#ifndef OGC_COMBINED_MODEL_MGK
#error "OGC_COMBINED_MODEL_MGK is not defined"
#endif
IM_INCBIN(ogc_combined_model, OGC_COMBINED_MODEL_MGK);
#define GESTURE_TTS_MODEL "/data/tts/tts_model.bin"
#define GESTURE_TTS_RESOURCE "/data/tts/tts_resource.bin"
#define GESTURE_DEFAULT_OK_IMAGE \
    GESTURE_MODEL_DIR "/ok_w640_h480_5.nv12"

#define GESTURE_AUDIO_PERIOD_FRAMES 160U
#define GESTURE_AUDIO_PERIOD_COUNT 100U
#define GESTURE_AUDIO_PREFILL_FRAMES \
    (GESTURE_AUDIO_PERIOD_FRAMES * 2U)
#define GESTURE_AUDIO_QUEUE_FRAMES \
    (GESTURE_AUDIO_PERIOD_FRAMES * GESTURE_AUDIO_PERIOD_COUNT)
#define GESTURE_AUDIO_DRAIN_WAIT_MS 100U
#define GESTURE_AUDIO_DRAIN_TIMEOUT_MS 2000U
#define GESTURE_TTS_CACHE_FRAMES 1
#define GESTURE_TTS_SOFTWARE_GAIN 4U

typedef enum {
    GESTURE_STATE_OFF = 0,
    GESTURE_STATE_STARTING,
    GESTURE_STATE_LOADING_MODELS,
    GESTURE_STATE_LOADING_TTS,
    GESTURE_STATE_WAIT_FRAME,
    GESTURE_STATE_RUNNING,
    GESTURE_STATE_SPEAKING,
    GESTURE_STATE_ERROR,
} ogc_gesture_state_t;

typedef struct {
    IVSRect box;
    int p_track_id;
} ogc_gesture_roi_t;

typedef struct {
    audio_stream_t *stream;
    uint32_t sequence;
    size_t offset;
    int16_t *pcm;
    size_t pcm_capacity;
    size_t pcm_length;
    uint32_t pcm_bytes;
    uint32_t peak_abs;
    uint32_t duration_ms;
    bool started;
    bool last_seen;
    error_code_t error;
} ogc_gesture_audio_session_t;

typedef struct {
    int16_t *pcm;
    uint32_t frames;
    float gain;
    uint16_t voice_id;
    bool ready;
} ogc_gesture_tts_cache_t;

static thread_ptr_t s_thread;
static volatile bool s_stop_requested;
static volatile bool s_test_requested;
static volatile ogc_gesture_trigger_t s_test_trigger =
    OGC_GESTURE_TRIGGER_OK;
static char s_test_text[96];
static volatile ogc_gesture_state_t s_state = GESTURE_STATE_OFF;
static volatile int32_t s_error;
static volatile uint32_t s_frames;
static volatile uint32_t s_person_count;
static volatile int32_t s_gesture_class = -1;
static volatile float s_gesture_confidence;
static volatile uint32_t s_ok_events;
static volatile uint32_t s_stop_events;
static volatile uint32_t s_ok_confirmations;
static volatile uint32_t s_stop_confirmations;
static volatile uint32_t s_tts_runs;
static volatile uint32_t s_last_trigger_ms;
static volatile uint32_t s_ok_last_seen_ms;
static volatile uint32_t s_stop_last_seen_ms;
static volatile bool s_ok_latched;
static volatile bool s_stop_latched;
static volatile bool s_speaking;
static volatile tts_handle_t *s_tts_handle;
static volatile bool s_tnpu_ready;
static volatile bool s_overlay_enabled = true;
static volatile bool s_tts_enabled = true;
static volatile uint32_t s_ok_confirmations_required =
    GESTURE_OK_CONFIRMATIONS;
static volatile uint32_t s_ok_accumulate_ms = GESTURE_OK_ACCUMULATE_MS;
static volatile uint32_t s_ok_cooldown_ms = GESTURE_OK_COOLDOWN_MS;
static volatile float s_ok_min_confidence = GESTURE_OK_MIN_CONFIDENCE;
static volatile uint16_t s_voice_id;
static volatile float s_tts_gain;
static volatile bool s_tts_start_requested;
static volatile bool s_tts_started;
static volatile bool s_tts_init_done;

static uint8_t s_frame_buffers[2][GESTURE_NV12_BYTES]
    __attribute__((aligned(64)));
static uint8_t *s_pending_frame = s_frame_buffers[0];
static uint8_t *s_work_frame = s_frame_buffers[1];
static struct mutex s_frame_mutex;
static bool s_frame_mutex_ready;
static volatile uint32_t s_pending_sequence;
static volatile uint32_t s_work_sequence;
static volatile int64_t s_pending_timestamp_us;
static volatile int64_t s_work_timestamp_us;
static volatile uint32_t s_submit_sequence;
static volatile bool s_test_image_requested;
static volatile error_code_t s_test_image_ret;
static volatile bool s_test_image_pending;
static volatile uint32_t s_test_image_request_seq;
static volatile uint32_t s_test_image_done_seq;
static char s_test_image_path[128];
static volatile bool s_test_image_confirm;
static int16_t s_audio_ring[GESTURE_AUDIO_QUEUE_FRAMES]
    __attribute__((aligned(64)));
static ogc_gesture_audio_session_t s_audio_session;
static ogc_gesture_tts_cache_t s_tts_ok_cache;
static ogc_gesture_tts_cache_t s_tts_stop_cache;
static ogc_gesture_overlay_t s_overlay;

/*
 * The bundled Mandarin acoustic model treats the ASCII token "OK" as an
 * empty utterance. Use the matching Chinese pronunciation while keeping the
 * UI label as OK.
 */
static const char s_tts_ok_text[] = "欧克";
static const char s_tts_stop_text[] = "似道蒲";

static bool ogc_gesture_roi_normalize(const IVSRect *input,
                                            int frame_width,
                                            int frame_height,
                                            IVSRect *output)
{
    int x0;
    int y0;
    int x1;
    int y1;

    if ((input == NULL) || (output == NULL) ||
        (frame_width <= 0) || (frame_height <= 0)) {
        return false;
    }

    x0 = input->ul.x;
    y0 = input->ul.y;
    x1 = input->br.x;
    y1 = input->br.y;
    if (x0 > x1) {
        int swap = x0;
        x0 = x1;
        x1 = swap;
    }
    if (y0 > y1) {
        int swap = y0;
        y0 = y1;
        y1 = swap;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 >= frame_width) {
        x1 = frame_width - 1;
    }
    if (y1 >= frame_height) {
        y1 = frame_height - 1;
    }
    if ((x1 - x0 + 1 < GESTURE_ROI_MIN_WIDTH) ||
        (y1 - y0 + 1 < GESTURE_ROI_MIN_HEIGHT)) {
        return false;
    }

    output->ul.x = x0;
    output->ul.y = y0;
    output->br.x = x1;
    output->br.y = y1;
    return true;
}

static uint32_t ogc_gesture_roi_area(const IVSRect *box)
{
    return (uint32_t)(box->br.x - box->ul.x + 1) *
           (uint32_t)(box->br.y - box->ul.y + 1);
}

static uint32_t ogc_gesture_select_person_rois(
    const multiobjectdet_param_output_t *result,
    ogc_gesture_roi_t *selected,
    uint32_t maximum)
{
    uint32_t count = 0U;
    int i;

    if ((result == NULL) || (selected == NULL) || (maximum == 0U)) {
        return 0U;
    }

    for (i = 0; (i < result->headperson_count) &&
                (i < NUM_OF_MULTIOBJECTS); i++) {
        const headperson_info *pair = &result->headperson[i];
        const IVSRect *roi_source = NULL;
        ogc_gesture_roi_t candidate;
        IVSRect box;
        uint32_t area;
        uint32_t insert_at = 0U;
        uint32_t move;

        if (pair->person_count > 0) {
            roi_source = &pair->person.show_box;
        }
        if ((roi_source == NULL) ||
            !ogc_gesture_roi_normalize(
                roi_source, GESTURE_WIDTH, GESTURE_HEIGHT, &box)) {
            continue;
        }
        candidate.box = box;
        candidate.p_track_id = pair->p_track_id;
        area = ogc_gesture_roi_area(&box);

        while ((insert_at < count) &&
               (ogc_gesture_roi_area(&selected[insert_at].box) >=
                area)) {
            insert_at++;
        }
        if (insert_at >= maximum) {
            continue;
        }
        move = (count < maximum) ? count : (maximum - 1U);
        while (move > insert_at) {
            selected[move] = selected[move - 1U];
            move--;
        }
        selected[insert_at] = candidate;
        if (count < maximum) {
            count++;
        }
    }

    if (count == 0U) {
        for (i = 0; (i < result->count) && (i < NUM_OF_MULTIOBJECTS); i++) {
            const multiobject_info *object = &result->multiobject[i];
            ogc_gesture_roi_t candidate;
            IVSRect box;

            if ((object->class_id != 0) ||
                !ogc_gesture_roi_normalize(
                    &object->show_box, GESTURE_WIDTH, GESTURE_HEIGHT,
                    &box)) {
                continue;
            }
            candidate.box = box;
            candidate.p_track_id = object->track_id;
            selected[count++] = candidate;
            break;
        }
    }

    return count;
}

static int ogc_gesture_run_person(
    IMPIVSInterface *interface,
    IVSFrame *frame,
    ogc_gesture_roi_t *rois,
    uint32_t maximum,
    uint32_t *roi_count)
{
    multiobjectdet_param_output_t *result = NULL;
    uint32_t count;
    int ret;

    ret = interface->preProcessSync(interface, frame);
    if (ret < 0) {
        return ret;
    }
    ret = interface->processAsync(interface, frame);
    if (ret < 0) {
        return ret;
    }
    ret = interface->getResult(interface, (void **)&result);
    if ((ret < 0) || (result == NULL)) {
        return ret < 0 ? ret : -1;
    }

    s_person_count = (uint32_t)result->headperson_count;
    count = ogc_gesture_select_person_rois(
        result, rois, maximum);
    *roi_count = count;
    ret = interface->releaseResult(interface, (void **)&result);
    if (ret < 0) {
        return ret;
    }
    return count != 0U ? 1 : 0;
}

static int ogc_gesture_update_roi(
    IMPIVSInterface *interface,
    const ogc_gesture_roi_t *roi)
{
    multiobjectdet_param_input_t param;
    int ret;

    memset(&param, 0, sizeof(param));
    ret = interface->getParam(interface, &param);
    if (ret < 0) {
        return ret;
    }

    param.box[0] = roi->box.ul.x;
    param.box[1] = roi->box.ul.y;
    param.box[2] = roi->box.br.x;
    param.box[3] = roi->box.br.y;
    param.fast_update_params = true;
    return interface->setParam(interface, &param);
}

static int ogc_gesture_run_hand(
    IMPIVSInterface *interface,
    IVSFrame *frame,
    IVSRect *box_out)
{
    multiobjectdet_param_output_t *result = NULL;
    int best_class = -1;
    float best_confidence = 0.0f;
    IVSRect best_box = {{0, 0}, {0, 0}};
    int i;
    int ret;

    ret = interface->preProcessSync(interface, frame);
    if (ret < 0) {
        return ret;
    }
    ret = interface->processAsync(interface, frame);
    if (ret < 0) {
        return ret;
    }
    ret = interface->getResult(interface, (void **)&result);
    if ((ret < 0) || (result == NULL)) {
        return ret < 0 ? ret : -1;
    }

    for (i = 0; (i < result->count) && (i < NUM_OF_MULTIOBJECTS); i++) {
        const multiobject_info *object = &result->multiobject[i];

        if ((best_class < 0) || (object->confidence > best_confidence)) {
            best_class = object->class_id;
            best_confidence = object->confidence;
            best_box = object->show_box;
        }
    }
    s_gesture_class = best_class;
    s_gesture_confidence = best_confidence;
    ret = interface->releaseResult(interface, (void **)&result);
    if (ret < 0) {
        return ret;
    }
    if ((box_out != NULL) && (best_class >= 0)) {
        *box_out = best_box;
    }
    return best_class;
}

static audio_stream_open_config_t ogc_gesture_audio_config(void)
{
    audio_stream_open_config_t config = {
        .stream = {
            .format = {
                .sample_rate = IM_AUDIO_SAMPLE_RATE_16000_HZ,
                .sample_width = IM_AUDIO_SAMPLE_WIDTH_16_BITS,
                .channels = 1U,
            },
            .period_frames = GESTURE_AUDIO_PERIOD_FRAMES,
            .period_count = GESTURE_AUDIO_PERIOD_COUNT,
            .min_start_frames = GESTURE_AUDIO_PREFILL_FRAMES,
        },
        .buffer = {
            .data = s_audio_ring,
            .data_bytes = sizeof(s_audio_ring),
        },
    };

    return config;
}

static error_code_t ogc_gesture_audio_open(
    ogc_gesture_audio_session_t *session)
{
    audio_stream_open_config_t config = ogc_gesture_audio_config();
    audio_device_t *device = NULL;
    error_code_t ret;

    ret = audio_is_initialized() ? IM_OK : audio_init();
    if (ret == IM_OK) {
        ret = audio_device_get("pwma-playback", &device);
    }
    if (ret == IM_OK) {
        ret = audio_stream_open(device, &config, &session->stream);
    }
    return ret;
}

static void ogc_gesture_audio_frame_out(
    void *user_data,
    tts_audio_frame_t *frame)
{
    ogc_gesture_audio_session_t *session =
        (ogc_gesture_audio_session_t *)user_data;

    (void)arch_enable_ingenic_aie_vector();
    if ((session == NULL) || (frame == NULL) || (frame->data == NULL)) {
        return;
    }

    if (frame->seq != session->sequence) {
        const int16_t *samples = (const int16_t *)frame->data;
        size_t sample_count = frame->size / sizeof(int16_t);
        size_t required;
        size_t index;

        session->sequence = frame->seq;
        required = session->pcm_length + frame->size;
        if (required > session->pcm_capacity) {
            size_t new_capacity = session->pcm_capacity != 0U ?
                                  session->pcm_capacity : 8192U;
            int16_t *new_pcm;

            while (new_capacity < required) {
                if (new_capacity > (SIZE_MAX / 2U)) {
                    session->error = IM_ERR_NO_MEMORY;
                    frame->is_busy = false;
                    return;
                }
                new_capacity *= 2U;
            }
            new_pcm = realloc(session->pcm, new_capacity);
            if (new_pcm == NULL) {
                session->error = IM_ERR_NO_MEMORY;
                frame->is_busy = false;
                return;
            }
            session->pcm = new_pcm;
            session->pcm_capacity = new_capacity;
        }
        ogc_fast_copy((uint8_t *)session->pcm + session->pcm_length,
                      frame->data, frame->size);
        session->pcm_length = required;
        session->pcm_bytes += (uint32_t)frame->size;
        session->duration_ms = frame->timestamp_ms + 32U;
        for (index = 0U; index < sample_count; index++) {
            int32_t sample = samples[index];
            uint32_t magnitude = (uint32_t)(sample < 0 ? -sample : sample);

            if (magnitude > session->peak_abs) {
                session->peak_abs = magnitude;
            }
        }
    }
    if (session->error != IM_OK) {
        frame->is_busy = false;
        return;
    }
    session->last_seen = frame->is_last;
    frame->is_busy = false;
}

static uint32_t ogc_gesture_pcm_apply_gain(
    int16_t *pcm,
    size_t pcm_bytes,
    uint32_t gain)
{
    size_t count;
    size_t index;
    uint32_t peak = 0U;

    if ((pcm == NULL) || (gain == 0U)) {
        return 0U;
    }
    count = pcm_bytes / sizeof(pcm[0]);
    for (index = 0U; index < count; index++) {
        int32_t sample = (int32_t)pcm[index] * (int32_t)gain;
        uint32_t magnitude;

        if (sample > INT16_MAX) {
            sample = INT16_MAX;
        } else if (sample < INT16_MIN) {
            sample = INT16_MIN;
        }
        pcm[index] = (int16_t)sample;
        magnitude = (uint32_t)(sample < 0 ? -sample : sample);
        if (magnitude > peak) {
            peak = magnitude;
        }
    }
    return peak;
}

static void ogc_gesture_tts_cache_clear(ogc_gesture_tts_cache_t *cache)
{
    if (cache == NULL) {
        return;
    }
    free(cache->pcm);
    memset(cache, 0, sizeof(*cache));
}

static error_code_t ogc_gesture_tts_synthesize(
    const char *text,
    tts_handle_t *handle,
    ogc_gesture_audio_session_t *session,
    int16_t **pcm_out,
    uint32_t *frames_out,
    uint32_t *peak_out)
{
    tts_params_t params;
    uint32_t process_start_ms;
    uint32_t process_elapsed_ms;
    uint32_t scaled_peak;
    int tts_status;
    error_code_t ret;

    session->sequence = UINT32_MAX;
    session->offset = 0U;
    session->pcm_length = 0U;
    session->pcm_bytes = 0U;
    session->peak_abs = 0U;
    session->duration_ms = 0U;
    session->started = false;
    session->last_seen = false;
    session->error = IM_OK;
    if (tts_get_param(handle, &params) == 0) {
        params.volume_dbfs = s_tts_gain;
        params.voice_id = s_voice_id;
        if (tts_set_param(handle, &params) != 0) {
            IM_LOGW("gesture: TTS parameter update failed voice=%u gain=%.2f",
                    (unsigned int)s_voice_id, (double)s_tts_gain);
        }
    }
    process_start_ms = (uint32_t)sys_time_get_ms();
    tts_status = tts_process(handle, text, strlen(text));
    process_elapsed_ms =
        (uint32_t)sys_time_get_ms() - process_start_ms;

    ret = session->error;
    if ((tts_status != 0) && (ret == IM_OK)) {
        ret = IM_ERR_INVALID_STATE;
    }
    if ((ret == IM_OK) && !session->last_seen) {
        ret = IM_ERR_INVALID_STATE;
    }
    if ((ret == IM_OK) && (session->pcm_length < sizeof(int16_t))) {
        ret = IM_ERR_INVALID_STATE;
    }
    scaled_peak = (ret == IM_OK) ?
        ogc_gesture_pcm_apply_gain(session->pcm, session->pcm_length,
                                   GESTURE_TTS_SOFTWARE_GAIN) : 0U;
    IM_LOGI("gesture: TTS status=%d stream_error=%d started=%u last=%u",
            tts_status, (int)session->error, 0U,
            session->last_seen ? 1U : 0U);
    IM_LOGI("gesture: TTS synth pcm=%lu bytes peak=%lu duration=%lums "
            "elapsed=%lums",
            (unsigned long)session->pcm_bytes,
            (unsigned long)session->peak_abs,
            (unsigned long)session->duration_ms,
            (unsigned long)process_elapsed_ms);
    if (ret == IM_OK) {
        IM_LOGI("gesture: TTS software gain=%ux peak=%lu",
                (unsigned int)GESTURE_TTS_SOFTWARE_GAIN,
                (unsigned long)scaled_peak);
        *pcm_out = session->pcm;
        *frames_out = (uint32_t)(session->pcm_length / sizeof(int16_t));
        if (peak_out != NULL) {
            *peak_out = scaled_peak;
        }
        session->pcm = NULL;
        session->pcm_capacity = 0U;
        session->pcm_length = 0U;
    }
    return ret;
}

static error_code_t ogc_gesture_tts_cache_fill(
    ogc_gesture_tts_cache_t *cache,
    const char *text,
    tts_handle_t *handle,
    ogc_gesture_audio_session_t *session)
{
    int16_t *pcm = NULL;
    uint32_t frames = 0U;
    error_code_t ret;

    ogc_gesture_tts_cache_clear(cache);
    ret = ogc_gesture_tts_synthesize(text, handle, session,
                                     &pcm, &frames, NULL);
    if (ret != IM_OK) {
        free(pcm);
        return ret;
    }
    cache->pcm = pcm;
    cache->frames = frames;
    cache->gain = s_tts_gain;
    cache->voice_id = s_voice_id;
    cache->ready = true;
    return IM_OK;
}

static error_code_t ogc_gesture_tts_init(
    ogc_gesture_audio_session_t *session,
    tts_handle_t **handle_out,
    void **workspace_out)
{
    tts_config_t config;
    tts_meminfo_t memory_info;
    tts_params_t params;
    tts_handle_t *handle;
    void *workspace;
    size_t required_memory = 0U;

    memset(&config, 0, sizeof(config));
    config.model_path = GESTURE_TTS_MODEL;
    config.res_path = GESTURE_TTS_RESOURCE;
    config.audio_format.sample_rate_hz = 16000U;
    config.audio_format.bit_depth = 16U;
    config.audio_format.channels = 1U;
    config.audio_format.frame_samples = 512U;
    config.audio_format_out = ogc_gesture_audio_frame_out;
    config.audio_format_out_user_data = session;
    config.cache_frame_count = GESTURE_TTS_CACHE_FRAMES;

    IM_LOGI("gesture: TTS create model=%s resource=%s",
            GESTURE_TTS_MODEL, GESTURE_TTS_RESOURCE);
    handle = tts_handle_create(&config);
    if (handle == NULL) {
        IM_LOGE("gesture: TTS handle create failed");
        return IM_ERR_NO_MEMORY;
    }
    IM_LOGI("gesture: TTS handle ready, querying workspace");
    if ((tts_get_memory_size(handle, &required_memory) != 0) ||
        (required_memory == 0U)) {
        IM_LOGE("gesture: TTS workspace query failed");
        tts_handle_destory(handle);
        return IM_ERR_INVALID_STATE;
    }
    IM_LOGI("gesture: TTS allocating workspace=%u bytes",
            (unsigned int)required_memory);

    workspace = malloc(required_memory);
    if (workspace == NULL) {
        IM_LOGE("gesture: TTS workspace allocation failed");
        tts_handle_destory(handle);
        return IM_ERR_NO_MEMORY;
    }

    memset(&params, 0, sizeof(params));
    params.speed = 1.0f;
    params.pitch = 1.0f;
    params.volume_dbfs = s_tts_gain;
    params.voice_id = s_voice_id;
    memory_info.addr = workspace;
    memory_info.size = required_memory;
    IM_LOGI("gesture: TTS initializing workspace=%p gain=%.2f voice=%u",
            workspace, (double)s_tts_gain, (unsigned int)s_voice_id);
    if (tts_init(handle, &memory_info, &params) != 0) {
        IM_LOGE("gesture: TTS init failed");
        free(workspace);
        tts_handle_destory(handle);
        return IM_ERR_INVALID_STATE;
    }

    IM_LOGI("gesture: TTS ready workspace=%u bytes",
            (unsigned int)required_memory);
    *handle_out = handle;
    *workspace_out = workspace;
    return IM_OK;
}

static error_code_t ogc_gesture_speak_text(
    const char *text,
    tts_handle_t *handle,
    ogc_gesture_audio_session_t *session,
    const ogc_gesture_tts_cache_t *cache)
{
    audio_delay_info_t delay = {0};
    audio_stream_state_t state = AUDIO_STREAM_STATE_CLOSED;
    error_code_t ret;
    int16_t *owned_pcm = NULL;
    const int16_t *pcm;
    uint32_t total_frames = 0U;
    uint32_t written_frames = 0U;
    uint32_t playback_start_ms = 0U;
    uint32_t playback_elapsed_ms = 0U;

    if ((text == NULL) || (handle == NULL) || (session == NULL) ||
        (session->stream == NULL)) {
        return IM_ERR_NOT_READY;
    }

    s_speaking = true;
    s_state = GESTURE_STATE_SPEAKING;
    if ((cache != NULL) && cache->ready && (cache->pcm != NULL) &&
        (cache->frames != 0U) && (cache->gain == s_tts_gain) &&
        (cache->voice_id == s_voice_id)) {
        pcm = cache->pcm;
        total_frames = cache->frames;
        ret = IM_OK;
        IM_LOGI("gesture: TTS cache hit frames=%lu",
                (unsigned long)total_frames);
    } else {
        ret = ogc_gesture_tts_synthesize(text, handle, session,
                                         &owned_pcm, &total_frames,
                                         NULL);
        pcm = owned_pcm;
    }
    if (ret == IM_OK) {
        uint32_t period_frames = GESTURE_AUDIO_PERIOD_FRAMES;
        uint32_t tail_frames = (period_frames - (total_frames % period_frames)) %
                               period_frames;
        uint64_t drain_frame = (uint64_t)total_frames + tail_frames;
        /*
         * Pad to a DMA period boundary and append one silent guard period so
         * the cyclic DMA cannot underrun at the end. Stop drops the guard.
         */
        uint32_t silence_frames = tail_frames + period_frames;
        static const int16_t silence[2U * GESTURE_AUDIO_PERIOD_FRAMES];
        audio_timestamp_t position;
        uint32_t drain_start_ms;
        uint32_t drain_elapsed_ms = 0U;
        uint32_t silence_written = 0U;

        session->started = false;
        playback_start_ms = (uint32_t)sys_time_get_ms();
        ret = board_audio_speaker_enable(true);
        if (ret != IM_OK) {
            goto playback_done;
        }

        /*
         * Synthesis can be slower than realtime. Feed only after the complete
         * PCM sentence is available, otherwise the PWMA ring repeatedly
         * underruns while the TTS engine produces the next frame.
         */
        while (written_frames < total_frames) {
            uint32_t written = 0U;

            ret = audio_stream_write(
                session->stream,
                pcm + written_frames,
                total_frames - written_frames,
                &written);
            if (ret == IM_ERR_NOT_READY) {
                uint32_t events = 0U;

                ret = audio_stream_wait(
                    session->stream,
                    (uint32_t)AUDIO_EVENT_PERIOD_DONE |
                    (uint32_t)AUDIO_EVENT_XRUN |
                    (uint32_t)AUDIO_EVENT_ERROR,
                    1000U, &events);
                if (ret != IM_OK) {
                    break;
                }
                if ((events & ((uint32_t)AUDIO_EVENT_XRUN |
                               (uint32_t)AUDIO_EVENT_ERROR)) != 0U) {
                    ret = IM_ERR_HARDWARE;
                    break;
                }
                continue;
            }
            if ((ret != IM_OK) || (written == 0U)) {
                ret = (ret == IM_OK) ? IM_ERR_IO : ret;
                break;
            }
            written_frames += written;

            if (!session->started &&
                (written_frames >= GESTURE_AUDIO_PREFILL_FRAMES)) {
                ret = audio_stream_start(session->stream);
                if (ret != IM_OK) {
                    break;
                }
                session->started = true;
            }
        }

        if (ret == IM_OK) {
            while (silence_written < silence_frames) {
                uint32_t written = 0U;

                ret = audio_stream_write(
                    session->stream,
                    silence + silence_written,
                    silence_frames - silence_written,
                    &written);
                if (ret == IM_ERR_NOT_READY) {
                    uint32_t events = 0U;

                    ret = audio_stream_wait(
                        session->stream,
                        (uint32_t)AUDIO_EVENT_PERIOD_DONE |
                        (uint32_t)AUDIO_EVENT_XRUN |
                        (uint32_t)AUDIO_EVENT_ERROR,
                        GESTURE_AUDIO_DRAIN_WAIT_MS, &events);
                    if ((events & ((uint32_t)AUDIO_EVENT_XRUN |
                                   (uint32_t)AUDIO_EVENT_ERROR)) != 0U) {
                        ret = IM_ERR_HARDWARE;
                        break;
                    }
                    if (ret != IM_OK) {
                        break;
                    }
                    continue;
                }
                if ((ret != IM_OK) || (written == 0U)) {
                    ret = (ret == IM_OK) ? IM_ERR_IO : ret;
                    break;
                }
                silence_written += written;
                if (!session->started &&
                    ((written_frames + silence_written) >=
                     GESTURE_AUDIO_PREFILL_FRAMES)) {
                    ret = audio_stream_start(session->stream);
                    if (ret != IM_OK) {
                        break;
                    }
                    session->started = true;
                }
            }
        }
        if ((ret == IM_OK) && !session->started) {
            ret = audio_stream_start(session->stream);
            if (ret == IM_OK) {
                session->started = true;
            }
        }
        playback_elapsed_ms =
            (uint32_t)sys_time_get_ms() - playback_start_ms;
        if (session->started) {
            if (ret == IM_OK) {
                drain_start_ms = (uint32_t)sys_time_get_ms();
                while (drain_elapsed_ms <
                       GESTURE_AUDIO_DRAIN_TIMEOUT_MS) {
                    uint32_t events = 0U;

                    ret = audio_stream_position_get(session->stream,
                                                    &position);
                    if ((ret != IM_OK) ||
                        (position.frame_index >= drain_frame)) {
                        break;
                    }
                    ret = audio_stream_wait(
                        session->stream,
                        (uint32_t)AUDIO_EVENT_PERIOD_DONE |
                        (uint32_t)AUDIO_EVENT_XRUN |
                        (uint32_t)AUDIO_EVENT_ERROR,
                        GESTURE_AUDIO_DRAIN_WAIT_MS, &events);
                    if ((events &
                         ((uint32_t)AUDIO_EVENT_XRUN |
                          (uint32_t)AUDIO_EVENT_ERROR)) != 0U) {
                        ret = IM_ERR_HARDWARE;
                        break;
                    }
                    if (ret == IM_ERR_TIMEOUT) {
                        ret = IM_OK;
                    }
                    if (ret != IM_OK) {
                        break;
                    }
                    drain_elapsed_ms =
                        (uint32_t)sys_time_get_ms() - drain_start_ms;
                }
                if (ret == IM_OK) {
                    ret = audio_stream_position_get(session->stream,
                                                    &position);
                    if ((ret == IM_OK) &&
                        (position.frame_index < drain_frame)) {
                        ret = IM_ERR_TIMEOUT;
                    }
                }
            }
            playback_elapsed_ms =
                (uint32_t)sys_time_get_ms() - playback_start_ms;
            (void)audio_stream_state_get(session->stream, &state);
            (void)audio_stream_delay_get(session->stream, &delay);
            IM_LOGI("gesture: audio frames=%lu drain=%llu state=%d "
                    "queued=%lu delay=%luus playback=%lums",
                    (unsigned long)total_frames,
                    (unsigned long long)drain_frame, (int)state,
                    (unsigned long)delay.queued_frames,
                    (unsigned long)delay.delay_us,
                    (unsigned long)playback_elapsed_ms);
            error_code_t stop_ret =
                audio_stream_stop(session->stream, AUDIO_STOP_MODE_DROP);

            if ((ret == IM_OK) && (stop_ret != IM_OK)) {
                ret = stop_ret;
            }
        }
    }

playback_done:
    free(owned_pcm);
    (void)board_audio_speaker_enable(false);
    if (ret == IM_OK) {
        s_tts_runs++;
        IM_LOGI("gesture: spoken text=%s", text);
    } else {
        IM_LOGE("gesture: TTS playback failed ret=%d", (int)ret);
    }
    s_speaking = false;
    s_state = GESTURE_STATE_RUNNING;
    return ret;
}

static int ogc_gesture_start_model(
    const char *model_path,
    const char *model_type,
    const char *reid_path,
    int det_size,
    int reid_topk,
    IMPIVSInterface **interface)
{
    multiobjectdet_param_input_t param;
    int i;
    int ret;

    memset(&param, 0, sizeof(param));
    param.frameInfo.width = GESTURE_WIDTH;
    param.frameInfo.height = GESTURE_HEIGHT;
    param.max_multiobject_box = 32U;
    param.check_model = false;
    param.detdist = -1;
    param.det_size = det_size;
    /* Both models use the vendor-recommended temporal tracking path. */
    param.switch_track = true;
    param.track_lifecycle = 30;
    param.track_hist_count = 10;
    param.observation_period = 5;
    param.active_count = 2;
    param.ptime = false;
    param.switch_stop_det = false;
    param.fast_update_params = false;
    param.hotmap = false;
    param.enable_perm = false;
    param.enable_det_data = false;
    param.reid_target_topk = reid_topk;
    for (i = 0; i < MAX_CLASSES; i++) {
        param.sense[i] = 0.3f;
    }

    {
        if (model_path != NULL) {
            IM_LOGE("gesture: combined model path must use embedded memory");
            return -1;
        }
        param.model_path[0] = (const char *)ogc_combined_modelData;
        param.model_path[1] = (const char *)ogc_combined_modelData;
        param.model_size = ogc_combined_modelSize;
    }
    param.model_type = model_type;
    param.person_reid_model_path = reid_path;
    param.person_reid_model_paddr = NULL;
    param.person_reid_model_size = 0U;

    *interface = MultiobjectDetInterfaceInit(&param);
    if (*interface == NULL) {
        IM_LOGE("gesture: create interface failed model=%s", model_type);
        return -1;
    }
    ret = (*interface)->init(*interface);
    if (ret < 0) {
        IM_LOGE("gesture: init failed model=%s ret=%d", model_type, ret);
        MultiobjectDetInterfaceExit(*interface);
        *interface = NULL;
        return ret;
    }
    return 0;
}

static void ogc_gesture_stop_model(IMPIVSInterface **interface)
{
    if ((interface != NULL) && (*interface != NULL)) {
        (*interface)->exit(*interface);
        MultiobjectDetInterfaceExit(*interface);
        *interface = NULL;
    }
}

static void ogc_gesture_publish_overlay(
    bool person_valid,
    const IVSRect *person_box,
    bool hand_valid,
    const IVSRect *hand_box,
    int gesture_class,
    float confidence)
{
    os_enter_critical();
    s_overlay.person_valid = person_valid;
    s_overlay.hand_valid = hand_valid;
    s_overlay.gesture_class = gesture_class;
    s_overlay.confidence = confidence;
    s_overlay.tts_enabled = s_tts_enabled;
    s_overlay.overlay_enabled = s_overlay_enabled;
    if (person_valid && (person_box != NULL)) {
        s_overlay.person_box[0] = person_box->ul.x;
        s_overlay.person_box[1] = person_box->ul.y;
        s_overlay.person_box[2] = person_box->br.x;
        s_overlay.person_box[3] = person_box->br.y;
    }
    if (hand_valid && (hand_box != NULL)) {
        s_overlay.hand_box[0] = hand_box->ul.x;
        s_overlay.hand_box[1] = hand_box->ul.y;
        s_overlay.hand_box[2] = hand_box->br.x;
        s_overlay.hand_box[3] = hand_box->br.y;
    }
    os_exit_critical();
}

static void ogc_gesture_observe_hand(
    int gesture_class,
    float confidence,
    tts_handle_t *tts,
    ogc_gesture_audio_session_t *audio)
{
    uint32_t now_ms;
    uint32_t confirmations_required;
    uint32_t accumulate_ms;
    uint32_t cooldown_ms;
    error_code_t ret;
    bool is_ok;
    bool is_stop;
    const char *tts_text;

    now_ms = (uint32_t)sys_time_get_ms();
    confirmations_required = s_ok_confirmations_required;
    accumulate_ms = s_ok_accumulate_ms;
    cooldown_ms = s_ok_cooldown_ms;
    is_ok = (gesture_class == GESTURE_OK_CLASS_ID) &&
            (confidence >= s_ok_min_confidence);
    is_stop = (gesture_class == GESTURE_STOP_CLASS_ID) &&
              (confidence >= s_ok_min_confidence);
    if (is_ok) {
        if (s_ok_latched) {
            s_ok_last_seen_ms = now_ms;
            return;
        }
        if ((s_ok_last_seen_ms != 0U) &&
            ((uint32_t)(now_ms - s_ok_last_seen_ms) <=
             accumulate_ms)) {
            s_ok_confirmations++;
        } else {
            s_ok_confirmations = 1U;
        }
        s_ok_last_seen_ms = now_ms;
    } else {
        if ((s_ok_last_seen_ms == 0U) ||
            ((uint32_t)(now_ms - s_ok_last_seen_ms) >=
             GESTURE_OK_RELEASE_MS)) {
            s_ok_confirmations = 0U;
            s_ok_latched = false;
        }
    }

    if (is_stop) {
        if (s_stop_latched) {
            s_stop_last_seen_ms = now_ms;
            return;
        }
        if ((s_stop_last_seen_ms != 0U) &&
            ((uint32_t)(now_ms - s_stop_last_seen_ms) <=
             accumulate_ms)) {
            s_stop_confirmations++;
        } else {
            s_stop_confirmations = 1U;
        }
        s_stop_last_seen_ms = now_ms;
    } else {
        if ((s_stop_last_seen_ms == 0U) ||
            ((uint32_t)(now_ms - s_stop_last_seen_ms) >=
             GESTURE_OK_RELEASE_MS)) {
            s_stop_confirmations = 0U;
            s_stop_latched = false;
        }
    }

    if ((!is_ok && !is_stop) ||
        ((s_last_trigger_ms != 0U) &&
         ((uint32_t)(now_ms - s_last_trigger_ms) <
          cooldown_ms))) {
        return;
    }

    if (is_ok && (s_ok_confirmations < confirmations_required)) {
        return;
    }
    if (is_stop && (s_stop_confirmations < confirmations_required)) {
        return;
    }

    s_last_trigger_ms = now_ms;
    if (is_ok) {
        s_ok_confirmations = 0U;
        s_ok_last_seen_ms = now_ms;
        s_ok_latched = true;
        s_ok_events++;
        tts_text = s_tts_ok_text;
        IM_LOGI("gesture: OK confirmed confidence=%.3f",
                (double)confidence);
    } else {
        s_stop_confirmations = 0U;
        s_stop_last_seen_ms = now_ms;
        s_stop_latched = true;
        s_stop_events++;
        tts_text = s_tts_stop_text;
        IM_LOGI("gesture: STOP confirmed confidence=%.3f",
                (double)confidence);
    }
    if (!s_tts_enabled) {
        return;
    }
    if (tts == NULL) {
        return;
    }
    ret = ogc_gesture_speak_text(
        tts_text, tts, audio,
        (gesture_class == GESTURE_OK_CLASS_ID) ?
        &s_tts_ok_cache : &s_tts_stop_cache);
    if (ret != IM_OK) {
        s_error = ret;
        s_state = GESTURE_STATE_ERROR;
    }
}

static void ogc_gesture_worker(void *arg)
{
    IMPIVSInterface *person_interface = NULL;
    IMPIVSInterface *hand_interface = NULL;
    ogc_gesture_audio_session_t *audio = &s_audio_session;
    tts_handle_t *tts = NULL;
    void *tts_workspace = NULL;
    error_code_t ret;

    (void)arg;
    IM_LOGI("gesture: worker started");
    memset(audio, 0, sizeof(*audio));
    s_state = GESTURE_STATE_STARTING;
    s_error = IM_OK;
    s_frames = 0U;
    s_person_count = 0U;
    s_gesture_class = -1;
    s_gesture_confidence = 0.0f;
    s_ok_confirmations = 0U;
    s_stop_confirmations = 0U;
    s_ok_events = 0U;
    s_stop_events = 0U;
    s_tts_runs = 0U;
    s_tts_enabled = true;
    s_last_trigger_ms = 0U;
    s_ok_last_seen_ms = 0U;
    s_stop_last_seen_ms = 0U;
    s_ok_latched = false;
    s_stop_latched = false;
    s_speaking = false;
    s_tnpu_ready = false;
    s_test_requested = false;
    s_test_image_requested = false;
    s_test_image_ret = IM_OK;
    s_test_image_pending = false;
    s_test_image_confirm = false;
    s_test_image_request_seq = 0U;
    s_test_image_done_seq = 0U;

    (void)arch_enable_fpu();
    (void)arch_enable_ingenic_aie_vector();
    IM_LOGI("gesture: CPU extensions enabled, initializing TNPU");
    if (tnpu_init() != 0) {
        s_error = IM_ERR_NOT_READY;
        s_state = GESTURE_STATE_ERROR;
        IM_LOGE("gesture: tnpu init failed");
        return;
    }
    s_tnpu_ready = true;
    IM_LOGI("gesture: TNPU ready, opening audio");

    ret = ogc_gesture_audio_open(audio);
    if (ret != IM_OK) {
        s_error = ret;
        s_state = GESTURE_STATE_ERROR;
        IM_LOGE("gesture: audio open failed ret=%d", (int)ret);
        return;
    }
    IM_LOGI("gesture: audio ready");

    s_state = GESTURE_STATE_LOADING_MODELS;
    IM_LOGI("gesture: loading person and hand models");
    ret = ogc_gesture_start_model(
        NULL, "personDet", NULL, 320, 3,
        &person_interface);
    if (ret == 0) {
        ret = ogc_gesture_start_model(
            NULL, "gestureDet", NULL, 160, 0,
            &hand_interface);
    }
    if (ret != 0) {
        s_error = (ret < 0) ? ret : IM_ERR_NOT_READY;
        s_state = GESTURE_STATE_ERROR;
        goto cleanup;
    }

    s_state = GESTURE_STATE_WAIT_FRAME;
    ogc_gesture_publish_overlay(
        false, NULL, false, NULL, -1, 0.0f);
    IM_LOGI("gesture: ready for UVC frames");

    while (!s_stop_requested) {
        ogc_gesture_roi_t rois[GESTURE_MAX_PERSON_ROIS];
        IVSFrame frame;
        IVSRect selected_person_box = {{0, 0}, {0, 0}};
        IVSRect selected_hand_box = {{0, 0}, {0, 0}};
        uint32_t sequence = 0U;
        int64_t timestamp_us = 0;
        bool got_frame = false;
        int person_ret;
        uint32_t person_roi_count = 0U;
        uint32_t roi_index;
        int best_class = -1;
        float best_confidence = 0.0f;

        if (s_tts_start_requested && !s_tts_started) {
            s_tts_started = true;
            s_state = GESTURE_STATE_LOADING_TTS;
            ret = ogc_gesture_tts_init(audio, &tts, &tts_workspace);
            if (ret == IM_OK) {
                s_tts_handle = tts;
                IM_LOGI("gesture: TTS ready");
                ret = ogc_gesture_tts_cache_fill(
                    &s_tts_ok_cache, s_tts_ok_text, tts, audio);
                if (ret == IM_OK) {
                    ret = ogc_gesture_tts_cache_fill(
                        &s_tts_stop_cache, s_tts_stop_text, tts, audio);
                }
                if (ret != IM_OK) {
                    IM_LOGW("gesture: fixed TTS cache unavailable ret=%d",
                            (int)ret);
                }
            } else {
                IM_LOGW("gesture: TTS unavailable ret=%d, video continues",
                        (int)ret);
                s_tts_enabled = false;
            }
            s_tts_init_done = true;
            s_state = GESTURE_STATE_WAIT_FRAME;
        }

        if (s_test_requested) {
            ogc_gesture_trigger_t test_trigger = s_test_trigger;

            s_test_requested = false;
            if (s_tts_enabled) {
                const char *text =
                    (test_trigger == OGC_GESTURE_TRIGGER_SAY) ?
                    s_test_text :
                    (test_trigger == OGC_GESTURE_TRIGGER_STOP ?
                     s_tts_stop_text : s_tts_ok_text);

                const ogc_gesture_tts_cache_t *cache =
                    (test_trigger == OGC_GESTURE_TRIGGER_SAY) ? NULL :
                    (test_trigger == OGC_GESTURE_TRIGGER_STOP ?
                     &s_tts_stop_cache : &s_tts_ok_cache);

                (void)ogc_gesture_speak_text(
                    text, tts, audio, cache);
            }
        }

        if (s_test_image_requested) {
            IVSFrame test_frame;
            ogc_gesture_roi_t test_rois[GESTURE_MAX_PERSON_ROIS];
            uint32_t test_roi_count = 0U;
            uint32_t test_bytes = 0U;
            int test_fd;
            int test_result = -1;
            uint32_t test_frame_index;

            test_fd = open(s_test_image_path, O_RDONLY);
            if (test_fd >= 0) {
                while (test_bytes < GESTURE_NV12_BYTES) {
                    ssize_t got = read(test_fd, s_work_frame + test_bytes,
                                       GESTURE_NV12_BYTES - test_bytes);

                    if (got <= 0) {
                        break;
                    }
                    test_bytes += (uint32_t)got;
                }
                (void)close(test_fd);
            }
            if (test_bytes != GESTURE_NV12_BYTES) {
                s_test_image_ret = IM_ERR_IO;
            } else {
                memset(&test_frame, 0, sizeof(test_frame));
                test_frame.sensor_index = 0;
                test_frame.width = GESTURE_WIDTH;
                test_frame.height = GESTURE_HEIGHT;
                test_frame.pixfmt = 0;
                test_frame.data = s_work_frame;
                /*
                 * Mirror the vendor ten-frame pipeline. Use the person box
                 * returned by personDet/ReID; gestureDet expects that box in
                 * its own input coordinate space.
                 */
                {
                    IVSRect test_hand_box = {{0, 0}, {0, 0}};
                    IVSRect best_hand_box = {{0, 0}, {0, 0}};
                    int test_class = -1;
                    int best_test_class = -1;
                    float best_test_confidence = 0.0f;
                    bool test_person_found = false;

                    for (test_frame_index = 0U;
                         test_frame_index < 10U; test_frame_index++) {
                        test_frame.index = (int)test_frame_index;
                        test_frame.timeStamp = sys_time_get_us();
                        test_result = ogc_gesture_run_person(
                            person_interface, &test_frame, test_rois,
                            GESTURE_MAX_PERSON_ROIS, &test_roi_count);
                        if ((test_result > 0) &&
                            (test_roi_count != 0U)) {
                            test_person_found = true;
                        }
                        if ((test_result > 0) &&
                            (test_roi_count != 0U)) {
                            if (ogc_gesture_update_roi(
                                    hand_interface, &test_rois[0]) < 0) {
                                continue;
                            }
                            test_class = ogc_gesture_run_hand(
                                hand_interface, &test_frame,
                                &test_hand_box);
                            if ((test_class >= 0) &&
                                ((best_test_class < 0) ||
                                 (s_gesture_confidence >
                                  best_test_confidence))) {
                                best_test_class = test_class;
                                best_test_confidence = s_gesture_confidence;
                                best_hand_box = test_hand_box;
                            }
                        }
                        (void)os_thread_wait_timeout(100U);
                    }
                    test_class = best_test_class;
                    if (best_test_class >= 0) {
                        s_gesture_class = best_test_class;
                        s_gesture_confidence = best_test_confidence;
                        test_hand_box = best_hand_box;
                    }

                    if (test_class >= 0) {
                        /*
                         * Exercise the production confirmation path for an
                         * offline image. The ten-image batch models the
                         * vendor tracking window, but all frames are the same
                         * still image, so report one observation instead of
                         * treating the batch as ten independent gestures.
                         */
                        ogc_gesture_publish_overlay(
                            test_person_found,
                            test_person_found ? &test_rois[0].box : NULL,
                            true, &test_hand_box,
                            test_class, s_gesture_confidence);
                        ogc_gesture_observe_hand(
                            test_class, s_gesture_confidence, tts, audio);
                        if (s_test_image_confirm) {
                            /*
                             * A still-image batch takes longer than the live
                             * 400 ms accumulation window. Feed the same
                             * observation immediately so this diagnostic can
                             * exercise confirmation and TTS deterministically.
                             */
                            ogc_gesture_observe_hand(
                                test_class, s_gesture_confidence, tts, audio);
                        }
                        s_frames++;
                        IM_LOGI("gesture: image=%s person=%lu class=%d "
                                "conf=%.3f box=%d,%d-%d,%d",
                                s_test_image_path,
                                (unsigned long)s_person_count, test_class,
                                (double)s_gesture_confidence,
                                test_hand_box.ul.x, test_hand_box.ul.y,
                                test_hand_box.br.x, test_hand_box.br.y);
                        s_test_image_ret = IM_OK;
                    } else if (test_person_found) {
                        IM_LOGW("gesture: image=%s person=%lu hand=NOT_FOUND",
                                s_test_image_path,
                                (unsigned long)s_person_count);
                        s_test_image_ret = IM_ERR_NOT_FOUND;
                    } else {
                        IM_LOGW("gesture: image=%s person ret=%d rois=%lu",
                                s_test_image_path, test_result,
                                (unsigned long)test_roi_count);
                        s_test_image_ret = IM_ERR_NOT_FOUND;
                    }
                }
            }
            s_test_image_done_seq = s_test_image_request_seq;
            s_test_image_requested = false;
            s_test_image_pending = false;
        }

        os_mutex_lock(&s_frame_mutex);
        if (s_pending_sequence != s_work_sequence) {
            uint8_t *temporary = s_pending_frame;

            s_pending_frame = s_work_frame;
            s_work_frame = temporary;
            s_work_sequence = s_pending_sequence;
            s_work_timestamp_us = s_pending_timestamp_us;
            got_frame = true;
        }
        sequence = s_work_sequence;
        timestamp_us = s_work_timestamp_us;
        os_mutex_unlock(&s_frame_mutex);

        if (!got_frame) {
            /*
             * The detector API is synchronous and can finish before the next
             * UVC frame arrives. Wait for submit_frame() to wake this task so
             * a new frame is picked up without any polling latency.
             */
            s_state = GESTURE_STATE_WAIT_FRAME;
            (void)os_thread_wait_timeout(
                (uint32_t)OS_TIMEOUT_NOT_LIMIT_MS);
            continue;
        }
        s_state = GESTURE_STATE_RUNNING;

        memset(&frame, 0, sizeof(frame));
        frame.index = (int)sequence;
        frame.sensor_index = 0;
        frame.data = s_work_frame;
        frame.width = GESTURE_WIDTH;
        frame.height = GESTURE_HEIGHT;
        frame.pixfmt = 0;
        frame.timeStamp = timestamp_us;

        person_ret = ogc_gesture_run_person(
            person_interface, &frame, rois,
            GESTURE_MAX_PERSON_ROIS, &person_roi_count);
        if (person_ret < 0) {
            s_person_count = 0U;
            s_gesture_class = -1;
            ogc_gesture_observe_hand(-1, 0.0f, tts, audio);
            ogc_gesture_publish_overlay(
                false, NULL, false, NULL, -1, 0.0f);
            if ((s_frames % 30U) == 0U) {
                IM_LOGW("gesture: person frame skipped ret=%d", person_ret);
            }
            s_frames++;
            continue;
        }
        if (person_ret == 0) {
            s_gesture_class = -1;
            ogc_gesture_observe_hand(-1, 0.0f, tts, audio);
            ogc_gesture_publish_overlay(
                false, NULL, false, NULL, -1, 0.0f);
            s_frames++;
            continue;
        }

        for (roi_index = 0U; roi_index < person_roi_count; roi_index++) {
            int hand_ret;
            IVSRect hand_box;

            ret = ogc_gesture_update_roi(
                hand_interface, &rois[roi_index]);
            if (ret < 0) {
                if ((s_frames % 30U) == 0U) {
                    IM_LOGW("gesture: ROI update skipped ret=%d", ret);
                }
                continue;
            }
            hand_ret = ogc_gesture_run_hand(
                hand_interface, &frame, &hand_box);
            if (hand_ret < 0) {
                if ((s_frames % 30U) == 0U) {
                    IM_LOGW("gesture: hand frame skipped ret=%d", hand_ret);
                }
                continue;
            }
            if ((hand_ret >= 0) &&
                ((best_class < 0) ||
                 (s_gesture_confidence > best_confidence))) {
                best_class = hand_ret;
                best_confidence = s_gesture_confidence;
                selected_hand_box = hand_box;
                selected_person_box = rois[roi_index].box;
            }
        }
        s_gesture_class = best_class;
        s_gesture_confidence = best_confidence;
        if (best_class < 0) {
            s_gesture_class = -1;
            ogc_gesture_observe_hand(-1, 0.0f, tts, audio);
            if ((s_frames % GESTURE_STATUS_LOG_INTERVAL) == 0U) {
                IM_LOGI("gesture: person=%lu class=-1 conf=0.000",
                        (unsigned long)s_person_count);
            }
            if (person_roi_count != 0U) {
                ogc_gesture_publish_overlay(
                    true, &rois[0].box, false, NULL, -1, 0.0f);
            }
            s_frames++;
            continue;
        }

        ogc_gesture_publish_overlay(
            true, &selected_person_box,
            best_class >= 0, &selected_hand_box,
            best_class, best_confidence);
        ogc_gesture_observe_hand(
            best_class, best_confidence, tts, audio);
        if ((s_frames % GESTURE_STATUS_LOG_INTERVAL) == 0U) {
            IM_LOGI("gesture: person=%lu class=%d conf=%.3f",
                    (unsigned long)s_person_count, best_class,
                    (double)best_confidence);
        }
        s_frames++;
    }

cleanup:
    IM_LOGI("gesture: worker cleanup state=%d error=%d",
            (int)s_state, (int)s_error);
    s_tts_handle = NULL;
    s_speaking = false;
    ogc_gesture_tts_cache_clear(&s_tts_ok_cache);
    ogc_gesture_tts_cache_clear(&s_tts_stop_cache);
    if (tts != NULL) {
        (void)tts_deinit(tts);
        tts_handle_destory(tts);
    }
    free(tts_workspace);
    free(audio->pcm);
    audio->pcm = NULL;
    audio->pcm_capacity = 0U;
    audio->pcm_length = 0U;
    if (audio->stream != NULL) {
        (void)audio_stream_close(audio->stream);
        audio->stream = NULL;
    }
    ogc_gesture_stop_model(&hand_interface);
    ogc_gesture_stop_model(&person_interface);
    if (s_tnpu_ready) {
        tnpu_deinit();
        s_tnpu_ready = false;
        IM_LOGI("gesture: TNPU released");
    }
    if (s_state != GESTURE_STATE_ERROR) {
        s_state = GESTURE_STATE_OFF;
    }
}

bool ogc_gesture_submit_frame(const im_vf_frame_t *frame)
{
    const im_vf_image_t *image;
    uintptr_t y_address;
    uintptr_t uv_address;
    uint32_t uv_offset;
    uint32_t submit_sequence;

    if ((frame == NULL) || !s_frame_mutex_ready || (s_thread == NULL)) {
        return false;
    }
    image = &frame->image;
    if ((frame->frame_type != IM_VF_FRAME_CAM_RAW) ||
        (image->format != IM_VF_FMT_NV12) ||
        (image->width != GESTURE_WIDTH) ||
        (image->height != GESTURE_HEIGHT) ||
        (image->stride[0] < GESTURE_WIDTH) ||
        (image->vaddr[0] == NULL) || (image->vaddr[1] == NULL) ||
        (im_vf_image_validate(image) != IM_VF_OK)) {
        return false;
    }
    y_address = (uintptr_t)image->vaddr[0];
    uv_address = (uintptr_t)image->vaddr[1];
    if (uv_address <= y_address) {
        return false;
    }
    uv_offset = (uint32_t)(uv_address - y_address);
    if ((uv_offset > image->data_size) ||
        ((image->data_size - uv_offset) <
         (((GESTURE_HEIGHT / 2U) - 1U) * image->stride[0] +
          GESTURE_WIDTH))) {
        return false;
    }

#if defined(CONFIG_SAVE_FPU_CONTEXT)
    /*
     * The detection worker consumes FPU state and runs on its own task.
     * Enable FS before taking a mutex and copying the pending frame so task
     * switches preserve a valid FPU header on every context switch.
     */
    __asm__ volatile("csrrs zero, mstatus, %0" ::
                     "r"((uintptr_t)CSR_MSTATUS_FS_DIRTY) : "memory");
#endif
    os_mutex_lock(&s_frame_mutex);
    if (image->stride[0] == GESTURE_WIDTH &&
        image->stride[1] == GESTURE_WIDTH &&
        image->data_size >= GESTURE_NV12_BYTES &&
        uv_offset == GESTURE_WIDTH * GESTURE_HEIGHT) {
        ogc_fast_copy(s_pending_frame, image->vaddr[0],
                      GESTURE_NV12_BYTES);
    } else {
        (void)im_vf_img_copy_payload(image, s_pending_frame,
                                     GESTURE_NV12_BYTES);
    }
    s_pending_timestamp_us = (int64_t)image->timestamp;
    submit_sequence = ++s_submit_sequence;
    s_pending_sequence = submit_sequence != 0U ? submit_sequence : ++s_submit_sequence;
    os_mutex_unlock(&s_frame_mutex);
    if (s_thread != NULL) {
        os_thread_wakeup(s_thread);
    }
    return true;
}

static error_code_t ogc_gesture_start_internal(bool start_tts)
{
    if (s_thread != NULL) {
        ogc_gesture_stop();
    }
    if (!s_frame_mutex_ready) {
        os_mutex_init(&s_frame_mutex);
        s_frame_mutex_ready = true;
    }

    s_tts_started = false;
    s_tts_start_requested = start_tts;
    s_tts_init_done = false;
    memset(&s_overlay, 0, sizeof(s_overlay));
    s_overlay.gesture_class = -1;
    s_pending_sequence = 0U;
    s_work_sequence = 0U;
    s_submit_sequence = 0U;
    s_pending_timestamp_us = 0;
    s_work_timestamp_us = 0;
    s_stop_requested = false;
    s_tnpu_ready = false;
    s_test_requested = false;
    s_test_image_requested = false;
    s_test_image_ret = IM_OK;
    s_test_image_pending = false;
    s_test_image_confirm = false;
    s_test_image_request_seq = 0U;
    s_test_image_done_seq = 0U;
    s_state = GESTURE_STATE_STARTING;
    s_error = IM_OK;
    s_thread = os_thread_create("gesture-app", GESTURE_THREAD_STACK,
                                ogc_gesture_worker, NULL);
    if (s_thread == NULL) {
        s_state = GESTURE_STATE_ERROR;
        s_error = IM_ERR_NO_MEMORY;
        return IM_ERR_NO_MEMORY;
    }
    return IM_OK;
}

error_code_t ogc_gesture_start(void)
{
    return ogc_gesture_start_internal(false);
}

error_code_t ogc_gesture_wait_ready(uint32_t timeout_ms)
{
    uint32_t start_ms = (uint32_t)sys_time_get_ms();

    for (;;) {
        ogc_gesture_state_t state = s_state;

        if ((state == GESTURE_STATE_WAIT_FRAME) ||
            (state == GESTURE_STATE_RUNNING) ||
            (state == GESTURE_STATE_SPEAKING)) {
            return IM_OK;
        }
        if (state == GESTURE_STATE_ERROR) {
            return (s_error != IM_OK) ? (error_code_t)s_error :
                   IM_ERR_NOT_READY;
        }
        if ((s_thread == NULL) ||
            ((uint32_t)((uint32_t)sys_time_get_ms() - start_ms) >=
             timeout_ms)) {
            return IM_ERR_NOT_READY;
        }
        (void)os_thread_wait_timeout(20U);
    }
}

error_code_t ogc_gesture_start_with_tts(void)
{
    return ogc_gesture_start_internal(true);
}

error_code_t ogc_gesture_wait_tts_ready(uint32_t timeout_ms)
{
    uint32_t start_ms = (uint32_t)sys_time_get_ms();

    for (;;) {
        if (s_tts_init_done) {
            return IM_OK;
        }
        if (s_state == GESTURE_STATE_ERROR) {
            return (s_error != IM_OK) ? (error_code_t)s_error :
                   IM_ERR_NOT_READY;
        }
        if ((s_thread == NULL) ||
            ((uint32_t)((uint32_t)sys_time_get_ms() - start_ms) >=
             timeout_ms)) {
            return IM_ERR_NOT_READY;
        }
        (void)os_thread_wait_timeout(20U);
    }
}

void ogc_gesture_stop(void)
{
    tts_handle_t *tts;

    if (s_thread == NULL) {
        s_state = GESTURE_STATE_OFF;
        return;
    }

    s_stop_requested = true;
    os_thread_wakeup(s_thread);
    tts = (tts_handle_t *)s_tts_handle;
    if ((tts != NULL) && s_speaking) {
        (void)tts_cancel(tts);
    }
    os_thread_join(s_thread, NULL);
    s_thread = NULL;
    s_state = GESTURE_STATE_OFF;
    s_pending_sequence = 0U;
    s_work_sequence = 0U;
    s_submit_sequence = 0U;
}

void ogc_gesture_poll(void)
{
    /* Gesture state is driven by the worker task and callbacks. */
}

bool ogc_gesture_request_speak(const char *text)
{
    if ((text == NULL) || (text[0] == '\0') || !s_tts_enabled ||
        (s_thread == NULL) || s_speaking ||
        (s_state == GESTURE_STATE_ERROR)) {
        return false;
    }
    (void)snprintf(s_test_text, sizeof(s_test_text), "%s", text);
    s_test_trigger = OGC_GESTURE_TRIGGER_SAY;
    s_test_requested = true;
    os_thread_wakeup(s_thread);
    return true;
}

void ogc_gesture_overlay_get(ogc_gesture_overlay_t *overlay)
{
    if (overlay == NULL) {
        return;
    }
    os_enter_critical();
    *overlay = s_overlay;
    os_exit_critical();
}

void ogc_gesture_runtime_get(ogc_gesture_runtime_t *runtime)
{
    if (runtime == NULL) {
        return;
    }
    memset(runtime, 0, sizeof(*runtime));
    os_enter_critical();
    runtime->running = s_thread != NULL;
    runtime->model_ready =
        (s_state == GESTURE_STATE_WAIT_FRAME) ||
        (s_state == GESTURE_STATE_RUNNING) ||
        (s_state == GESTURE_STATE_SPEAKING);
    runtime->speaking = s_speaking;
    runtime->tts_enabled = s_tts_enabled;
    runtime->ok_latched = s_ok_latched;
    runtime->stop_latched = s_stop_latched;
    runtime->ok_count = s_ok_events;
    runtime->stop_count = s_stop_events;
    runtime->frames = s_frames;
    runtime->person_count = s_person_count;
    runtime->ok_confirmations = s_ok_confirmations;
    runtime->stop_confirmations = s_stop_confirmations;
    runtime->tts_runs = s_tts_runs;
    runtime->error = (int)s_error;
    runtime->gesture_class = (int)s_gesture_class;
    runtime->confidence = s_gesture_confidence;
    os_exit_critical();
}

bool ogc_gesture_runtime_is_running(void)
{
    return s_thread != NULL;
}

bool ogc_gesture_audio_busy(void)
{
    return s_speaking;
}

bool ogc_gesture_get_tts_enabled(void)
{
    return s_tts_enabled;
}

void ogc_gesture_set_tts_enabled(bool enabled)
{
    s_tts_enabled = enabled;
}

bool ogc_gesture_get_overlay_enabled(void)
{
    return s_overlay_enabled;
}

void ogc_gesture_set_overlay_enabled(bool enabled)
{
    s_overlay_enabled = enabled;
}

uint32_t ogc_gesture_get_confirmations(void)
{
    return s_ok_confirmations_required;
}

bool ogc_gesture_set_confirmations(uint32_t confirmations)
{
    if ((confirmations < GESTURE_OK_CONFIRMATIONS_MIN) ||
        (confirmations > GESTURE_OK_CONFIRMATIONS_MAX)) {
        return false;
    }
    os_enter_critical();
    s_ok_confirmations_required = confirmations;
    os_exit_critical();
    return true;
}

uint32_t ogc_gesture_get_accumulate_ms(void)
{
    return s_ok_accumulate_ms;
}

bool ogc_gesture_set_accumulate_ms(uint32_t accumulate_ms)
{
    if ((accumulate_ms < GESTURE_OK_ACCUMULATE_MIN_MS) ||
        (accumulate_ms > GESTURE_OK_ACCUMULATE_MAX_MS)) {
        return false;
    }
    os_enter_critical();
    s_ok_accumulate_ms = accumulate_ms;
    os_exit_critical();
    return true;
}

uint32_t ogc_gesture_get_cooldown_ms(void)
{
    return s_ok_cooldown_ms;
}

bool ogc_gesture_set_cooldown_ms(uint32_t cooldown_ms)
{
    if (cooldown_ms > GESTURE_OK_COOLDOWN_MAX_MS) {
        return false;
    }
    os_enter_critical();
    s_ok_cooldown_ms = cooldown_ms;
    os_exit_critical();
    return true;
}

float ogc_gesture_get_min_confidence(void)
{
    return s_ok_min_confidence;
}

void ogc_gesture_set_min_confidence(float confidence)
{
    if ((confidence >= 0.30f) && (confidence <= 0.90f)) {
        s_ok_min_confidence = confidence;
    }
}

uint16_t ogc_gesture_get_voice_id(void)
{
    return s_voice_id;
}

void ogc_gesture_set_voice_id(uint16_t voice_id)
{
    s_voice_id = voice_id <= 1U ? voice_id : 0U;
}

float ogc_gesture_get_output_gain(void)
{
    return s_tts_gain;
}

void ogc_gesture_set_output_gain(float gain)
{
    if (gain < -60.0f) {
        gain = -60.0f;
    } else if (gain > 0.0f) {
        gain = 0.0f;
    }
    s_tts_gain = gain;
}

void ogc_gesture_status(char *buffer, size_t capacity)
{
    const char *state;

    if ((buffer == NULL) || (capacity == 0U)) {
        return;
    }
    switch (s_state) {
    case GESTURE_STATE_STARTING:
        state = "STARTING";
        break;
    case GESTURE_STATE_LOADING_MODELS:
        state = "LOAD MODELS";
        break;
    case GESTURE_STATE_LOADING_TTS:
        state = "LOAD TTS";
        break;
    case GESTURE_STATE_WAIT_FRAME:
        state = "WAIT VIDEO";
        break;
    case GESTURE_STATE_RUNNING:
        state = "LISTENING";
        break;
    case GESTURE_STATE_SPEAKING:
        state = "SPEAKING";
        break;
    case GESTURE_STATE_ERROR:
        state = "ERROR";
        break;
    default:
        state = "STOPPED";
        break;
    }

    if (s_state == GESTURE_STATE_ERROR) {
        (void)snprintf(buffer, capacity,
                       "GESTURE TTS\n%s ret=%d\nframes=%lu\nsays=%lu",
                       state, (int)s_error, (unsigned long)s_frames,
                       (unsigned long)s_tts_runs);
    } else if (s_gesture_class == GESTURE_OK_CLASS_ID) {
        (void)snprintf(buffer, capacity,
                       "GESTURE TTS\n%s\nOK %.2f %lu/%u\nsays=%lu",
                       state, (double)s_gesture_confidence,
                       (unsigned long)s_ok_confirmations,
                       (unsigned int)s_ok_confirmations_required,
                       (unsigned long)s_tts_runs);
    } else if (s_gesture_class == GESTURE_STOP_CLASS_ID) {
        (void)snprintf(buffer, capacity,
                       "GESTURE TTS\n%s\nSTOP %.2f %lu/%u\nsays=%lu",
                       state, (double)s_gesture_confidence,
                       (unsigned long)s_stop_confirmations,
                       (unsigned int)s_ok_confirmations_required,
                       (unsigned long)s_tts_runs);
    } else {
        (void)snprintf(buffer, capacity,
                       "GESTURE TTS\n%s\nperson=%lu class=%ld\n"
                       "cmd: gesture test",
                       state, (unsigned long)s_person_count,
                       (long)s_gesture_class);
    }
}

bool ogc_gesture_request_test(ogc_gesture_trigger_t trigger)
{
    if ((s_state != GESTURE_STATE_ERROR) &&
        ((trigger == OGC_GESTURE_TRIGGER_OK) ||
         (trigger == OGC_GESTURE_TRIGGER_STOP) ||
         (trigger == OGC_GESTURE_TRIGGER_SAY))) {
        s_test_trigger = trigger;
        s_test_requested = true;
        if (s_thread != NULL) {
            os_thread_wakeup(s_thread);
        }
        return true;
    }
    return false;
}

static error_code_t ogc_gesture_test_image_request(const char *path,
                                                   bool confirm)
{
    if ((path == NULL) || (s_thread == NULL) ||
        s_test_image_pending || (s_state == GESTURE_STATE_ERROR)) {
        return IM_ERR_NOT_READY;
    }
    if (path[0] == '\0') {
        path = GESTURE_DEFAULT_OK_IMAGE;
    }
    (void)snprintf(s_test_image_path, sizeof(s_test_image_path),
                   "%s", path);
    s_test_image_ret = IM_ERR_BUSY;
    s_test_image_request_seq++;
    if (s_test_image_request_seq == 0U) {
        s_test_image_request_seq = 1U;
    }
    s_test_image_pending = true;
    s_test_image_requested = true;
    s_test_image_confirm = confirm;
    os_thread_wakeup(s_thread);
    while ((s_test_image_done_seq != s_test_image_request_seq) &&
           (s_thread != NULL) &&
           !s_stop_requested) {
        (void)os_thread_wait_timeout(20U);
    }
    if ((s_test_image_done_seq != s_test_image_request_seq) &&
        s_stop_requested) {
        return IM_ERR_NOT_READY;
    }
    return s_test_image_ret;
}

error_code_t ogc_gesture_test_image(const char *path)
{
    return ogc_gesture_test_image_request(path, false);
}

error_code_t ogc_gesture_test_image_confirm(const char *path)
{
    return ogc_gesture_test_image_request(path, true);
}

bool ogc_gesture_test_image_ready(void)
{
    ogc_gesture_state_t state = s_state;

    return (s_thread != NULL) &&
           ((state == GESTURE_STATE_WAIT_FRAME) ||
            (state == GESTURE_STATE_RUNNING) ||
            (state == GESTURE_STATE_SPEAKING));
}

#else

error_code_t ogc_gesture_start(void)
{
    return IM_ERR_UNSUPPORTED;
}

error_code_t ogc_gesture_start_with_tts(void)
{
    return IM_ERR_UNSUPPORTED;
}

error_code_t ogc_gesture_wait_ready(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return IM_ERR_UNSUPPORTED;
}

error_code_t ogc_gesture_wait_tts_ready(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return IM_ERR_UNSUPPORTED;
}

void ogc_gesture_stop(void)
{
}

void ogc_gesture_poll(void)
{
    /* Gesture state is driven by the worker task and callbacks. */
}

bool ogc_gesture_request_speak(const char *text)
{
    (void)text;
    return false;
}

void ogc_gesture_status(char *buffer, size_t capacity)
{
    if ((buffer != NULL) && (capacity != 0U)) {
        (void)snprintf(buffer, capacity,
                       "GESTURE TTS\nNOT BUILD ENABLED\n");
    }
}

bool ogc_gesture_request_test(ogc_gesture_trigger_t trigger)
{
    (void)trigger;
    return false;
}

error_code_t ogc_gesture_test_image(const char *path)
{
    (void)path;
    return IM_ERR_UNSUPPORTED;
}

error_code_t ogc_gesture_test_image_confirm(const char *path)
{
    (void)path;
    return IM_ERR_UNSUPPORTED;
}

bool ogc_gesture_test_image_ready(void)
{
    return false;
}

bool ogc_gesture_submit_frame(const im_vf_frame_t *frame)
{
    (void)frame;
    return false;
}

void ogc_gesture_overlay_get(ogc_gesture_overlay_t *overlay)
{
    if (overlay != NULL) {
        memset(overlay, 0, sizeof(*overlay));
        overlay->gesture_class = -1;
    }
}

void ogc_gesture_runtime_get(ogc_gesture_runtime_t *runtime)
{
    if (runtime != NULL) {
        memset(runtime, 0, sizeof(*runtime));
    }
}

bool ogc_gesture_runtime_is_running(void)
{
    return false;
}

bool ogc_gesture_audio_busy(void)
{
    return false;
}

bool ogc_gesture_get_tts_enabled(void)
{
    return false;
}

void ogc_gesture_set_tts_enabled(bool enabled)
{
    (void)enabled;
}

bool ogc_gesture_get_overlay_enabled(void)
{
    return false;
}

void ogc_gesture_set_overlay_enabled(bool enabled)
{
    (void)enabled;
}

uint32_t ogc_gesture_get_confirmations(void)
{
    return 0U;
}

bool ogc_gesture_set_confirmations(uint32_t confirmations)
{
    (void)confirmations;
    return false;
}

uint32_t ogc_gesture_get_accumulate_ms(void)
{
    return 0U;
}

bool ogc_gesture_set_accumulate_ms(uint32_t accumulate_ms)
{
    (void)accumulate_ms;
    return false;
}

uint32_t ogc_gesture_get_cooldown_ms(void)
{
    return 0U;
}

bool ogc_gesture_set_cooldown_ms(uint32_t cooldown_ms)
{
    (void)cooldown_ms;
    return false;
}

float ogc_gesture_get_min_confidence(void)
{
    return 0.0f;
}

void ogc_gesture_set_min_confidence(float confidence)
{
    (void)confidence;
}

uint16_t ogc_gesture_get_voice_id(void)
{
    return 0U;
}

void ogc_gesture_set_voice_id(uint16_t voice_id)
{
    (void)voice_id;
}

float ogc_gesture_get_output_gain(void)
{
    return 0.0f;
}

void ogc_gesture_set_output_gain(float gain)
{
    (void)gain;
}

#endif
