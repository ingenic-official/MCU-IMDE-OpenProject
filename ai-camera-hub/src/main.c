/**
 * @file main.c
 * @brief G32S103 AI camera entry point.
 */
#include "im_config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dfs_posix.h"
#include "filesystem_init.h"
#include "im_error.h"
#include "im_log.h"
#include "im_shell.h"
#include "im_time.h"
#include "ogc_gesture_service.h"
#include "ogc_uvc_service.h"
#include "os/os.h"
#include "v1_cpu.h"

#define AI_CAMERA_IDLE_TICK_MS 1000U

static bool s_camera_started;
static bool s_camera_failure_logged;

static error_code_t ai_camera_data_mount(void)
{
#if defined(CONFIG_DFS_YAFFS) && defined(CONFIG_MIDDLEWARE_SFC_NAND)
    struct stat data_stat;
    error_code_t ret;

    if (stat("/data/tts/tts_model.bin", &data_stat) == 0) {
        IM_LOGI("ai-camera: /data ready");
        return IM_OK;
    }
    ret = im_dfs_mount_point_create("/data");
    if ((ret != IM_OK) && (ret != IM_ERR_ALREADY_EXISTS)) {
        IM_LOGE("ai-camera: create /data failed ret=%d", (int)ret);
        return ret;
    }
    if (dfs_mount("data", "/data", "yaffs", 0U, NULL) != 0) {
        IM_LOGE("ai-camera: mount /data failed");
        return IM_ERR_IO;
    }
    IM_LOGI("ai-camera: /data mounted");
#endif
    return IM_OK;
}

static error_code_t ai_camera_start(void)
{
    error_code_t ret;

    if (ogc_uvc_worker_failed()) {
        s_camera_started = false;
    }
    if (ogc_uvc_background_active() && !ogc_uvc_worker_failed()) {
        s_camera_started = true;
        return IM_OK;
    }
    if (ogc_uvc_background_active() && ogc_uvc_worker_failed()) {
        IM_LOGW("ai-camera: UVC worker stopped in error state; restarting");
        ogc_uvc_stop();
    }
    s_camera_started = false;
    s_camera_failure_logged = false;
    ret = ogc_uvc_start(OGC_UVC_MODE_DUAL);
    if (ret != IM_OK) {
        IM_LOGE("ai-camera: UVC start failed ret=%d", (int)ret);
        return ret;
    }
    s_camera_started = true;
    IM_LOGI("ai-camera: UVC and gesture pipeline started");
    return IM_OK;
}

static void ai_camera_stop(void)
{
    if (!s_camera_started && !ogc_uvc_background_active() &&
        !ogc_uvc_worker_failed()) {
        return;
    }
    ogc_uvc_stop();
    s_camera_started = false;
    s_camera_failure_logged = false;
    IM_LOGI("ai-camera: stopped");
}

#if defined(CONFIG_MIDDLEWARE_SHELL)
static bool ai_camera_parse_u32(const char *text, uint32_t *value)
{
    char *end = NULL;
    unsigned long parsed;

    if ((text == NULL) || (text[0] == '\0') || (value == NULL)) {
        return false;
    }
    parsed = strtoul(text, &end, 10);
    if ((end == text) || (*end != '\0') || (parsed > UINT32_MAX)) {
        return false;
    }
    *value = (uint32_t)parsed;
    return true;
}

static int ai_camera_cam_command(int argc, char *argv[], void *user_ctx)
{
    char status[192];
    error_code_t ret;

    (void)user_ctx;
    if (argc < 2) {
        im_shell_printf("usage: cam <start|stop|status|"
                        "preview-on|preview-off>\r\n");
        return -1;
    }
    if (strcmp(argv[1], "start") == 0) {
        ret = ai_camera_start();
    } else if (strcmp(argv[1], "stop") == 0) {
        ai_camera_stop();
        ret = IM_OK;
    } else if (strcmp(argv[1], "status") == 0) {
        ogc_uvc_status(status, sizeof(status));
        im_shell_printf("%s\r\n", status);
        return 0;
    } else if (strcmp(argv[1], "preview-on") == 0) {
        ret = ogc_uvc_preview_start();
    } else if (strcmp(argv[1], "preview-off") == 0) {
        ogc_uvc_preview_stop();
        ret = IM_OK;
    } else {
        im_shell_printf("usage: cam <start|stop|status|"
                        "preview-on|preview-off>\r\n");
        return -1;
    }
    if (ret != IM_OK) {
        im_shell_printf("cam %s failed ret=%d\r\n",
                        argv[1], (int)ret);
        return -1;
    }
    return 0;
}

static const im_shell_command_t s_cam_command = {
    .name = "cam",
    .usage = "cam <start|stop|status|preview-on|preview-off>",
    .help = "control the USB AI camera pipeline",
    .handler = ai_camera_cam_command,
    .user_ctx = NULL,
};

static int ai_camera_gesture_command(int argc, char *argv[],
                                     void *user_ctx)
{
    char status[192];
    ogc_gesture_trigger_t trigger = OGC_GESTURE_TRIGGER_OK;

    (void)user_ctx;
    if ((argc < 2) || (argc > 5)) {
        im_shell_printf("usage: gesture <test [ok|stop]|"
                        "image [path] [--confirm]|config|"
                        "set <n> <ms> <ms>|status>\r\n");
        return -1;
    }
    if (strcmp(argv[1], "test") == 0) {
        if (argc == 3) {
            if (strcmp(argv[2], "stop") == 0) {
                trigger = OGC_GESTURE_TRIGGER_STOP;
            } else if (strcmp(argv[2], "ok") != 0) {
                im_shell_printf("unknown test gesture: %s\r\n", argv[2]);
                return -1;
            }
        }
        if (!ogc_gesture_test_image_ready()) {
            uint32_t deadline_ms =
                (uint32_t)sys_time_get_ms() + 12000U;

            if (ai_camera_start() != IM_OK) {
                im_shell_printf("gesture test unavailable\r\n");
                return -1;
            }
            while (!ogc_gesture_test_image_ready() &&
                   ((int32_t)(deadline_ms -
                              (uint32_t)sys_time_get_ms()) > 0)) {
                (void)os_thread_wait_timeout(20U);
            }
        }
        if (!ogc_gesture_test_image_ready() ||
            !ogc_gesture_request_test(trigger)) {
            im_shell_printf("gesture test unavailable\r\n");
            return -1;
        }
        return 0;
    }
    if ((strcmp(argv[1], "image") == 0) &&
        ((argc == 2) || (argc == 3) || (argc == 4))) {
        error_code_t ret = ai_camera_start();

        if (ret == IM_OK && !ogc_gesture_test_image_ready()) {
            uint32_t deadline_ms =
                (uint32_t)sys_time_get_ms() + 10000U;

            while (!ogc_gesture_test_image_ready() &&
                   ((int32_t)(deadline_ms -
                              (uint32_t)sys_time_get_ms()) > 0)) {
                (void)os_thread_wait_timeout(20U);
            }
        }
        if (ret == IM_OK) {
            const char *image_path = (argc >= 3) ? argv[2] : "";

            if ((argc == 4) && (strcmp(argv[3], "--confirm") != 0)) {
                im_shell_printf("usage: gesture image [path] [--confirm]\r\n");
                return -1;
            }
            ret = (argc == 4) ?
                  ogc_gesture_test_image_confirm(image_path) :
                  ogc_gesture_test_image(image_path);
        }
        if (ret != IM_OK) {
            im_shell_printf("gesture image failed ret=%d\r\n", (int)ret);
            return -1;
        }
        return 0;
    }
    if ((argc == 2) && (strcmp(argv[1], "status") == 0)) {
        ogc_gesture_status(status, sizeof(status));
        im_shell_printf("%s\r\n", status);
        return 0;
    }
    if ((argc == 2) && (strcmp(argv[1], "config") == 0)) {
        im_shell_printf(
            "gesture config: confirmations=%lu accumulate=%lums "
            "cooldown=%lums\r\n",
            (unsigned long)ogc_gesture_get_confirmations(),
            (unsigned long)ogc_gesture_get_accumulate_ms(),
            (unsigned long)ogc_gesture_get_cooldown_ms());
        return 0;
    }
    if ((argc >= 2) && (strcmp(argv[1], "set") == 0)) {
        uint32_t confirmations;
        uint32_t accumulate_ms;
        uint32_t cooldown_ms;

        if ((argc != 5) ||
            !ai_camera_parse_u32(argv[2], &confirmations) ||
            !ai_camera_parse_u32(argv[3], &accumulate_ms) ||
            !ai_camera_parse_u32(argv[4], &cooldown_ms)) {
            im_shell_printf("usage: gesture set <confirmations> "
                            "<accumulate_ms> <cooldown_ms>\r\n");
            return -1;
        }
        if (!ogc_gesture_set_confirmations(confirmations) ||
            !ogc_gesture_set_accumulate_ms(accumulate_ms) ||
            !ogc_gesture_set_cooldown_ms(cooldown_ms)) {
            im_shell_printf("invalid gesture config: confirmations=1..5 "
                            "accumulate=100..3000 cooldown=0..10000\r\n");
            return -1;
        }
        im_shell_printf("gesture config updated\r\n");
        return 0;
    }
    im_shell_printf("usage: gesture <test [ok|stop]|"
                    "image [path] [--confirm]|config|"
                    "set <n> <ms> <ms>|status>\r\n");
    return -1;
}

static const im_shell_command_t s_gesture_command = {
    .name = "gesture",
    .usage = "gesture <test [ok|stop]|image [path] [--confirm]|"
             "config|set <n> <ms> <ms>|status>",
    .help = "test TTS, configure timing, or show gesture status",
    .handler = ai_camera_gesture_command,
    .user_ctx = NULL,
};

static int ai_camera_voice_command(int argc, char *argv[], void *user_ctx)
{
    char text[96];
    size_t length = 0U;
    int i;

    (void)user_ctx;
    if (argc < 2) {
        im_shell_printf("usage: voice <text...>\r\n");
        return -1;
    }
    for (i = 1; i < argc; i++) {
        int written = snprintf(text + length, sizeof(text) - length,
                               "%s%s", i == 1 ? "" : " ", argv[i]);

        if ((written < 0) ||
            ((size_t)written >= sizeof(text) - length)) {
            im_shell_printf("voice text too long\r\n");
            return -1;
        }
        length += (size_t)written;
    }
    if (!ogc_gesture_request_speak(text)) {
        im_shell_printf("voice unavailable\r\n");
        return -1;
    }
    return 0;
}

static const im_shell_command_t s_voice_command = {
    .name = "voice",
    .usage = "voice <text...>",
    .help = "queue text for the offline TTS voice",
    .handler = ai_camera_voice_command,
    .user_ctx = NULL,
};

error_code_t im_shell_custom_commands_register(void)
{
    error_code_t ret;

    ret = im_shell_register_command(&s_cam_command);
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_shell_register_command(&s_gesture_command);
    if (ret != IM_OK) {
        return ret;
    }
    return im_shell_register_command(&s_voice_command);
}
#endif

int main(void)
{
    error_code_t ret;

    (void)arch_enable_fpu();
    ret = file_system_init();
    if (ret != IM_OK) {
        IM_LOGE("ai-camera: file system init failed ret=%d", (int)ret);
    }
    ret = ai_camera_data_mount();
    if (ret != IM_OK) {
        IM_LOGW("ai-camera: /data unavailable; TTS will report an error");
    }
    ret = ai_camera_start();
    if (ret != IM_OK) {
        IM_LOGE("ai-camera: startup failed ret=%d", (int)ret);
    }

    for (;;) {
        if (ogc_uvc_worker_failed() && !s_camera_failure_logged) {
            IM_LOGE("ai-camera: UVC worker failed; run 'cam stop' then "
                    "'cam start'");
            s_camera_started = false;
            s_camera_failure_logged = true;
        }
        ogc_uvc_poll();
        ogc_gesture_poll();
        os_msleep(AI_CAMERA_IDLE_TICK_MS);
    }
}
