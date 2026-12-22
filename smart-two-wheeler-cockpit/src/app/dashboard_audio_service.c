/**
 * @file dashboard_audio_service.c
 * @brief Asynchronous product audio routing for the G32S105 dashboard.
 *
 * Splash and turn sounds are loaded once from /fs into PSRAM. Playback uses
 * one shared IMAF Player and persistent live streams, keeping storage access and
 * task creation out of the 350 ms turn cadence.
 */
#include "dashboard_audio_service.h"

#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "dashboard_link.h"
#include "dashboard_data_paths.h"
#include "dfs_posix.h"
#include "im_af_player.h"
#include "im_cache.h"
#include "im_log.h"
#include "im_time.h"
#include "os.h"
#include "os/mutex.h"
#include "os/semaphore.h"
#include "os/thread.h"

#define AUDIO_SERVICE_STACK_BYTES    (16U * 1024U)
#define AUDIO_RATE_HZ                48000U
#define AUDIO_CHANNELS               1U
#define AUDIO_MAX_MIX_INPUTS         4U
#define AUDIO_WAKE_MS                10U
/*
 * The PWMA ring carries ten periods of startup/steady headroom above the
 * device layer's 200 ms prefill watermark. This absorbs Bluetooth SDIO and
 * display work without increasing the mixer period or startup latency.
 */
#define AUDIO_OUTPUT_BUFFER_MS       400U
#define AUDIO_OUTPUT_PERIOD_MS       20U
#define AUDIO_STREAM_BUFFER_MS       250U
#define AUDIO_MIX_PERIOD_FRAMES \
    (AUDIO_RATE_HZ * AUDIO_OUTPUT_PERIOD_MS / 1000U)
#define AUDIO_STREAM_CHUNK_MS        40U
#define AUDIO_STREAM_CHUNK_BYTES \
    (AUDIO_RATE_HZ * AUDIO_STREAM_CHUNK_MS / 1000U * (uint32_t)sizeof(int16_t))
#define AUDIO_TURN_BLINK_MS          350U
#define AUDIO_TURN_TAIL_MS           250U
#define AUDIO_PLAYER_RETRY_MS        1000U
#define AUDIO_RESOURCE_RETRY_MS      500U
#define AUDIO_TURN_REL_PATH \
    "/turn_signal_soft_tick.pcm"
#define AUDIO_SPLASH_REL_PATH \
    "/ingenic_red_splash_audio.pcm"
#define AUDIO_TURN_BYTES             (7200U * sizeof(int16_t))
#define AUDIO_SPLASH_BYTES           (134400U * sizeof(int16_t))

typedef struct {
    mutex_t lock;
    semaphore_t wake;
    thread_ptr_t thread;
    bool lock_ready;
    bool wake_ready;
    bool started;
    bool running;
    bool active;
    bool player_ready;
    bool player_requested;

    int16_t *turn_pcm;
    int16_t *splash_pcm;
    uint32_t turn_pcm_bytes;
    uint32_t splash_pcm_bytes;
    bool resources_loaded;
    bool resource_failure_logged;
    uint64_t next_resource_retry_us;

    bool splash_requested;
    bool splash_started;
    bool splash_finished;
    bool splash_eos_sent;
    bool splash_drained;
    bool splash_failed;
    im_af_player_handle_t splash_stream;
    uint32_t splash_position;

    bool turn_left;
    bool turn_right;
    bool turn_active;
    bool turn_tick_pending;
    bool turn_drain_pending;
    bool turn_failed;
    uint64_t turn_drain_until_us;
    im_af_player_handle_t turn_stream;
    uint32_t turn_position;
    uint32_t turn_last_bucket;
    uint32_t turn_generation;

    uint32_t turn_tick_count;
    uint32_t turn_tick_complete_count;
    uint32_t splash_start_count;
    uint32_t splash_complete_count;
    uint32_t error_count;
    int32_t last_error;
    uint64_t next_player_retry_us;
} audio_service_t;

static audio_service_t s_audio;

static dashboard_audio_state_t service_state_locked(void)
{
    if (!s_audio.running) {
        return DASHBOARD_AUDIO_STATE_STOPPED;
    }
    if (s_audio.player_ready) {
        return DASHBOARD_AUDIO_STATE_READY;
    }
    return s_audio.error_count == 0U ? DASHBOARD_AUDIO_STATE_STARTING :
                                      DASHBOARD_AUDIO_STATE_ERROR;
}

static void note_error_locked(int32_t error)
{
    s_audio.error_count++;
    s_audio.last_error = error;
}

static void wake_service(void)
{
    if (s_audio.wake_ready) {
        os_semaphore_post(&s_audio.wake);
    }
}

static void player_event(im_af_player_handle_t handle,
                         im_af_player_event_t event,
                         void *user_data)
{
    audio_service_t *audio = user_data;

    if (audio == NULL) {
        return;
    }
    os_mutex_lock(&audio->lock);
    if (handle == audio->turn_stream &&
        event == IM_AF_PLAYER_EVENT_COMPLETE) {
        audio->turn_tick_complete_count++;
    }
    if (handle == audio->splash_stream &&
        event == IM_AF_PLAYER_EVENT_COMPLETE) {
        audio->splash_complete_count++;
        audio->splash_drained = true;
    }
    if (event == IM_AF_PLAYER_EVENT_ERROR) {
        if (handle == audio->splash_stream) {
            audio->splash_failed = true;
        }
        if (handle == audio->turn_stream) {
            audio->turn_failed = true;
        }
        note_error_locked(IM_ERR_IO);
    }
    os_mutex_unlock(&audio->lock);
    os_semaphore_post(&audio->wake);
    if (event == IM_AF_PLAYER_EVENT_ERROR) {
        IM_LOGW("Audio: player error handle=%lu",
                (unsigned long)handle);
    }
}

static int read_exact_file(const char *path, uint8_t *buffer, uint32_t bytes)
{
    uint32_t offset = 0U;
    const int fd = open(path, O_RDONLY);

    if (fd < 0) {
        return IM_ERR_NOT_FOUND;
    }
    while (offset < bytes) {
        const int got = read(fd, buffer + offset, bytes - offset);

        if (got <= 0) {
            (void)close(fd);
            return IM_ERR_IO;
        }
        offset += (uint32_t)got;
    }
    {
        uint8_t extra = 0U;
        const int got = read(fd, &extra, 1U);

        (void)close(fd);
        if (got != 0) {
            return IM_ERR_INVALID_PARAM;
        }
    }
    return IM_OK;
}

static int load_resource(const char *mount_path,
                         const char *relative_path,
                         uint32_t expected_bytes,
                         int16_t **pcm_out,
                         uint32_t *bytes_out)
{
    char path[DFS_PATH_MAX];
    int16_t *pcm;
    int ret;

    if (pcm_out == NULL || bytes_out == NULL) {
        return IM_ERR_INVALID_PARAM;
    }
    *pcm_out = NULL;
    *bytes_out = 0U;
    if (snprintf(path, sizeof(path), "%s%s", mount_path,
                 relative_path) >= (int)sizeof(path)) {
        return IM_ERR_INVALID_PARAM;
    }
    pcm = sys_cache_aligned_malloc(expected_bytes);
    if (pcm == NULL) {
        return IM_ERR_NO_MEMORY;
    }
    ret = read_exact_file(path, (uint8_t *)pcm, expected_bytes);
    if (ret != IM_OK) {
        sys_cache_free(pcm);
        return ret;
    }
    *pcm_out = pcm;
    *bytes_out = expected_bytes;
    return IM_OK;
}

static void resources_release(void)
{
    if (s_audio.turn_pcm != NULL) {
        sys_cache_free(s_audio.turn_pcm);
        s_audio.turn_pcm = NULL;
    }
    if (s_audio.splash_pcm != NULL) {
        sys_cache_free(s_audio.splash_pcm);
        s_audio.splash_pcm = NULL;
    }
    s_audio.turn_pcm_bytes = 0U;
    s_audio.splash_pcm_bytes = 0U;
    s_audio.resources_loaded = false;
}

static void try_load_resources(uint64_t now_us)
{
    char mount_path[DFS_PATH_MAX];
    int16_t *turn_pcm = NULL;
    int16_t *splash_pcm = NULL;
    uint32_t turn_bytes = 0U;
    uint32_t splash_bytes = 0U;
    int ret;

    os_mutex_lock(&s_audio.lock);
    if (s_audio.resources_loaded || now_us < s_audio.next_resource_retry_us) {
        os_mutex_unlock(&s_audio.lock);
        return;
    }
    os_mutex_unlock(&s_audio.lock);

    if (!dashboard_fs_build_path(mount_path, sizeof(mount_path), "RAS/media/audio")) {
        ret = IM_ERR_NOT_READY;
        goto retry;
    }
    ret = load_resource(mount_path, AUDIO_TURN_REL_PATH, AUDIO_TURN_BYTES,
                        &turn_pcm, &turn_bytes);
    if (ret != IM_OK) {
        goto retry;
    }
    ret = load_resource(mount_path, AUDIO_SPLASH_REL_PATH, AUDIO_SPLASH_BYTES,
                        &splash_pcm, &splash_bytes);
    if (ret != IM_OK) {
        sys_cache_free(turn_pcm);
        goto retry;
    }

    os_mutex_lock(&s_audio.lock);
    s_audio.turn_pcm = turn_pcm;
    s_audio.splash_pcm = splash_pcm;
    s_audio.turn_pcm_bytes = turn_bytes;
    s_audio.splash_pcm_bytes = splash_bytes;
    s_audio.resources_loaded = true;
    os_mutex_unlock(&s_audio.lock);
    IM_LOGI("Audio: /fs resources loaded tick=%u splash=%u bytes",
            (unsigned)turn_bytes, (unsigned)splash_bytes);
    return;

retry:
    if (ret != IM_ERR_NOT_READY) {
        bool log_once;

        os_mutex_lock(&s_audio.lock);
        note_error_locked(ret);
        log_once = !s_audio.resource_failure_logged;
        s_audio.resource_failure_logged = true;
        os_mutex_unlock(&s_audio.lock);
        if (log_once) {
            IM_LOGW("Audio: /fs resource load failed ret=%d", ret);
        }
    }
    os_mutex_lock(&s_audio.lock);
    s_audio.next_resource_retry_us = now_us +
        ((uint64_t)AUDIO_RESOURCE_RETRY_MS * 1000ULL);
    os_mutex_unlock(&s_audio.lock);
}

static int init_player(void)
{
    im_af_player_cfg_t cfg;
    int ret = im_af_player_cfg_default(&cfg);

    if (ret != IM_AF_OK) {
        return ret;
    }
    cfg.output_format.sample_rate_hz = AUDIO_RATE_HZ;
    cfg.output_format.channels = AUDIO_CHANNELS;
    cfg.output_format.bits_per_sample = 16U;
    cfg.output_format.sample_format = IM_AF_SAMPLE_S16LE;
    cfg.output_buffer_time_ms = AUDIO_OUTPUT_BUFFER_MS;
    cfg.output_period_time_ms = AUDIO_OUTPUT_PERIOD_MS;
    cfg.stream_buffer_ms = AUDIO_STREAM_BUFFER_MS;
    /*
     * The dashboard has only PWMA, and always opens the software mixer. Do
     * not feed the unused AIC reference path; the old true default coupled
     * the mixer to a second stream and its keepalive lifecycle unnecessarily.
     */
    cfg.use_aic_path = false;
    cfg.enable_fmt_conv = true;
    cfg.mix.enable_mix = true;
    cfg.mix.max_mix_inputs = AUDIO_MAX_MIX_INPUTS;
    cfg.mix.mix_period_frames = AUDIO_MIX_PERIOD_FRAMES;
    ret = im_af_player_init(&cfg);
    if (ret == IM_AF_OK) {
        ret = im_af_player_set_volume(80U);
    }
    return ret;
}

static int open_owned_stream(const char *name,
                             im_af_player_handle_t *handle_out)
{
    im_af_player_task_cfg_t task;
    im_af_player_stream_cfg_t stream;
    int ret;

    if (handle_out == NULL) {
        return IM_ERR_INVALID_PARAM;
    }
    *handle_out = IM_AF_PLAYER_INVALID_HANDLE;

    ret = im_af_player_task_cfg_set_default(&task);
    if (ret != IM_AF_OK) {
        return ret;
    }
    task.name = name;
    task.pri = IM_AF_PLAYER_PRI_HIGH;
    task.event_cb = player_event;
    task.user_data = &s_audio;
    task.auto_start = true;
    /* A live cue stream ends only through explicit close. */
    task.auto_close = false;
    task.mix.enable_mix = true;
    task.mix.gain_q8_8 = 256U;
    task.mix.duckable = false;
    task.mix.duck_background = true;
    task.mix.duck_attenuation_db = 12U;
    task.mix.duck_attack_ms = 20U;
    task.mix.duck_release_ms = 200U;

    ret = im_af_player_stream_cfg_set_default(&stream);
    if (ret != IM_AF_OK) {
        return ret;
    }
    stream.pcm_input_format.sample_rate_hz = AUDIO_RATE_HZ;
    stream.pcm_input_format.channels = AUDIO_CHANNELS;
    stream.pcm_input_format.bits_per_sample = 16U;
    stream.pcm_input_format.sample_format = IM_AF_SAMPLE_S16LE;
    stream.start_threshold_ms = AUDIO_STREAM_CHUNK_MS;
    stream.resume_threshold_ms = AUDIO_STREAM_CHUNK_MS;
    stream.overflow_policy = IM_AF_PLAYER_OVERFLOW_DROP_NEW;
    stream.underflow_policy = IM_AF_PLAYER_UNDERFLOW_SILENCE;
    return im_af_player_open_stream(&stream, &task, handle_out);
}

static int queue_pcm(im_af_player_handle_t handle,
                     const int16_t *samples,
                     uint32_t *position,
                     uint32_t total_bytes)
{
    if (handle == IM_AF_PLAYER_INVALID_HANDLE || samples == NULL ||
        position == NULL || total_bytes == 0U) {
        return IM_ERR_INVALID_PARAM;
    }
    while (*position < total_bytes) {
        const uint32_t remaining = total_bytes - *position;
        const uint32_t bytes = remaining < AUDIO_STREAM_CHUNK_BYTES ?
            remaining : AUDIO_STREAM_CHUNK_BYTES;
        const int ret = im_af_player_write(
            handle, (const uint8_t *)samples + *position, bytes, 0U);

        if (ret == (int)bytes) {
            *position += bytes;
            continue;
        }
        if (ret == IM_AF_ERR_NOT_READY || ret == IM_AF_ERR_OVERFLOW ||
            ret == IM_AF_ERR_TIMEOUT) {
            return IM_OK;
        }
        if (ret == IM_AF_ERR_NOT_FOUND || ret == IM_AF_ERR_BAD_STATE) {
            return IM_ERR_NOT_FOUND;
        }
        return ret < 0 ? ret : IM_ERR_IO;
    }
    return IM_OK;
}

static void start_splash_stream(void)
{
    im_af_player_handle_t handle = IM_AF_PLAYER_INVALID_HANDLE;
    int ret = open_owned_stream("splash_audio", &handle);

    os_mutex_lock(&s_audio.lock);
    if (ret == IM_AF_OK && s_audio.splash_requested &&
        !s_audio.splash_started) {
        s_audio.splash_stream = handle;
        s_audio.splash_position = 0U;
        s_audio.splash_eos_sent = false;
        s_audio.splash_drained = false;
        s_audio.splash_failed = false;
        s_audio.splash_requested = false;
        s_audio.splash_started = true;
        s_audio.splash_start_count++;
        os_mutex_unlock(&s_audio.lock);
        IM_LOGI("Audio: splash stream start handle=%lu",
                (unsigned long)handle);
        return;
    }
    if (ret != IM_AF_OK) {
        note_error_locked(ret);
    }
    s_audio.splash_requested = false;
    os_mutex_unlock(&s_audio.lock);
    if (ret == IM_AF_OK) {
        (void)im_af_player_close(handle);
    }
}

static void start_turn_stream(void)
{
    im_af_player_handle_t handle = IM_AF_PLAYER_INVALID_HANDLE;
    uint32_t generation;
    int ret;

    os_mutex_lock(&s_audio.lock);
    generation = s_audio.turn_generation;
    os_mutex_unlock(&s_audio.lock);

    ret = open_owned_stream("turn_tick", &handle);
    os_mutex_lock(&s_audio.lock);
    if (ret == IM_AF_OK && s_audio.turn_active &&
        generation == s_audio.turn_generation &&
        s_audio.turn_stream == IM_AF_PLAYER_INVALID_HANDLE) {
        s_audio.turn_stream = handle;
        s_audio.turn_position = 0U;
        s_audio.turn_tick_pending = true;
        s_audio.turn_drain_pending = false;
        s_audio.turn_failed = false;
        os_mutex_unlock(&s_audio.lock);
        IM_LOGI("Audio: turn stream start handle=%lu",
                (unsigned long)handle);
        return;
    }
    if (ret != IM_AF_OK) {
        note_error_locked(ret);
    }
    os_mutex_unlock(&s_audio.lock);
    if (ret == IM_AF_OK) {
        (void)im_af_player_close(handle);
    }
}

static void apply_turn_sample(const dashboard_link_telemetry_t *sample)
{
    const bool left =
        (sample->status_flags & DASHBOARD_STATUS_TURN_LEFT) != 0U;
    const bool right =
        (sample->status_flags & DASHBOARD_STATUS_TURN_RIGHT) != 0U;
    const bool active =
        (left || right) &&
        ((sample->status_flags & DASHBOARD_STATUS_CHRISTMAS_MODE) == 0U);
    const uint32_t bucket =
        sample->turn_phase_ms / AUDIO_TURN_BLINK_MS;
    bool trigger;

    os_mutex_lock(&s_audio.lock);
    if (!s_audio.active) {
        /* A dark display must not consume turn phases or queue cue audio. */
        s_audio.turn_generation++;
        s_audio.turn_tick_pending = false;
        s_audio.turn_drain_pending = false;
        s_audio.turn_failed = false;
        s_audio.turn_active = false;
        s_audio.turn_left = false;
        s_audio.turn_right = false;
        s_audio.turn_last_bucket = UINT32_MAX;
        os_mutex_unlock(&s_audio.lock);
        return;
    }
    /* A newly active turn reuses its still-draining persistent stream. */
    if (active && !s_audio.turn_active && s_audio.turn_drain_pending &&
        s_audio.turn_stream != IM_AF_PLAYER_INVALID_HANDLE &&
        !s_audio.turn_tick_pending) {
        s_audio.turn_drain_pending = false;
    }
    trigger = active &&
        (!s_audio.turn_active ||
         left != s_audio.turn_left ||
         right != s_audio.turn_right ||
         bucket != s_audio.turn_last_bucket);
    if (trigger) {
        s_audio.turn_tick_pending = true;
        s_audio.turn_drain_pending = false;
        s_audio.turn_position = 0U;
        s_audio.turn_tick_count++;
    }
    if (active != s_audio.turn_active ||
        left != s_audio.turn_left || right != s_audio.turn_right) {
        s_audio.turn_generation++;
    }
    if (!active && s_audio.turn_active) {
        s_audio.turn_tick_pending = false;
        s_audio.turn_drain_pending = true;
        s_audio.turn_drain_until_us =
            sys_time_get_us() + ((uint64_t)AUDIO_TURN_TAIL_MS * 1000ULL);
    }
    s_audio.turn_left = left;
    s_audio.turn_right = right;
    s_audio.turn_active = active;
    s_audio.turn_last_bucket = active ? bucket : UINT32_MAX;
    os_mutex_unlock(&s_audio.lock);

    if (trigger) {
        IM_LOGD("Audio: tick phase=%ums",
                (unsigned)sample->turn_phase_ms);
    }
}

static void fill_splash(void)
{
    im_af_player_handle_t handle;
    im_af_player_handle_t close_handle = IM_AF_PLAYER_INVALID_HANDLE;
    uint32_t position;
    bool eos_sent;
    const int16_t *samples;
    uint32_t total_bytes;
    int ret;

    os_mutex_lock(&s_audio.lock);
    handle = s_audio.splash_stream;
    position = s_audio.splash_position;
    eos_sent = s_audio.splash_eos_sent;
    samples = s_audio.splash_pcm;
    total_bytes = s_audio.splash_pcm_bytes;
    os_mutex_unlock(&s_audio.lock);
    if (handle == IM_AF_PLAYER_INVALID_HANDLE || samples == NULL ||
        total_bytes == 0U) {
        return;
    }

    ret = queue_pcm(handle, samples, &position, total_bytes);
    if (ret == IM_OK && !eos_sent && position == total_bytes) {
        ret = im_af_player_set_eos(handle);
        if (ret == IM_AF_OK) {
            eos_sent = true;
        }
    }
    os_mutex_lock(&s_audio.lock);
    if (s_audio.splash_stream == handle) {
        s_audio.splash_position = position;
        s_audio.splash_eos_sent = eos_sent;
        if (ret == IM_AF_ERR_NOT_FOUND || ret == IM_AF_ERR_BAD_STATE) {
            close_handle = handle;
            s_audio.splash_stream = IM_AF_PLAYER_INVALID_HANDLE;
        } else if (ret != IM_AF_OK) {
            close_handle = handle;
            s_audio.splash_stream = IM_AF_PLAYER_INVALID_HANDLE;
            note_error_locked(ret);
        }
    }
    os_mutex_unlock(&s_audio.lock);
    if (close_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_close(close_handle);
    }
}

static void reap_finished_streams(void)
{
    im_af_player_handle_t splash_handle = IM_AF_PLAYER_INVALID_HANDLE;
    im_af_player_handle_t turn_handle = IM_AF_PLAYER_INVALID_HANDLE;

    os_mutex_lock(&s_audio.lock);
    if (s_audio.splash_stream != IM_AF_PLAYER_INVALID_HANDLE &&
        (s_audio.splash_failed ||
         (s_audio.splash_drained &&
          s_audio.splash_position == s_audio.splash_pcm_bytes))) {
        splash_handle = s_audio.splash_stream;
        s_audio.splash_stream = IM_AF_PLAYER_INVALID_HANDLE;
        s_audio.splash_finished = true;
    }
    if (s_audio.turn_stream != IM_AF_PLAYER_INVALID_HANDLE &&
        (s_audio.turn_failed ||
         (s_audio.turn_drain_pending &&
          sys_time_get_us() >= s_audio.turn_drain_until_us))) {
        turn_handle = s_audio.turn_stream;
        s_audio.turn_stream = IM_AF_PLAYER_INVALID_HANDLE;
        s_audio.turn_drain_pending = false;
        s_audio.turn_failed = false;
    }
    os_mutex_unlock(&s_audio.lock);

    if (splash_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_close(splash_handle);
        IM_LOGI("Audio: splash stream closed after EOS");
    }
    if (turn_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_close(turn_handle);
        IM_LOGI("Audio: turn stream stopped");
    }
}

static void fill_turn(void)
{
    im_af_player_handle_t handle;
    im_af_player_handle_t close_handle = IM_AF_PLAYER_INVALID_HANDLE;
    uint32_t position;
    bool pending;
    const int16_t *samples;
    uint32_t total_bytes;
    int ret;

    os_mutex_lock(&s_audio.lock);
    handle = s_audio.turn_stream;
    position = s_audio.turn_position;
    pending = s_audio.turn_tick_pending;
    samples = s_audio.turn_pcm;
    total_bytes = s_audio.turn_pcm_bytes;
    os_mutex_unlock(&s_audio.lock);
    if (handle == IM_AF_PLAYER_INVALID_HANDLE || !pending ||
        samples == NULL || total_bytes == 0U) {
        return;
    }

    ret = queue_pcm(handle, samples, &position, total_bytes);
    os_mutex_lock(&s_audio.lock);
    if (s_audio.turn_stream == handle) {
        s_audio.turn_position = position;
        if (position == total_bytes) {
            s_audio.turn_tick_pending = false;
        }
        if (ret == IM_AF_ERR_NOT_FOUND || ret == IM_AF_ERR_BAD_STATE) {
            close_handle = handle;
            s_audio.turn_stream = IM_AF_PLAYER_INVALID_HANDLE;
        } else if (ret != IM_AF_OK) {
            close_handle = handle;
            s_audio.turn_stream = IM_AF_PLAYER_INVALID_HANDLE;
            note_error_locked(ret);
        }
    }
    os_mutex_unlock(&s_audio.lock);
    if (close_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_close(close_handle);
    }
}

static void service_thread(void *argument)
{
    (void)argument;
    for (;;) {
        bool running;
        bool resources_loaded;
        bool player_ready;
        bool splash_requested;
        bool turn_active;
        bool turn_stream_missing;
        bool retry_player;
        bool active;
        dashboard_link_telemetry_t sample;
        const uint64_t now_us = sys_time_get_us();

        os_mutex_lock(&s_audio.lock);
        running = s_audio.running;
        resources_loaded = s_audio.resources_loaded;
        player_ready = s_audio.player_ready;
        splash_requested = s_audio.splash_requested;
        turn_active = s_audio.turn_active;
        active = s_audio.active;
        retry_player = now_us >= s_audio.next_player_retry_us;
        os_mutex_unlock(&s_audio.lock);
        if (!running) {
            break;
        }

        if (!resources_loaded) {
            try_load_resources(now_us);
        }
        if (dashboard_link_v1_latest(&sample)) {
            apply_turn_sample(&sample);
        } else {
            const dashboard_link_telemetry_t inactive = {
                .status_flags = 0U,
                .turn_phase_ms = DASHBOARD_TURN_PHASE_IDLE,
            };
            apply_turn_sample(&inactive);
        }

        os_mutex_lock(&s_audio.lock);
        resources_loaded = s_audio.resources_loaded;
        splash_requested = s_audio.splash_requested;
        turn_active = s_audio.turn_active;
        active = s_audio.active;
        os_mutex_unlock(&s_audio.lock);

        if (!player_ready && retry_player &&
            active &&
            (s_audio.player_requested || splash_requested || turn_active)) {
            const int ret = init_player();

            os_mutex_lock(&s_audio.lock);
            if (ret == IM_AF_OK) {
                s_audio.player_ready = true;
                IM_LOGI("Audio: shared IMAF player ready %u Hz %u ch mix=%u",
                        (unsigned)AUDIO_RATE_HZ, (unsigned)AUDIO_CHANNELS,
                        (unsigned)AUDIO_MAX_MIX_INPUTS);
            } else {
                note_error_locked(ret);
                s_audio.next_player_retry_us = now_us +
                    ((uint64_t)AUDIO_PLAYER_RETRY_MS * 1000ULL);
            }
            os_mutex_unlock(&s_audio.lock);
        }

        os_mutex_lock(&s_audio.lock);
        resources_loaded = s_audio.resources_loaded;
        player_ready = s_audio.player_ready;
        splash_requested = s_audio.splash_requested;
        turn_active = s_audio.turn_active;
        turn_stream_missing =
            s_audio.turn_stream == IM_AF_PLAYER_INVALID_HANDLE;
        active = s_audio.active;
        os_mutex_unlock(&s_audio.lock);

        if (active && resources_loaded && player_ready &&
            splash_requested) {
            start_splash_stream();
        }
        if (active && resources_loaded && player_ready && turn_active &&
            turn_stream_missing) {
            start_turn_stream();
        }
        if (active && player_ready) {
            fill_splash();
            fill_turn();
        }
        /*
         * Retire a completed cue even while OFF. Before this guard, an EOS
         * completion landing just after audio was disabled left the old
         * stream handle installed until the next wake; start_splash_stream()
         * then could not install the new handle, so only the first splash
         * after boot had sound.
         */
        if (player_ready) {
            reap_finished_streams();
        }
        (void)os_semaphore_wait_timeout(&s_audio.wake, AUDIO_WAKE_MS);
    }
    os_thread_delete(NULL);
}

error_code_t dashboard_audio_service_start(void)
{
    os_enter_critical();
    if (s_audio.started) {
        os_exit_critical();
        return IM_OK;
    }
    os_exit_critical();

    memset(&s_audio, 0, sizeof(s_audio));
    s_audio.splash_stream = IM_AF_PLAYER_INVALID_HANDLE;
    s_audio.turn_stream = IM_AF_PLAYER_INVALID_HANDLE;
    s_audio.turn_last_bucket = UINT32_MAX;
    s_audio.player_ready = false;
    os_mutex_init(&s_audio.lock);
    s_audio.lock_ready = true;
    if (os_semaphore_init(&s_audio.wake, 0U) != 0) {
        os_mutex_uninit(&s_audio.lock);
        s_audio.lock_ready = false;
        return IM_ERR_NO_MEMORY;
    }
    s_audio.wake_ready = true;
    s_audio.running = true;
    s_audio.active = true;
    s_audio.thread = os_thread_create("dashboard-audio",
                                      AUDIO_SERVICE_STACK_BYTES,
                                      service_thread, NULL);
    if (s_audio.thread == NULL) {
        s_audio.running = false;
        os_semaphore_uninit(&s_audio.wake);
        s_audio.wake_ready = false;
        os_mutex_uninit(&s_audio.lock);
        s_audio.lock_ready = false;
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(s_audio.thread, OS_priority_low);
    s_audio.started = true;
    IM_LOGI("Audio: service started asynchronously");
    return IM_OK;
}

void dashboard_audio_service_preload_resources(void)
{
    if (!s_audio.lock_ready) {
        return;
    }

    wake_service();
}

error_code_t dashboard_audio_service_set_active(bool active)
{
    im_af_player_handle_t splash_handle;
    im_af_player_handle_t turn_handle;
    bool changed;
    bool player_ready;

    if (!s_audio.lock_ready) {
        return IM_ERR_NOT_READY;
    }

    os_mutex_lock(&s_audio.lock);
    changed = (active != s_audio.active);
    player_ready = s_audio.player_ready;
    s_audio.active = active;
    /* Audio hardware stays initialized; mute and detach live streams. */
    if (!active) {
        s_audio.splash_requested = false;
        s_audio.turn_left = false;
        s_audio.turn_right = false;
        s_audio.turn_active = false;
        s_audio.turn_tick_pending = false;
        s_audio.turn_drain_pending = false;
        s_audio.turn_generation++;
        splash_handle = s_audio.splash_stream;
        turn_handle = s_audio.turn_stream;
        s_audio.splash_stream = IM_AF_PLAYER_INVALID_HANDLE;
        s_audio.turn_stream = IM_AF_PLAYER_INVALID_HANDLE;
    } else {
        s_audio.splash_requested = false;
        s_audio.splash_started = false;
        s_audio.splash_finished = false;
        s_audio.splash_eos_sent = false;
        s_audio.splash_drained = false;
        s_audio.splash_failed = false;
        s_audio.splash_position = 0U;
        splash_handle = IM_AF_PLAYER_INVALID_HANDLE;
        turn_handle = IM_AF_PLAYER_INVALID_HANDLE;
    }
    os_mutex_unlock(&s_audio.lock);

    if (player_ready) {
        (void)im_af_player_set_mute(!active);
    }
    if (splash_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_stop(splash_handle);
        (void)im_af_player_close(splash_handle);
    }
    if (turn_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_stop(turn_handle);
        (void)im_af_player_close(turn_handle);
    }
    if (changed) {
        IM_LOGI("Audio: %s", active ? "resumed" : "paused");
    }
    wake_service();
    return IM_OK;
}

void dashboard_audio_service_splash_request(void)
{
    if (!s_audio.lock_ready) {
        return;
    }
    os_mutex_lock(&s_audio.lock);
    if (s_audio.active && !s_audio.splash_started &&
        !s_audio.splash_requested) {
        s_audio.splash_requested = true;
        s_audio.next_player_retry_us = 0U;
        IM_LOGI("Audio: splash sound requested");
    }
    os_mutex_unlock(&s_audio.lock);
    wake_service();
}

bool dashboard_audio_service_player_ready(void)
{
    bool ready;

    if (!s_audio.lock_ready) {
        return false;
    }
    os_mutex_lock(&s_audio.lock);
    ready = s_audio.player_ready;
    os_mutex_unlock(&s_audio.lock);
    return ready;
}

error_code_t dashboard_audio_service_request_player(void)
{
    if (!s_audio.lock_ready) {
        return IM_ERR_NOT_READY;
    }
    os_mutex_lock(&s_audio.lock);
    if (s_audio.active) {
        s_audio.player_requested = true;
        s_audio.next_player_retry_us = 0U;
    }
    os_mutex_unlock(&s_audio.lock);
    wake_service();
    return IM_OK;
}

void dashboard_audio_service_get_status(dashboard_audio_status_t *status)
{
    if (status == NULL) {
        return;
    }
    if (!s_audio.lock_ready) {
        memset(status, 0, sizeof(*status));
        status->state = DASHBOARD_AUDIO_STATE_STOPPED;
        return;
    }
    os_mutex_lock(&s_audio.lock);
    status->state = service_state_locked();
    status->turn_left = s_audio.turn_left;
    status->turn_right = s_audio.turn_right;
    status->turn_tick_active = s_audio.turn_tick_pending;
    status->splash_played =
        s_audio.splash_started || s_audio.splash_finished;
    status->splash_active =
        s_audio.splash_stream != IM_AF_PLAYER_INVALID_HANDLE;
    status->turn_start_count = s_audio.turn_tick_count;
    status->turn_complete_count = s_audio.turn_tick_complete_count;
    status->splash_start_count = s_audio.splash_start_count;
    status->splash_complete_count = s_audio.splash_complete_count;
    status->error_count = s_audio.error_count;
    status->last_error = s_audio.last_error;
    os_mutex_unlock(&s_audio.lock);
}

void dashboard_audio_service_deinit(void)
{
    im_af_player_handle_t splash_handle;
    im_af_player_handle_t turn_handle;
    int close_ret = IM_OK;
    int player_ret = IM_OK;

    if (!s_audio.lock_ready) {
        return;
    }
    os_mutex_lock(&s_audio.lock);
    s_audio.running = false;
    os_mutex_unlock(&s_audio.lock);
    wake_service();
    if (s_audio.thread != NULL) {
        (void)os_thread_join(s_audio.thread, NULL);
        s_audio.thread = NULL;
    }

    os_mutex_lock(&s_audio.lock);
    turn_handle = s_audio.turn_stream;
    splash_handle = s_audio.splash_stream;
    s_audio.turn_stream = IM_AF_PLAYER_INVALID_HANDLE;
    s_audio.splash_stream = IM_AF_PLAYER_INVALID_HANDLE;
    os_mutex_unlock(&s_audio.lock);

    if (turn_handle != IM_AF_PLAYER_INVALID_HANDLE) {
        close_ret = im_af_player_close(turn_handle);
    }
    if ((close_ret == IM_OK) &&
        (splash_handle != IM_AF_PLAYER_INVALID_HANDLE)) {
        close_ret = im_af_player_close(splash_handle);
    }
    if (s_audio.player_ready) {
        player_ret = im_af_player_deinit();
    }
    if ((close_ret != IM_OK) || (player_ret != IM_OK)) {
        IM_LOGE("Audio: deinit retained context close=%d player=%d",
                close_ret, player_ret);
        return;
    }
    resources_release();
    os_semaphore_uninit(&s_audio.wake);
    os_mutex_uninit(&s_audio.lock);
    memset(&s_audio, 0, sizeof(s_audio));
}
