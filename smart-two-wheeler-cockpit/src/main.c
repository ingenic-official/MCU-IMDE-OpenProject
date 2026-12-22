/**
 * @file main.c
 * @brief G32S105 LVGL dashboard application entry point.
 */
#include "im_error.h"
#include "im_log.h"

error_code_t dashboard_run(void);

int main(void)
{
    const error_code_t ret = dashboard_run();

    if (ret == IM_OK) {
        IM_LOGI("Smart Two-Wheeler Cockpit started");
    } else {
        IM_LOGE("Smart Two-Wheeler Cockpit failed ret=%d", (int)ret);
    }
    return (int)ret;
}
