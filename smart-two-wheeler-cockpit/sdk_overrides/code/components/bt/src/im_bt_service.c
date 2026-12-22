/**
 * @file im_bt_service.c
 * @brief Bluetooth runtime policy, configuration and deferred link events.
 */

#include "im_bt_service.h"

#include <stdio.h>
#include <string.h>

#include "im_bt_audio_sink_imaf.h"
#include "im_bt_config.h"
#include "im_bt_link_key_store.h"
#include "im_bt_link_key_store_file.h"
#include "im_bt_source_file_internal.h"
#include "im_check.h"
#include "im_config.h"
#include "im_log.h"
#include "os/mutex.h"
#include "os/os.h"
#include "os/semaphore.h"
#include "os/thread.h"

#define IM_BT_SERVICE_THREAD_STACK_BYTES 4096U
#define IM_BT_SERVICE_EVENT_LINK_UP 1U
#define IM_BT_SERVICE_EVENT_LINK_DOWN 2U
#define IM_BT_SERVICE_EVENT_LINK_SECURE 4U

static DEFINE_MUTEX(s_control_lock);
static DEFINE_MUTEX(s_state_lock);
static DEFINE_MUTEX(s_flag_lock);
static bool s_prepared;
static bool s_initialized;
static bool s_sem_ready;
static bool s_worker_started;
static bool s_persist_failed;
static bool s_switching;
static semaphore_t s_event_sem;
static uint32_t s_event_pending;
static uint32_t s_event_generation;
static bool s_event_link_connected;
static bool s_event_link_secure;
static uint8_t s_secure_peer[IM_BT_ADDR_LEN];
static uint8_t s_event_disconnect_reason;
static bool s_connect_pending;
static bool s_connect_processing;
static uint8_t s_connect_peer[IM_BT_ADDR_LEN];
static uint32_t s_connect_generation;

/* s_control_lock and s_state_lock cannot guard these flags: control_busy() is
 * called while both are held, so the flags get a lock of their own. */
static bool service_control_busy(void)
{
    os_mutex_lock(&s_flag_lock);
    bool busy = s_switching;
    os_mutex_unlock(&s_flag_lock);
    return busy;
}

static void service_control_busy_set(bool busy)
{
    os_mutex_lock(&s_flag_lock);
    s_switching = busy;
    os_mutex_unlock(&s_flag_lock);
}

static bool service_persist_failed_get(void)
{
    os_mutex_lock(&s_flag_lock);
    bool failed = s_persist_failed;
    os_mutex_unlock(&s_flag_lock);
    return failed;
}

static void service_persist_failed_set(bool failed)
{
    os_mutex_lock(&s_flag_lock);
    s_persist_failed = failed;
    os_mutex_unlock(&s_flag_lock);
}

static void service_clear_requests(void)
{
    os_mutex_lock(&s_state_lock);
    s_event_pending = 0U;
    s_connect_pending = false;
    os_mutex_unlock(&s_state_lock);
}

static void im_bt_service_on_event(const im_bt_event_t *event, void *user_ctx)
{
    (void)user_ctx;
    /*
     * Link notifications are merged into a pending bitmap and evaluated by
     * the worker against the final role/enable generation. Dropping them
     * while a control operation was in progress left disconnected Sinks
     * non-connectable.
     */
    if (event == NULL) {
        return;
    }
    os_mutex_lock(&s_state_lock);
    if (s_event_generation != event->generation) {
        s_event_pending = 0U;
        s_event_link_connected = false;
        s_event_link_secure = false;
    }
    s_event_generation = event->generation;
    if (event->type == IM_BT_EVENT_LINK_UP) {
        s_event_link_connected = true;
        s_event_link_secure = false;
        s_event_pending |= IM_BT_SERVICE_EVENT_LINK_UP;
    } else if (event->type == IM_BT_EVENT_LINK_DOWN) {
        s_event_link_connected = false;
        s_event_link_secure = false;
        s_event_disconnect_reason = event->disconnect_reason;
        s_event_pending |= IM_BT_SERVICE_EVENT_LINK_DOWN;
    } else if (event->type == IM_BT_EVENT_LINK_SECURE) {
        s_event_link_secure = true;
        memcpy(s_secure_peer, event->peer, sizeof(s_secure_peer));
        s_event_pending |= IM_BT_SERVICE_EVENT_LINK_SECURE;
    }
    os_mutex_unlock(&s_state_lock);
    os_semaphore_post(&s_event_sem);
}

/* Serialize the final generation check and enqueue with role/enable changes.
 * Do not hold this lock while waiting for inquiry shutdown. */
static bool service_lock_generation(uint32_t generation, im_bt_role_t role)
{
    im_bt_status_t status;
    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return false;
    }
    if (service_control_busy() || im_bt_status_get(&status) != IM_OK || !status.enabled ||
        status.role_state != IM_BT_ROLE_READY || status.role != role ||
        status.generation != generation) {
        os_mutex_unlock(&s_control_lock);
        return false;
    }
    return true;
}

static void im_bt_service_event_thread(void *data)
{
    (void)data;
    while (1) {
        uint32_t events, generation, connect_generation;
        bool connect, link_connected;
        uint8_t peer[IM_BT_ADDR_LEN], secure_peer[IM_BT_ADDR_LEN];
        im_bt_status_t status;
        error_code_t ret;
        os_semaphore_wait(&s_event_sem);
        os_mutex_lock(&s_state_lock);
        events = s_event_pending;
        s_event_pending = 0U;
        generation = s_event_generation;
        link_connected = s_event_link_connected;
        connect = s_connect_pending;
        s_connect_pending = false;
        s_connect_processing = connect;
        connect_generation = s_connect_generation;
        memcpy(peer, s_connect_peer, sizeof(peer));
        memcpy(secure_peer, s_secure_peer, sizeof(secure_peer));
        os_mutex_unlock(&s_state_lock);
        if (connect) {
            /* Every path that abandons the request logs, otherwise a tap looks
             * like it did nothing at all on either board. */
            if (!service_lock_generation(connect_generation, IM_BT_ROLE_SOURCE)) {
                IM_LOGW("bt service: connect dropped: role or state changed");
            } else {
                ret = im_bt_scan_stop();
                os_mutex_unlock(&s_control_lock);
                if (ret != IM_OK) {
                    IM_LOGW("bt service: scan stop failed: %d; connect not sent", (int)ret);
                } else {
                    bool idle = false;

                    /* Observe actual scan shutdown, not a guessed settling
                     * delay. Role switches invalidate this work while it is
                     * waiting. */
                    for (uint32_t i = 0U; i < 300U; i++) {
                        if (service_control_busy() || im_bt_status_get(&status) != IM_OK ||
                            status.generation != connect_generation ||
                            status.role != IM_BT_ROLE_SOURCE || !status.enabled) {
                            break;
                        }
                        if (!status.scanning) {
                            idle = true;
                            if (service_lock_generation(connect_generation, IM_BT_ROLE_SOURCE)) {
                                ret = im_bt_pair(peer);
                                os_mutex_unlock(&s_control_lock);
                                if (ret != IM_OK) {
                                    IM_LOGW("bt pair request failed: %d", (int)ret);
                                }
                            } else {
                                IM_LOGW("bt service: connect dropped: role or state changed");
                            }
                            break;
                        }
                        os_msleep(50U);
                    }
                    if (!idle) {
                        IM_LOGW("bt service: connect not sent: scan did not settle or role changed");
                    }
                }
            }
        }
        os_mutex_lock(&s_state_lock);
        s_connect_processing = false;
        os_mutex_unlock(&s_state_lock);
        if (service_control_busy() || im_bt_status_get(&status) != IM_OK || !status.enabled ||
            status.generation != generation || status.role_state != IM_BT_ROLE_READY) {
            continue;
        }
        if (status.role == IM_BT_ROLE_SOURCE) {
            if ((events & IM_BT_SERVICE_EVENT_LINK_SECURE) &&
                service_lock_generation(generation, IM_BT_ROLE_SOURCE)) {
                ret = im_bt_a2dp_connect(secure_peer);
                os_mutex_unlock(&s_control_lock);
                if (ret != IM_OK) {
                    IM_LOGW("bt a2dp start failed: %d", (int)ret);
                }
            }
        } else {
#if defined(CONFIG_BT_SERVICE_AUTO_DISCOVERABLE)
            if (service_lock_generation(generation, IM_BT_ROLE_SINK)) {
                /* If both events were coalesced, use the actual link state. */
                if (events & (IM_BT_SERVICE_EVENT_LINK_UP | IM_BT_SERVICE_EVENT_LINK_DOWN)) {
                    /*
                     * status.connected is a driver snapshot and can still show
                     * the pre-DISCONNECTION_COMPLETE value here. The event
                     * callback has already observed the authoritative link
                     * transition, so never turn page scan off from stale status.
                     */
                    ret = im_bt_discoverable_set(!link_connected);
                    if (ret != IM_OK) {
                        IM_LOGW("bt service: discoverable restore failed: %d", (int)ret);
                    } else {
                        IM_LOGI("bt service: discoverable=%u link=%s",
                                (unsigned)!link_connected,
                                link_connected ? "connected" : "disconnected");
                    }
                }
                os_mutex_unlock(&s_control_lock);
            }
#endif
            /*
             * Open exactly one Sink-side signaling channel after the ACL is
             * secure. The A2DP module prevents duplicate CIDs, while this
             * path also lets sources which wait for the Sink to initiate
             * discover the SEP and complete codec configuration.
             */
            if ((events & IM_BT_SERVICE_EVENT_LINK_SECURE) &&
                service_lock_generation(generation, IM_BT_ROLE_SINK)) {
                ret = im_bt_a2dp_sink_connect(secure_peer);
                os_mutex_unlock(&s_control_lock);
                if (ret != IM_OK) {
                    IM_LOGW("bt a2dp sink start failed: %d", (int)ret);
                }
            }
        }
    }
}

static error_code_t service_prepare_locked(void)
{
    error_code_t ret;
    if (s_prepared) {
        return IM_OK;
    }
    ret = im_bt_config_init(NULL);
    if (ret != IM_OK) {
        return ret;
    }
    if (!im_bt_is_registered()) {
        return IM_ERR_NOT_READY;
    }
    ret = im_bt_link_key_store_file_register();
    if (ret != IM_OK) {
        return ret;
    }
    ret = im_bt_audio_sink_imaf_register();
    if (ret != IM_OK) {
        return ret;
    }
    if (!s_sem_ready) {
        if (os_semaphore_init(&s_event_sem, 0U) != 0) {
            return IM_ERR_NO_MEMORY;
        }
        s_sem_ready = true;
    }
    ret = im_bt_register_event_cb(im_bt_service_on_event, NULL);
    if (ret != IM_OK) {
        return ret;
    }
    if (!s_worker_started) {
        if (os_thread_create("bt_service", IM_BT_SERVICE_THREAD_STACK_BYTES,
                             im_bt_service_event_thread, NULL) == NULL) {
            return IM_ERR_NO_MEMORY;
        }
        s_worker_started = true;
    }
#if defined(CONFIG_BT_SERVICE_AUDIO_SOURCE)
    ret = im_bt_source_file_prepare();
    if (ret != IM_OK) {
        return ret;
    }
#endif
    s_prepared = true;
    return IM_OK;
}

error_code_t im_bt_service_prepare(void)
{
    error_code_t ret;

    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
    ret = service_prepare_locked();
    os_mutex_unlock(&s_control_lock);
    return ret;
}

/* Push the configured name to the driver; a not-yet-started host keeps it for
 * the next enable, so those results are not failures. */
static void service_apply_name(const im_bt_config_t *config)
{
    error_code_t ret = im_bt_name_set(config->bt_name);

    if ((ret != IM_OK) && (ret != IM_ERR_NOT_READY) && (ret != IM_ERR_UNSUPPORTED)) {
        IM_LOGW("bt service: local name apply failed: %d", (int)ret);
    }
}

static bool service_name_printable(const char *name)
{
    size_t index;

    for (index = 0U; name[index] != '\0'; index++) {
        if ((name[index] < 0x20) || (name[index] == 0x7f)) {
            return false;
        }
    }
    return true;
}

error_code_t im_bt_service_name_get(char *out, size_t out_size)
{
    im_bt_config_t config;
    error_code_t ret;

    IM_PARAM_CHECK(out != NULL);
    IM_PARAM_CHECK(out_size > 0U);
    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
    /* The name is usable before the radio exists: only the configuration is
     * needed, so a quick edit during bring-up still reads the stored value. */
    ret = im_bt_config_init(NULL);
    if (ret == IM_OK) {
        ret = im_bt_get_config(&config);
    }
    if (ret == IM_OK) {
        if (config.bt_name[0] != '\0') {
            (void)snprintf(out, out_size, "%s", config.bt_name);
        } else {
            char suffix[18];

            /* Match what the backend applies to the factory default. */
            if ((im_bt_name_suffix_get(suffix, sizeof(suffix)) == IM_OK) &&
                (suffix[0] != '\0')) {
                (void)snprintf(out, out_size, "%s-%s", IM_BT_DEFAULT_NAME,
                               suffix);
            } else {
                (void)snprintf(out, out_size, "%s", IM_BT_DEFAULT_NAME);
            }
        }
    }
    os_mutex_unlock(&s_control_lock);
    return ret;
}

error_code_t im_bt_service_name_set(const char *name)
{
    im_bt_config_t config;
    error_code_t ret;

    IM_PARAM_CHECK(name != NULL);
    if ((strlen(name) >= IM_BT_LOCAL_NAME_MAX) || !service_name_printable(name)) {
        return IM_ERR_INVALID_PARAM;
    }
    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
    ret = im_bt_config_init(NULL);
    if (ret == IM_OK) {
        ret = im_bt_get_config(&config);
    }
    if (ret == IM_OK) {
        (void)snprintf(config.bt_name, sizeof(config.bt_name), "%s", name);
        ret = im_bt_update_config(&config);
    }
    if (ret == IM_OK) {
        /* The active radio identity must not depend on filesystem persistence. Apply
         * the in-memory name immediately, then report save failure separately. */
        service_apply_name(&config);
        error_code_t save_ret = im_bt_save_config();
        if (save_ret != IM_OK) {
            ret = save_ret;
        }
    }
    os_mutex_unlock(&s_control_lock);
    return ret;
}

static error_code_t service_save_role(im_bt_role_t role)
{
    im_bt_config_t config;
    error_code_t ret = im_bt_get_config(&config);
    if (ret != IM_OK) {
        return ret;
    }
    if (config.bt_role == role && !service_persist_failed_get()) {
        return IM_OK;
    }
    config.bt_role = role;
    ret = im_bt_update_config(&config);
    if (ret == IM_OK) {
        ret = im_bt_save_config();
    }
    service_persist_failed_set(ret != IM_OK);
    return ret == IM_OK ? IM_OK : IM_ERR_IO;
}

error_code_t im_bt_service_set_role(im_bt_role_t role)
{
    error_code_t ret;

    IM_PARAM_CHECK(role == IM_BT_ROLE_SINK || role == IM_BT_ROLE_SOURCE);
    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
    ret = service_prepare_locked();
    if (ret == IM_OK) {
        im_bt_status_t status;
        if (im_bt_status_get(&status) == IM_OK && status.role == role &&
            status.role_state == IM_BT_ROLE_READY) {
            ret = service_save_role(role);
            os_mutex_unlock(&s_control_lock);
            return ret;
        }
        service_control_busy_set(true);
        service_clear_requests();
#if defined(CONFIG_BT_SERVICE_AUDIO_SOURCE)
        ret = im_bt_source_file_stop_wait();
#endif
        if (ret == IM_OK) {
            ret = im_bt_role_set(role);
        }
        if (ret == IM_OK) {
            ret = service_save_role(role);
        }
        service_clear_requests();
        service_control_busy_set(false);
    }
    os_mutex_unlock(&s_control_lock);
    return ret;
}

error_code_t im_bt_service_init(void)
{
    im_bt_config_t config;
    error_code_t ret;

    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
    ret = service_prepare_locked();
    if (ret == IM_OK && !s_initialized) {
        ret = im_bt_get_config(&config);
        service_control_busy_set(true);
        if (ret == IM_OK) {
            service_apply_name(&config);
            ret = im_bt_role_set(config.bt_role);
        }
        if (ret == IM_OK && config.bt_enable) {
            ret = im_bt_enable();
        }
        if (ret == IM_OK) {
            s_initialized = true;
        }
        service_control_busy_set(false);
    }
    os_mutex_unlock(&s_control_lock);
    return ret;
}

error_code_t im_bt_service_set_enabled(bool enable)
{
    im_bt_config_t config;
    im_bt_status_t status;
    error_code_t ret;

    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
    ret = service_prepare_locked();
    if (ret == IM_OK) {
        ret = im_bt_get_config(&config);
    }
    if (ret == IM_OK) {
        if (enable) {
            service_apply_name(&config);
        }
        ret = im_bt_status_get(&status);
    }
    service_control_busy_set(true);
    service_clear_requests();
#if defined(CONFIG_BT_SERVICE_AUDIO_SOURCE)
    if (ret == IM_OK && !enable) {
        ret = im_bt_source_file_stop_wait();
    }
#endif
    if (ret == IM_OK && enable && status.role == IM_BT_ROLE_NONE) {
        ret = im_bt_role_set(config.bt_role);
    }
    if (ret == IM_OK) {
        ret = enable ? im_bt_enable() : im_bt_disable();
    }
    if (ret == IM_OK) {
        s_initialized = true;
        /*
         * Product panel power is a runtime state. Keep bt_enable as the
         * boot/default capability so an intentional shutdown cannot turn the
         * radio off permanently across the next power cycle.
         */
        (void)config;
    }
    service_control_busy_set(false);
    os_mutex_unlock(&s_control_lock);
    return ret;
}

error_code_t im_bt_service_get_status(im_bt_status_t *status_out)
{
    error_code_t ret = im_bt_status_get(status_out);
    if (ret == IM_OK) {
        os_mutex_lock(&s_state_lock);
        status_out->disconnect_reason = s_event_disconnect_reason;
        os_mutex_unlock(&s_state_lock);
        status_out->role_persist_failed = service_persist_failed_get();
    }
    return ret;
}

error_code_t im_bt_service_source_play_file(const char *path)
{
    IM_PARAM_CHECK(path != NULL);
    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
#if defined(CONFIG_BT_SERVICE_AUDIO_SOURCE)
    error_code_t ret = service_control_busy() ? IM_ERR_BUSY : im_bt_source_file_submit(path, NULL);
#else
    error_code_t ret = IM_ERR_UNSUPPORTED;
#endif
    os_mutex_unlock(&s_control_lock);
    return ret;
}

error_code_t im_bt_service_source_play_pcm_file(const char *path,
                                                const im_bt_source_pcm_format_t *format)
{
    IM_PARAM_CHECK(path != NULL);
    IM_PARAM_CHECK(format != NULL);
    if (os_mutex_try_lock(&s_control_lock) == 0) {
        return IM_ERR_BUSY;
    }
#if defined(CONFIG_BT_SERVICE_AUDIO_SOURCE)
    error_code_t ret =
        service_control_busy() ? IM_ERR_BUSY : im_bt_source_file_submit(path, format);
#else
    error_code_t ret = IM_ERR_UNSUPPORTED;
#endif
    os_mutex_unlock(&s_control_lock);
    return ret;
}

#if !defined(CONFIG_BT_SERVICE_AUDIO_SOURCE)
error_code_t im_bt_service_source_stop(void)
{
    return IM_ERR_UNSUPPORTED;
}

error_code_t im_bt_service_source_pause(bool pause)
{
    (void)pause;
    return IM_ERR_UNSUPPORTED;
}

error_code_t im_bt_service_source_file_status_get(im_bt_source_file_status_t *status_out)
{
    IM_PARAM_CHECK(status_out != NULL);
    memset(status_out, 0, sizeof(*status_out));
    return IM_ERR_UNSUPPORTED;
}
#endif

error_code_t im_bt_service_set_volume(uint8_t volume_0_127)
{
    return service_control_busy() ? IM_ERR_BUSY : im_bt_volume_set(volume_0_127);
}

error_code_t im_bt_service_scan_start(uint32_t duration_ms)
{
    return service_control_busy() ? IM_ERR_BUSY : im_bt_scan_start(duration_ms);
}

error_code_t im_bt_service_scan_stop(void)
{
    return service_control_busy() ? IM_ERR_BUSY : im_bt_scan_stop();
}

error_code_t im_bt_service_scan_results_get(im_bt_scan_result_t *results_out, uint32_t max_results,
                                            uint32_t *count_out)
{
    return im_bt_scan_results_get(results_out, max_results, count_out);
}

error_code_t im_bt_service_connect(const uint8_t *address)
{
    im_bt_status_t status;
    error_code_t ret;

    IM_PARAM_CHECK(address != NULL);
    if (service_control_busy()) {
        return IM_ERR_BUSY;
    }
    ret = im_bt_status_get(&status);
    if (ret != IM_OK) {
        return ret;
    }
    if (status.role_state != IM_BT_ROLE_READY) {
        return IM_ERR_BUSY;
    }
    if (!status.enabled || !s_worker_started) {
        return IM_ERR_NOT_READY;
    }
    if (status.connection_busy) {
        return IM_ERR_BUSY;
    }
    if (status.role != IM_BT_ROLE_SOURCE) {
        return im_bt_pair(address);
    }
    os_mutex_lock(&s_state_lock);
    if (s_connect_pending || s_connect_processing || service_control_busy()) {
        os_mutex_unlock(&s_state_lock);
        return IM_ERR_BUSY;
    }
    memcpy(s_connect_peer, address, sizeof(s_connect_peer));
    s_connect_generation = status.generation;
    s_connect_pending = true;
    os_mutex_unlock(&s_state_lock);
    os_semaphore_post(&s_event_sem);
    return IM_OK;
}

error_code_t im_bt_service_disconnect(void)
{
    return service_control_busy() ? IM_ERR_BUSY : im_bt_disconnect();
}

error_code_t im_bt_service_forget(const uint8_t *address)
{
    IM_PARAM_CHECK(address != NULL);
    return service_control_busy() ? IM_ERR_BUSY : im_bt_forget(address);
}

error_code_t im_bt_service_bonded_addr_get(uint8_t index, uint8_t *addr_out)
{
    im_bt_link_key_t key;
    error_code_t ret;

    IM_PARAM_CHECK(addr_out != NULL);
    ret = im_bt_link_key_store_get_at(index, &key);
    if (ret == IM_OK) {
        memcpy(addr_out, key.addr, IM_BT_LINK_KEY_ADDR_LEN);
    }
    return ret;
}
