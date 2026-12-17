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
        IM_LOGI("G32S105 dashboard started");
    } else {
        IM_LOGE("G32S105 dashboard failed ret=%d", (int)ret);
    }
    return (int)ret;
}
