/**
 * @file im_bt_config.c
 * @brief Persisted Bluetooth enable state and last successful audio role.
 */

#include "im_bt_config.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "im_check.h"
#include "im_config.h"
#include "im_log.h"
#include "json_utils.h"
#include "os/mutex.h"

#define IM_BT_CONFIG_JSON_PATH "/data/bt_config.json"
#define IM_BT_CONFIG_PATH_MAX_LEN 128
#define IM_BT_CONFIG_DEFAULT_ENABLE 1

static im_bt_config_t g_bt_config = {
    .bt_enable = IM_BT_CONFIG_DEFAULT_ENABLE != 0,
#if defined(CONFIG_WIRELESS_SKW6621_BT_SOURCE)
    .bt_role = IM_BT_ROLE_SOURCE,
#else
    .bt_role = IM_BT_ROLE_SINK,
#endif
};
static int g_bt_config_loaded;
static char g_bt_config_path[IM_BT_CONFIG_PATH_MAX_LEN] = IM_BT_CONFIG_JSON_PATH;
static DEFINE_MUTEX(g_bt_config_lock);

static int im_bt_load_config(void)
{
    cJSON *root = json_load(g_bt_config_path);

    if (root == NULL) {
        IM_LOGE("bt config load %s failed", g_bt_config_path);
        return -1;
    }

    cJSON *bt_enable = cJSON_GetObjectItem(root, "bt_enable");
    if (cJSON_IsNumber(bt_enable)) {
        g_bt_config.bt_enable = bt_enable->valueint != 0;
    }
    cJSON *role = cJSON_GetObjectItem(root, "bt_role");
    if (cJSON_IsString(role) && strcmp(role->valuestring, "source") == 0) {
        g_bt_config.bt_role = IM_BT_ROLE_SOURCE;
    } else if (cJSON_IsString(role) && strcmp(role->valuestring, "sink") == 0) {
        g_bt_config.bt_role = IM_BT_ROLE_SINK;
    }
    cJSON *name = cJSON_GetObjectItem(root, "bt_name");
    if (cJSON_IsString(name) && (strlen(name->valuestring) < IM_BT_LOCAL_NAME_MAX)) {
        strcpy(g_bt_config.bt_name, name->valuestring);
    }
    cJSON *peer = cJSON_GetObjectItem(root, "last_peer");
    if (cJSON_IsString(peer)) {
        unsigned int addr[IM_BT_ADDR_LEN];
        char tail;

        if (sscanf(peer->valuestring, "%2x:%2x:%2x:%2x:%2x:%2x%c",
                   &addr[0], &addr[1], &addr[2], &addr[3], &addr[4],
                   &addr[5], &tail) == 6) {
            for (size_t i = 0U; i < IM_BT_ADDR_LEN; ++i) {
                g_bt_config.last_peer[i] = (uint8_t)addr[i];
            }
            g_bt_config.last_peer_valid = true;
        }
    }

    json_release(root);

    return 0;
}

error_code_t im_bt_config_init(const char *path)
{
    size_t len;
    int ret;

    os_mutex_lock(&g_bt_config_lock);
    if (g_bt_config_loaded) {
        os_mutex_unlock(&g_bt_config_lock);
        return IM_OK;
    }

    /* NULL means the built-in default file. */
    if (path == NULL) {
        path = IM_BT_CONFIG_JSON_PATH;
    }

    len = strlen(path);
    if ((len == 0U) || (len >= sizeof(g_bt_config_path))) {
        IM_LOGE("invalid bt config path");
        os_mutex_unlock(&g_bt_config_lock);
        return IM_ERR_INVALID_PARAM;
    }
    memcpy(g_bt_config_path, path, len + 1U);

    ret = im_bt_load_config();
    if (ret == 0) {
        g_bt_config_loaded = 1;
        IM_LOGI("bt config path: %s", g_bt_config_path);
    }
    os_mutex_unlock(&g_bt_config_lock);

    return (ret == 0) ? IM_OK : IM_ERR_IO;
}

error_code_t im_bt_get_config(im_bt_config_t *config_out)
{
    IM_PARAM_CHECK(config_out != NULL);

    os_mutex_lock(&g_bt_config_lock);
    if (!g_bt_config_loaded) {
        os_mutex_unlock(&g_bt_config_lock);
        IM_LOGE("bt config is not inited");
        return IM_ERR_NOT_READY;
    }

    memcpy(config_out, &g_bt_config, sizeof(*config_out));
    os_mutex_unlock(&g_bt_config_lock);
    return IM_OK;
}

error_code_t im_bt_update_config(const im_bt_config_t *config)
{
    IM_PARAM_CHECK(config != NULL);
    IM_PARAM_CHECK(config->bt_role == IM_BT_ROLE_SOURCE || config->bt_role == IM_BT_ROLE_SINK);

    os_mutex_lock(&g_bt_config_lock);
    if (!g_bt_config_loaded) {
        os_mutex_unlock(&g_bt_config_lock);
        IM_LOGE("bt config is not inited");
        return IM_ERR_NOT_READY;
    }

    /* RAM only: im_bt_save_config() is what writes the file. */
    g_bt_config.bt_enable = config->bt_enable;
    g_bt_config.bt_role = config->bt_role;
    memcpy(g_bt_config.bt_name, config->bt_name, sizeof(g_bt_config.bt_name));
    g_bt_config.bt_name[sizeof(g_bt_config.bt_name) - 1U] = '\0';
    memcpy(g_bt_config.last_peer, config->last_peer,
           sizeof(g_bt_config.last_peer));
    g_bt_config.last_peer_valid = config->last_peer_valid;
    os_mutex_unlock(&g_bt_config_lock);

    return IM_OK;
}

error_code_t im_bt_save_config(void)
{
    cJSON *root;
    error_code_t ret;

    os_mutex_lock(&g_bt_config_lock);
    if (!g_bt_config_loaded) {
        os_mutex_unlock(&g_bt_config_lock);
        IM_LOGE("bt config is not inited");
        return IM_ERR_NOT_READY;
    }

    /* Re-read first so keys this module does not know about survive the
     * rewrite. The lock is held across the whole read-modify-write and the
     * file write, so the persisted state always matches the in-memory one. */
    root = json_load(g_bt_config_path);
    if (root == NULL) {
        IM_LOGE("bt config load %s failed", g_bt_config_path);
        os_mutex_unlock(&g_bt_config_lock);
        return IM_ERR_IO;
    }

    cJSON_DeleteItemFromObject(root, "bt_enable");
    cJSON_AddNumberToObject(root, "bt_enable", g_bt_config.bt_enable ? 1 : 0);
    cJSON_DeleteItemFromObject(root, "bt_role");
    cJSON_AddStringToObject(root, "bt_role",
                            g_bt_config.bt_role == IM_BT_ROLE_SOURCE ? "source" : "sink");
    cJSON_DeleteItemFromObject(root, "bt_name");
    if (g_bt_config.bt_name[0] != '\0') {
        cJSON_AddStringToObject(root, "bt_name", g_bt_config.bt_name);
    }
    cJSON_DeleteItemFromObject(root, "last_peer");
    if (g_bt_config.last_peer_valid) {
        char peer[18];

        (void)snprintf(peer, sizeof(peer), "%02X:%02X:%02X:%02X:%02X:%02X",
                       g_bt_config.last_peer[0], g_bt_config.last_peer[1],
                       g_bt_config.last_peer[2], g_bt_config.last_peer[3],
                       g_bt_config.last_peer[4], g_bt_config.last_peer[5]);
        cJSON_AddStringToObject(root, "last_peer", peer);
    }
    ret = json_save(g_bt_config_path, root) != 0 ? IM_ERR_IO : IM_OK;
    json_release(root);
    os_mutex_unlock(&g_bt_config_lock);

    return ret;
}
