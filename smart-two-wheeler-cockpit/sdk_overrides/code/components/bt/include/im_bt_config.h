/**
 * @file im_bt_config.h
 * @brief Persisted Bluetooth capability configuration.
 *
 * The configuration is a small JSON document (default /data/bt_config.json)
 * holding the persisted "Bluetooth on" switch. Loading tolerates a missing,
 * empty or damaged file by falling back to the defaults.
 */
#ifndef IM_BT_CONFIG_H
#define IM_BT_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#include "im_bt.h"
#include "im_error.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Bluetooth configuration. */
typedef struct {
    bool bt_enable;       /**< Persisted switch; true starts Bluetooth at boot. */
    im_bt_role_t bt_role; /**< Last successful role; defaults from defconfig. */
    /** Classic local name; empty keeps the per-role factory name. */
    char bt_name[IM_BT_LOCAL_NAME_MAX];
    /** Last securely connected Classic peer, or an all-zero address. */
    uint8_t last_peer[IM_BT_ADDR_LEN];
    bool last_peer_valid;
} im_bt_config_t;

/**
 * @brief Initialise the configuration from a JSON file (idempotent)
 *
 * A missing, empty or unparsable file loads as the defaults, so this only
 * fails when the document cannot be allocated or the path is invalid. A repeat
 * call returns 0 without reading the file again.
 *
 * @param path Configuration file to load; NULL selects the default,
 *             /data/bt_config.json
 * @return IM_OK on success, IM_ERR_INVALID_PARAM for an unusable path,
 *         IM_ERR_IO when the file could not be read
 */
error_code_t im_bt_config_init(const char *path);

/**
 * @brief Get a copy of the Bluetooth configuration
 * @param config_out Receives the copy
 * @return IM_OK on success, IM_ERR_INVALID_PARAM when config_out is NULL,
 *         IM_ERR_NOT_READY when the module is not initialised
 */
error_code_t im_bt_get_config(im_bt_config_t *config_out);

/**
 * @brief Update the in-memory configuration
 *
 * No file I/O: the new value is visible to im_bt_get_config() at once, and is
 * lost at the next boot unless im_bt_save_config() follows.
 *
 * @param config The configuration to apply
 * @return IM_OK on success, IM_ERR_INVALID_PARAM when config is NULL,
 *         IM_ERR_NOT_READY when the module is not initialised
 */
error_code_t im_bt_update_config(const im_bt_config_t *config);

/**
 * @brief Persist the in-memory configuration
 *
 * Writes the current value to the configured file. The file is re-read first
 * so keys this module does not know about are preserved, and the
 * read-modify-write plus the write happen under the module's lock.
 *
 * @return IM_OK when the value is on disk, IM_ERR_NOT_READY when the module is
 *         not initialised, IM_ERR_IO when the file could not be read or
 *         written
 */
error_code_t im_bt_save_config(void);

#ifdef __cplusplus
}
#endif

#endif /* IM_BT_CONFIG_H */
