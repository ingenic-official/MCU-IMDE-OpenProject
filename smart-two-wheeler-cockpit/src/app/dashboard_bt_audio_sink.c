/**
 * @file dashboard_bt_audio_sink.c
 * @brief A2DP Sink PCM port sharing dashboard_audio_service's IMAF Player.
 *
 * The Bluetooth host calls this port on its own task. It copies decoded PCM
 * into a bounded handoff queue and returns immediately. A dedicated worker
 * performs any waiting Player writes, keeping HCI/L2CAP processing independent
 * from audio-consumer stalls.
 */
#include "dashboard_bt_audio_sink.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "dashboard_audio_service.h"
#include "im_af_player.h"
#include "im_bt_audio_sink.h"
#include "im_log.h"
#include "im_time.h"
#include "lib/ring_buffer.h"
#include "os/mutex.h"
#include "os/semaphore.h"
#include "os/thread.h"

#define BT_SINK_HANDOFF_MS 1000U
#define BT_SINK_START_THRESHOLD_MS 120U
#define BT_SINK_RESUME_THRESHOLD_MS 80U
#define BT_SINK_WORKER_CHUNK_FRAMES 960U
#define BT_SINK_WORKER_STACK_BYTES (8U * 1024U)
#define BT_SINK_WORKER_IDLE_MS 20U
#define BT_SINK_WRITE_TIMEOUT_MS 80U
#define BT_SINK_WRITE_RETRY_DELAY_MS 2U

typedef struct {
    im_af_player_handle_t handle;
    uint32_t sample_rate_hz;
    uint8_t channels;
    uint8_t volume_0_127;
    bool open;
    bool retire_pending;
    bool retire_closing;
    uint64_t retire_deadline_us;
    uint32_t packets;
    uint32_t pcm_frames;
    uint32_t dropped_frames;
    uint32_t ring_full;
    uint32_t errors;
    struct ring_buffer_writer handoff_writer;
    struct ring_buffer_reader handoff_reader;
    uint8_t *handoff_memory;
    uint32_t handoff_capacity;
    semaphore_t worker_wake;
    thread_ptr_t worker_thread;
    bool worker_wake_ready;
    bool worker_run;
    bool worker_started;
    bool force_retire;
    bool reopen_pending;
    uint32_t queued_frames;
    uint32_t written_frames;
    uint32_t handoff_dropped_frames;
    uint32_t handoff_ok;
    uint32_t handoff_busy;
    uint32_t write_waits;
} bt_sink_t;

static bt_sink_t s_sink = {
    .handle = IM_AF_PLAYER_INVALID_HANDLE,
    .volume_0_127 = 127U,
};
static DEFINE_MUTEX(s_sink_lock);

static uint32_t sink_frame_bytes_locked(void)
{
    return (uint32_t)s_sink.channels * (uint32_t)sizeof(int16_t);
}

static uint32_t sink_ring_bytes_locked(void)
{
    return ring_buffer_used_size(&s_sink.handoff_reader);
}

static uint32_t sink_ring_free_bytes_locked(void)
{
    return s_sink.handoff_capacity - sink_ring_bytes_locked();
}

static uint32_t sink_ring_copy_peek_locked(void *dst, uint32_t bytes)
{
    const struct ring_buffer_writer *writer = &s_sink.handoff_writer;
    const uint32_t used = sink_ring_bytes_locked();
    const uint32_t read_index =
        (writer->index + writer->buffer_size - used) % writer->buffer_size;
    uint8_t *out = (uint8_t *)dst;
    uint8_t *memory = (uint8_t *)writer->mem;
    uint32_t count;
    uint32_t first;

    if ((writer->mem == NULL) || (writer->buffer_size == 0U) ||
        (dst == NULL) || (bytes == 0U) || (used == 0U)) {
        return 0U;
    }
    count = (bytes > used) ? used : bytes;
    first = (uint32_t)writer->buffer_size - read_index;
    if (count <= first) {
        memcpy(out, memory + read_index, count);
    } else {
        memcpy(out, memory + read_index, first);
        memcpy(out + first, memory, count - first);
    }
    return count;
}

static void sink_handoff_discard_locked(void)
{
    if (s_sink.handoff_memory != NULL) {
        ring_buffer_writer_init(&s_sink.handoff_writer,
                                s_sink.handoff_memory,
                                s_sink.handoff_capacity);
        ring_buffer_reader_init(&s_sink.handoff_reader,
                                &s_sink.handoff_writer);
    }
    s_sink.queued_frames = 0U;
}

static void sink_worker_wake(void)
{
    if (s_sink.worker_wake_ready) {
        os_semaphore_post(&s_sink.worker_wake);
    }
}

static bool sink_write_retryable(int ret)
{
    return ret == IM_AF_ERR_NOT_READY ||
           ret == IM_AF_ERR_OVERFLOW ||
           ret == IM_AF_ERR_TIMEOUT;
}

static void sink_worker(void *argument)
{
    int16_t chunk[BT_SINK_WORKER_CHUNK_FRAMES *
                  IM_BT_AUDIO_SINK_MAX_CHANNELS];

    (void)argument;
    for (;;) {
        im_af_player_handle_t handle;
        uint32_t channels;
        uint32_t frame_bytes;
        uint32_t available;
        uint32_t frames;
        uint32_t bytes;
        uint32_t copied;
        int ret;

        os_mutex_lock(&s_sink_lock);
        if (!s_sink.worker_run) {
            os_mutex_unlock(&s_sink_lock);
            break;
        }
        handle = s_sink.handle;
        channels = s_sink.channels;
        frame_bytes = sink_frame_bytes_locked();
        available = s_sink.handoff_memory == NULL ? 0U :
            sink_ring_bytes_locked();
        if (!s_sink.open || handle == IM_AF_PLAYER_INVALID_HANDLE ||
            channels == 0U || available < frame_bytes ||
            s_sink.retire_pending || s_sink.retire_closing) {
            if (available != 0U &&
                (!s_sink.open || handle == IM_AF_PLAYER_INVALID_HANDLE ||
                 channels == 0U)) {
                sink_handoff_discard_locked();
            }
            os_mutex_unlock(&s_sink_lock);
            (void)os_semaphore_wait_timeout(&s_sink.worker_wake,
                                            BT_SINK_WORKER_IDLE_MS);
            continue;
        }
        frames = available / frame_bytes;
        if (frames > BT_SINK_WORKER_CHUNK_FRAMES) {
            frames = BT_SINK_WORKER_CHUNK_FRAMES;
        }
        bytes = frames * frame_bytes;
        /*
         * Peek first so a retryable Player write failure preserves the exact
         * PCM block. The handoff reader advances only after a full write.
         */
        copied = sink_ring_copy_peek_locked(chunk, bytes);
        if (copied != bytes) {
            sink_handoff_discard_locked();
            os_mutex_unlock(&s_sink_lock);
            continue;
        }
        os_mutex_unlock(&s_sink_lock);

        /*
         * This wait belongs to the dedicated audio worker. A Player lock or
         * PWMA consumer stall can no longer block the Bluetooth Host task or
         * delay its L2CAP/HCI event processing.
         */
        ret = IM_AF_ERR_NOT_READY;
        {
            const uint64_t deadline_us = sys_time_get_us() +
                ((uint64_t)BT_SINK_WRITE_TIMEOUT_MS * 1000ULL);

            do {
                const uint64_t now = sys_time_get_us();
                uint32_t remaining_ms;

                if (now >= deadline_us) {
                    ret = IM_AF_ERR_TIMEOUT;
                    break;
                }
                remaining_ms = (uint32_t)((deadline_us - now + 999ULL) /
                                          1000ULL);
                ret = im_af_player_write(handle, chunk, bytes, remaining_ms);
                if (ret == (int)bytes || !sink_write_retryable(ret)) {
                    break;
                }
                os_mutex_lock(&s_sink_lock);
                s_sink.write_waits++;
                os_mutex_unlock(&s_sink_lock);
                os_msleep(BT_SINK_WRITE_RETRY_DELAY_MS);
            } while (1);
        }
        os_mutex_lock(&s_sink_lock);
        if (ret == (int)bytes) {
            s_sink.queued_frames -= frames;
            (void)ring_buffer_add_reader(&s_sink.handoff_reader, bytes);
            s_sink.packets++;
            s_sink.pcm_frames += frames;
            s_sink.written_frames += frames;
        } else if (sink_write_retryable(ret)) {
            /*
             * Bounded retries preserve short backpressure, while a persistent
             * producer/consumer clock mismatch must not retain forever and
             * deadlock the mixed stream.
             */
            s_sink.dropped_frames += frames;
            s_sink.ring_full++;
            s_sink.handoff_dropped_frames += frames;
            if (s_sink.queued_frames >= frames) {
                s_sink.queued_frames -= frames;
            } else {
                s_sink.queued_frames = 0U;
            }
            (void)ring_buffer_add_reader(&s_sink.handoff_reader, bytes);
        } else {
            s_sink.errors++;
            s_sink.handoff_dropped_frames += frames;
            if (s_sink.queued_frames >= frames) {
                s_sink.queued_frames -= frames;
            } else {
                s_sink.queued_frames = 0U;
            }
            (void)ring_buffer_add_reader(&s_sink.handoff_reader, bytes);
            if (ret == IM_AF_ERR_NOT_FOUND || ret == IM_AF_ERR_BAD_STATE) {
                if (s_sink.handle == handle) {
                    /*
                     * Preserve the failed handle until the product BT worker
                     * closes it. Clearing it here made reopen_pending
                     * unreachable and permanently froze playback after one
                     * transient player-state fault.
                     */
                    s_sink.retire_pending = true;
                    s_sink.force_retire = true;
                    s_sink.reopen_pending = s_sink.open;
                    s_sink.retire_deadline_us = sys_time_get_us();
                }
            }
        }
        os_mutex_unlock(&s_sink_lock);
    }
    os_thread_delete(NULL);
}

static error_code_t sink_worker_start_locked(void)
{
    if (s_sink.worker_started) {
        s_sink.worker_run = true;
        return IM_OK;
    }
    s_sink.worker_run = true;
    if (os_semaphore_init(&s_sink.worker_wake, 0U) != 0) {
        s_sink.worker_run = false;
        return IM_ERR_NO_MEMORY;
    }
    s_sink.worker_wake_ready = true;
    s_sink.worker_thread = os_thread_create("bt-pcm-handoff",
                                            BT_SINK_WORKER_STACK_BYTES,
                                            sink_worker, NULL);
    if (s_sink.worker_thread == NULL) {
        s_sink.worker_run = false;
        s_sink.worker_wake_ready = false;
        os_semaphore_uninit(&s_sink.worker_wake);
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(s_sink.worker_thread, OS_priority_high);
    s_sink.worker_started = true;
    return IM_OK;
}

static error_code_t sink_map_error(int af_ret)
{
    switch (af_ret) {
    case IM_AF_OK:
        return IM_OK;
    case IM_AF_ERR_INVALID_PARAM:
        return IM_ERR_INVALID_PARAM;
    case IM_AF_ERR_NO_RESOURCE:
        return IM_ERR_NO_MEMORY;
    case IM_AF_ERR_NOT_FOUND:
        return IM_ERR_NOT_FOUND;
    case IM_AF_ERR_NOT_READY:
        return IM_ERR_NOT_READY;
    case IM_AF_ERR_TIMEOUT:
        return IM_ERR_TIMEOUT;
    case IM_AF_ERR_BUSY:
    case IM_AF_ERR_OVERFLOW:
        return IM_ERR_BUSY;
    case IM_AF_ERR_UNSUPPORTED:
    case IM_AF_ERR_FORMAT:
        return IM_ERR_UNSUPPORTED;
    case IM_AF_ERR_BAD_STATE:
        return IM_ERR_INVALID_STATE;
    case IM_AF_ERR_UNDERFLOW:
        return IM_ERR_NOT_READY;
    default:
        return IM_ERR_IO;
    }
}

static error_code_t sink_open_stream_locked(void)
{
    im_af_player_task_cfg_t task;
    im_af_player_stream_cfg_t stream;
    im_af_player_handle_t handle = IM_AF_PLAYER_INVALID_HANDLE;
    int ret;

    if (!dashboard_audio_service_player_ready()) {
        (void)dashboard_audio_service_request_player();
        return IM_ERR_NOT_READY;
    }
    ret = im_af_player_task_cfg_set_default(&task);
    if (ret != IM_AF_OK) {
        return sink_map_error(ret);
    }
    task.name = "bt_a2dp_sink";
    task.pri = IM_AF_PLAYER_PRI_LOW;
    task.auto_start = true;
    task.auto_close = false;
    task.mix.enable_mix = true;
    task.mix.gain_q8_8 = s_sink.volume_0_127 * 256U / 127U;
    task.mix.duckable = true;
    task.mix.duck_background = false;
    task.mix.duck_attenuation_db = 12U;
    task.mix.duck_attack_ms = 20U;
    task.mix.duck_release_ms = 300U;

    ret = im_af_player_stream_cfg_set_default(&stream);
    if (ret != IM_AF_OK) {
        return sink_map_error(ret);
    }
    stream.pcm_input_format.sample_rate_hz = s_sink.sample_rate_hz;
    stream.pcm_input_format.channels = s_sink.channels;
    stream.pcm_input_format.bits_per_sample = 16U;
    stream.pcm_input_format.sample_format = IM_AF_SAMPLE_S16LE;
    /*
     * The one-second handoff absorbs the asynchronous Player retirement when
     * a phone resumes immediately after pause. Keep Player startup short so
     * the extra capacity does not become first-packet latency.
     */
    stream.start_threshold_ms = BT_SINK_START_THRESHOLD_MS;
    stream.resume_threshold_ms = BT_SINK_RESUME_THRESHOLD_MS;
    /*
     * A2DP media arrives in bursts while the phone and PWMA use independent
     * clocks. Keep a deeper jitter window, retain queued samples through a
     * short gap instead of inserting silence per mixer period, and evict stale
     * audio if the peer clock eventually overruns the bounded queue.
     */
    stream.overflow_policy = IM_AF_PLAYER_OVERFLOW_DROP_OLD;
    stream.underflow_policy = IM_AF_PLAYER_UNDERFLOW_WAIT;

    ret = im_af_player_open_stream(&stream, &task, &handle);
    if (ret != IM_AF_OK) {
        return sink_map_error(ret);
    }
    s_sink.handle = handle;
    return IM_OK;
}

static error_code_t sink_open(uint32_t sample_rate_hz, uint8_t channels)
{
    error_code_t ret = IM_OK;
    uint8_t *new_handoff = NULL;

    if (sample_rate_hz == 0U || channels == 0U ||
        channels > IM_BT_AUDIO_SINK_MAX_CHANNELS) {
        return IM_ERR_INVALID_PARAM;
    }
    os_mutex_lock(&s_sink_lock);
    if (s_sink.handoff_memory == NULL ||
        sample_rate_hz != s_sink.sample_rate_hz ||
        s_sink.channels != channels) {
        const uint32_t capacity =
            sample_rate_hz * BT_SINK_HANDOFF_MS / 1000U *
            channels * (uint32_t)sizeof(int16_t);

        new_handoff = calloc(1U, capacity);
        if (new_handoff == NULL) {
            os_mutex_unlock(&s_sink_lock);
            return IM_ERR_NO_MEMORY;
        }
        free(s_sink.handoff_memory);
        s_sink.handoff_memory = new_handoff;
        s_sink.handoff_capacity = capacity;
        ring_buffer_writer_init(&s_sink.handoff_writer,
                                s_sink.handoff_memory,
                                s_sink.handoff_capacity);
        ring_buffer_reader_init(&s_sink.handoff_reader,
                                &s_sink.handoff_writer);
        s_sink.queued_frames = 0U;
    }
    sink_handoff_discard_locked();
    ret = sink_worker_start_locked();
    if (ret != IM_OK) {
        os_mutex_unlock(&s_sink_lock);
        return ret;
    }
    s_sink.sample_rate_hz = sample_rate_hz;
    s_sink.channels = channels;
    s_sink.open = true;
    /*
     * A2DP open runs on the BT Host task. Never wait for a Player worker here:
     * queue the previous live stream for retirement and let the product BT
     * worker close it before the next media write creates a fresh stream.
     */
    if (s_sink.handle != IM_AF_PLAYER_INVALID_HANDLE) {
        s_sink.retire_pending = true;
        s_sink.force_retire = true;
        s_sink.reopen_pending = true;
        s_sink.retire_deadline_us = sys_time_get_us();
    }
    if (s_sink.handle == IM_AF_PLAYER_INVALID_HANDLE &&
        !s_sink.retire_closing) {
        ret = sink_open_stream_locked();
        if (ret == IM_OK) {
            s_sink.retire_pending = false;
            s_sink.force_retire = false;
            s_sink.reopen_pending = false;
        }
    } else if (s_sink.retire_pending || s_sink.retire_closing) {
        ret = IM_ERR_NOT_READY;
    }
    os_mutex_unlock(&s_sink_lock);
    if (ret == IM_OK) {
        IM_LOGI("BT audio: sink open %lu Hz %u ch handoff=%lu B",
                (unsigned long)sample_rate_hz, (unsigned)channels,
                (unsigned long)s_sink.handoff_capacity);
    }
    return ret;
}

static error_code_t sink_write(const int16_t *pcm, uint32_t frames,
                               uint32_t timeout_ms)
{
    uint32_t bytes;
    uint32_t free_bytes;

    (void)timeout_ms;
    if (pcm == NULL || frames == 0U ||
        frames > IM_BT_AUDIO_SINK_MAX_FRAMES) {
        return IM_ERR_INVALID_PARAM;
    }
    os_mutex_lock(&s_sink_lock);
    if (!s_sink.open) {
        os_mutex_unlock(&s_sink_lock);
        return IM_ERR_NOT_READY;
    }
    if (s_sink.handle == IM_AF_PLAYER_INVALID_HANDLE ||
        s_sink.retire_closing) {
        s_sink.dropped_frames += frames;
        s_sink.handoff_busy++;
        os_mutex_unlock(&s_sink_lock);
        return IM_ERR_BUSY;
    }
    bytes = frames * s_sink.channels * (uint32_t)sizeof(pcm[0]);
    free_bytes = sink_ring_free_bytes_locked();
    if (free_bytes < bytes) {
        s_sink.dropped_frames += frames;
        s_sink.handoff_busy++;
        os_mutex_unlock(&s_sink_lock);
        return IM_ERR_BUSY;
    }
    ring_buffer_write(&s_sink.handoff_writer, pcm, bytes);
    s_sink.queued_frames += frames;
    s_sink.handoff_ok++;
    os_mutex_unlock(&s_sink_lock);
    sink_worker_wake();
    return IM_OK;
}

static error_code_t sink_stop(void)
{
    os_mutex_lock(&s_sink_lock);
    sink_handoff_discard_locked();
    if (s_sink.handle != IM_AF_PLAYER_INVALID_HANDLE) {
        s_sink.retire_pending = true;
        s_sink.force_retire = true;
        s_sink.reopen_pending = false;
        s_sink.retire_deadline_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_sink_lock);
    return IM_OK;
}

static error_code_t sink_close(void)
{
    error_code_t ret = IM_OK;

    /*
     * A2DP close is called by the BTstack Host task. Player close may wait
     * for the Player worker, so only detach and request retirement here.
     * dashboard_bt_media_service's worker performs the blocking close.
     */
    os_mutex_lock(&s_sink_lock);
    s_sink.open = false;
    sink_handoff_discard_locked();
    if (s_sink.handle != IM_AF_PLAYER_INVALID_HANDLE) {
        s_sink.retire_pending = true;
        s_sink.force_retire = true;
        s_sink.reopen_pending = false;
        s_sink.retire_deadline_us = sys_time_get_us();
    }
    os_mutex_unlock(&s_sink_lock);
    return ret;
}

void dashboard_bt_audio_sink_service_retire(bool immediate)
{
    im_af_player_handle_t handle = IM_AF_PLAYER_INVALID_HANDLE;
    bool reopen_now = false;
    uint64_t now_us = sys_time_get_us();

    os_mutex_lock(&s_sink_lock);
    if (s_sink.retire_pending && s_sink.handle != IM_AF_PLAYER_INVALID_HANDLE &&
        (immediate || now_us >= s_sink.retire_deadline_us)) {
        handle = s_sink.handle;
        s_sink.handle = IM_AF_PLAYER_INVALID_HANDLE;
        s_sink.retire_pending = false;
        s_sink.force_retire = false;
        s_sink.retire_closing = true;
    }
    os_mutex_unlock(&s_sink_lock);

    if (handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_close(handle);
        os_mutex_lock(&s_sink_lock);
        s_sink.retire_closing = false;
        if (s_sink.reopen_pending && s_sink.open) {
            s_sink.reopen_pending = false;
            reopen_now = true;
        }
        os_mutex_unlock(&s_sink_lock);
    } else {
        os_mutex_lock(&s_sink_lock);
        if (s_sink.handle == IM_AF_PLAYER_INVALID_HANDLE &&
            s_sink.reopen_pending && s_sink.open &&
            !s_sink.retire_closing) {
            s_sink.reopen_pending = false;
            reopen_now = true;
        }
        os_mutex_unlock(&s_sink_lock);
    }
    if (reopen_now) {
        const error_code_t ret = sink_open_stream_locked();

        os_mutex_lock(&s_sink_lock);
        if (ret != IM_OK && s_sink.open &&
            s_sink.handle == IM_AF_PLAYER_INVALID_HANDLE) {
            s_sink.reopen_pending = true;
            s_sink.retire_deadline_us = sys_time_get_us() +
                ((uint64_t)BT_SINK_WORKER_IDLE_MS * 1000ULL);
        } else {
            s_sink.reopen_pending = false;
        }
        os_mutex_unlock(&s_sink_lock);
    }
}

static error_code_t sink_set_volume(uint8_t volume_0_127)
{
    error_code_t ret = IM_OK;

    os_mutex_lock(&s_sink_lock);
    s_sink.volume_0_127 = volume_0_127 > 127U ? 127U : volume_0_127;
    if (s_sink.handle != IM_AF_PLAYER_INVALID_HANDLE) {
        /*
         * Use IMAF's fixed-point mixer gain instead of scaling every sample
         * on the Bluetooth host task. The global IMAF output volume remains
         * the product-wide 80% setting; this per-stream gain applies only the
         * relative AVRCP attenuation.
         */
        uint32_t mix_volume = s_sink.volume_0_127 * 100U / 127U;
        ret = sink_map_error(im_af_player_set_mix_volume(s_sink.handle,
                                                         mix_volume));
    }
    os_mutex_unlock(&s_sink_lock);
    return ret;
}

static im_bt_audio_sink_state_t sink_get_state(void)
{
    im_bt_audio_sink_state_t state;

    os_mutex_lock(&s_sink_lock);
    if (!s_sink.open) {
        state = IM_BT_AUDIO_SINK_CLOSED;
    } else if (s_sink.handle == IM_AF_PLAYER_INVALID_HANDLE) {
        state = IM_BT_AUDIO_SINK_OPEN;
    } else {
        state = IM_BT_AUDIO_SINK_RUNNING;
    }
    os_mutex_unlock(&s_sink_lock);
    return state;
}

static const im_bt_audio_sink_ops_t s_dashboard_bt_sink_ops = {
    .open = sink_open,
    .write = sink_write,
    .stop = sink_stop,
    .close = sink_close,
    .volume_set = sink_set_volume,
    .state_get = sink_get_state,
};

error_code_t dashboard_bt_audio_sink_register(void)
{
    return im_bt_audio_sink_register_ops(&s_dashboard_bt_sink_ops);
}

__attribute__((noinline))
bool im_bt_skw6621_audio_idle_on_host(void)
{
    bool retiring;

    os_mutex_lock(&s_sink_lock);
    retiring = s_sink.retire_pending || s_sink.retire_closing;
    os_mutex_unlock(&s_sink_lock);
    return !retiring;
}

void dashboard_bt_audio_sink_deinit(void)
{
    im_af_player_handle_t handle;

    os_mutex_lock(&s_sink_lock);
    handle = s_sink.handle;
    s_sink.handle = IM_AF_PLAYER_INVALID_HANDLE;
    s_sink.open = false;
    sink_handoff_discard_locked();
    s_sink.retire_pending = false;
    s_sink.retire_closing = false;
    s_sink.force_retire = false;
    s_sink.reopen_pending = false;
    s_sink.worker_run = false;
    os_mutex_unlock(&s_sink_lock);
    sink_worker_wake();
    if (s_sink.worker_thread != NULL) {
        (void)os_thread_join(s_sink.worker_thread, NULL);
        s_sink.worker_thread = NULL;
    }
    if (s_sink.worker_wake_ready) {
        os_semaphore_uninit(&s_sink.worker_wake);
        s_sink.worker_wake_ready = false;
    }
    s_sink.worker_started = false;
    free(s_sink.handoff_memory);
    s_sink.handoff_memory = NULL;
    s_sink.handoff_capacity = 0U;
    if (handle != IM_AF_PLAYER_INVALID_HANDLE) {
        (void)im_af_player_close(handle);
    }
}

void dashboard_bt_audio_sink_get_counters(uint32_t *packets,
                                          uint32_t *dropped_frames,
                                          uint32_t *errors)
{
    os_mutex_lock(&s_sink_lock);
    if (packets != NULL) {
        *packets = s_sink.packets;
    }
    if (dropped_frames != NULL) {
        *dropped_frames = s_sink.dropped_frames;
    }
    if (errors != NULL) {
        *errors = s_sink.errors;
    }
    os_mutex_unlock(&s_sink_lock);
}

uint32_t dashboard_bt_audio_sink_pcm_frames_get(void)
{
    uint32_t frames;

    os_mutex_lock(&s_sink_lock);
    frames = s_sink.pcm_frames;
    os_mutex_unlock(&s_sink_lock);
    return frames;
}

uint32_t dashboard_bt_audio_sink_packets_get(void)
{
    uint32_t packets;

    os_mutex_lock(&s_sink_lock);
    packets = s_sink.packets;
    os_mutex_unlock(&s_sink_lock);
    return packets;
}

uint32_t dashboard_bt_audio_sink_ring_full_get(void)
{
    uint32_t ring_full;

    os_mutex_lock(&s_sink_lock);
    ring_full = s_sink.ring_full;
    os_mutex_unlock(&s_sink_lock);
    return ring_full;
}

void dashboard_bt_audio_sink_handoff_get(uint32_t *queued_frames,
                                          uint32_t *written_frames,
                                          uint32_t *dropped_frames,
                                          uint32_t *accepted_blocks,
                                          uint32_t *busy_blocks,
                                          uint32_t *write_waits)
{
    os_mutex_lock(&s_sink_lock);
    if (queued_frames != NULL) {
        *queued_frames = s_sink.queued_frames;
    }
    if (written_frames != NULL) {
        *written_frames = s_sink.written_frames;
    }
    if (dropped_frames != NULL) {
        *dropped_frames = s_sink.handoff_dropped_frames;
    }
    if (accepted_blocks != NULL) {
        *accepted_blocks = s_sink.handoff_ok;
    }
    if (busy_blocks != NULL) {
        *busy_blocks = s_sink.handoff_busy;
    }
    if (write_waits != NULL) {
        *write_waits = s_sink.write_waits;
    }
    os_mutex_unlock(&s_sink_lock);
}
