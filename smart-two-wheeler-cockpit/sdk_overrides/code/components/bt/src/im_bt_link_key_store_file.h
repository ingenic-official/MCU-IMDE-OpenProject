/**
 * @file im_bt_link_key_store_file.h
 * @brief File-backed implementation of the Classic link-key store.
 */
#ifndef IM_BT_LINK_KEY_STORE_FILE_H
#define IM_BT_LINK_KEY_STORE_FILE_H

#include "im_error.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the product filesystem link-key storage backend.
 *
 * Called by im_bt_service_prepare() before Bluetooth is enabled. Repeating the
 * call is harmless.
 *
 * @return IM_OK on success
 */
error_code_t im_bt_link_key_store_file_register(void);

#ifdef __cplusplus
}
#endif

#endif /* IM_BT_LINK_KEY_STORE_FILE_H */
