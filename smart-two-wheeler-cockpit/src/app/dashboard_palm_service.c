/**
 * @file dashboard_palm_service.c
 * @brief SC035 + multiobjectDet gestureDet palm-presence service.
 *
 * The detector runs at 8 FPS and accepts the model's OK gesture (class 18)
 * as palm presence. Four stable detections produce one PRESENT
 * event per gesture; after a short hysteresis interval, release state is
 * re-armed so the next stable palm can trigger again. This is an explicit
 * adapter, not a palm-vein identity recognizer; replacing the provider keeps
 * the callback and debounce contract. Events are delivered from the worker
 * thread without holding the service mutex.
 */
#include "dashboard_palm_service.h"

#include <fcntl.h>
#include <stddef.h>
#include <sys/stat.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "board_camera.h"
#include "dashboard_data_paths.h"
#include "dashboard_tnpu_manager.h"
#include "dfs_posix.h"
#include "im_cache.h"
#include "im_camera_vic.h"
#include "im_config.h"
#include "im_log.h"
#include "im_time.h"
#include "ivs_common.h"
#include "ivs_inf_multiobjectDet.h"
#include "ivs_interface.h"
#include "os/mutex.h"
#include "os/semaphore.h"
#include "os/thread.h"

#define PALM_WORKER_STACK_BYTES       (48U * 1024U)
#define PALM_MODEL_PATH_MAX           192U
#define PALM_FRAME_WAIT_MS            200U
#define PALM_STOP_WAIT_MS             3000U
#define PALM_INFERENCE_LOCK_TIMEOUT_MS 5000U
#define PALM_RECOVERY_TIMEOUTS        4U
#define PALM_RECOVERY_DELAY_MS        20U
#define PALM_FIRST_FRAME_TIMEOUT_MS   3000U
#define PALM_MODEL_TYPE               "gestureDet"
#define PALM_GESTURE_CLASS            DASHBOARD_PALM_GESTURE_ACTIVE
#define PALM_MODEL_MAX_BOXES          16U
#define PALM_GESTURE_DET_SIZE         160U
#define PALM_CONFIDENCE_MIN_SCALE     1000U
#define PALM_CONFIDENCE_MIN_Q1000     350U
#define PALM_MIN_BOX_SIDE             8

typedef struct {
    mutex_t lock;
    semaphore_t wake;
    thread_ptr_t worker;
    bool lock_ready;
    bool wake_ready;
    bool running;
    bool stop_requested;
    bool camera_registered;
    camera_device_t *camera;
    bool camera_opened;
    bool camera_started;
    bool model_ready;
    IMPIVSInterface *gesture;
    void *model_buffer;
    uint32_t model_size;

    uint32_t frames;
    uint32_t detections;
    uint32_t present_events;
    uint32_t release_events;
    uint32_t frame_timeouts;
    uint32_t recoveries;
    uint32_t errors;
    float last_confidence;
    int32_t last_error;
    bool palm_present;
    uint32_t present_streak;
    uint32_t absent_streak;

    dashboard_palm_hit_callback_t callback;
    void *callback_user_data;
} palm_service_t;

static palm_service_t s_palm;

static void palm_lock(void)
{
    os_mutex_lock(&s_palm.lock);
}

static void palm_unlock(void)
{
    os_mutex_unlock(&s_palm.lock);
}

static void palm_wake(void)
{
    if (s_palm.wake_ready) {
        os_semaphore_post(&s_palm.wake);
    }
}

static void palm_record_error_locked(error_code_t error)
{
    s_palm.errors++;
    s_palm.last_error = (int32_t)error;
}

static bool palm_stop_requested(void)
{
    bool stop;

    palm_lock();
    stop = s_palm.stop_requested;
    palm_unlock();
    return stop;
}

static void palm_deliver_hit(void)
{
    dashboard_palm_hit_callback_t callback;
    void *user_data;

    palm_lock();
    s_palm.present_events++;
    callback = s_palm.callback;
    user_data = s_palm.callback_user_data;
    palm_unlock();
    if (callback != NULL) {
        /*
         * The callback is a notification boundary. Do not hold the service
         * mutex while invoking it: a caller may immediately enqueue a power
         * transition and query status from its own worker.
         */
        callback(DASHBOARD_PALM_HIT_PRESENT, user_data);
    }
}

static bool palm_box_is_valid(const multiobject_info *object, int width,
                              int height)
{
    const IVSRect *box;
    int box_width;
    int box_height;

    if ((object == NULL) || (width <= 0) || (height <= 0)) {
        return false;
    }
    box = &object->show_box;
    if ((box->ul.x < 0) || (box->ul.y < 0) ||
        (box->br.x <= box->ul.x) || (box->br.y <= box->ul.y) ||
        (box->br.x >= width) || (box->br.y >= height)) {
        return false;
    }
    box_width = box->br.x - box->ul.x + 1;
    box_height = box->br.y - box->ul.y + 1;
    return (box_width >= PALM_MIN_BOX_SIDE) &&
           (box_height >= PALM_MIN_BOX_SIDE);
}

static bool palm_result_has_palm(const multiobjectdet_param_output_t *result,
                                 int width, int height, float *confidence_out)
{
    const float min_confidence =
        (float)PALM_CONFIDENCE_MIN_Q1000 /
        (float)PALM_CONFIDENCE_MIN_SCALE;
    int count;
    int index;
    float best = 0.0f;
    bool found = false;

    if (result == NULL) {
        return false;
    }
    count = result->count;
    if ((count < 0) || (count > (int)NUM_OF_MULTIOBJECTS)) {
        return false;
    }
    for (index = 0; index < count; index++) {
        const multiobject_info *object = &result->multiobject[index];

        if ((object->class_id != PALM_GESTURE_CLASS) ||
            !palm_box_is_valid(object, width, height) ||
            (object->confidence < min_confidence)) {
            continue;
        }
        if (!found || (object->confidence > best)) {
            best = object->confidence;
            found = true;
        }
    }
    if (confidence_out != NULL) {
        *confidence_out = found ? best : 0.0f;
    }
    return found;
}

static error_code_t palm_load_model(const char *path, void **buffer_out,
                                    uint32_t *size_out)
{
    struct stat st;
    int fd;
    size_t total;
    uint8_t *buffer;
    size_t done = 0U;

    if ((path == NULL) || (buffer_out == NULL) || (size_out == NULL)) {
        return IM_ERR_INVALID_PARAM;
    }
    *buffer_out = NULL;
    *size_out = 0U;
    if ((stat(path, &st) != 0) || !S_ISREG(st.st_mode) ||
        (st.st_size <= 0) || ((uint64_t)st.st_size > UINT32_MAX)) {
        return IM_ERR_NOT_FOUND;
    }
    total = (size_t)st.st_size;
    buffer = sys_cache_aligned_malloc(total);
    if (buffer == NULL) {
        return IM_ERR_NO_MEMORY;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        (void)sys_cache_free(buffer);
        return IM_ERR_NOT_FOUND;
    }
    while (done < total) {
        const int got = read(fd, buffer + done, (unsigned int)(total - done));

        if (got <= 0) {
            (void)close(fd);
            (void)sys_cache_free(buffer);
            return IM_ERR_IO;
        }
        done += (size_t)got;
    }
    (void)close(fd);
    *buffer_out = buffer;
    *size_out = (uint32_t)total;
    return IM_OK;
}

static error_code_t palm_initialize_model(void)
{
    char model_path[PALM_MODEL_PATH_MAX];
    multiobjectdet_param_input_t param;
    IMPIVSInterface *gesture;
    error_code_t ret;
    int index;
    int init_ret;

    if (multiobjectdet_get_version_info() != MULTIOBJECTDET_VERSION_NUM) {
        IM_LOGE("Palm: multiobjectDet version mismatch lib=0x%08x header=0x%08x",
                (unsigned)multiobjectdet_get_version_info(),
                (unsigned)MULTIOBJECTDET_VERSION_NUM);
        return IM_ERR_UNSUPPORTED;
    }
    if (!dashboard_fs_build_path(model_path, sizeof(model_path),
                                  "models/s10_multi_person_ges_reid.mgk")) {
        return IM_ERR_NOT_READY;
    }
    ret = palm_load_model(model_path, &s_palm.model_buffer,
                          &s_palm.model_size);
    if (ret != IM_OK) {
        IM_LOGW("Palm: model unavailable path=%s ret=%d",
                model_path, (int)ret);
        return ret;
    }

    if (!dashboard_tnpu_manager_is_ready()) {
        IM_LOGE("Palm: shared TNPU is not ready");
        ret = IM_ERR_NOT_READY;
        goto fail_tnpu;
    }

    memset(&param, 0, sizeof(param));
    param.frameInfo.width = 640;
    param.frameInfo.height = 480;
    param.max_multiobject_box = PALM_MODEL_MAX_BOXES;
    param.check_model = false;
    param.model_type = PALM_MODEL_TYPE;
    param.model_path[0] = (const char *)s_palm.model_buffer;
    param.model_path[1] = (const char *)s_palm.model_buffer;
    param.model_size = s_palm.model_size;
    param.detdist = -1;
    param.det_size = PALM_GESTURE_DET_SIZE;
    param.switch_track = false;
    param.enable_move = false;
    param.open_move_filter = false;
    param.enable_move_grid = false;
    param.enable_perm = false;
    param.hotmap = false;
    param.enable_det_data = false;
    param.ptime = false;
    param.switch_stop_det = false;
    param.fast_update_params = false;
    for (index = 0; index < MAX_CLASSES; index++) {
        param.sense[index] = 0.75f;
    }
    /* The SDK gesture model is conservative at its default 0.75 sensitivity.
     * Lower only the product's active gesture class and retain the application
     * confidence and multi-frame checks below to reject isolated detections. */
    param.sense[PALM_GESTURE_CLASS] = 0.35f;
    param.box[0] = 0;
    param.box[1] = 0;
    param.box[2] = 639;
    param.box[3] = 479;
    param.observation_period = 5;
    param.active_count = 2;
    param.person_reid_model_path = NULL;
    param.person_reid_model_paddr = NULL;
    param.person_reid_model_size = 0U;
    param.reid_target_topk = 0;

    IM_LOGI("Palm: creating algorithm interface model_type=%s",
            param.model_type);
    gesture = MultiobjectDetInterfaceInit(&param);
    if (gesture == NULL) {
        IM_LOGE("Palm: MultiobjectDetInterfaceInit failed");
        ret = IM_ERR_IO;
        goto fail_tnpu;
    }
    IM_LOGI("Palm: algorithm interface created");
    init_ret = gesture->init(gesture);
    IM_LOGI("Palm: algorithm init returned=%d", init_ret);
    if (init_ret < 0) {
        IM_LOGE("Palm: gestureDet init failed ret=%d", init_ret);
        MultiobjectDetInterfaceExit(gesture);
        ret = IM_ERR_IO;
        goto fail_tnpu;
    }
    s_palm.gesture = gesture;
    s_palm.model_ready = true;
    IM_LOGI("Palm: gestureDet model ready model=%u bytes",
            (unsigned)s_palm.model_size);
    return IM_OK;

fail_tnpu:
    if (s_palm.model_buffer != NULL) {
        (void)sys_cache_free(s_palm.model_buffer);
        s_palm.model_buffer = NULL;
        s_palm.model_size = 0U;
    }
    return ret;
}

static void palm_log_resource_check(void)
{
    struct stat model;
    const bool model_ok = stat(DASHBOARD_PALM_MODEL_PATH, &model) == 0 &&
                          S_ISREG(model.st_mode) && model.st_size > 0;

    if (model_ok) {
        IM_LOGI("Palm: resources ready model=%s (%u bytes)",
                DASHBOARD_PALM_MODEL_PATH, (unsigned)model.st_size);
    } else {
        IM_LOGE("Palm: resource check failed model=%s missing",
                DASHBOARD_PALM_MODEL_PATH);
    }
}

static error_code_t palm_check_start_resources(void)
{
    struct stat st;

    if (multiobjectdet_get_version_info() != MULTIOBJECTDET_VERSION_NUM) {
        IM_LOGE("Palm: start blocked: multiobjectDet version mismatch "
                "lib=0x%08x header=0x%08x",
                (unsigned)multiobjectdet_get_version_info(),
                (unsigned)MULTIOBJECTDET_VERSION_NUM);
        return IM_ERR_UNSUPPORTED;
    }
    if (!dashboard_tnpu_manager_is_ready()) {
        IM_LOGE("Palm: start blocked: shared TNPU is not ready");
        return IM_ERR_NOT_READY;
    }
    if ((stat(DASHBOARD_PALM_MODEL_PATH, &st) == 0) &&
        S_ISREG(st.st_mode) && (st.st_size > 0)) {
        IM_LOGI("Palm: start resources ready model=%s (%u bytes)",
                DASHBOARD_PALM_MODEL_PATH, (unsigned)st.st_size);
        return IM_OK;
    }
    IM_LOGE("Palm: start blocked: model missing path=%s",
            DASHBOARD_PALM_MODEL_PATH);
    return IM_ERR_NOT_FOUND;
}

static void palm_release_model(void)
{
    if (s_palm.gesture != NULL) {
        if (s_palm.model_ready) {
            s_palm.gesture->exit(s_palm.gesture);
        }
        MultiobjectDetInterfaceExit(s_palm.gesture);
        s_palm.gesture = NULL;
    }
    s_palm.model_ready = false;
    if (s_palm.model_buffer != NULL) {
        (void)sys_cache_free(s_palm.model_buffer);
        s_palm.model_buffer = NULL;
        s_palm.model_size = 0U;
    }
}

static error_code_t palm_initialize_camera(void)
{
    camera_sensor_ops_t sensor_ops;
    camera_sensor_port_config_t port_config;
    camera_device_t *camera;
    error_code_t ret;

    camera = camera_detect(DASHBOARD_PALM_CAMERA_INDEX);
    if (camera == NULL) {
        ret = board_camera_get_sensor_ops(DASHBOARD_PALM_CAMERA_INDEX,
                                          &sensor_ops);
        if (ret != IM_OK) {
            return ret;
        }
        ret = board_camera_configure(DASHBOARD_PALM_CAMERA_INDEX, &port_config);
        if (ret != IM_OK) {
            return ret;
        }
        ret = camera_register_device(DASHBOARD_PALM_CAMERA_INDEX,
                                     &sensor_ops, &port_config);
        if ((ret != IM_OK) && (ret != IM_ERR_ALREADY_REGISTERED)) {
            return ret;
        }
        camera = camera_detect(DASHBOARD_PALM_CAMERA_INDEX);
    }
    if (camera == NULL) {
        return IM_ERR_NOT_READY;
    }
    s_palm.camera = camera;
    s_palm.camera_registered = true;

    ret = camera_open(camera);
    if (ret != IM_OK) {
        return ret;
    }
    s_palm.camera_opened = true;

    ret = camera_set_format(camera, CAMERA_PIXEL_FORMAT_NV12);
    if (ret != IM_OK) {
        return ret;
    }
    /*
     * SC035's init table is 60 FPS. This reduces frame production to 8 FPS
     * so camera DMA does not compete with dashboard scanout.
     */
    ret = camera_set_fps(camera, DASHBOARD_PALM_TARGET_FPS);
    if (ret != IM_OK) {
        return ret;
    }
    {
        uint32_t actual_fps = 0U;

        ret = camera_get_fps(camera, &actual_fps);
        if ((ret != IM_OK) ||
            (actual_fps != DASHBOARD_PALM_TARGET_FPS)) {
            IM_LOGE("Palm: camera fps mismatch actual=%u target=%u",
                    (unsigned)actual_fps,
                    (unsigned)DASHBOARD_PALM_TARGET_FPS);
            return (ret != IM_OK) ? ret : IM_ERR_UNSUPPORTED;
        }
    }
    ret = camera_start(camera);
    if (ret != IM_OK) {
        return ret;
    }
    s_palm.camera_started = true;
    return IM_OK;
}

static error_code_t palm_recover_camera(void)
{
    error_code_t ret;

    if (s_palm.camera == NULL) {
        return IM_ERR_NOT_READY;
    }
    (void)camera_stop(s_palm.camera);
    s_palm.camera_started = false;
    /* Restart the capture pipe from a clean WDMA/list state; registration and
     * sensor configuration remain valid across this recovery. */
    ret = camera_start(s_palm.camera);
    if (ret == IM_OK) {
        s_palm.camera_started = true;
    }
    return ret;
}

static void palm_release_camera(void)
{
    if (s_palm.camera != NULL) {
        if (s_palm.camera_started) {
            (void)camera_stop(s_palm.camera);
            s_palm.camera_started = false;
        }
        if (s_palm.camera_opened) {
            camera_close(s_palm.camera);
            s_palm.camera_opened = false;
        }
    }
    /*
     * The camera middleware treats registration as firmware-lifetime state.
     * Keep the registration, but clear the open/streaming ownership flags so
     * a later service restart can reuse the same device handle.
     */
    s_palm.camera_registered = false;
}

static bool palm_infer_frame(const camera_frame_info_t *frame_info,
                             bool *detected, float *confidence)
{
    IVSFrame frame;
    multiobjectdet_param_output_t *result = NULL;
    int ret;
    bool found;

    memset(&frame, 0, sizeof(frame));
    frame.index = (int)frame_info->sequence;
    frame.sensor_index = (int)DASHBOARD_PALM_CAMERA_INDEX;
    frame.data = (unsigned char *)frame_info->vaddr;
    frame.width = (int)frame_info->width;
    frame.height = (int)frame_info->height;
    frame.pixfmt = 0;
    frame.timeStamp = (int64_t)frame_info->timestamp_us;

    if (!dashboard_tnpu_manager_inference_lock(
            PALM_INFERENCE_LOCK_TIMEOUT_MS)) {
        palm_lock();
        palm_record_error_locked(IM_ERR_TIMEOUT);
        palm_unlock();
        IM_LOGW("Palm: shared inference lock timeout");
        return false;
    }
    ret = s_palm.gesture->preProcessSync(s_palm.gesture, &frame);
    if (ret < 0) {
        dashboard_tnpu_manager_inference_unlock();
        palm_lock();
        palm_record_error_locked(IM_ERR_IO);
        palm_unlock();
        return false;
    }
    ret = s_palm.gesture->processAsync(s_palm.gesture, &frame);
    if (ret < 0) {
        dashboard_tnpu_manager_inference_unlock();
        palm_lock();
        palm_record_error_locked(IM_ERR_IO);
        palm_unlock();
        return false;
    }
    ret = s_palm.gesture->getResult(s_palm.gesture, (void **)&result);
    if ((ret < 0) || (result == NULL)) {
        /*
         * Once getResult() writes a non-NULL pointer, callers own the result
         * lease even when the same call reports an error. Release it before
         * returning so an exceptional path cannot retain vendor locks.
         */
        if (result != NULL) {
            (void)s_palm.gesture->releaseResult(s_palm.gesture,
                                                (void *)result);
        }
        dashboard_tnpu_manager_inference_unlock();
        palm_lock();
        palm_record_error_locked(IM_ERR_IO);
        palm_unlock();
        return false;
    }
    found = palm_result_has_palm(result, frame.width, frame.height,
                                 confidence);
    (void)s_palm.gesture->releaseResult(s_palm.gesture, (void *)result);
    dashboard_tnpu_manager_inference_unlock();
    *detected = found;
    return true;
}

static void palm_update_debounce(bool detected, float confidence)
{
    bool hit = false;

    palm_lock();
    s_palm.frames++;
    s_palm.last_confidence = confidence;
    if (detected) {
        s_palm.detections++;
        s_palm.absent_streak = 0U;
        if (s_palm.present_streak < DASHBOARD_PALM_STABLE_FRAMES) {
            s_palm.present_streak++;
        }
        if (!s_palm.palm_present &&
            (s_palm.present_streak >= DASHBOARD_PALM_STABLE_FRAMES)) {
            s_palm.palm_present = true;
            s_palm.absent_streak = 0U;
            hit = true;
        }
    } else {
        s_palm.present_streak = 0U;
        if (s_palm.absent_streak < DASHBOARD_PALM_RELEASE_FRAMES) {
            s_palm.absent_streak++;
        }
        if (s_palm.palm_present &&
            (s_palm.absent_streak >= DASHBOARD_PALM_RELEASE_FRAMES)) {
            s_palm.palm_present = false;
            s_palm.present_streak = 0U;
            s_palm.release_events++;
        }
    }
    palm_unlock();

    if (hit) {
        IM_LOGI("Palm: hit confidence=%u", (unsigned)(confidence * 1000.0f));
        palm_deliver_hit();
    }
}

static void palm_worker(void *argument)
{
    (void)argument;
    error_code_t ret;
    uint32_t consecutive_timeouts = 0U;

    palm_log_resource_check();
    IM_LOGI("Palm: worker begin");
    ret = palm_initialize_camera();
    if (ret != IM_OK) {
        IM_LOGE("Palm: camera init failed ret=%d", (int)ret);
        palm_lock();
        palm_record_error_locked(ret);
        palm_unlock();
        goto fail;
    }
    ret = palm_initialize_model();
    if (ret != IM_OK) {
        IM_LOGE("Palm: model init failed ret=%d", (int)ret);
        palm_lock();
        palm_record_error_locked(ret);
        palm_unlock();
        goto fail;
    }

    palm_lock();
    s_palm.last_error = IM_OK;
    palm_unlock();
    IM_LOGI("Palm: running camera=%u fps=%u stable=%u release=%u",
            (unsigned)DASHBOARD_PALM_CAMERA_INDEX,
            (unsigned)DASHBOARD_PALM_TARGET_FPS,
            (unsigned)DASHBOARD_PALM_STABLE_FRAMES,
            (unsigned)DASHBOARD_PALM_RELEASE_FRAMES);
    {
        camera_frame_info_t first_frame;

        ret = camera_wait_frame_info(s_palm.camera, &first_frame,
                                     PALM_FIRST_FRAME_TIMEOUT_MS);
        if (ret != IM_OK) {
            palm_lock();
            palm_record_error_locked(ret);
            palm_unlock();
            IM_LOGE("Palm: first frame unavailable ret=%d", (int)ret);
            goto fail;
        }
        (void)camera_put_frame(s_palm.camera, first_frame.vaddr);
    }

    while (!palm_stop_requested()) {
        camera_frame_info_t frame_info;
        bool detected = false;
        float confidence = 0.0f;
        bool inferred;

        ret = camera_wait_frame_info(s_palm.camera, &frame_info,
                                     PALM_FRAME_WAIT_MS);
        if (ret == IM_ERR_TIMEOUT) {
            palm_lock();
            s_palm.frame_timeouts++;
            palm_unlock();
            consecutive_timeouts++;
            if (consecutive_timeouts >= PALM_RECOVERY_TIMEOUTS) {
                ret = palm_recover_camera();
                consecutive_timeouts = 0U;
                palm_lock();
                s_palm.recoveries++;
                if (ret != IM_OK) {
                    palm_record_error_locked(ret);
                }
                palm_unlock();
                if (ret != IM_OK) {
                    os_semaphore_wait_timeout(&s_palm.wake,
                                              PALM_RECOVERY_DELAY_MS);
                }
            }
            continue;
        }
        if (ret == IM_ERR_BUSY) {
            os_semaphore_wait_timeout(&s_palm.wake, 10U);
            continue;
        }
        if (ret != IM_OK) {
            palm_lock();
            palm_record_error_locked(ret);
            palm_unlock();
            os_semaphore_wait_timeout(&s_palm.wake, 20U);
            continue;
        }
        consecutive_timeouts = 0U;
        inferred = palm_infer_frame(&frame_info, &detected, &confidence);
        (void)camera_put_frame(s_palm.camera, frame_info.vaddr);
        if (!inferred) {
            continue;
        }
        palm_update_debounce(detected, confidence);
    }

    palm_lock();
    s_palm.running = false;
    palm_unlock();
    palm_release_model();
    palm_release_camera();
    os_thread_delete(NULL);

fail:
    palm_lock();
    s_palm.running = false;
    palm_unlock();
    palm_release_model();
    palm_release_camera();
    os_thread_delete(NULL);
}

error_code_t dashboard_palm_service_start(void)
{
    thread_ptr_t worker;
    error_code_t ret;

    if (!s_palm.lock_ready) {
        memset(&s_palm, 0, sizeof(s_palm));
        os_mutex_init(&s_palm.lock);
        s_palm.lock_ready = true;
        if (os_semaphore_init(&s_palm.wake, 0U) != 0) {
            os_mutex_uninit(&s_palm.lock);
            s_palm.lock_ready = false;
            return IM_ERR_NO_MEMORY;
        }
        s_palm.wake_ready = true;
    }

    palm_lock();
    if (s_palm.running) {
        palm_unlock();
        return IM_OK;
    }
    ret = palm_check_start_resources();
    if (ret != IM_OK) {
        s_palm.last_error = (int32_t)ret;
        palm_unlock();
        return ret;
    }
    s_palm.running = true;
    s_palm.stop_requested = false;
    s_palm.palm_present = false;
    s_palm.present_streak = 0U;
    s_palm.absent_streak = 0U;
    s_palm.recoveries = 0U;
    s_palm.errors = 0U;
    s_palm.last_error = IM_OK;
    palm_unlock();

    worker = os_thread_create("dashboard-palm", PALM_WORKER_STACK_BYTES,
                              palm_worker, NULL);
    if (worker == NULL) {
        palm_lock();
        s_palm.running = false;
        palm_record_error_locked(IM_ERR_NO_MEMORY);
        palm_unlock();
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(worker, OS_priority_normal);
    palm_lock();
    s_palm.worker = worker;
    palm_unlock();
    IM_LOGI("Palm: service starting stack=%u",
            (unsigned)PALM_WORKER_STACK_BYTES);
    return IM_OK;
}

void dashboard_palm_service_stop(void)
{
    thread_ptr_t worker;
    uint64_t start_us;

    if (!s_palm.lock_ready) {
        return;
    }
    palm_lock();
    s_palm.stop_requested = true;
    worker = s_palm.worker;
    palm_unlock();
    palm_wake();
    if (worker == NULL) {
        return;
    }

    start_us = sys_time_get_us();
    for (;;) {
        bool running;

        palm_lock();
        running = s_palm.running;
        palm_unlock();
        if (!running) {
            break;
        }
        if ((sys_time_get_us() - start_us) >=
            ((uint64_t)PALM_STOP_WAIT_MS * 1000ULL)) {
            palm_lock();
            palm_record_error_locked(IM_ERR_TIMEOUT);
            palm_unlock();
            IM_LOGW("Palm: stop timed out");
            return;
        }
        os_msleep(10U);
    }
    if (os_thread_join(worker, NULL) == 0) {
        palm_lock();
        if (s_palm.worker == worker) {
            s_palm.worker = NULL;
        }
        palm_unlock();
    }
}

void dashboard_palm_service_set_callback(
    dashboard_palm_hit_callback_t callback, void *user_data)
{
    if (!s_palm.lock_ready) {
        memset(&s_palm, 0, sizeof(s_palm));
        os_mutex_init(&s_palm.lock);
        s_palm.lock_ready = true;
    }
    palm_lock();
    s_palm.callback = callback;
    s_palm.callback_user_data = user_data;
    palm_unlock();
}

void dashboard_palm_service_get_status(dashboard_palm_status_t *status)
{
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof(*status));
    status->state = DASHBOARD_PALM_STOPPED;
    status->stable_frames_required = DASHBOARD_PALM_STABLE_FRAMES;
    status->release_frames_required = DASHBOARD_PALM_RELEASE_FRAMES;
    status->target_fps = DASHBOARD_PALM_TARGET_FPS;
    if (!s_palm.lock_ready) {
        return;
    }
    palm_lock();
    if (s_palm.running) {
        status->state = s_palm.model_ready ? DASHBOARD_PALM_RUNNING :
                                            DASHBOARD_PALM_STARTING;
    } else if (s_palm.last_error != IM_OK) {
        status->state = DASHBOARD_PALM_ERROR;
    }
    status->palm_present = s_palm.palm_present;
    status->frames = s_palm.frames;
    status->detections = s_palm.detections;
    status->present_events = s_palm.present_events;
    status->release_events = s_palm.release_events;
    status->frame_timeouts = s_palm.frame_timeouts;
    status->recoveries = s_palm.recoveries;
    status->errors = s_palm.errors;
    status->last_error = s_palm.last_error;
    status->last_confidence = s_palm.last_confidence;
    palm_unlock();
}

void dashboard_palm_service_deinit(void)
{
    if (!s_palm.lock_ready) {
        return;
    }
    dashboard_palm_service_stop();
    if (s_palm.worker != NULL) {
        return;
    }
    palm_lock();
    s_palm.callback = NULL;
    s_palm.callback_user_data = NULL;
    palm_unlock();
    if (s_palm.wake_ready) {
        os_semaphore_uninit(&s_palm.wake);
        s_palm.wake_ready = false;
    }
    os_mutex_uninit(&s_palm.lock);
    memset(&s_palm, 0, sizeof(s_palm));
}
