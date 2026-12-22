/**
 * @file dashboard_tnpu_manager.c
 * @brief Process-wide TNPU ownership for the dashboard command service.
 */
#include "dashboard_tnpu_manager.h"

#include "im_log.h"
#include "os/mutex.h"
#include "tnpu_base.h"
#include "v1_cpu.h"

typedef struct {
    mutex_t lock;
    mutex_t inference_lock;
    bool lock_ready;
    bool inference_lock_ready;
    bool initialized;
    bool ready;
    int32_t last_error;
} tnpu_manager_state_t;

static tnpu_manager_state_t s_tnpu;

static void tnpu_manager_lock(void)
{
    if (!s_tnpu.lock_ready) {
        os_mutex_init(&s_tnpu.lock);
        s_tnpu.lock_ready = true;
    }
    os_mutex_lock(&s_tnpu.lock);
}

error_code_t dashboard_tnpu_manager_init(void)
{
    error_code_t ret = IM_OK;

    tnpu_manager_lock();
    if (s_tnpu.initialized) {
        os_mutex_unlock(&s_tnpu.lock);
        return IM_OK;
    }

    os_mutex_init(&s_tnpu.inference_lock);
    s_tnpu.inference_lock_ready = true;

    (void)arch_enable_fpu();
    (void)arch_enable_ingenic_aie_vector();
    if (tnpu_init() != 0) {
        s_tnpu.last_error = IM_ERR_IO;
        ret = IM_ERR_IO;
        IM_LOGE("TNPU: shared init failed");
    } else {
        s_tnpu.initialized = true;
        s_tnpu.ready = true;
        s_tnpu.last_error = IM_OK;
        IM_LOGI("TNPU: shared owner ready");
    }
    os_mutex_unlock(&s_tnpu.lock);
    return ret;
}

void dashboard_tnpu_manager_deinit(void)
{
    if (!s_tnpu.lock_ready) {
        return;
    }
    os_mutex_lock(&s_tnpu.lock);
    if (s_tnpu.initialized) {
        if (s_tnpu.ready) {
            tnpu_deinit();
        }
        s_tnpu.initialized = false;
        s_tnpu.ready = false;
        IM_LOGI("TNPU: shared owner released");
    }
    os_mutex_unlock(&s_tnpu.lock);
}

bool dashboard_tnpu_manager_is_ready(void)
{
    bool ready;

    if (!s_tnpu.lock_ready) {
        return false;
    }
    os_mutex_lock(&s_tnpu.lock);
    ready = s_tnpu.initialized && s_tnpu.ready;
    os_mutex_unlock(&s_tnpu.lock);
    return ready;
}

bool dashboard_tnpu_manager_inference_lock(uint32_t timeout_ms)
{
    bool ready;

    if (!s_tnpu.lock_ready || !s_tnpu.inference_lock_ready) {
        return false;
    }
    os_mutex_lock(&s_tnpu.lock);
    ready = s_tnpu.initialized && s_tnpu.ready;
    os_mutex_unlock(&s_tnpu.lock);
    if (!ready) {
        return false;
    }
    if (os_mutex_lock_timeout(&s_tnpu.inference_lock, timeout_ms) != 0) {
        IM_LOGW("TNPU: inference lock timeout %ums", (unsigned)timeout_ms);
        return false;
    }
    return true;
}

void dashboard_tnpu_manager_inference_unlock(void)
{
    if (s_tnpu.inference_lock_ready) {
        os_mutex_unlock(&s_tnpu.inference_lock);
    }
}
