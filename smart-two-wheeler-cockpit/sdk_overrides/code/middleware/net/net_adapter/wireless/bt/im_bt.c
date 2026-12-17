/**
 * @file im_bt.c
 * @brief Chip-independent Bluetooth service dispatcher.
 *
 * These wrappers only validate the call and forward it to the registered
 * driver. Keeping the policy out of the driver is what lets AIC8800 reuse the
 * shell command and the application switch without a second command set.
 */

#include <stddef.h>
#include <string.h>

#include "im_bt.h"
#include "im_check.h"

static const im_bt_ops_t *s_ops;

error_code_t im_bt_a2dp_stop_request(uint32_t *request_out)
{
    IM_PARAM_CHECK(request_out != NULL);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    return s_ops->a2dp_stop_request != NULL ? s_ops->a2dp_stop_request(request_out)
                                            : IM_ERR_UNSUPPORTED;
}

error_code_t im_bt_role_set(im_bt_role_t role)
{
    IM_PARAM_CHECK(role == IM_BT_ROLE_SINK || role == IM_BT_ROLE_SOURCE);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    return s_ops->role_set != NULL ? s_ops->role_set(role) : IM_ERR_UNSUPPORTED;
}

error_code_t im_bt_name_set(const char *name)
{
    size_t index;

    IM_PARAM_CHECK(name != NULL);
    if (strlen(name) >= IM_BT_LOCAL_NAME_MAX) {
        return IM_ERR_INVALID_PARAM;
    }
    for (index = 0U; name[index] != '\0'; index++) {
        /* Printable UTF-8: control characters are rejected, any byte of a
         * multibyte character passes. */
        if ((name[index] < 0x20) || (name[index] == 0x7f)) {
            return IM_ERR_INVALID_PARAM;
        }
    }
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    return s_ops->name_set != NULL ? s_ops->name_set(name) : IM_ERR_UNSUPPORTED;
}

error_code_t im_bt_name_suffix_get(char *suffix_out, size_t suffix_size)
{
    IM_PARAM_CHECK(suffix_out != NULL);
    IM_PARAM_CHECK(suffix_size > 0U);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->name_suffix_get == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->name_suffix_get(suffix_out, suffix_size);
}

error_code_t im_bt_register_ops(const im_bt_ops_t *ops)
{
    IM_PARAM_CHECK(ops != NULL);
    s_ops = ops;
    return IM_OK;
}

const char *im_bt_backend_name(void)
{
    return (s_ops != NULL) ? s_ops->name : NULL;
}

bool im_bt_is_registered(void)
{
    return s_ops != NULL;
}

error_code_t im_bt_register_event_cb(im_bt_event_cb_t callback, void *user_ctx)
{
    IM_PARAM_CHECK(callback != NULL);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->event_cb_set == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->event_cb_set(callback, user_ctx);
}

error_code_t im_bt_scan_start(uint32_t duration_ms)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->scan_start == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->scan_start(duration_ms);
}

error_code_t im_bt_scan_stop(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->scan_stop == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->scan_stop();
}

error_code_t im_bt_scan_results_get(im_bt_scan_result_t *results_out, uint32_t max_results,
                                    uint32_t *count_out)
{
    IM_PARAM_CHECK(count_out != NULL);
    IM_PARAM_CHECK(results_out != NULL || max_results == 0U);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->scan_results_get == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->scan_results_get(results_out, max_results, count_out);
}

error_code_t im_bt_a2dp_connect(const uint8_t *address)
{
    IM_PARAM_CHECK(address != NULL);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->a2dp_connect == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->a2dp_connect(address);
}

error_code_t im_bt_a2dp_sink_connect(const uint8_t *address)
{
    IM_PARAM_CHECK(address != NULL);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->a2dp_sink_connect == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->a2dp_sink_connect(address);
}

error_code_t im_bt_a2dp_play(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->a2dp_play == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->a2dp_play();
}

error_code_t im_bt_a2dp_pause(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->a2dp_pause == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->a2dp_pause();
}

error_code_t im_bt_a2dp_stop(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->a2dp_stop == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->a2dp_stop();
}

error_code_t im_bt_init(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->init == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->init();
}

error_code_t im_bt_deinit(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->deinit == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->deinit();
}

error_code_t im_bt_enable(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->enable == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->enable();
}

error_code_t im_bt_disable(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->disable == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->disable();
}

error_code_t im_bt_discoverable_set(bool enable)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->discoverable_set == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->discoverable_set(enable);
}

error_code_t im_bt_connect(const uint8_t *address)
{
    IM_PARAM_CHECK(address != NULL);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->connect == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->connect(address);
}

error_code_t im_bt_disconnect(void)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->disconnect == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->disconnect();
}

error_code_t im_bt_pair(const uint8_t *address)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->pair == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->pair(address);
}

error_code_t im_bt_forget(const uint8_t *address)
{
    IM_PARAM_CHECK(address != NULL);
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->forget == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->forget(address);
}

error_code_t im_bt_volume_set(uint8_t volume_0_127)
{
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->volume_set == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    if (volume_0_127 > 127U) {
        volume_0_127 = 127U;
    }
    return s_ops->volume_set(volume_0_127);
}

error_code_t im_bt_status_get(im_bt_status_t *status_out)
{
    IM_PARAM_CHECK(status_out != NULL);
    memset(status_out, 0, sizeof(*status_out));
    if (s_ops == NULL) {
        return IM_ERR_NOT_READY;
    }
    if (s_ops->status_get == NULL) {
        return IM_ERR_UNSUPPORTED;
    }
    return s_ops->status_get(status_out);
}
