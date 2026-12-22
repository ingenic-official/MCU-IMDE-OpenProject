/**
 * @brief POSIX/DFS bridge for LVGL 9 file-backed images and binary fonts.
 *
 * The SDK DFS headers expose the POSIX subset under dfs_posix.h. Keep the
 * implementation local to the product override so LVGL does not depend on
 * libc's stdio layout or errno values.
 */
#include "lvgl.h"

#if LV_USE_FS_POSIX

#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include "dfs_posix.h"
#include "../../../src/core/lv_global.h"
#include "lv_fsdrv.h"

#if !LV_FS_IS_VALID_LETTER(LV_FS_POSIX_LETTER)
#error "Invalid LVGL POSIX filesystem letter"
#endif

#define FILEP2FD(file_p) ((lv_uintptr_t)(file_p) - 1U)
#define FD2FILEP(fd) ((void *)((lv_uintptr_t)(fd) + 1U))
#define PATH_BUFFER_COUNT 2U

static const char *resolve_path(const char *path)
{
    static char buffer[PATH_BUFFER_COUNT][LV_FS_MAX_PATH_LEN];
    static uint32_t next_buffer;
    char *out = buffer[next_buffer];

    next_buffer = (next_buffer + 1U) % PATH_BUFFER_COUNT;
    (void)lv_snprintf(out, LV_FS_MAX_PATH_LEN, LV_FS_POSIX_PATH "%s",
                      (path != NULL) ? path : "");
    return out;
}

static void *fs_open(lv_fs_drv_t *drv, const char *path,
                     lv_fs_mode_t mode)
{
    int flags;
    int fd;

    LV_UNUSED(drv);
    flags = (mode == LV_FS_MODE_WR) ? (O_WRONLY | O_CREAT) :
            (mode == LV_FS_MODE_RD) ? O_RDONLY : (O_RDWR | O_CREAT);
    fd = open(resolve_path(path), flags, 0666);
    return (fd < 0) ? NULL : FD2FILEP(fd);
}

static lv_fs_res_t fs_close(lv_fs_drv_t *drv, void *file_p)
{
    LV_UNUSED(drv);
    return (close((int)FILEP2FD(file_p)) < 0) ?
        LV_FS_RES_FS_ERR : LV_FS_RES_OK;
}

static lv_fs_res_t fs_read(lv_fs_drv_t *drv, void *file_p, void *buf,
                           uint32_t btr, uint32_t *br)
{
    ssize_t result;

    LV_UNUSED(drv);
    result = read((int)FILEP2FD(file_p), buf, btr);
    if (result < 0) {
        return LV_FS_RES_FS_ERR;
    }
    if (br != NULL) {
        *br = (uint32_t)result;
    }
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_write(lv_fs_drv_t *drv, void *file_p,
                            const void *buf, uint32_t btw, uint32_t *bw)
{
    ssize_t result;

    LV_UNUSED(drv);
    result = write((int)FILEP2FD(file_p), buf, btw);
    if (result < 0) {
        return LV_FS_RES_FS_ERR;
    }
    if (bw != NULL) {
        *bw = (uint32_t)result;
    }
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_seek(lv_fs_drv_t *drv, void *file_p,
                           uint32_t pos, lv_fs_whence_t whence)
{
    int flag;
    off_t result;

    LV_UNUSED(drv);
    switch (whence) {
    case LV_FS_SEEK_SET:
        flag = SEEK_SET;
        break;
    case LV_FS_SEEK_CUR:
        flag = SEEK_CUR;
        break;
    case LV_FS_SEEK_END:
        flag = SEEK_END;
        break;
    default:
        return LV_FS_RES_INV_PARAM;
    }
    result = lseek((int)FILEP2FD(file_p), (off_t)pos, flag);
    return (result < 0) ? LV_FS_RES_FS_ERR : LV_FS_RES_OK;
}

static lv_fs_res_t fs_tell(lv_fs_drv_t *drv, void *file_p,
                           uint32_t *pos_p)
{
    off_t result;

    LV_UNUSED(drv);
    result = lseek((int)FILEP2FD(file_p), 0, SEEK_CUR);
    if (result < 0) {
        return LV_FS_RES_FS_ERR;
    }
    *pos_p = (uint32_t)result;
    return LV_FS_RES_OK;
}

static void *fs_dir_open(lv_fs_drv_t *drv, const char *path)
{
    LV_UNUSED(drv);
    return opendir(resolve_path(path));
}

static lv_fs_res_t fs_dir_read(lv_fs_drv_t *drv, void *dir_p,
                               char *fn, uint32_t fn_len)
{
    struct dirent *entry;

    LV_UNUSED(drv);
    entry = readdir((DIR *)dir_p);
    if (entry == NULL) {
        fn[0] = '\0';
        return LV_FS_RES_OK;
    }
    (void)lv_snprintf(fn, fn_len, "%s", entry->d_name);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_dir_close(lv_fs_drv_t *drv, void *dir_p)
{
    LV_UNUSED(drv);
    return (closedir((DIR *)dir_p) < 0) ?
        LV_FS_RES_FS_ERR : LV_FS_RES_OK;
}

void lv_fs_posix_init(void)
{
    lv_fs_drv_t *driver = &(LV_GLOBAL_DEFAULT()->posix_fs_drv);

    lv_fs_drv_init(driver);
    driver->letter = LV_FS_POSIX_LETTER;
    driver->cache_size = LV_FS_POSIX_CACHE_SIZE;
    driver->open_cb = fs_open;
    driver->close_cb = fs_close;
    driver->read_cb = fs_read;
    driver->write_cb = fs_write;
    driver->seek_cb = fs_seek;
    driver->tell_cb = fs_tell;
    driver->dir_close_cb = fs_dir_close;
    driver->dir_open_cb = fs_dir_open;
    driver->dir_read_cb = fs_dir_read;
    lv_fs_drv_register(driver);
}

#endif
