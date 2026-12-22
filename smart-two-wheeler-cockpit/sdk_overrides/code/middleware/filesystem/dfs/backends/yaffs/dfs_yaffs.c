/**
 * @file dfs_yaffs.c
 * @brief DFS backend that mounts YAFFS2 volumes on SPI NAND partitions.
 *
 * Ported from the legacy FreeRTOS DFS yaffs adapter. One static slot per
 * mounted volume holds the yaffs_dev object; the NAND device wrapper
 * registered by the caller supplies the device and partition block range.
 */
#include <dfs_yaffs.h>

#include <dfs.h>
#include <dfs_device.h>
#include <dfs_file.h>
#include <dfs_fs.h>
#include <im_mtd_nand_device.h>

#include <im_log.h>
#include <im_mtd_raw.h>

#include <assert.h>
#include <errno.h>
#include <string.h>

#include <yaffs_guts.h>
#include <yaffs_packedtags2.h>
#include <yaffs_trace.h>
#include <yaffsfs.h>

/** @brief NAND driver bridge installed by yaffs_flashif.c. */
extern error_code_t yaffs_nand_drv_install(struct yaffs_dev *dev,
                                           const im_mtd_partition_t *part);
extern int yaffs_mount2_reldev(struct yaffs_dev *dev, int readonly);

static struct yaffs_dev s_yaffs_device[YAFFS_MAX_VOLUMES];

static struct yaffs_dev *dfs_yaffs_slot_acquire(void)
{
    int index;

    for (index = 0; index < YAFFS_MAX_VOLUMES; index++) {
        if (!s_yaffs_device[index].is_mounted) {
            memset(&s_yaffs_device[index], 0, sizeof(s_yaffs_device[index]));
            return &s_yaffs_device[index];
        }
    }

    return NULL;
}

static struct yaffs_dev *dfs_yaffs_slot_find(device_t dev_id)
{
    int index;

    for (index = 0; index < YAFFS_MAX_VOLUMES; index++) {
        if (s_yaffs_device[index].driver_context == dev_id) {
            return &s_yaffs_device[index];
        }
    }

    return NULL;
}

static void dfs_yaffs_slot_release(device_t dev_id)
{
    struct yaffs_dev *dev = dfs_yaffs_slot_find(dev_id);

    if (dev != NULL) {
        if ((dev->os_context != NULL) &&
            (dev->drv.drv_deinitialise_fn != NULL)) {
            dev->drv.drv_deinitialise_fn(dev);
        }
        yaffsfs_Lock();
        yaffs_remove_device(dev);
        yaffsfs_Unlock();
        memset(dev, 0, sizeof(*dev));
    }
}

static int dfs_yaffs_dev_setup(struct dfs_filesystem *fs,
                               im_mtd_nand_device_t *nand_dev,
                               bool read_only)
{
    im_mtd_raw_geometry_t geometry;
    const im_mtd_partition_t *part;
    struct yaffs_dev *dev;
    error_code_t ret;

    dev = dfs_yaffs_slot_find((device_t)nand_dev);
    if (dev == NULL) {
        dev = dfs_yaffs_slot_acquire();
        if (dev == NULL) {
            IM_LOGE("yaffs volume slot exhausted");
            return -IM_ERR_NO_SPACE;
        }
    } else if (dev->drv.drv_deinitialise_fn != NULL) {
        /* Reusing a slot left behind by an earlier failed attempt. */
        dev->drv.drv_deinitialise_fn(dev);
        yaffsfs_Lock();
        yaffs_remove_device(dev);
        yaffsfs_Unlock();
    }

    memset(dev, 0, sizeof(*dev));

    if ((nand_dev == NULL) || (nand_dev->mtd == NULL)) {
        IM_LOGE("yaffs device without MTD backend");
        return -IM_ERR_INVALID_PARAM;
    }
    if (nand_dev->partition_index >= nand_dev->mtd->partition_count) {
        IM_LOGE("yaffs partition index %u out of range (%u)",
                (unsigned int)nand_dev->partition_index,
                (unsigned int)nand_dev->mtd->partition_count);
        return -IM_ERR_INVALID_PARAM;
    }
    part = &nand_dev->mtd->partition[nand_dev->partition_index];
    if ((part->sector_size == 0U) || (part->sector_count == 0U)) {
        IM_LOGE("yaffs partition has an invalid sector geometry");
        return -IM_ERR_INVALID_PARAM;
    }
    ret = im_mtd_raw_get_geometry(nand_dev->mtd, &geometry);
    if (ret != IM_OK) {
        IM_LOGE("im_mtd_raw_get_geometry failed ret=%d", (int)ret);
        return -(int)ret;
    }
    if ((geometry.pages_per_block == 0U) || (geometry.page_size == 0U)) {
        IM_LOGE("yaffs MTD geometry is invalid");
        return -IM_ERR_INVALID_PARAM;
    }

    dev->param.name = fs->path;
    /* Tags live inband: the OOB area is not touched by the file system. */
    dev->param.inband_tags = 1;
    dev->param.is_yaffs2 = 1;
    dev->param.disable_lazy_load = 1;
    dev->param.n_caches = 50;
    dev->param.start_block = part->offset / part->sector_size;
    dev->param.end_block = dev->param.start_block + part->sector_count - 1U;
    dev->param.total_bytes_per_chunk = geometry.page_size;
    dev->param.spare_bytes_per_chunk = geometry.spare_size;
    dev->param.chunks_per_block = geometry.pages_per_block;
    dev->param.use_nand_ecc = 1;
    dev->param.refresh_period = 1000;
    dev->param.no_tags_ecc = 0;
    dev->param.empty_lost_n_found = read_only ? 0 : 1;
    /* Always scan the on-flash tags on mount. Checkpoint blocks are not used
     * by this image layout and can keep stale object state after a reset. */
    dev->param.skip_checkpt_rd = 1;
    dev->param.skip_checkpt_wr = 1;
    dev->param.n_reserved_blocks = 5;
    dev->param.enable_xattr = 1;
    dev->param.hide_lost_n_found = 1;
    dev->param.always_check_erased = 1;

    ret = yaffs_nand_drv_install(dev, part);
    if (ret != IM_OK) {
        IM_LOGE("yaffs NAND driver install failed ret=%d", (int)ret);
        return -(int)ret;
    }
    dev->driver_context = nand_dev;
    yaffsfs_Lock();
    yaffs_add_device(dev);
    yaffsfs_Unlock();

    return 0;
}

static int dfs_yfile_open(struct dfs_fd *file)
{
    struct dfs_filesystem *fs;
    struct yaffs_obj *obj;
    int fd;
    int oflag;
    int result;

    fs = (struct dfs_filesystem *)file->data;
    obj = (struct yaffs_obj *)fs->data;

    oflag = file->flags;
    if (oflag & O_DIRECTORY) {
        yaffs_DIR *dir;

        if (oflag & O_CREAT) {
            result = yaffs_mkdir_reldir(obj, file->path, 0x777);
            if (result < 0) {
                return yaffsfs_GetLastError();
            }
        }

        dir = yaffs_opendir_reldir(obj, file->path);
        if (dir == NULL) {
            return yaffsfs_GetLastError();
        }
        /* Saved for dfs_yaffs_getdents. */
        file->data = dir;
        return 0;
    }

    fd = yaffs_open_reldir(obj, file->path, oflag, (S_IREAD | S_IWRITE));
    if (fd < 0) {
        return yaffsfs_GetLastError();
    }

    file->data = (void *)(intptr_t)fd;
    file->pos = yaffs_lseek(fd, 0, SEEK_CUR);
    file->size = yaffs_lseek(fd, 0, SEEK_END);
    yaffs_lseek(fd, file->pos, SEEK_SET);

    if (oflag & O_APPEND) {
        file->pos = file->size;
        file->size = yaffs_lseek(fd, 0, SEEK_END);
    }

    return 0;
}

static int dfs_yfile_close(struct dfs_fd *file)
{
    if (file->flags & O_DIRECTORY) {
        if (yaffs_closedir((yaffs_DIR *)file->data) < 0) {
            return yaffsfs_GetLastError();
        }
        return 0;
    }

    if (yaffs_close((int)(intptr_t)file->data) == 0) {
        return 0;
    }

    return yaffsfs_GetLastError();
}

static int dfs_yfile_ioctl(struct dfs_fd *file, int cmd, void *args)
{
    (void)file;
    (void)cmd;
    (void)args;

    return -ENOSYS;
}

static int dfs_yfile_read(struct dfs_fd *file, void *buf, size_t len)
{
    int fd = (int)(intptr_t)file->data;
    int char_read;

    char_read = yaffs_read(fd, buf, len);
    if (char_read < 0) {
        return yaffsfs_GetLastError();
    }

    file->pos = yaffs_lseek(fd, 0, SEEK_CUR);

    return char_read;
}

static int dfs_yfile_write(struct dfs_fd *file, const void *buf, size_t len)
{
    int fd = (int)(intptr_t)file->data;
    int char_write;

    char_write = yaffs_write(fd, buf, len);
    if (char_write < 0) {
        return yaffsfs_GetLastError();
    }

    file->pos = yaffs_lseek(fd, 0, SEEK_CUR);

    return char_write;
}

static int dfs_yfile_flush(struct dfs_fd *file)
{
    int fd = (int)(intptr_t)file->data;
    int result;

    result = yaffs_flush(fd);
    if (result < 0) {
        return yaffsfs_GetLastError();
    }

    return 0;
}

static int yaffs_seekdir(yaffs_DIR *dir, long offset)
{
    int index = 0;

    while (index < offset) {
        if (yaffs_readdir(dir) == NULL) {
            return -1;
        }
        index++;
    }

    return 0;
}

static int dfs_yfile_lseek(struct dfs_fd *file, off_t offset)
{
    int result = -1;

    if (file->type == FT_DIRECTORY) {
        yaffs_rewinddir((yaffs_DIR *)file->data);
        result = yaffs_seekdir((yaffs_DIR *)file->data, offset / sizeof(struct dirent));
        if (result >= 0) {
            file->pos = offset;
            return offset;
        }
    } else if (file->type == FT_REGULAR) {
        int fd = (int)(intptr_t)file->data;

        result = yaffs_lseek(fd, offset, SEEK_SET);
        if (result < 0) {
            return yaffsfs_GetLastError();
        }
        return result;
    }

    return result;
}

static int dfs_yfile_getdents(struct dfs_fd *file,
                              struct dirent *dirp,
                              uint32_t count)
{
    uint32_t index;
    struct dirent *d;
    yaffs_DIR *dir;
    struct yaffs_dirent *yaffs_d;

    dir = (yaffs_DIR *)file->data;
    assert(dir != NULL);

    /* count is usually one dirent; truncate to a whole number of entries */
    count = (count / sizeof(struct dirent)) * sizeof(struct dirent);
    if (count == 0U) {
        return -EINVAL;
    }

    index = 0U;
    while (1) {
        d = dirp + index;

        yaffs_d = yaffs_readdir(dir);
        if (yaffs_d == NULL) {
            if (yaffsfs_GetLastError() == EBADF) {
                return -EBADF;
            }
            /* End of directory. */
            return index * sizeof(struct dirent);
        }

        d->d_namlen = strlen(yaffs_d->d_name);
        d->d_reclen = (uint16_t)sizeof(struct dirent);
        strncpy(d->d_name, yaffs_d->d_name, sizeof(d->d_name) - 1U);
        d->d_name[sizeof(d->d_name) - 1U] = '\0';

        index++;
        if ((index * sizeof(struct dirent)) >= count) {
            break;
        }
    }

    return index * sizeof(struct dirent);
}

static int dfs_yaffs_mount(struct dfs_filesystem *fs,
                           unsigned long rwflag,
                           const void *data)
{
    im_mtd_nand_device_t *nand_dev;
    struct yaffs_dev *dev;
    int ret;

    (void)data;

    if ((fs->dev_id == NULL) || (fs->dev_id->type != Device_Class_MTD)) {
        return -IM_ERR_UNSUPPORTED;
    }

    nand_dev = (im_mtd_nand_device_t *)fs->dev_id;

    ret = dfs_yaffs_dev_setup(fs, nand_dev, rwflag != 0U);
    if (ret < 0) {
        return ret;
    }

    dev = dfs_yaffs_slot_find(fs->dev_id);
    ret = yaffs_mount2_reldev(dev, (int)(rwflag != 0U));
    if (ret < 0) {
        ret = yaffsfs_GetLastError();
        IM_LOGE("yaffs mount %s failed ret=%d, releasing device",
                fs->path, ret);
        dfs_yaffs_slot_release(fs->dev_id);
        if (ret == -ENODEV) {
            ret = -IM_ERR_NOT_FOUND;
        }
        return ret;
    }

    if (rwflag != 0U) {
        IM_LOGI("yaffs readonly mount %s blocks=%u..%u objs=%d free=%d ecc_fixed=%u ecc_bad=%u",
                fs->path,
                (unsigned)dev->internal_start_block,
                (unsigned)dev->internal_end_block,
                dev->n_obj,
                dev->n_free_chunks,
                (unsigned)dev->n_ecc_fixed,
                (unsigned)dev->n_ecc_unfixed);
    } else {
        IM_LOGI("yaffs rw mount %s blocks=%u..%u objs=%d free=%d",
                fs->path,
                (unsigned)dev->internal_start_block,
                (unsigned)dev->internal_end_block,
                dev->n_obj,
                dev->n_free_chunks);
    }

    fs->data = dev->root_dir;

    return 0;
}

static int dfs_yaffs_unmount(struct dfs_filesystem *fs)
{
    struct yaffs_dev *dev = dfs_yaffs_slot_find(fs->dev_id);
    int ret = 0;

    if (dev != NULL) {
        if (yaffs_unmount_reldev(dev) < 0) {
            ret = yaffsfs_GetLastError();
        }
        dfs_yaffs_slot_release(fs->dev_id);
    }

    return ret;
}

static int dfs_yaffs_mkfs(device_t dev_id)
{
    im_mtd_nand_device_t *nand_dev;
    struct yaffs_dev *dev;
    struct dfs_filesystem fs_slot;
    bool created = false;
    int ret;

    if ((dev_id == NULL) || (dev_id->type != Device_Class_MTD)) {
        return -IM_ERR_UNSUPPORTED;
    }

    nand_dev = (im_mtd_nand_device_t *)dev_id;

    dev = dfs_yaffs_slot_find(dev_id);
    if (dev == NULL) {
        memset(&fs_slot, 0, sizeof(fs_slot));
        fs_slot.path = (char *)dev_id->name;
        ret = dfs_yaffs_dev_setup(&fs_slot, nand_dev, false);
        if (ret < 0) {
            return ret;
        }
        dev = dfs_yaffs_slot_find(dev_id);
        created = true;
    }

    ret = yaffs_format_reldev(dev, 0, 1, 0);
    if (ret < 0) {
        ret = yaffsfs_GetLastError();
    }

    /* A freshly created device is left for the retried mount to name by
     * its mount path. */
    if (created) {
        dfs_yaffs_slot_release(dev_id);
    }

    return ret;
}

static int dfs_yaffs_statfs(struct dfs_filesystem *fs, struct statfs *buf)
{
    im_mtd_nand_device_t *nand_dev = (im_mtd_nand_device_t *)fs->dev_id;
    im_mtd_raw_geometry_t geometry;
    const im_mtd_partition_t *part;
    struct yaffs_dev *dev = dfs_yaffs_slot_find(fs->dev_id);
    uint32_t page_size;

    if (dev == NULL) {
        return -IM_ERR_NOT_READY;
    }

    if (im_mtd_raw_get_geometry(nand_dev->mtd, &geometry) != IM_OK) {
        return -IM_ERR_INVALID_STATE;
    }

    part = &nand_dev->mtd->partition[nand_dev->partition_index];
    page_size = geometry.page_size;
    buf->f_bsize = page_size;
    buf->f_blocks = part->size / page_size;
    buf->f_bfree = yaffs_freespace_reldev(dev) / page_size;

    return 0;
}

static int dfs_yaffs_unlink(struct dfs_filesystem *fs, const char *path)
{
    int result;
    struct yaffs_stat s;

    /* Judge file type: dirs are removed by yaffs_rmdir, files by unlink. */
    if (yaffs_lstat_reldir(fs->data, path, &s) < 0) {
        return yaffsfs_GetLastError();
    }

    switch (s.st_mode & S_IFMT) {
    case S_IFREG:
        result = yaffs_unlink_reldir(fs->data, path);
        break;
    case S_IFDIR:
        result = yaffs_rmdir_reldir(fs->data, path);
        break;
    default:
        return -1;
    }

    if (result < 0) {
        return yaffsfs_GetLastError();
    }

    return 0;
}

static int dfs_yaffs_stat(struct dfs_filesystem *fs,
                          const char *path,
                          struct stat *st)
{
    int result;
    struct yaffs_stat s;

    result = yaffs_stat_reldir(fs->data, path, &s);
    if (result < 0) {
        return yaffsfs_GetLastError();
    }

    st->st_dev = 0;
    st->st_mode = s.st_mode;
    st->st_size = s.st_size;
    st->st_mtime = s.yst_mtime;

    return 0;
}

static int dfs_yaffs_rename(struct dfs_filesystem *fs,
                            const char *oldpath,
                            const char *newpath)
{
    int result;

    result = yaffs_rename_reldir(fs->data, oldpath, newpath);
    if (result < 0) {
        return yaffsfs_GetLastError();
    }

    return 0;
}

static const struct dfs_file_ops s_yaffs_fops = {
    dfs_yfile_open,
    dfs_yfile_close,
    dfs_yfile_ioctl,
    dfs_yfile_read,
    dfs_yfile_write,
    dfs_yfile_flush,
    dfs_yfile_lseek,
    dfs_yfile_getdents,
    NULL, /* poll interface */
};

static const struct dfs_filesystem_ops s_dfs_yaffs_ops = {
    "yaffs",
    DFS_FS_FLAG_DEFAULT,
    &s_yaffs_fops,

    dfs_yaffs_mount,
    dfs_yaffs_unmount,
    dfs_yaffs_mkfs,
    dfs_yaffs_statfs,

    dfs_yaffs_unlink,
    dfs_yaffs_stat,
    dfs_yaffs_rename,
};

int dfs_yaffs_init(void)
{
    yaffsfs_OSInitialisation();

    return dfs_register(&s_dfs_yaffs_ops);
}
