/**
 * @file dashboard_command_service.c
 * @brief Event dispatcher for the palm-presence power trigger.
 */
#include "dashboard_command_service.h"

#include <stdbool.h>
#include <stddef.h>

#include "dashboard_power_service.h"
#if defined(DASHBOARD_HAS_AI_SERVICES)
#include "dashboard_tnpu_manager.h"
#if defined(DASHBOARD_HAS_PALM_SERVICE)
#include "dashboard_palm_service.h"
#endif
#endif
#include "im_log.h"

#if defined(DASHBOARD_HAS_AI_SERVICES)
static void command_power_toggle(const char *source, const char *detail)
{
    const error_code_t ret = dashboard_power_service_toggle();

    IM_LOGI("Command: power toggle source=%s detail=%s ret=%d",
            source, (detail != NULL) ? detail : "-", (int)ret);
}
#endif

#if defined(DASHBOARD_HAS_AI_SERVICES)
#if defined(DASHBOARD_HAS_PALM_SERVICE)
static void command_palm_hit(dashboard_palm_hit_t hit, void *user_data)
{
    (void)user_data;
    if (hit == DASHBOARD_PALM_HIT_PRESENT) {
        command_power_toggle("palm", "present");
    }
}
#endif
#endif

error_code_t dashboard_command_service_start(void)
{
#if !defined(DASHBOARD_HAS_AI_SERVICES)
    IM_LOGI("Command: Palm disabled in this build");
    return IM_OK;
#else
    error_code_t ret;
    bool palm_started = false;

    ret = dashboard_tnpu_manager_init();
    if (ret != IM_OK) {
        return ret;
    }
#if defined(DASHBOARD_HAS_PALM_SERVICE)
    dashboard_palm_service_set_callback(command_palm_hit, NULL);
    ret = dashboard_palm_service_start();
    if (ret != IM_OK) {
        IM_LOGW("Command: palm service unavailable ret=%d", (int)ret);
        dashboard_palm_service_set_callback(NULL, NULL);
    } else {
        palm_started = true;
    }
#endif
    return (palm_started || ret == IM_OK) ? IM_OK : ret;
#endif
}

void dashboard_command_service_deinit(void)
{
#if defined(DASHBOARD_HAS_AI_SERVICES)
    /*
     * Stop every consumer and join its worker before releasing the shared
     * TNPU. Reverse dependency order keeps model/workspace memory valid until
     * the inference workers have quiesced.
     */
#if defined(DASHBOARD_HAS_PALM_SERVICE)
    dashboard_palm_service_stop();
#endif
#if defined(DASHBOARD_HAS_PALM_SERVICE)
    dashboard_palm_service_set_callback(NULL, NULL);
#endif
    dashboard_tnpu_manager_deinit();
#endif
}
