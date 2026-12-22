#include <dfs.h>
#include <dfs_device.h>
#include <dfs_fs.h>
#include <dfs_file.h>
#include <dfs_posix.h>
#include <stdlib.h>
#include <string.h>

#include "filesystem_init.h"
#include "filesystem_partition.h"
#include "../backends/root_stub/im_dfs_root_stub.h"
#include "im_check.h"
#include "im_error.h"
#include "im_log.h"

#ifdef CONFIG_DFS_ROOT_DEVICE_RAMDISK
#include "../device/ramdisk/ramdisk_partition.h"
#endif
#if defined(CONFIG_DFS_MSC_ADAPTER) && !defined(CONFIG_SMART_TWO_WHEELER_COCKPIT)
#include <im_dfs_msc.h>
#endif
#if defined(CONFIG_MIDDLEWARE_SFC_NOR) || defined(CONFIG_MIDDLEWARE_SFC_NAND)
#include <im_sfc_device.h>
#endif
#ifdef CONFIG_MIDDLEWARE_SFC_NOR
#include <im_mtd_block_device.h>
#endif
#ifdef CONFIG_MIDDLEWARE_SFC_NAND
#include <im_mtd_nand_device.h>
#endif

#define FILESYSTEM_ROOT_DIR             "/"
#define FILESYSTEM_LEGACY_ROOT_DEVICE   "rootfs"
#define FILESYSTEM_TYPE_ELM             "elm"
#define FILESYSTEM_TYPE_YAFFS           "yaffs"

typedef enum {
    FILESYSTEM_INIT_STATE_NOT_STARTED = 0,
    FILESYSTEM_INIT_STATE_INITIALIZING,
    FILESYSTEM_INIT_STATE_WAITING_MSC_ADAPTER,
    FILESYSTEM_INIT_STATE_DONE,
    FILESYSTEM_INIT_STATE_FAILED,
} filesystem_init_state_t;

#ifdef CONFIG_DFS_ROOT_DEVICE_RAMDISK
extern int ramdisk_devices_init(void);
#endif
static error_code_t file_system_init_error_from_ret(int ret)
{
    int err;

    err = (ret < 0) ? -ret : ret;
    if ((err <= IM_OK) || (err >= IM_ERR_CODE_LAST)) {
        return IM_ERR_IO;
    }

    return (error_code_t)err;
}

int file_system_create_device_mount_point(const char *dir_name)
{
    DIR *dir;
    int ret = -1;
    int try_count;

    for (try_count = 0; try_count < 2; try_count++) {
        dir = opendir(dir_name);
        if (dir != NULL) {
            closedir(dir);
            return 0;
        }

        if (try_count != 0) {
            break;
        }

        ret = mkdir(dir_name, 0666);
        if (ret < 0) {
            IM_LOGE("create dir %s failed ret=%d error=%d", dir_name, ret, im_dfs_get_errno());
            return -1;
        }
    }

    IM_LOGE("open dir %s failed error=%d", dir_name, im_dfs_get_errno());
    return -1;
}

int file_system_destroy_device_mount_point(const char *dir_name)
{
    return rmdir(dir_name);
}

error_code_t im_dfs_mount_point_create(const char *path)
{
    DIR *dir;
    int ret;

    if (im_dfs_root_stub_is_mounted())
        return im_dfs_root_stub_mount_point_create(path);
    dir = opendir(path);
    if (dir != NULL) {
        closedir(dir);
        return IM_ERR_ALREADY_EXISTS;
    }
    if (im_dfs_get_errno() != -IM_ERR_NOT_FOUND)
        return file_system_init_error_from_ret(im_dfs_get_errno());
    ret = file_system_create_device_mount_point(path);
    return ret == 0 ? IM_OK :
        file_system_init_error_from_ret(im_dfs_get_errno());
}

error_code_t im_dfs_mount_point_remove(const char *path)
{
    int ret;

    if (im_dfs_root_stub_is_mounted())
        return im_dfs_root_stub_mount_point_remove(path);
    ret = file_system_destroy_device_mount_point(path);
    return ret == 0 ? IM_OK :
        file_system_init_error_from_ret(im_dfs_get_errno());
}

#if defined(CONFIG_DFS_ROOT_DEVICE_RAMDISK) || \
    defined(CONFIG_DFS_ROOT_DEVICE_FLASH) || \
    defined(CONFIG_DFS_ROOT_DEVICE_STUB) || \
    (defined(CONFIG_DFS_YAFFS) && defined(CONFIG_MIDDLEWARE_SFC_NAND))
static int file_system_mount_partition_resource(const char *name,
                                                const char *fs_type,
                                                enum format_filesystem_type format)
{
    char mount_dir[128];
    const char *part_name;
    unsigned long rwflag = 0U;
    int ret;

    IM_INTERNAL_CHECK_RETURN(IM_CHECK_SCOPE_INTERNAL, name != NULL,
                             -IM_ERR_INVALID_PARAM);

    part_name = name;
#if defined(CONFIG_DFS_YAFFS) && defined(CONFIG_MIDDLEWARE_SFC_NAND)
    /* Product policy: /fs holds immutable display/audio/model resources.
     * Keep its mount read-only so YAFFS never checkpoints or runs GC against
     * the factory image; /data remains writable for runtime state. */
    if ((strcmp(fs_type, FILESYSTEM_TYPE_YAFFS) == 0) &&
        (strcmp(part_name, "fs") == 0)) {
        rwflag = 1U;
    }
#endif
    memset(mount_dir, 0x00, sizeof(mount_dir));
    ret = snprintf(mount_dir, sizeof(mount_dir), "/%s", part_name);
    if ((ret < 0) || ((size_t)ret >= sizeof(mount_dir))) {
        IM_LOGE("mount point path for %s is too long", part_name);
        return -IM_ERR_INVALID_PARAM;
    }

    ret = (int)im_dfs_mount_point_create(mount_dir);
    if ((ret != (int)IM_OK) && (ret != (int)IM_ERR_ALREADY_EXISTS)) {
        IM_LOGE("create mount point(%s) failed ret=%d", mount_dir, ret);
        return ret;
    }

    ret = mount_fs(mount_dir, part_name, fs_type, rwflag, NULL, format);
    if (ret < 0) {
        IM_LOGE("mount file system [%s] on dir [%s] failed",
                part_name, mount_dir);
        (void)im_dfs_mount_point_remove(mount_dir);
        return ret;
    }

    return 0;
}

#if defined(CONFIG_DFS_ROOT_DEVICE_RAMDISK) || \
    defined(CONFIG_DFS_ROOT_DEVICE_FLASH) || \
    defined(CONFIG_DFS_ROOT_DEVICE_STUB) || \
    (defined(CONFIG_DFS_YAFFS) && defined(CONFIG_MIDDLEWARE_SFC_NAND))
static void file_system_mount_fixed_partitions(const char *fs_type,
                                               enum format_filesystem_type format)
{
    const filesystem_auto_mount_partition_t *parts;
    error_code_t ret;
    size_t part_count;
    size_t index;

    ret = filesystem_partition_get(fs_type, &parts, &part_count);
    if (ret != IM_OK) {
        return;
    }

    for (index = 0U; index < part_count; index++) {
        if (parts[index].part_name == NULL) {
            continue;
        }

        if (device_find(parts[index].part_name) == NULL) {
            continue;
        }

        (void)file_system_mount_partition_resource(parts[index].part_name, fs_type, format);
    }
}
#endif
#endif

#if defined(CONFIG_DFS_ROOT_DEVICE_FLASH) || defined(CONFIG_DFS_ROOT_DEVICE_RAMDISK)
static int file_system_mount_root(const char *device_name,
                                  const char *fs_type,
                                  enum format_filesystem_type format)
{
    int ret;

    ret = mount_fs(FILESYSTEM_ROOT_DIR, device_name, fs_type, 0U, NULL,
                   format);
    if (ret < 0) {
        IM_LOGE("mount file system (%s) failed", device_name);
    }

    return ret;
}
#endif /* CONFIG_DFS_ROOT_DEVICE_FLASH || CONFIG_DFS_ROOT_DEVICE_RAMDISK */

error_code_t file_system_init(void)
{
    static filesystem_init_state_t init_state = FILESYSTEM_INIT_STATE_NOT_STARTED;
    static error_code_t init_error = IM_OK;
    bool resume_msc_adapter =
        init_state == FILESYSTEM_INIT_STATE_WAITING_MSC_ADAPTER;
    int ret;

    if (init_state == FILESYSTEM_INIT_STATE_DONE) {
        return IM_OK;
    }
    if (init_state == FILESYSTEM_INIT_STATE_INITIALIZING) {
        IM_LOGW("file system init is already running");
        return IM_ERR_BUSY;
    }
    if (init_state == FILESYSTEM_INIT_STATE_FAILED) {
        IM_LOGW("file system init already failed, skip re-entry");
        return init_error;
    }

    init_state = FILESYSTEM_INIT_STATE_INITIALIZING;
    init_error = IM_OK;

    if (resume_msc_adapter)
        goto initialize_msc_adapter;

    dfs_device_init();

#ifdef CONFIG_MIDDLEWARE_SFC_NOR
    init_error = im_sfc_device_start(IM_SFC_DEVICE_ID_DEFAULT);
    if (init_error == IM_OK) {
        im_mtd_t *mtd = im_sfc_device_mtd_get(IM_SFC_DEVICE_ID_DEFAULT);

        init_error = (mtd != NULL) ? im_mtd_block_devices_register(mtd) :
                                      IM_ERR_NOT_READY;
    }
    if (init_error != IM_OK) {
        IM_LOGE("NOR flash device init failed ret=%d", (int)init_error);
        goto failed;
    }
#endif

#ifdef CONFIG_MIDDLEWARE_SFC_NAND
    init_error = im_sfc_device_start(IM_SFC_DEVICE_ID_DEFAULT);
    if (init_error == IM_OK) {
        im_mtd_t *mtd = im_sfc_device_mtd_get(IM_SFC_DEVICE_ID_DEFAULT);

        init_error = (mtd != NULL) ? im_mtd_nand_devices_register(mtd) :
                                      IM_ERR_NOT_READY;
    }
    if (init_error != IM_OK) {
        IM_LOGE("NAND flash device init failed ret=%d", (int)init_error);
        goto failed;
    }
#endif

#ifdef CONFIG_DFS_ROOT_DEVICE_RAMDISK
    ret = ramdisk_devices_init();
    if (ret < 0) {
        IM_LOGE("ramdisk devices init failed ret=%d", ret);
        init_error = file_system_init_error_from_ret(ret);
        goto failed;
    }
#endif

    ret = dfs_init();
    if (ret < 0) {
        IM_LOGE("dfs init failed ret=%d", ret);
        init_error = file_system_init_error_from_ret(ret);
        goto failed;
    }

#ifdef CONFIG_DFS_ROOT_DEVICE_RAMDISK
    ret = dfs_mkfs(FILESYSTEM_TYPE_ELM, RAMDISK_ROOT_PARTITION_NAME);
    if (ret != 0) {
        IM_LOGE("ramdisk root format failed ret=%d", ret);
        init_error = file_system_init_error_from_ret(ret);
        goto failed;
    }

    ret = file_system_mount_root(RAMDISK_ROOT_PARTITION_NAME,
                                 FILESYSTEM_TYPE_ELM,
                                 FORMAT_FILESYSTEM_TYPE_NO_FORMAT);
    if (ret < 0) {
        init_error = file_system_init_error_from_ret(ret);
        goto failed;
    }
#elif defined(CONFIG_DFS_ROOT_DEVICE_FLASH)
    ret = file_system_mount_root(FILESYSTEM_LEGACY_ROOT_DEVICE,
                                 FILESYSTEM_TYPE_ELM,
                                 FORMAT_FILESYSTEM_TYPE_FAT);
    if (ret < 0) {
        init_error = file_system_init_error_from_ret(ret);
        goto failed;
    }
#else
    ret = im_dfs_root_stub_init();
    if (ret < 0) {
        init_error = file_system_init_error_from_ret(ret);
        goto failed;
    }
    ret = dfs_mount(NULL, FILESYSTEM_ROOT_DIR, "root-stub", 0U, NULL);
    if (ret < 0) {
        init_error = file_system_init_error_from_ret(im_dfs_get_errno());
        goto failed;
    }
#endif

initialize_msc_adapter:
#if defined(CONFIG_DFS_MSC_ADAPTER) && !defined(CONFIG_SMART_TWO_WHEELER_COCKPIT)
    init_error = im_dfs_msc_adapter_init();
    if (init_error == IM_ERR_BUSY) {
        init_state = FILESYSTEM_INIT_STATE_WAITING_MSC_ADAPTER;
        IM_LOGW("MSC DFS adapter is busy; initialization may be retried");
        return init_error;
    }
    if (init_error != IM_OK) {
        IM_LOGE("MSC DFS adapter init failed error=%d", (int)init_error);
        goto failed;
    }
#endif

#ifdef CONFIG_DFS_ELMFAT
#if defined(CONFIG_DFS_ROOT_DEVICE_RAMDISK) || \
    defined(CONFIG_DFS_ROOT_DEVICE_FLASH) || \
    defined(CONFIG_DFS_ROOT_DEVICE_STUB)
    file_system_mount_fixed_partitions(
        FILESYSTEM_TYPE_ELM,
        FORMAT_FILESYSTEM_TYPE_FAT);
#endif
#endif

#if defined(CONFIG_DFS_YAFFS) && defined(CONFIG_MIDDLEWARE_SFC_NAND)
    file_system_mount_fixed_partitions(
        FILESYSTEM_TYPE_YAFFS,
        FORMAT_FILESYSTEM_TYPE_NO_FORMAT);
#endif

    im_log_notify_backend_ready();

    init_state = FILESYSTEM_INIT_STATE_DONE;
    return IM_OK;

failed:
    if (init_error == IM_OK) {
        init_error = IM_ERR_IO;
    }
    init_state = FILESYSTEM_INIT_STATE_FAILED;
    return init_error;
}
