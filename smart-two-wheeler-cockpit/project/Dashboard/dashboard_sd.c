/**
 * @file dashboard_sd.c
 * @brief Optional SD resource storage for the dashboard.
 *
 * SD is a cold-storage resource. The default dashboard, fonts and telemetry
 * remain fully available when no card is fitted, the card is unreadable, or
 * the removable-media stack fails to start. A future theme/log worker may
 * access the mount only after this manager reports it ready.
 */
#include "dashboard_sd.h"

#include "board_msc.h"
#include "dfs_fs.h"
#include "filesystem_init.h"
#include "im_dfs_msc.h"
#include "im_log.h"
#include "im_msc.h"
#include "im_time.h"
#include "os.h"
#include "os/thread.h"

#include <string.h>

#define DASHBOARD_SD_CTRL       0U
#define DASHBOARD_SD_POLL_MS    1000U
#define DASHBOARD_SD_STACK      (3U * 1024U)

static thread_ptr_t s_sd_thread;
static bool s_started;
static volatile bool s_mounted;
static volatile bool s_fs_drive_ready;
static char s_mount_path[DFS_PATH_MAX];

static void dashboard_sd_mount_if_present(void)
{
    char mount_path[DFS_PATH_MAX];
    device_t device;

    device = device_find("mscblk0p0");
    if (device == NULL) {
        s_mounted = false;
        s_mount_path[0] = '\0';
        return;
    }
    if (dfs_filesystem_mounted_path_copy(device, mount_path,
                                         sizeof(mount_path)) == IM_OK) {
        if (!s_mounted || strcmp(s_mount_path, mount_path) != 0) {
            (void)strncpy(s_mount_path, mount_path,
                          sizeof(s_mount_path) - 1U);
            s_mount_path[sizeof(s_mount_path) - 1U] = '\0';
            IM_LOGI("Dashboard: SD ready at %s", s_mount_path);
        }
        s_mounted = true;
        return;
    }
    if (im_dfs_msc_mount(&(const im_dfs_msc_mount_cfg_t){
            .device_name = "mscblk0p0",
            .mount_path = "/sdcard",
            .fs_type = "elm",
            .flags = 0U,
            .data = NULL,
        }) == IM_OK) {
        (void)strncpy(s_mount_path, "/sdcard",
                      sizeof(s_mount_path) - 1U);
        s_mount_path[sizeof(s_mount_path) - 1U] = '\0';
        s_mounted = true;
        IM_LOGI("Dashboard: SD ready at /sdcard");
        return;
    }
    s_mounted = false;
    s_mount_path[0] = '\0';
}

static void dashboard_sd_task(void *argument)
{
    error_code_t status;
    uint32_t retry_count = 0U;

    (void)argument;
    for (;;) {
        status = im_msc_device_start_with_dma(
            DASHBOARD_SD_CTRL, HAL_MSC_DMA_ADMA2_IRQ);
        if (status == IM_OK) {
            break;
        }
        if ((retry_count++ % 30U) == 0U) {
            IM_LOGW("Dashboard: SD controller not ready ret=%d; retrying",
                    (int)status);
        }
        os_msleep(DASHBOARD_SD_POLL_MS);
    }
    for (;;) {
        (void)file_system_init();
        dashboard_sd_mount_if_present();
        os_msleep(DASHBOARD_SD_POLL_MS);
    }
}

error_code_t dashboard_sd_start(void)
{
    error_code_t status;

    os_enter_critical();
    if (s_started) {
        os_exit_critical();
        return IM_OK;
    }
    s_started = true;
    os_exit_critical();

    status = board_msc_register_devices();

    if ((status != IM_OK) && (status != IM_ERR_ALREADY_REGISTERED)) {
        IM_LOGW("Dashboard: SD registration unavailable ret=%d", (int)status);
        os_enter_critical();
        s_started = false;
        os_exit_critical();
        return status;
    }
    /*
     * Start the controller asynchronously. A missing socket or card must not
     * delay display bring-up.
     */
    s_sd_thread = os_thread_create("dashboard-sd", DASHBOARD_SD_STACK,
                                   dashboard_sd_task, NULL);
    if (s_sd_thread == NULL) {
        os_enter_critical();
        s_started = false;
        os_exit_critical();
        return IM_ERR_NO_MEMORY;
    }
    os_thread_set_priority(s_sd_thread, OS_priority_low);
    return IM_OK;
}

bool dashboard_sd_is_ready(void)
{
    return s_mounted;
}

bool dashboard_sd_mount_path(char *path, size_t path_size)
{
    bool mounted;
    size_t length;

    if ((path == NULL) || (path_size == 0U)) {
        return false;
    }
    os_enter_critical();
    mounted = s_mounted;
    if (!mounted) {
        os_exit_critical();
        return false;
    }
    length = strlen(s_mount_path);
    if ((length == 0U) || (length >= path_size)) {
        os_exit_critical();
        return false;
    }
    memcpy(path, s_mount_path, length + 1U);
    os_exit_critical();
    return true;
}

bool dashboard_sd_wait_ready(uint32_t timeout_ms)
{
    const uint64_t deadline_us =
        sys_time_get_us() + ((uint64_t)timeout_ms * 1000U);

    while (!s_mounted) {
        if (sys_time_get_us() >= deadline_us) {
            return false;
        }
        os_msleep(10U);
    }
    return true;
}

void dashboard_sd_set_fs_drive_ready(bool ready)
{
    s_fs_drive_ready = ready;
}

bool dashboard_sd_fs_drive_is_ready(void)
{
    return s_fs_drive_ready;
}
