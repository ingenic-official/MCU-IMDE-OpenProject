#include "im_time.h"
#include <os.h>
#include <stdlib.h>
#include <string.h>
#include "im_af_player_common.h"
#include "im_af_player_mix.h"
#include "im_af_volume.h"
#include "im_log.h"

#define IM_AF_PLAYER_MIX_STACK_SIZE 8192u
#define IM_AF_PLAYER_MIX_WAIT_MS 10u
#define IM_AF_PLAYER_MIX_WRITE_RETRY_COUNT 2u
#define IM_AF_PLAYER_MIX_SILENT_TAIL_MS 100u
/*
 * After a scheduler stall, catch up the resulting PCM deficit in bounded
 * bursts. Bounding the debt keeps a long stall from turning into an
 * unbounded, zero-delay producer loop, while still refilling the PWMA ring.
 */
#define IM_AF_PLAYER_MIX_MAX_CATCHUP_PERIODS 10u

/*
 * Wait to an absolute deadline with tick sleeps only. A wake can be up to one
 * tick early or late; render-period pacing keeps the absolute schedule and
 * catches up any small oversleep over the following periods. Avoid a
 * sub-millisecond busy-wait in this realtime task.
 */
static void im_af_player_mix_wait_until(uint64_t deadline_us)
{
    uint64_t now_us = sys_time_get_us();

    while (now_us < deadline_us) {
        uint64_t remain_us = deadline_us - now_us;

        os_msleep((uint32_t)((remain_us + 999u) / 1000u));
        now_us = sys_time_get_us();
    }
}

typedef struct im_af_player_mix_context {
    im_af_pcm_format_t format;
    im_af_player_context_t *player;
    bool mix_stop_requested;
    bool mix_worker_exited;
    bool hw_volume_enabled;
    bool hw_mute_enabled;
    bool output_controls_valid;
    uint32_t applied_hw_volume;
    bool applied_muted;
    struct mutex mix_io_lock;
    im_af_player_backend_t *mix_backend;
    bool mix_backend_started;
    uint64_t silence_tail_until_us;
} im_af_player_mix_context_t;

/*
 * The mix output worker polls the shared volume/mute every period so that
 * changes made through im_af_player_set_volume() reach the shared backend.
 * Only push them when they actually changed: re-writing an unchanged PWMA
 * volume also re-triggers AUDIO_UPDATE, which audibly ticks at the period
 * rate while the stream runs. A freshly opened backend must be told once even
 * when the values are unchanged.
 */
static void im_af_player_mix_apply_output_controls(im_af_player_context_t *context,
                                                   im_af_player_backend_t *backend,
                                                   bool force)
{
    im_af_player_mix_context_t *mix;
    uint32_t volume;
    uint32_t hardware_volume;
    bool muted;
    bool settled;
    int volume_ret;
    int mute_ret;

    if (context == NULL || backend == NULL) {
        return;
    }
    os_mutex_lock(&context->lock);
    volume = context->output_volume;
    muted = context->output_muted;
    hardware_volume = volume > 100u ? 100u : volume;
    mix = (im_af_player_mix_context_t *)context->mix_context;
    if (!force && mix != NULL && mix->output_controls_valid &&
        mix->applied_hw_volume == hardware_volume &&
        mix->applied_muted == muted) {
        os_mutex_unlock(&context->lock);
        return;
    }
    volume_ret = im_af_player_backend_set_volume(backend, hardware_volume);
    mute_ret = im_af_player_backend_set_mute(backend, muted);
    if (mix != NULL) {
        if (volume_ret == IM_AF_OK) {
            mix->hw_volume_enabled = volume <= 100u;
        } else if (volume_ret == IM_AF_ERR_UNSUPPORTED ||
                   volume_ret == IM_AF_ERR_BAD_STATE) {
            mix->hw_volume_enabled = false;
        }
        if (mute_ret == IM_AF_OK) {
            mix->hw_mute_enabled = true;
        } else if (mute_ret == IM_AF_ERR_UNSUPPORTED ||
                   mute_ret == IM_AF_ERR_BAD_STATE) {
            mix->hw_mute_enabled = false;
        }
        /* Only remember values the backend accepted (or explicitly cannot);
         * a hard failure is retried on the next period. */
        settled = (volume_ret == IM_AF_OK ||
                   volume_ret == IM_AF_ERR_UNSUPPORTED ||
                   volume_ret == IM_AF_ERR_BAD_STATE) &&
                  (mute_ret == IM_AF_OK ||
                   mute_ret == IM_AF_ERR_UNSUPPORTED ||
                   mute_ret == IM_AF_ERR_BAD_STATE);
        if (settled) {
            mix->applied_hw_volume = hardware_volume;
            mix->applied_muted = muted;
            mix->output_controls_valid = true;
        }
    }
    os_mutex_unlock(&context->lock);
}

static void im_af_player_mix_apply_software_volume(im_af_player_context_t *context, void *data,
                                                   uint32_t frames)
{
    uint32_t volume;
    uint32_t software_volume;
    bool muted;
    bool software_muted;
    bool hw_volume_enabled;
    bool hw_mute_enabled;
    if (context == NULL || data == NULL ||
        context->output_format.sample_format != IM_AF_SAMPLE_S16LE) {
        return;
    }
    os_mutex_lock(&context->lock);
    volume = context->output_volume;
    muted = context->output_muted;
    hw_volume_enabled = context->mix_context != NULL &&
        ((im_af_player_mix_context_t *)context->mix_context)->hw_volume_enabled;
    hw_mute_enabled = context->mix_context != NULL &&
        ((im_af_player_mix_context_t *)context->mix_context)->hw_mute_enabled;
    os_mutex_unlock(&context->lock);
    software_volume = hw_volume_enabled ? 100u : volume;
    software_muted = muted && !hw_mute_enabled;
    if (software_volume == 100u && !software_muted) {
        return;
    }
    im_af_volume_apply(&context->output_format, data,
                       frames * im_af_frame_bytes(&context->output_format),
                       software_volume, software_muted);
}

typedef struct im_af_player_mix_iteration {
    im_af_player_task_t *inputs[IM_AF_PLAYER_MAX_TASKS];
    uint32_t input_bytes[IM_AF_PLAYER_MAX_TASKS];
    im_af_player_task_t *complete_tasks[IM_AF_PLAYER_MAX_TASKS];
    im_af_player_event_t complete_events[IM_AF_PLAYER_MAX_TASKS];
    uint32_t input_count;
    uint32_t active_count;
    uint32_t complete_count;
    bool duck_active;
    bool input_ready;
    bool stop;
    bool exclusive_active;
} im_af_player_mix_iteration_t;

/*
 * The mix backend has a longer lifetime than an individual input task.
 * Keep its lifetime and blocking I/O behind a separate lock so the input
 * workers can continue filling their ring buffers while playback drains.
 */
static void im_af_player_mix_drop_backend(im_af_player_mix_context_t *mix,
                                          im_af_stream_stop_mode_t mode)
{
    im_af_player_backend_t *backend;
    im_af_player_context_t *context;

    if (mix == NULL || mix->player == NULL) {
        return;
    }
    context = mix->player;
    os_mutex_lock(&mix->mix_io_lock);
    os_mutex_lock(&context->lock);
    backend = mix->mix_backend;
    mix->mix_backend = NULL;
    mix->mix_backend_started = false;
    os_mutex_unlock(&context->lock);
    if (backend != NULL) {
        im_af_player_backend_stop(backend, mode);
        im_af_player_backend_close(backend);
    }
    os_mutex_unlock(&mix->mix_io_lock);
}

static int im_af_player_mix_write_backend(im_af_player_mix_context_t *mix,
                                          const void *data,
                                          uint32_t frames,
                                          uint32_t timeout_ms)
{
    im_af_player_context_t *context;
    im_af_player_backend_t *backend = NULL;
    im_af_player_backend_t *new_backend = NULL;
    int ret;

    if (mix == NULL || mix->player == NULL || data == NULL || frames == 0u) {
        return IM_AF_ERR_INVALID_PARAM;
    }
    context = mix->player;

    os_mutex_lock(&mix->mix_io_lock);
    os_mutex_lock(&context->lock);
    if (mix->mix_stop_requested || context->focus != NULL) {
        os_mutex_unlock(&context->lock);
        os_mutex_unlock(&mix->mix_io_lock);
        return IM_AF_ERR_BAD_STATE;
    }
    backend = mix->mix_backend;
    os_mutex_unlock(&context->lock);

    if (backend == NULL) {
        ret = im_af_player_backend_open(&context->output_format,
                                        context->cfg.use_aic_path,
                                        context->cfg.output_buffer_time_ms,
                                        context->cfg.output_period_time_ms,
                                        &new_backend);
        if (ret != IM_AF_OK) {
            if (new_backend != NULL) {
                im_af_player_backend_close(new_backend);
            }
            os_mutex_unlock(&mix->mix_io_lock);
            return ret;
        }
        im_af_player_mix_apply_output_controls(context, new_backend, true);
        ret = im_af_player_backend_start(new_backend);
        if (ret != IM_AF_OK) {
            im_af_player_backend_close(new_backend);
            os_mutex_unlock(&mix->mix_io_lock);
            return ret;
        }

        os_mutex_lock(&context->lock);
        if (mix->mix_stop_requested || context->focus != NULL) {
            os_mutex_unlock(&context->lock);
            im_af_player_backend_stop(new_backend, IM_AF_STOP_MODE_DROP);
            im_af_player_backend_close(new_backend);
            os_mutex_unlock(&mix->mix_io_lock);
            return IM_AF_ERR_BAD_STATE;
        }
        if (mix->mix_backend == NULL) {
            mix->mix_backend = new_backend;
            mix->mix_backend_started = true;
            backend = new_backend;
            new_backend = NULL;
        } else {
            backend = mix->mix_backend;
        }
        os_mutex_unlock(&context->lock);
        if (new_backend != NULL) {
            im_af_player_backend_stop(new_backend, IM_AF_STOP_MODE_DROP);
            im_af_player_backend_close(new_backend);
            /* The controls went to the discarded backend; re-apply them to
             * the live one on the next write. */
            os_mutex_lock(&context->lock);
            mix->output_controls_valid = false;
            os_mutex_unlock(&context->lock);
        }
    }

    im_af_player_mix_apply_output_controls(context, backend, false);
    im_af_player_mix_apply_software_volume(context, (void *)data, frames);

    ret = im_af_player_backend_write(backend, data, frames, timeout_ms);
    if (ret < 0) {
        os_mutex_lock(&context->lock);
        if (mix->mix_backend == backend) {
            mix->mix_backend = NULL;
            mix->mix_backend_started = false;
        }
        os_mutex_unlock(&context->lock);
        im_af_player_backend_stop(backend, IM_AF_STOP_MODE_DROP);
        im_af_player_backend_close(backend);
    }
    os_mutex_unlock(&mix->mix_io_lock);
    return ret;
}

static void im_af_player_mix_drain_backend(im_af_player_mix_context_t *mix)
{
    im_af_player_backend_t *backend;
    im_af_player_context_t *context;

    if (mix == NULL || mix->player == NULL) {
        return;
    }
    context = mix->player;
    os_mutex_lock(&mix->mix_io_lock);
    os_mutex_lock(&context->lock);
    backend = mix->mix_backend;
    mix->mix_backend = NULL;
    mix->mix_backend_started = false;
    os_mutex_unlock(&context->lock);
    if (backend != NULL) {
        im_af_player_backend_drain(backend, 1000u);
        im_af_player_backend_close(backend);
    }
    os_mutex_unlock(&mix->mix_io_lock);
}

static uint32_t im_af_player_mix_period_frames(const im_af_player_mix_context_t *mix)
{
    const im_af_player_context_t *context = mix->player;
    uint32_t frames = context->cfg.mix.mix_period_frames;

    if (frames == 0u) {
        frames = context->output_format.sample_rate_hz / 100u;
    }
    return frames == 0u ? 1u : frames;
}

static uint32_t im_af_player_mix_input_capacity(const im_af_player_context_t *context,
                                                const im_af_player_task_t *task,
                                                uint32_t period_bytes)
{
    uint32_t capacity;

    if (task == NULL || context == NULL ||
        !task->fmt_conv_initialized ||
        context->fmt_conv_ops == NULL ||
        context->fmt_conv_ops->get_input_capacity == NULL) {
        return period_bytes;
    }
    capacity = context->fmt_conv_ops->get_input_capacity(task->fmt_conv,
                                                         period_bytes);
    return capacity != 0u ? capacity : period_bytes;
}

static int im_af_player_mix_init(const im_af_pcm_format_t *output_format,
                                 void **context_out)
{
    im_af_player_mix_context_t *context;
    im_af_player_context_t *player;

    if (output_format == NULL || context_out == NULL ||
        output_format->sample_format != IM_AF_SAMPLE_S16LE ||
        output_format->bits_per_sample != 16u) {
        IM_LOGE("im_af mix: unsupported output format, only S16LE is supported");
        return IM_AF_ERR_FORMAT;
    }
    context = (im_af_player_mix_context_t *)calloc(1u, sizeof(*context));
    if (context == NULL) {
        IM_LOGE("im_af mix: out of memory");
        return IM_AF_ERR_NO_RESOURCE;
    }
    context->format = *output_format;
    player = im_af_player_context_get();
    if (player == NULL) {
        free(context);
        return IM_AF_ERR_BAD_STATE;
    }
    context->player = player;
    os_mutex_init(&context->mix_io_lock);
    context->mix_worker_exited = true;
    *context_out = context;
    return IM_AF_OK;
}

static int im_af_player_mix_process(void *context,
                                    im_af_player_mix_input_t *inputs,
                                    uint32_t input_count, void *output,
                                    uint32_t frames, bool duck_active)
{
    im_af_player_mix_context_t *mix =
        (im_af_player_mix_context_t *)context;

    if (mix == NULL) {
        return IM_AF_ERR_INVALID_PARAM;
    }
    return im_af_player_mix_alg_process(&mix->format, inputs, input_count,
                                        output, frames, duck_active);
}

static void im_af_player_mix_deinit(void *context)
{
    im_af_player_mix_context_t *mix = (im_af_player_mix_context_t *)context;

    if (mix == NULL) {
        return;
    }
    os_mutex_uninit(&mix->mix_io_lock);
    free(mix);
}

static int im_af_player_mix_input_transfer(im_af_player_context_t *context,
                                           im_af_player_task_t *task,
                                           bool is_file,
                                           uint8_t *input_buffer,
                                           uint32_t input_capacity,
                                           uint8_t *output_buffer,
                                           uint32_t output_capacity,
                                           bool *source_done,
                                           bool *stopped)
{
    uint32_t input_bytes = 0u;
    uint32_t consumed = 0u;
    uint32_t converted = 0u;
    int ret;

    *source_done = false;
    *stopped = false;
    if (is_file) {
        ret = im_af_player_file_source_read(task->file_source,
                                            input_buffer,
                                            input_capacity,
                                            &input_bytes);
    } else {
        ret = im_af_player_stream_source_read(task->input_source,
                                              input_buffer,
                                              input_capacity,
                                              &input_bytes);
    }
    if (ret == IM_AF_ERR_NOT_READY && input_bytes == 0u) {
        if (is_file ||
            im_af_player_stream_source_drained(task->input_source)) {
            im_af_player_stream_source_set_eos(task->pcm_source);
            *source_done = true;
            return IM_AF_OK;
        }
        os_msleep(IM_AF_PLAYER_MIX_WAIT_MS);
        return IM_AF_ERR_NOT_READY;
    }
    if (ret != IM_AF_OK || input_bytes == 0u) {
        return ret != IM_AF_OK ? ret : IM_AF_ERR_IO;
    }
    if (task->fmt_conv_initialized && context->fmt_conv_ops != NULL) {
        ret = context->fmt_conv_ops->process(task->fmt_conv,
                                             input_buffer, input_bytes,
                                             &consumed, output_buffer,
                                             output_capacity, &converted);
        if (ret != IM_AF_OK || consumed != input_bytes) {
            return ret != IM_AF_OK ? ret : IM_AF_ERR_IO;
        }
    } else {
        memcpy(output_buffer, input_buffer, input_bytes);
        converted = input_bytes;
    }
    if (converted == 0u) {
        return IM_AF_OK;
    }
    while (1) {
        ret = im_af_player_stream_source_write(task->pcm_source,
                                               output_buffer, converted,
                                               IM_AF_PLAYER_MIX_WAIT_MS);
        if (ret == (int)converted) {
            return IM_AF_OK;
        }
        os_mutex_lock(&context->lock);
        *stopped = task->stop_requested;
        os_mutex_unlock(&context->lock);
        if (*stopped) {
            return IM_AF_OK;
        }
        if (ret != IM_AF_ERR_TIMEOUT) {
            return ret < 0 ? ret : IM_AF_ERR_IO;
        }
    }
}

static bool im_af_player_mix_run_input_loop(im_af_player_context_t *context,
                                            im_af_player_task_t *task,
                                            uint8_t *input_buffer,
                                            uint32_t input_capacity,
                                            uint8_t *output_buffer,
                                            uint32_t output_capacity)
{
    bool failed = false;

    while (1) {
        bool stop;
        bool paused;
        bool is_file;
        bool has_decoder;
        bool decoder_exited;
        int ret;

        os_mutex_lock(&context->lock);
        stop = task->stop_requested;
        paused = task->pause_requested;
        is_file = task->is_file;
        has_decoder = task->decoder != NULL;
        decoder_exited = task->decoder_worker_exited;
        os_mutex_unlock(&context->lock);

        if (stop) {
            im_af_player_stream_source_set_eos(task->pcm_source);
            break;
        }
        if (paused) {
            os_mutex_lock(&context->lock);
            if (task->state != IM_AF_PLAYER_PAUSED) {
                task->state = IM_AF_PLAYER_PAUSED;
            }
            os_mutex_unlock(&context->lock);
            os_msleep(IM_AF_PLAYER_MIX_WAIT_MS);
            continue;
        }
        os_mutex_lock(&context->lock);
        if (task->state == IM_AF_PLAYER_PAUSED) {
            task->state = IM_AF_PLAYER_READY;
        }
        os_mutex_unlock(&context->lock);

        if (has_decoder) {
            if (decoder_exited &&
                im_af_player_stream_source_drained(task->pcm_source)) {
                os_mutex_lock(&context->lock);
                task->source_done = true;
                os_mutex_unlock(&context->lock);
                break;
            }
            os_msleep(IM_AF_PLAYER_MIX_WAIT_MS);
            continue;
        }

        {
            bool source_done;
            bool stopped;

            ret = im_af_player_mix_input_transfer(context, task, is_file, input_buffer,
                                                  input_capacity, output_buffer, output_capacity,
                                                  &source_done, &stopped);
            if (source_done || stopped) {
                os_mutex_lock(&context->lock);
                task->source_done = source_done;
                os_mutex_unlock(&context->lock);
                break;
            }
            if (ret == IM_AF_ERR_NOT_READY) {
                continue;
            }
            if (ret != IM_AF_OK) {
                failed = true;
                break;
            }
        }
    }
    return failed;
}

static void im_af_player_mix_input_finish(im_af_player_task_t *task)
{
    im_af_player_context_t *context = im_af_player_context_get();
    bool is_decoder_running;

    os_mutex_lock(&context->lock);
    is_decoder_running = task->decoder != NULL && !task->decoder_worker_exited;
    os_mutex_unlock(&context->lock);

    /* A decoder that already reached EOF must not turn completion into stop. */
    if (is_decoder_running && context->decoder_ops != NULL) {
        context->decoder_ops->stop(task);
    }

    os_mutex_lock(&context->lock);
    if (task->stop_requested || task->state == IM_AF_PLAYER_ERROR) {
        task->auto_close_pending = true;
    }
    task->worker = NULL;
    task->worker_exited = true;
    os_mutex_unlock(&context->lock);
}

static void im_af_player_mix_input_worker(void *data)
{
    im_af_player_task_t *task = (im_af_player_task_t *)data;
    im_af_player_context_t *context = im_af_player_context_get();
    im_af_player_mix_context_t *mix = context != NULL ?
        (im_af_player_mix_context_t *)context->mix_context : NULL;
    uint32_t period_bytes;
    uint32_t input_capacity;
    uint32_t output_capacity;
    uint8_t *buffer = NULL;
    uint8_t *input_buffer = NULL;
    bool failed = false;
    bool stopped;

    /* The creator holds this lock until the thread handle is published. */
    os_mutex_lock(&context->lock);
    if (os_thread_detach(NULL) != 0) {
        IM_LOGE("im_af mix: input worker detach failed");
    }
    os_mutex_unlock(&context->lock);

    if (task == NULL || context == NULL || mix == NULL ||
        task->pcm_source == NULL) {
        if (task != NULL && context != NULL) {
            os_mutex_lock(&context->lock);
            task->source_done = true;
            task->state = IM_AF_PLAYER_ERROR;
            os_mutex_unlock(&context->lock);
            im_af_player_notify(task, IM_AF_PLAYER_EVENT_ERROR);
            im_af_player_mix_input_finish(task);
        }
        os_thread_delete(NULL);
        return;
    }

    period_bytes = im_af_player_mix_period_frames(mix) *
                   im_af_frame_bytes(&context->output_format);
    output_capacity = period_bytes > UINT32_MAX / 4u ?
                      period_bytes : period_bytes * 4u;
    input_capacity = im_af_player_mix_input_capacity(context, task,
                                                     period_bytes);
    buffer = (uint8_t *)malloc(output_capacity);
    input_buffer = (uint8_t *)malloc(input_capacity);
    if (buffer == NULL || input_buffer == NULL) {
        free(buffer);
        free(input_buffer);
        buffer = NULL;
        input_buffer = NULL;
        failed = true;
        goto out;
    }

    failed = im_af_player_mix_run_input_loop(context, task, input_buffer, input_capacity,
                                             buffer, output_capacity);

out:
    free(buffer);
    free(input_buffer);
    os_mutex_lock(&context->lock);
    task->source_done = true;
    stopped = task->stop_requested;
    if (stopped && !failed) {
        task->state = IM_AF_PLAYER_STOPPED;
    }
    if (failed && !stopped) {
        task->state = IM_AF_PLAYER_ERROR;
    }
    os_mutex_unlock(&context->lock);
    if (failed) {
        im_af_player_stream_source_set_eos(task->pcm_source);
        im_af_player_notify(task, IM_AF_PLAYER_EVENT_ERROR);
    } else if (stopped) {
        im_af_player_notify(task, IM_AF_PLAYER_EVENT_STOPPED);
    }
    im_af_player_mix_input_finish(task);
    os_thread_delete(NULL);
}

static void im_af_player_mix_mark_inputs_error(im_af_player_context_t *context)
{
    unsigned int i;

    os_mutex_lock(&context->lock);
    for (i = 0u; i < IM_AF_PLAYER_MAX_TASKS; ++i) {
        im_af_player_task_t *task = &context->tasks[i];

        if (task->in_use && task->task_cfg.mix.enable_mix &&
            !task->mix_complete_notified) {
            task->stop_requested = true;
            task->state = IM_AF_PLAYER_ERROR;
            task->mix_complete_notified = true;
        }
    }
    os_mutex_unlock(&context->lock);
}

static void im_af_player_mix_collect_inputs(im_af_player_mix_context_t *mix,
                                            im_af_player_mix_iteration_t *iteration,
                                            uint8_t *input_buffers[IM_AF_PLAYER_MAX_TASKS],
                                            uint32_t period_bytes,
                                            uint32_t frame_bytes)
{
    im_af_player_context_t *context = mix->player;
    unsigned int i;

    memset(iteration, 0, sizeof(*iteration));
    os_mutex_lock(&context->lock);
    iteration->stop = mix->mix_stop_requested;
    iteration->exclusive_active = context->focus != NULL;
    if (!iteration->stop && !iteration->exclusive_active) {
        for (i = 0u; i < IM_AF_PLAYER_MAX_TASKS; ++i) {
            im_af_player_task_t *task = &context->tasks[i];
            bool was_running;
            int read_ret;

        if (!task->in_use || !task->task_cfg.mix.enable_mix ||
                task->pcm_source == NULL || task->stop_requested ||
                task->state == IM_AF_PLAYER_ERROR ||
                task->state == IM_AF_PLAYER_STOPPED ||
                task->state == IM_AF_PLAYER_COMPLETED) {
                continue;
            }
            iteration->inputs[iteration->input_count] = task;
            task->mix_in_use = true;
            iteration->input_bytes[iteration->input_count] = 0u;
            ++iteration->active_count;
            was_running = task->state == IM_AF_PLAYER_RUNNING;
            if (was_running && task->is_file) {
                iteration->input_ready = true;
            }
            if (task->pause_requested || task->state == IM_AF_PLAYER_PAUSED) {
                ++iteration->input_count;
                continue;
            }
            if (!was_running &&
                !im_af_player_stream_source_ready(task->pcm_source)) {
                ++iteration->input_count;
                continue;
            }
            if (task->is_file) {
                read_ret = im_af_player_stream_source_read(
                    task->pcm_source, input_buffers[iteration->input_count],
                    period_bytes, &iteration->input_bytes[iteration->input_count]);
            } else {
                read_ret = im_af_player_stream_source_read_pcm(
                    task->pcm_source, input_buffers[iteration->input_count],
                    period_bytes, &iteration->input_bytes[iteration->input_count]);
            }
            if (read_ret == IM_AF_ERR_UNDERFLOW) {
                /* The feeder observes stop_requested and emits STOPPED. */
                task->stop_requested = true;
                task->state = IM_AF_PLAYER_STOPPED;
                im_af_player_stream_source_set_eos(task->input_source);
                --iteration->active_count;
                ++iteration->input_count;
                continue;
            }
            if (!task->is_file && read_ret == IM_AF_ERR_NOT_READY) {
                task->state = IM_AF_PLAYER_BUFFERING;
            }
            if (read_ret == IM_AF_OK) {
                iteration->input_bytes[iteration->input_count] -=
                    iteration->input_bytes[iteration->input_count] % frame_bytes;
                if (iteration->input_bytes[iteration->input_count] != 0u) {
                    iteration->input_ready = true;
                    task->state = IM_AF_PLAYER_RUNNING;
                    if (task->task_cfg.mix.duck_background) {
                        iteration->duck_active = true;
                    }
                }
            }
            /* Keep ducking asserted during a short prompt underrun. */
            if (task->task_cfg.mix.duck_background &&
                !im_af_player_stream_source_drained(task->pcm_source)) {
                iteration->duck_active = true;
            }
            ++iteration->input_count;
        }
    }
    os_mutex_unlock(&context->lock);
}

static void im_af_player_mix_finalize_inputs(im_af_player_context_t *context,
                                             im_af_player_mix_iteration_t *iteration,
                                             uint8_t *input_buffers[IM_AF_PLAYER_MAX_TASKS],
                                             uint32_t period_frames,
                                             uint32_t frame_bytes)
{
    unsigned int i;

    os_mutex_lock(&context->lock);
    for (i = 0u; i < iteration->input_count; ++i) {
        im_af_player_task_t *task = iteration->inputs[i];
        uint32_t frames = iteration->input_bytes[i] / frame_bytes;

        if (iteration->input_bytes[i] == 0u && !task->pause_requested &&
            !task->stop_requested &&
            im_af_player_stream_source_drained(task->pcm_source) &&
            !task->mix_complete_notified) {
            task->state = task->decoder_error ? IM_AF_PLAYER_ERROR :
                         IM_AF_PLAYER_COMPLETED;
            task->mix_complete_notified = true;
            iteration->complete_tasks[iteration->complete_count] = task;
            iteration->complete_events[iteration->complete_count] =
                task->decoder_error ? IM_AF_PLAYER_EVENT_ERROR :
                                      IM_AF_PLAYER_EVENT_COMPLETE;
            ++iteration->complete_count;
        }
        if (frames < period_frames) {
            memset(input_buffers[i] + iteration->input_bytes[i], 0,
                   (period_frames - frames) * frame_bytes);
        }
    }
    os_mutex_unlock(&context->lock);
}

static bool im_af_player_mix_render_period(im_af_player_mix_context_t *mix,
                                           im_af_player_mix_iteration_t *iteration,
                                           uint8_t *input_buffers[IM_AF_PLAYER_MAX_TASKS],
                                           uint8_t *output,
                                           uint32_t period_frames,
                                           uint32_t period_bytes,
                                           uint64_t *next_period_us,
                                           uint32_t *retry_count)
{
    im_af_player_context_t *context = mix->player;
    bool backend_paced = false;
    bool silence_hold = false;

    if (iteration->active_count == 0u || !iteration->input_ready) {
        bool backend_live;
        const uint64_t now_us = sys_time_get_us();

        os_mutex_lock(&context->lock);
        backend_live = mix->mix_backend != NULL &&
                       mix->mix_backend_started;
        os_mutex_unlock(&context->lock);
        if (!backend_live) {
            mix->silence_tail_until_us = 0U;
            *next_period_us = 0u;
            im_af_player_mix_drain_backend(mix);
            return false;
        }
        if (mix->silence_tail_until_us == 0U) {
            mix->silence_tail_until_us = now_us +
                ((uint64_t)IM_AF_PLAYER_MIX_SILENT_TAIL_MS * 1000ULL);
        }
        if (now_us >= mix->silence_tail_until_us) {
            mix->silence_tail_until_us = 0U;
            *next_period_us = 0u;
            im_af_player_mix_drain_backend(mix);
            return false;
        }
        memset(output, 0, period_bytes);
        silence_hold = true;
    } else {
        mix->silence_tail_until_us = 0U;
    }

    if (!silence_hold) {
        uint32_t sample_rate = context->output_format.sample_rate_hz;
        uint32_t period_ms = sample_rate != 0u ?
            (period_frames * 1000u + sample_rate - 1u) / sample_rate :
            IM_AF_PLAYER_MIX_WAIT_MS;
        uint16_t gains[IM_AF_PLAYER_MAX_TASKS];
        im_af_player_mix_input_t mix_inputs[IM_AF_PLAYER_MAX_TASKS];
        unsigned int i;

        memset(output, 0, period_bytes);
        os_mutex_lock(&context->lock);
        for (i = 0u; i < iteration->input_count; ++i) {
            gains[i] = im_af_player_mix_alg_update_gain(
                iteration->inputs[i], iteration->duck_active, period_ms);
            mix_inputs[i].samples = (const int16_t *)input_buffers[i];
        mix_inputs[i].cfg = iteration->inputs[i]->task_cfg.mix;
            mix_inputs[i].gain_q8_8 = gains[i];
            mix_inputs[i].current_gain_q8_8 = gains[i];
            mix_inputs[i].muted = iteration->inputs[i]->mix_muted;
        }
        os_mutex_unlock(&context->lock);

        if (context->mix_ops == NULL ||
            context->mix_ops->process(context->mix_context, mix_inputs,
                                      iteration->input_count, output,
                                      period_frames,
                                      iteration->duck_active) != IM_AF_OK) {
            os_mutex_lock(&context->lock);
            for (i = 0u; i < iteration->input_count; ++i) {
                iteration->inputs[i]->stop_requested = true;
                iteration->inputs[i]->state = IM_AF_PLAYER_ERROR;
            }
            os_mutex_unlock(&context->lock);
            return false;
        }
    }

    {
        uint32_t sample_rate = context->output_format.sample_rate_hz;
        uint32_t period_ms = sample_rate != 0u ?
            (period_frames * 1000u + sample_rate - 1u) / sample_rate :
            IM_AF_PLAYER_MIX_WAIT_MS;
        uint32_t wait_ms = period_ms * 2u;
        int write_ret;

        if (wait_ms < IM_AF_PLAYER_MIX_WAIT_MS) {
            wait_ms = IM_AF_PLAYER_MIX_WAIT_MS;
        }
        write_ret = im_af_player_mix_write_backend(mix, output, period_frames,
                                                   wait_ms);

        if (write_ret == (int)period_frames) {
            backend_paced = true;
            *retry_count = 0U;
        } else if (write_ret != IM_AF_ERR_BAD_STATE &&
                   *retry_count < IM_AF_PLAYER_MIX_WRITE_RETRY_COUNT) {
            /*
             * A transient PWMA XRUN or backend overflow describes the shared
             * output lifecycle, not end-of-stream on every mixer input. The
             * write helper already closed the failed backend. Reopen it and
             * retry this same rendered period while preserving all source
             * buffers, so one scheduling miss cannot terminate BT playback.
             */
            ++*retry_count;
            *next_period_us = 0U;
            os_msleep(IM_AF_PLAYER_MIX_WAIT_MS);
            return false;
        } else if (write_ret != IM_AF_ERR_BAD_STATE) {
            unsigned int i;

            *retry_count = 0U;
            os_mutex_lock(&context->lock);
            for (i = 0u; i < iteration->input_count; ++i) {
                if (iteration->input_bytes[i] != 0u &&
                    !iteration->inputs[i]->mix_complete_notified) {
                    iteration->inputs[i]->stop_requested = true;
                    iteration->inputs[i]->state = IM_AF_PLAYER_ERROR;
                    iteration->inputs[i]->mix_complete_notified = true;
                    iteration->complete_tasks[iteration->complete_count] = iteration->inputs[i];
                    iteration->complete_events[iteration->complete_count] = IM_AF_PLAYER_EVENT_ERROR;
                    ++iteration->complete_count;
                }
            }
            os_mutex_unlock(&context->lock);
        }

        if (write_ret == (int)period_frames) {
            uint32_t sample_rate = context->output_format.sample_rate_hz;
            uint64_t period_us = sample_rate != 0u ?
                ((uint64_t)period_frames * 1000000ULL) / sample_rate : 0u;
            uint64_t now_us = sys_time_get_us();

            if (period_us != 0u) {
                const uint64_t max_lag_us =
                    period_us *
                    (uint64_t)IM_AF_PLAYER_MIX_MAX_CATCHUP_PERIODS;
                uint64_t deadline_us;

                if (*next_period_us == 0u) {
                    deadline_us = now_us + period_us;
                } else {
                    deadline_us = *next_period_us + period_us;
                    if (deadline_us < now_us &&
                        now_us - deadline_us > max_lag_us) {
                        /* Retain only a bounded catch-up window of missed time. */
                        deadline_us = now_us - max_lag_us;
                    }
                }
                *next_period_us = deadline_us;
                if (deadline_us > now_us) {
                    im_af_player_mix_wait_until(deadline_us);
                }
            }
        } else if (write_ret == IM_AF_ERR_BAD_STATE) {
            *retry_count = 0U;
            *next_period_us = 0u;
        }
    }
    return backend_paced;
}

static void im_af_player_mix_notify_completed(const im_af_player_mix_iteration_t *iteration)
{
    unsigned int i;

    for (i = 0u; i < iteration->complete_count; ++i) {
        im_af_player_task_t *task = iteration->complete_tasks[i];
        im_af_player_context_t *context = im_af_player_context_get();
        im_af_player_handle_t handle = task->handle;
        bool auto_close = task->task_cfg.auto_close;

        im_af_player_notify(task, iteration->complete_events[i]);
        if (auto_close) {
            os_mutex_lock(&context->lock);
            task = im_af_player_task_find(handle);
            if (task != NULL) {
                task->auto_close_pending = true;
            }
            os_mutex_unlock(&context->lock);
        }
    }
}

static void im_af_player_mix_reap_auto_close(im_af_player_context_t *context)
{
    im_af_player_handle_t handles[IM_AF_PLAYER_MAX_TASKS];
    unsigned int count = 0u;
    unsigned int i;

    if (context == NULL) {
        return;
    }
    os_mutex_lock(&context->lock);
    for (i = 0u; i < IM_AF_PLAYER_MAX_TASKS; ++i) {
        im_af_player_task_t *task = &context->tasks[i];

        if (task->in_use && task->worker_exited && !task->mix_in_use &&
            (task->close_requested ||
             (task->task_cfg.auto_close && task->auto_close_pending)) &&
            count < IM_AF_PLAYER_MAX_TASKS) {
            handles[count++] = task->handle;
        }
    }
    os_mutex_unlock(&context->lock);

    for (i = 0u; i < count; ++i) {
        im_af_player_auto_close(handles[i]);
    }
}

static void im_af_player_mix_release_inputs(im_af_player_context_t *context,
                                            const im_af_player_mix_iteration_t *iteration)
{
    unsigned int i;

    os_mutex_lock(&context->lock);
    for (i = 0u; i < iteration->input_count; ++i) {
        iteration->inputs[i]->mix_in_use = false;
    }
    os_mutex_unlock(&context->lock);
}

static void im_af_player_mix_output_worker(void *data)
{
    im_af_player_mix_context_t *mix = (im_af_player_mix_context_t *)data;
    im_af_player_context_t *context = mix != NULL ? mix->player : NULL;
    im_af_player_mix_iteration_t iteration;
    uint8_t *input_buffers[IM_AF_PLAYER_MAX_TASKS] = {0};
    uint8_t *output = NULL;
    uint32_t period_frames;
    uint32_t frame_bytes;
    uint32_t period_bytes;
    uint64_t next_period_us = 0u;
    uint32_t period_retry_count = 0u;
    unsigned int i;

    /* The creator holds this lock until the thread handle is published. */
    os_mutex_lock(&context->lock);
    if (os_thread_detach(NULL) != 0) {
        IM_LOGE("im_af mix: output worker detach failed");
    }
    os_mutex_unlock(&context->lock);

    if (mix == NULL || context == NULL) {
        os_thread_delete(NULL);
        return;
    }
    period_frames = im_af_player_mix_period_frames(mix);
    frame_bytes = im_af_frame_bytes(&context->output_format);
    period_bytes = period_frames * frame_bytes;
    output = (uint8_t *)malloc(period_bytes);
    for (i = 0u; i < IM_AF_PLAYER_MAX_TASKS; ++i) {
        input_buffers[i] = (uint8_t *)malloc(period_bytes);
    }
    for (i = 0u; i < IM_AF_PLAYER_MAX_TASKS; ++i) {
        if (input_buffers[i] == NULL) {
            im_af_player_mix_mark_inputs_error(context);
            goto exit;
        }
    }
    if (output == NULL || context->output_format.sample_format != IM_AF_SAMPLE_S16LE) {
        if (output == NULL) {
            im_af_player_mix_mark_inputs_error(context);
        }
        goto exit;
    }
    while (1) {
        bool backend_paced;

        im_af_player_mix_collect_inputs(mix, &iteration, input_buffers,
                                        period_bytes, frame_bytes);
        if (iteration.stop) {
            break;
        }
        if (iteration.exclusive_active) {
            /* The exclusive worker owns the hardware while focus is set. */
            im_af_player_mix_drop_backend(mix, IM_AF_STOP_MODE_DROP);
            os_msleep(IM_AF_PLAYER_MIX_WAIT_MS);
            continue;
        }
        im_af_player_mix_finalize_inputs(context, &iteration, input_buffers,
                                         period_frames, frame_bytes);

        /* Keep the hardware clock running through a temporary input underrun.
         * Reopening the legacy PCM device for every empty period produces
         * clicks/noise and can leave the codec in an unstable state. */
        backend_paced = im_af_player_mix_render_period(
            mix, &iteration, input_buffers, output, period_frames,
            period_bytes, &next_period_us, &period_retry_count);
        im_af_player_mix_notify_completed(&iteration);
        im_af_player_mix_release_inputs(context, &iteration);
        im_af_player_mix_reap_auto_close(context);
        if (!backend_paced) {
            os_msleep(IM_AF_PLAYER_MIX_WAIT_MS);
        }
    }

exit:
    free(output);
    for (i = 0u; i < IM_AF_PLAYER_MAX_TASKS; ++i) {
        free(input_buffers[i]);
    }
    im_af_player_mix_drop_backend(mix, IM_AF_STOP_MODE_DROP);
    im_af_player_mix_reap_auto_close(context);
    os_mutex_lock(&context->lock);
    mix->mix_worker_exited = true;
    context->mix_worker = NULL;
    os_mutex_unlock(&context->lock);
    os_thread_delete(NULL);
}
static int im_af_player_mix_start(void *mix_context,
                                  im_af_player_task_t *task)
{
    im_af_player_mix_context_t *mix = (im_af_player_mix_context_t *)mix_context;
    im_af_player_context_t *context = mix != NULL ? mix->player : NULL;
    if (task == NULL || mix == NULL || context == NULL) {
        return IM_AF_ERR_INVALID_PARAM;
    }
    if (!context->initialized) {
        return IM_AF_ERR_BAD_STATE;
    }
    if (context->mix_worker == NULL || mix->mix_worker_exited) {
        mix->mix_stop_requested = false;
        mix->mix_worker_exited = false;
        context->mix_worker = os_thread_create("im_af_mix",
                                               IM_AF_PLAYER_MIX_STACK_SIZE,
                                               im_af_player_mix_output_worker, mix);
        if (context->mix_worker == NULL) {
            IM_LOGE("im_af mix: cannot create mix output worker");
            mix->mix_worker_exited = true;
            return IM_AF_ERR_NO_RESOURCE;
        }
        /*
         * This worker owns the 20 ms hardware cadence. FreeRTOS maps
         * OS_priority_high to priority 4, which is shared with the UI,
         * Bluetooth host, and several SDIO workers; a long preemption there
         * drains the entire PWMA prefill. Keep the mixer above those
         * intermittent workers but below interrupt processing.
         */
        os_thread_set_priority(context->mix_worker, OS_priority_realtime);
    }

    task->worker = os_thread_create(task->name, context->cfg.task_stack_size,
                                 im_af_player_mix_input_worker, task);
    if (task->worker == NULL) {
        IM_LOGE("im_af mix: cannot create input worker '%s'", task->name);
        return IM_AF_ERR_NO_RESOURCE;
    }
    return IM_AF_OK;
}

static void im_af_player_mix_stop(void *mix_context)
{
    im_af_player_mix_context_t *mix = (im_af_player_mix_context_t *)mix_context;
    im_af_player_context_t *context = mix != NULL ? mix->player : NULL;
    bool exited;

    if (mix == NULL || context == NULL) {
        return;
    }
    do {
        os_mutex_lock(&context->lock);
        mix->mix_stop_requested = true;
        exited = mix->mix_worker_exited;
        os_mutex_unlock(&context->lock);
        if (!exited) {
            os_msleep(1u);
        }
    } while (!exited);
    im_af_player_mix_drop_backend(mix, IM_AF_STOP_MODE_DROP);
}

static void im_af_player_mix_suspend_for_exclusive(void *mix_context)
{
    im_af_player_mix_context_t *mix =
        (im_af_player_mix_context_t *)mix_context;

    if (mix == NULL) {
        return;
    }
    im_af_player_mix_drop_backend(mix, IM_AF_STOP_MODE_DROP);
}

static const im_af_player_mix_ops_t g_mix_ops = {
    .init = im_af_player_mix_init,
    .start = im_af_player_mix_start,
    .process = im_af_player_mix_process,
    .stop = im_af_player_mix_stop,
    .deinit = im_af_player_mix_deinit,
    .suspend_shared = im_af_player_mix_suspend_for_exclusive,
};

int im_af_player_mix_get_ops(const im_af_player_mix_ops_t **ops_out)
{
    if (ops_out == NULL) {
        return IM_AF_ERR_INVALID_PARAM;
    }
    *ops_out = &g_mix_ops;
    return IM_AF_OK;
}
