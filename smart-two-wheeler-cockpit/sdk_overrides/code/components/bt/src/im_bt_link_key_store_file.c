/**
 * @file im_bt_link_key_store_file.c
 * @brief File-backed Classic link-key store.
 *
 * Registered by im_bt_service_prepare(); the Bluetooth driver reaches it through
 * the middleware dispatcher in code/middleware/.../bt/im_bt_link_key_store.c.
 *
 * The controller driver owns the pairing procedure; this module only keeps
 * the resulting bonds so a peer's cached key still matches after a reboot.
 * Entries are opaque: the key type byte is stored and returned unchanged.
 *
 * The file is written only when a bond is added or removed, using a temporary
 * file plus rename so a power loss cannot leave a half-written table.
 */

#include "im_bt_link_key_store.h"

#include "im_check.h"
#include "im_config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "im_log.h"
#include "os/mutex.h"

#define IM_BT_LINK_KEY_STORE_PATH "/mscblk0p0/RAS/config/bt_link_keys.bin"
#define IM_BT_LINK_KEY_STORE_PATH_MAX 128
#define IM_BT_LINK_KEY_STORE_MAGIC 0x4B4C5442u /* "BTLK" */
#define IM_BT_LINK_KEY_STORE_VERSION 1u

typedef struct {
    uint8_t valid;
    uint8_t type;
    uint8_t addr[IM_BT_LINK_KEY_ADDR_LEN];
    uint8_t key[IM_BT_LINK_KEY_LEN];
} im_bt_link_key_file_t;

/* The file starts with a versioned header so a future layout change is
 * detected instead of being misread as bond data. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
} im_bt_link_key_store_header_t;

static im_bt_link_key_file_t g_entries[IM_BT_LINK_KEY_STORE_MAX];
static char g_path[IM_BT_LINK_KEY_STORE_PATH_MAX] = IM_BT_LINK_KEY_STORE_PATH;
static bool g_loaded;
static DEFINE_MUTEX(g_lock);

#if defined(CONFIG_BT_SERVICE_LINK_KEY_STORE_PERSIST)
static bool g_save_warned;

static ssize_t im_bt_link_key_store_read(int fd, void *buf, size_t len)
{
    size_t done = 0U;

    while (done < len) {
        ssize_t n = read(fd, (uint8_t *)buf + done, len - done);

        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        done += (size_t)n;
    }

    return (ssize_t)done;
}

static bool im_bt_link_key_store_write(int fd, const void *buf, size_t len)
{
    size_t done = 0U;

    while (done < len) {
        ssize_t n = write(fd, (const uint8_t *)buf + done, len - done);

        if (n <= 0) {
            return false;
        }
        done += (size_t)n;
    }

    return true;
}

static error_code_t im_bt_link_key_store_load(void)
{
    im_bt_link_key_store_header_t header;
    ssize_t got;
    int fd;

    memset(g_entries, 0, sizeof(g_entries));

    fd = open(g_path, O_RDONLY);
    if (fd < 0) {
        /* First boot or no bond stored yet. */
        return IM_OK;
    }

    got = im_bt_link_key_store_read(fd, &header, sizeof(header));
    if (got < 0) {
        close(fd);
        IM_LOGE("read %s failed", g_path);
        return IM_ERR_IO;
    }
    if (got != (ssize_t)sizeof(header)) {
        close(fd);
        if (got > 0) {
            /* Short or pre-versioning file. */
            IM_LOGW("%s: unknown link-key file, starting empty", g_path);
        }
        return IM_OK;
    }

    if ((header.magic != IM_BT_LINK_KEY_STORE_MAGIC) ||
        (header.version != IM_BT_LINK_KEY_STORE_VERSION)) {
        close(fd);
        IM_LOGW("%s: unsupported link-key format, starting empty", g_path);
        return IM_OK;
    }

    got = im_bt_link_key_store_read(fd, g_entries, sizeof(g_entries));
    close(fd);
    if (got < 0) {
        IM_LOGE("read %s failed", g_path);
        return IM_ERR_IO;
    }
    if (got != (ssize_t)sizeof(g_entries)) {
        IM_LOGW("%s: truncated link-key table, starting empty", g_path);
        memset(g_entries, 0, sizeof(g_entries));
    }

    return IM_OK;
}

static error_code_t im_bt_link_key_store_save(void)
{
    char tmp_path[IM_BT_LINK_KEY_STORE_PATH_MAX + 8];
    const im_bt_link_key_store_header_t header = {
        .magic = IM_BT_LINK_KEY_STORE_MAGIC,
        .version = IM_BT_LINK_KEY_STORE_VERSION,
        .reserved = 0u,
    };
    bool written;
    int fd;

    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", g_path);

    fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        if (!g_save_warned) {
            g_save_warned = true;
            IM_LOGW("%s: cannot create link-key file; bonds are kept in RAM "
                    "until the next boot",
                    tmp_path);
        }
        return IM_ERR_IO;
    }

    written = im_bt_link_key_store_write(fd, &header, sizeof(header)) &&
              im_bt_link_key_store_write(fd, g_entries, sizeof(g_entries));
    close(fd);

    if (!written) {
        IM_LOGE("write %s failed", tmp_path);
        if (unlink(tmp_path) != 0) {
            IM_LOGW("remove %s failed", tmp_path);
        }
        return IM_ERR_IO;
    }

    /* FatFs refuses to rename over an existing file, so drop the old table
     * only after the new one is fully written. The first save has no target
     * and takes the rename-only path. */
    if (rename(tmp_path, g_path) != 0) {
        if ((unlink(g_path) != 0) && (errno != ENOENT)) {
            IM_LOGE("remove %s failed", g_path);
            if (unlink(tmp_path) != 0) {
                IM_LOGW("remove %s failed", tmp_path);
            }
            return IM_ERR_IO;
        }
        if (rename(tmp_path, g_path) != 0) {
            IM_LOGE("rename %s failed", tmp_path);
            if (unlink(tmp_path) != 0) {
                IM_LOGW("remove %s failed", tmp_path);
            }
            return IM_ERR_IO;
        }
    }

    return IM_OK;
}

#else /* CONFIG_BT_SERVICE_LINK_KEY_STORE_PERSIST */

/* No filesystem or persistence disabled: the table lives in RAM only, so a
 * bond survives until the next boot and no file I/O is attempted. */
static error_code_t im_bt_link_key_store_load(void)
{
    return IM_OK;
}

static error_code_t im_bt_link_key_store_save(void)
{
    return IM_OK;
}

#endif /* CONFIG_BT_SERVICE_LINK_KEY_STORE_PERSIST */

static int im_bt_link_key_store_find(const uint8_t *addr)
{
    uint8_t i;

    for (i = 0; i < IM_BT_LINK_KEY_STORE_MAX; i++) {
        if (g_entries[i].valid && (memcmp(g_entries[i].addr, addr, IM_BT_LINK_KEY_ADDR_LEN) == 0)) {
            return (int)i;
        }
    }

    return -1;
}

static int im_bt_link_key_store_free_slot(void)
{
    uint8_t i;

    for (i = 0; i < IM_BT_LINK_KEY_STORE_MAX; i++) {
        if (!g_entries[i].valid) {
            return (int)i;
        }
    }

    return -1;
}

static error_code_t link_key_store_file_init(const char *path)
{
    error_code_t ret;
    size_t len;

    if (path == NULL) {
        path = IM_BT_LINK_KEY_STORE_PATH;
    }

    len = strlen(path);
    if ((len == 0U) || (len >= sizeof(g_path))) {
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&g_lock);
    if (g_loaded) {
        os_mutex_unlock(&g_lock);
        return IM_OK;
    }

    memcpy(g_path, path, len + 1U);

    ret = im_bt_link_key_store_load();
    if (ret == IM_OK) {
        g_loaded = true;
        IM_LOGI("bt link key store: %s", g_path);
    }
    os_mutex_unlock(&g_lock);

    return ret;
}

static error_code_t link_key_store_file_get(const uint8_t *addr, im_bt_link_key_t *key_out)
{
    int index;

    IM_PARAM_CHECK(addr != NULL);
    IM_PARAM_CHECK(key_out != NULL);

    os_mutex_lock(&g_lock);
    if (!g_loaded) {
        os_mutex_unlock(&g_lock);
        return IM_ERR_NOT_READY;
    }

    index = im_bt_link_key_store_find(addr);
    if (index < 0) {
        os_mutex_unlock(&g_lock);
        return IM_ERR_NOT_FOUND;
    }

    key_out->type = g_entries[index].type;
    memcpy(key_out->addr, g_entries[index].addr, sizeof(key_out->addr));
    memcpy(key_out->key, g_entries[index].key, sizeof(key_out->key));
    os_mutex_unlock(&g_lock);

    return IM_OK;
}

static error_code_t link_key_store_file_set(const im_bt_link_key_t *key)
{
    error_code_t ret;
    int index;

    IM_PARAM_CHECK(key != NULL);

    os_mutex_lock(&g_lock);
    if (!g_loaded) {
        os_mutex_unlock(&g_lock);
        return IM_ERR_NOT_READY;
    }

    index = im_bt_link_key_store_find(key->addr);
    if (index < 0) {
        index = im_bt_link_key_store_free_slot();
    }
    if (index < 0) {
        /* Table full: replace the first slot, like the stack's memory DB. */
        index = 0;
    }

    g_entries[index].valid = 1U;
    g_entries[index].type = key->type;
    memcpy(g_entries[index].addr, key->addr, sizeof(g_entries[index].addr));
    memcpy(g_entries[index].key, key->key, sizeof(g_entries[index].key));

    ret = im_bt_link_key_store_save();
    os_mutex_unlock(&g_lock);

    return ret;
}

static error_code_t link_key_store_file_delete(const uint8_t *addr)
{
    error_code_t ret = IM_OK;
    int index;

    IM_PARAM_CHECK(addr != NULL);

    os_mutex_lock(&g_lock);
    if (!g_loaded) {
        os_mutex_unlock(&g_lock);
        return IM_ERR_NOT_READY;
    }

    index = im_bt_link_key_store_find(addr);
    if (index >= 0) {
        memset(&g_entries[index], 0, sizeof(g_entries[index]));
        ret = im_bt_link_key_store_save();
    }
    os_mutex_unlock(&g_lock);

    return ret;
}

static error_code_t link_key_store_file_get_at(uint8_t index, im_bt_link_key_t *key_out)
{
    IM_PARAM_CHECK(key_out != NULL);
    if (index >= IM_BT_LINK_KEY_STORE_MAX) {
        return IM_ERR_NOT_FOUND;
    }

    os_mutex_lock(&g_lock);
    if (!g_loaded) {
        os_mutex_unlock(&g_lock);
        return IM_ERR_NOT_READY;
    }
    if (!g_entries[index].valid) {
        os_mutex_unlock(&g_lock);
        return IM_ERR_NOT_FOUND;
    }

    key_out->type = g_entries[index].type;
    memcpy(key_out->addr, g_entries[index].addr, sizeof(key_out->addr));
    memcpy(key_out->key, g_entries[index].key, sizeof(key_out->key));
    os_mutex_unlock(&g_lock);

    return IM_OK;
}

static const im_bt_link_key_store_ops_t s_file_ops = {
    .init = link_key_store_file_init,
    .get = link_key_store_file_get,
    .set = link_key_store_file_set,
    .delete = link_key_store_file_delete,
    .get_at = link_key_store_file_get_at,
};

error_code_t im_bt_link_key_store_file_register(void)
{
    return im_bt_link_key_store_register_ops(&s_file_ops);
}
