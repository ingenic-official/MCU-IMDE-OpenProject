/**
 * @file dashboard_fs_sd.c
 * @brief LVGL "S:" filesystem adapter backed by the SDK DFS SD mount.
 *
 * The MSC stack already mounts the card as /sdcard through DFS. Registering
 * LVGL's stock FatFS driver would open the same FatFs volume a second time, so
 * this adapter forwards LVGL file operations through the existing DFS POSIX
 * API. The card remains optional and all paths are absolute below /sdcard.
 */
#include "lvgl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "dashboard_fs_sd.h"
#include "dashboard_sd.h"
#include "dfs_posix.h"

#define DASHBOARD_SD_DRIVE_LETTER 'S'
typedef struct {
    int fd;
} dashboard_sd_file_t;

typedef struct {
    DIR *dir;
} dashboard_sd_dir_t;

static lv_fs_drv_t s_sd_fs_driver;

static bool dashboard_sd_fs_ready(lv_fs_drv_t *driver)
{
    (void)driver;
    return dashboard_sd_is_ready();
}

static bool dashboard_sd_build_path(const char *path, char *out,
                                    size_t out_size)
{
    char mount_path[DFS_PATH_MAX];
    int written;

    if (!dashboard_sd_mount_path(mount_path, sizeof(mount_path))) {
        return false;
    }
    while ((path != NULL) && (*path == '/')) {
        path++;
    }
    if ((path == NULL) || (*path == '\0')) {
        written = snprintf(out, out_size, "%s", mount_path);
    } else {
        written = snprintf(out, out_size, "%s/%s", mount_path, path);
    }
    return (written >= 0) && ((size_t)written < out_size);
}

static void *dashboard_sd_fs_open(lv_fs_drv_t *driver, const char *path,
                                  lv_fs_mode_t mode)
{
    dashboard_sd_file_t *file;
    char full_path[DFS_PATH_MAX];
    int flags = O_RDONLY;

    (void)driver;
    if (!dashboard_sd_is_ready() || (path == NULL)) {
        return NULL;
    }
    if (mode == LV_FS_MODE_WR) {
        flags = O_WRONLY | O_CREAT;
    } else if (mode == (LV_FS_MODE_RD | LV_FS_MODE_WR)) {
        flags = O_RDWR | O_CREAT;
    }
    if (!dashboard_sd_build_path(path, full_path, sizeof(full_path))) {
        return NULL;
    }
    file = lv_malloc(sizeof(*file));
    if (file == NULL) {
        return NULL;
    }
    file->fd = open(full_path, flags);
    if (file->fd < 0) {
        lv_free(file);
        return NULL;
    }
    return file;
}

static lv_fs_res_t dashboard_sd_fs_close(lv_fs_drv_t *driver, void *file_p)
{
    dashboard_sd_file_t *file = file_p;
    lv_fs_res_t result = LV_FS_RES_OK;

    (void)driver;
    if (file == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    if (close(file->fd) != 0) {
        result = LV_FS_RES_UNKNOWN;
    }
    lv_free(file);
    return result;
}

static lv_fs_res_t dashboard_sd_fs_read(lv_fs_drv_t *driver, void *file_p,
                                        void *buf, uint32_t btr,
                                        uint32_t *br)
{
    dashboard_sd_file_t *file = file_p;
    int result;

    (void)driver;
    if ((file == NULL) || (buf == NULL) || (br == NULL)) {
        return LV_FS_RES_INV_PARAM;
    }
    result = read(file->fd, buf, btr);
    if (result < 0) {
        *br = 0U;
        return LV_FS_RES_UNKNOWN;
    }
    *br = (uint32_t)result;
    return LV_FS_RES_OK;
}

static lv_fs_res_t dashboard_sd_fs_write(lv_fs_drv_t *driver, void *file_p,
                                         const void *buf, uint32_t btw,
                                         uint32_t *bw)
{
    dashboard_sd_file_t *file = file_p;
    int result;

    (void)driver;
    if ((file == NULL) || (buf == NULL) || (bw == NULL)) {
        return LV_FS_RES_INV_PARAM;
    }
    result = write(file->fd, buf, btw);
    if (result < 0) {
        *bw = 0U;
        return LV_FS_RES_UNKNOWN;
    }
    *bw = (uint32_t)result;
    return LV_FS_RES_OK;
}

static lv_fs_res_t dashboard_sd_fs_seek(lv_fs_drv_t *driver, void *file_p,
                                        uint32_t pos, lv_fs_whence_t whence)
{
    dashboard_sd_file_t *file = file_p;
    int origin;

    (void)driver;
    if (file == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    origin = (whence == LV_FS_SEEK_SET) ? SEEK_SET :
             ((whence == LV_FS_SEEK_CUR) ? SEEK_CUR : SEEK_END);
    return (lseek(file->fd, (off_t)pos, origin) < 0) ?
           LV_FS_RES_UNKNOWN : LV_FS_RES_OK;
}

static lv_fs_res_t dashboard_sd_fs_tell(lv_fs_drv_t *driver, void *file_p,
                                        uint32_t *pos_p)
{
    dashboard_sd_file_t *file = file_p;
    off_t pos;

    (void)driver;
    if ((file == NULL) || (pos_p == NULL)) {
        return LV_FS_RES_INV_PARAM;
    }
    pos = lseek(file->fd, 0, SEEK_CUR);
    if (pos < 0) {
        return LV_FS_RES_UNKNOWN;
    }
    *pos_p = (uint32_t)pos;
    return LV_FS_RES_OK;
}

static void *dashboard_sd_fs_dir_open(lv_fs_drv_t *driver, const char *path)
{
    dashboard_sd_dir_t *directory;
    char full_path[DFS_PATH_MAX];

    (void)driver;
    if ((!dashboard_sd_is_ready()) || (path == NULL) ||
        (!dashboard_sd_build_path(path, full_path, sizeof(full_path)))) {
        return NULL;
    }
    directory = lv_malloc(sizeof(*directory));
    if (directory == NULL) {
        return NULL;
    }
    directory->dir = opendir(full_path);
    if (directory->dir == NULL) {
        lv_free(directory);
        return NULL;
    }
    return directory;
}

static lv_fs_res_t dashboard_sd_fs_dir_read(lv_fs_drv_t *driver,
                                            void *dir_p, char *fn,
                                            uint32_t fn_len)
{
    dashboard_sd_dir_t *directory = dir_p;
    struct dirent *entry;

    (void)driver;
    if ((directory == NULL) || (directory->dir == NULL) ||
        (fn == NULL) || (fn_len == 0U)) {
        return LV_FS_RES_INV_PARAM;
    }
    do {
        entry = readdir(directory->dir);
        if (entry == NULL) {
            fn[0] = '\0';
            return LV_FS_RES_OK;
        }
        if ((strcmp(entry->d_name, ".") == 0) ||
            (strcmp(entry->d_name, "..") == 0)) {
            continue;
        }
        break;
    } while (true);

    if (((size_t)entry->d_namlen +
         ((entry->d_type == DT_DIR) ? 2U : 1U)) > fn_len) {
        fn[0] = '\0';
        return LV_FS_RES_INV_PARAM;
    }
    if (entry->d_type == DT_DIR) {
        fn[0] = '/';
        memcpy(fn + 1, entry->d_name, (size_t)entry->d_namlen);
        fn[entry->d_namlen + 1U] = '\0';
    } else {
        memcpy(fn, entry->d_name, (size_t)entry->d_namlen);
        fn[entry->d_namlen] = '\0';
    }
    return LV_FS_RES_OK;
}

static lv_fs_res_t dashboard_sd_fs_dir_close(lv_fs_drv_t *driver,
                                             void *dir_p)
{
    dashboard_sd_dir_t *directory = dir_p;
    lv_fs_res_t result = LV_FS_RES_OK;

    (void)driver;
    if ((directory == NULL) || (directory->dir == NULL)) {
        return LV_FS_RES_INV_PARAM;
    }
    if (closedir(directory->dir) != 0) {
        result = LV_FS_RES_UNKNOWN;
    }
    lv_free(directory);
    return result;
}

error_code_t dashboard_fs_sd_register(void)
{
    if (lv_fs_get_drv(DASHBOARD_SD_DRIVE_LETTER) != NULL) {
        return IM_OK;
    }
    lv_fs_drv_init(&s_sd_fs_driver);
    s_sd_fs_driver.letter = DASHBOARD_SD_DRIVE_LETTER;
    s_sd_fs_driver.ready_cb = dashboard_sd_fs_ready;
    s_sd_fs_driver.open_cb = dashboard_sd_fs_open;
    s_sd_fs_driver.close_cb = dashboard_sd_fs_close;
    s_sd_fs_driver.read_cb = dashboard_sd_fs_read;
    s_sd_fs_driver.write_cb = dashboard_sd_fs_write;
    s_sd_fs_driver.seek_cb = dashboard_sd_fs_seek;
    s_sd_fs_driver.tell_cb = dashboard_sd_fs_tell;
    s_sd_fs_driver.dir_open_cb = dashboard_sd_fs_dir_open;
    s_sd_fs_driver.dir_read_cb = dashboard_sd_fs_dir_read;
    s_sd_fs_driver.dir_close_cb = dashboard_sd_fs_dir_close;
    lv_fs_drv_register(&s_sd_fs_driver);
    if (lv_fs_get_drv(DASHBOARD_SD_DRIVE_LETTER) == NULL) {
        dashboard_sd_set_fs_drive_ready(false);
        return IM_ERR_NO_MEMORY;
    }
    dashboard_sd_set_fs_drive_ready(true);
    return IM_OK;
}
