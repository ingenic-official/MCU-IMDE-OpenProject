/**
 * @file im_bt_skw6621.c
 * @brief SKW6621 Bluetooth backend for the chip-independent im_bt service.
 *
 * The vendor BTstack application (bt_demo/bt_demo/app) supplies the host task,
 * both A2DP roles and the Classic pairing module. This file adapts those
 * modules to im_bt_ops_t, so the shell `bt` command and the application HMI
 * never call vendor code directly. An AIC8800 backend can register the same
 * table shape later.
 *
 * The demo shell command set is intentionally not registered: the unified `bt`
 * command is the only user-facing control surface.
 */

#include "im_bt_skw6621.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "im_bt.h"
#include "im_bt_link_key_store.h"
#include "im_check.h"
#include "im_config.h"
#include "im_log.h"

#include "demo/a2dp_sink/swtbt_stack_a2dp_sink.h"
#include "demo/a2dp_source/swtbt_stack_a2dp_media.h"
#include "demo/a2dp_source/swtbt_stack_a2dp_source.h"
#include "demo/avrcp/swtbt_stack_avrcp.h"
#include "demo/classic/swtbt_stack_classic.h"
#include "demo/common/swtbt_stack_demo_dispatch.h"
#include "demo/common/swtbt_stack_demo_gap.h"
#include "demo/common/swtbt_stack_demo_link.h"
#include "demo/scan/swtbt_stack_scan.h"
#include "os/mutex.h"
#include "os/os.h"
#include "os/semaphore.h"
#include "os/thread.h"
#include "skw6621_bt_id.h"
#include "swtbt_stack_host.h"
#include "swtbt_stack_log.h"

#define IM_SKW6621_BT_READY_RETRY_COUNT 500U
#define IM_SKW6621_BT_READY_RETRY_MS 10U
/* Base name plus "-" and the 17-character address suffix. */
#define IM_SKW6621_BT_NAME_MAX 64U
#define IM_SKW6621_BT_SCAN_MAX 16U
#define IM_SKW6621_BT_SCAN_LOCK_TIMEOUT_MS 10U
#define IM_SKW6621_ROLE_TIMEOUT_MS 45000U
#define IM_SKW6621_ROLE_GRACE_MS 2000U

/* The device layer must not depend on the product audio port. The product
 * overrides this weak hook when its sink close is asynchronous. */
__attribute__((weak)) bool im_bt_skw6621_audio_idle_on_host(void)
{
    return true;
}

/* Exported by the delivered library; its common A2DP header is not shipped. */
void a2dp_deinit(void);

static volatile uint8_t s_started; /* host task created, never torn down */
static volatile uint8_t s_enabled; /* user-visible radio on/off */
static bool s_discoverable;
static im_bt_status_t s_status_cache;

/* Link events for the capability layer. The callback runs on the host task. */
static im_bt_event_cb_t s_event_cb;
static void *s_event_ctx;
static bool s_event_handler_added;
static hci_con_handle_t s_event_handle = HCI_CON_HANDLE_INVALID;
static swtbt_stack_packet_callback_registration_t s_event_registration;
static uint8_t s_event_peer[IM_BT_ADDR_LEN];
static bool s_event_peer_valid;
static uint8_t s_event_disconnect_reason;

/* Inquiry results for the capability layer. Written on the host task, read
 * from the application task, hence the mutex. */
static im_bt_scan_result_t s_scan_results[IM_SKW6621_BT_SCAN_MAX];
static uint32_t s_scan_count;
static DEFINE_MUTEX(s_scan_lock);

/* --------------------------------------------------------------------------
 *  Classic link-key DB adapter
 *
 *  Replace the vendor's in-memory DB with the common link-key store so bonds
 *  can survive a reboot. The capability layer provides the storage backend;
 *  all callbacks below run on the BTstack Host task.
 * -------------------------------------------------------------------------- */

static bool s_store_ready;

/*
 * The shared BTstack host may be started by the BLE backend before the
 * capability layer has registered the storage backend. The host loads the
 * table once when it starts, so retry the load from the vendor callbacks
 * until the dispatcher has a backend; after that it is a no-op.
 */
static void skw6621_link_key_db_ensure_ready(void)
{
    if (!s_store_ready && (im_bt_link_key_store_init(NULL) == IM_OK)) {
        s_store_ready = true;
    }
}

static void skw6621_link_key_db_open(void)
{
    /* The store is loaded by im_bt_link_key_store_init(). */
}

static void skw6621_link_key_db_set_local_bd_addr(bd_addr_t bd_addr)
{
    /* EFUSE may be blank: the controller's own address is then the only
     * stable per-module identity. */
    skw6621_bt_id_use_controller_addr(bd_addr);

    /* The PC's bond is keyed by this address. It must stay the same across
     * reboots, otherwise the host looks like a new device. */
    IM_LOGI("[skw] bt local address %s", bd_addr_to_str(bd_addr));
}

static void skw6621_link_key_db_close(void)
{
}

static int skw6621_link_key_db_get(bd_addr_t bd_addr, link_key_t link_key, link_key_type_t *type)
{
    im_bt_link_key_t entry;
    error_code_t ret;

    skw6621_link_key_db_ensure_ready();

    ret = im_bt_link_key_store_get(bd_addr, &entry);
    if (ret != IM_OK) {
        IM_LOGW("[skw] no stored link key for %s", bd_addr_to_str(bd_addr));
        return 0;
    }

    memcpy(link_key, entry.key, IM_BT_LINK_KEY_LEN);
    if (type != NULL) {
        *type = (link_key_type_t)entry.type;
    }

    return 1;
}

static void skw6621_link_key_db_put(bd_addr_t bd_addr, link_key_t link_key, link_key_type_t type)
{
    im_bt_link_key_t entry;
    error_code_t ret;

    skw6621_link_key_db_ensure_ready();

    entry.type = (uint8_t)type;
    memcpy(entry.addr, bd_addr, IM_BT_LINK_KEY_ADDR_LEN);
    memcpy(entry.key, link_key, IM_BT_LINK_KEY_LEN);

    ret = im_bt_link_key_store_set(&entry);
    if (ret != IM_OK) {
        IM_LOGE("store bt link key failed: %d", (int)ret);
    }
}

static void skw6621_link_key_db_delete(bd_addr_t bd_addr)
{
    error_code_t ret;

    skw6621_link_key_db_ensure_ready();

    ret = im_bt_link_key_store_delete(bd_addr);
    if (ret != IM_OK) {
        IM_LOGE("delete bt link key failed: %d", (int)ret);
    }
}

static int skw6621_link_key_db_iterator_init(swtbt_stack_link_key_iterator_t *it)
{
    if (it == NULL) {
        return 0;
    }

    it->context = (void *)(uintptr_t)0;
    return 1;
}

static int skw6621_link_key_db_iterator_get_next(swtbt_stack_link_key_iterator_t *it,
                                                 bd_addr_t bd_addr, link_key_t link_key,
                                                 link_key_type_t *type)
{
    im_bt_link_key_t entry;
    uintptr_t index;

    if (it == NULL) {
        return 0;
    }

    skw6621_link_key_db_ensure_ready();

    index = (uintptr_t)it->context;
    while (index < IM_BT_LINK_KEY_STORE_MAX) {
        if (im_bt_link_key_store_get_at((uint8_t)index, &entry) == IM_OK) {
            memcpy(bd_addr, entry.addr, IM_BT_LINK_KEY_ADDR_LEN);
            memcpy(link_key, entry.key, IM_BT_LINK_KEY_LEN);
            if (type != NULL) {
                *type = (link_key_type_t)entry.type;
            }
            it->context = (void *)(index + 1U);
            return 1;
        }
        index++;
    }

    it->context = (void *)index;
    return 0;
}

static void skw6621_link_key_db_iterator_done(swtbt_stack_link_key_iterator_t *it)
{
    if (it != NULL) {
        it->context = NULL;
    }
}

static const swtbt_stack_link_key_db_t s_skw6621_link_key_db = {
    .open = skw6621_link_key_db_open,
    .set_local_bd_addr = skw6621_link_key_db_set_local_bd_addr,
    .close = skw6621_link_key_db_close,
    .get_link_key = skw6621_link_key_db_get,
    .put_link_key = skw6621_link_key_db_put,
    .delete_link_key = skw6621_link_key_db_delete,
    .iterator_init = skw6621_link_key_db_iterator_init,
    .iterator_get_next = skw6621_link_key_db_iterator_get_next,
    .iterator_done = skw6621_link_key_db_iterator_done,
};

void im_bt_skw6621_link_key_db_init(void)
{
    error_code_t ret;

    ret = im_bt_link_key_store_init(NULL);
    if (ret == IM_OK) {
        im_bt_link_key_t entry;
        uint8_t index;
        uint8_t count = 0U;

        s_store_ready = true;
        for (index = 0U; index < IM_BT_LINK_KEY_STORE_MAX; index++) {
            if (im_bt_link_key_store_get_at(index, &entry) == IM_OK) {
                count++;
            }
        }
        IM_LOGI("[skw] bt link keys loaded: %u", (unsigned)count);
    } else {
        /* BLE may have started the host before the capability layer was
         * initialised; the callbacks retry the load. */
        IM_LOGW("bt link key store not ready yet: %d", (int)ret);
    }

    /* app_init runs before HCI power-on, so this becomes the DB used for the
     * controller's link-key requests. */
    hci_set_link_key_db(&s_skw6621_link_key_db);
}

static error_code_t skw6621_post_result(int result)
{
    switch (result) {
    case BTSTACK_DEMO_POST_OK:
        return IM_OK;
    case BTSTACK_DEMO_POST_NOT_READY:
        return IM_ERR_NOT_READY;
    case BTSTACK_DEMO_POST_QUEUE_FULL:
        return IM_ERR_BUSY;
    case BTSTACK_DEMO_POST_INVALID:
    default:
        return IM_ERR_INVALID_PARAM;
    }
}

static void skw6621_bt_deliver_event(im_bt_event_type_t type, const uint8_t *peer)
{
    im_bt_event_t event;

    if (s_event_cb == NULL) {
        return;
    }

    memset(&event, 0, sizeof(event));
    event.type = type;
    event.generation = swtbt_stack_demo_dispatch_generation();
    if (type == IM_BT_EVENT_LINK_DOWN) {
        /* Publish before waking the service so every LINK_DOWN observer sees
         * the same atomic snapshot rather than a late status field. */
        os_enter_critical();
        s_status_cache.disconnect_reason = s_event_disconnect_reason;
        os_exit_critical();
        event.disconnect_reason = s_event_disconnect_reason;
    } else if (peer != NULL) {
        memcpy(event.peer, peer, sizeof(event.peer));
    }
    s_event_cb(&event, s_event_ctx);
}

static void skw6621_bt_scan_record(const uint8_t *packet)
{
    bd_addr_t addr;
    im_bt_scan_result_t *entry = NULL;
    uint32_t i;
    uint16_t length;

    if (os_mutex_lock_timeout(&s_scan_lock, IM_SKW6621_BT_SCAN_LOCK_TIMEOUT_MS) != 0) {
        return;
    }

    gap_event_inquiry_result_get_bd_addr(packet, addr);
    for (i = 0U; i < s_scan_count; i++) {
        if (memcmp(s_scan_results[i].addr, addr, IM_BT_ADDR_LEN) == 0) {
            entry = &s_scan_results[i];
            break;
        }
    }
    if (entry == NULL) {
        if (s_scan_count >= IM_SKW6621_BT_SCAN_MAX) {
            os_mutex_unlock(&s_scan_lock);
            return;
        }
        entry = &s_scan_results[s_scan_count++];
        memset(entry, 0, sizeof(*entry));
        memcpy(entry->addr, addr, IM_BT_ADDR_LEN);
        IM_LOGI("[skw] scan found %02X:%02X:%02X:%02X:%02X:%02X", (unsigned)addr[0],
                (unsigned)addr[1], (unsigned)addr[2], (unsigned)addr[3], (unsigned)addr[4],
                (unsigned)addr[5]);
    }

    entry->class_of_device = gap_event_inquiry_result_get_class_of_device(packet);
    if (gap_event_inquiry_result_get_rssi_available(packet)) {
        entry->rssi = gap_event_inquiry_result_get_rssi(packet);
        entry->rssi_valid = true;
    }
    if (gap_event_inquiry_result_get_name_available(packet)) {
        const uint8_t *name = gap_event_inquiry_result_get_name(packet);
        uint16_t j;

        length = gap_event_inquiry_result_get_name_len(packet);
        if (length > (IM_BT_NAME_LEN - 1U)) {
            length = IM_BT_NAME_LEN - 1U;
        }
        for (j = 0U; j < length; j++) {
            /* The UI fonts only carry ASCII; unprintable bytes would render as
             * missing glyphs. */
            entry->name[j] = ((name[j] >= 0x20U) && (name[j] <= 0x7eU)) ? (char)name[j] : '.';
        }
        entry->name[length] = '\0';
    }

    os_mutex_unlock(&s_scan_lock);
}

static void skw6621_bt_event_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet,
                                     uint16_t size)
{
    (void)channel;
    if (packet_type != HCI_EVENT_PACKET || size < 2U || size < (uint16_t)packet[1] + 2U) {
        return;
    }

    switch (hci_event_packet_get_type(packet)) {
    case HCI_EVENT_CONNECTION_COMPLETE: {
        bd_addr_t peer;

        if (hci_event_connection_complete_get_status(packet) != ERROR_CODE_SUCCESS) {
            return;
        }
        if (hci_event_connection_complete_get_link_type(packet) != HCI_LINK_TYPE_ACL) {
            return;
        }
        hci_event_connection_complete_get_bd_addr(packet, peer);
        s_event_handle = hci_event_connection_complete_get_connection_handle(packet);
        memcpy(s_event_peer, peer, sizeof(s_event_peer));
        s_event_peer_valid = true;
        skw6621_bt_deliver_event(IM_BT_EVENT_LINK_UP, peer);
        break;
    }
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        if (s_event_handle == HCI_CON_HANDLE_INVALID) {
            return;
        }
        if (hci_event_disconnection_complete_get_connection_handle(packet) != s_event_handle) {
            return;
        }
        s_event_handle = HCI_CON_HANDLE_INVALID;
        s_event_peer_valid = false;
        s_event_disconnect_reason =
            hci_event_disconnection_complete_get_reason(packet);
        IM_LOGW("[skw] ACL disconnected reason=0x%02x",
                s_event_disconnect_reason);
        skw6621_bt_deliver_event(IM_BT_EVENT_LINK_DOWN, NULL);
        break;
    case GAP_EVENT_INQUIRY_RESULT:
        skw6621_bt_scan_record(packet);
        break;
    case GAP_EVENT_SECURITY_LEVEL:
        /* GAP emits this after the authentication procedure. The classic
         * module registers its handler first and moves its link state to
         * CONNECTED in the same dispatch, so the capability layer can open
         * A2DP as soon as it sees this event. */
        if (gap_event_security_level_get_status(packet) != 0U) {
            return;
        }
        if (gap_event_security_level_get_security_level(packet) < LEVEL_2) {
            return;
        }
        if (gap_event_security_level_get_handle(packet) != s_event_handle) {
            return;
        }
        if (!s_event_peer_valid) {
            return;
        }
        skw6621_bt_deliver_event(IM_BT_EVENT_LINK_SECURE, s_event_peer);
        break;
    default:
        break;
    }
}

/* BTstack handlers must be added on the host task; the demo dispatch queue is
 * the supported way to reach it from a caller task. */
static void skw6621_bt_add_event_handler_on_host(const void *data, uint16_t size)
{
    (void)data;
    (void)size;

    if (s_event_handler_added) {
        return;
    }
    s_event_registration.callback = skw6621_bt_event_handler;
    hci_add_event_handler(&s_event_registration);
    s_event_handler_added = true;
}

static void skw6621_bt_install_event_handler(void)
{
    int result;

    if (s_event_handler_added) {
        return;
    }

    /* The host may not have created its dispatch queue yet; enable() retries
     * once the host is up. */
    result = swtbt_stack_demo_dispatch_post(skw6621_bt_add_event_handler_on_host, NULL, 0U);
    if ((result != BTSTACK_DEMO_POST_OK) && (result != BTSTACK_DEMO_POST_NOT_READY)) {
        IM_LOGW("[skw] BT event handler post failed: %d", result);
    }
}

static error_code_t skw6621_bt_event_cb_set(im_bt_event_cb_t callback, void *user_ctx)
{
    s_event_cb = callback;
    s_event_ctx = user_ctx;
    skw6621_bt_install_event_handler();
    return IM_OK;
}

static error_code_t skw6621_bt_init(void)
{
    if (s_started) {
        return IM_OK;
    }
    /* The host task runs the BTstack run loop forever; it cannot be stopped
     * and recreated, so start it once and keep it resident. */
    /* The SDK defaults to WARN; this product only wants errors on the console.
     * The application can raise it later with swtbt_stack_log_set_level(). */
    (void)swtbt_stack_log_set_level(SWTBT_STACK_LOG_ERROR);
    swtbt_stack_app_start();
    s_started = 1U;
    /* Discoverable + connectable are enabled by enable() once the host is
     * working; classic init only sets the name and class of device. */
#ifdef CONFIG_WIRELESS_SKW6621_BT_DEBUG
    IM_LOGI("[skw] BT backend registered; host task started");
#endif
    return IM_OK;
}

static error_code_t skw6621_bt_deinit(void)
{
    /* The BTstack run loop never returns; stopping it would leave the shared
     * SDIO transport in an undefined state. */
    return IM_ERR_UNSUPPORTED;
}

static im_bt_role_t s_role;
static im_bt_role_t s_target_role;
/** Application local name; empty keeps the per-role factory name. */
static char s_local_name[IM_BT_LOCAL_NAME_MAX];
/** Base name plus the chip-unique suffix, rebuilt on every apply. */
static char s_generated_name[IM_SKW6621_BT_NAME_MAX];
static im_bt_role_state_t s_role_state;
static error_code_t s_role_error;
static swtbt_stack_timer_source_t s_role_timer;
static DEFINE_MUTEX(s_role_lock);
static semaphore_t s_role_done;
static bool s_role_sem_ready;
static volatile bool s_role_pending;
static bool s_role_changing;
static bool s_role_resume;
static bool s_acl_close_requested;
static uint32_t s_role_deadline;
static uint32_t s_role_grace;
static volatile bool s_role_cancelled;
static volatile bool s_scan_stop_pending;
static bool s_scan_stop_seen;
static uint32_t s_source_stop_next;
static uint32_t s_source_stop_pending;
static uint32_t s_source_stop_completed;

im_bt_role_t im_bt_skw6621_role_on_host(void)
{
    return s_role;
}

bool im_bt_skw6621_accept_on_host(void)
{
    return s_enabled && !s_role_changing && s_role_state == IM_BT_ROLE_READY;
}

static void skw6621_publish_status(void)
{
    im_bt_status_t status = {0};
    swtbt_stack_demo_link_snapshot_t link;
    swtbt_stack_classic_get_snapshot_on_host(&link);
    status.enabled = s_enabled != 0U;
    status.discoverable = s_discoverable;
    status.connected = link.phase == BTSTACK_DEMO_LINK_READY;
    if (link.phase != BTSTACK_DEMO_LINK_IDLE) {
        status.peer_valid = true;
        memcpy(status.peer, link.peer, sizeof(status.peer));
    }
    if (s_role == IM_BT_ROLE_SINK) {
        swtbt_a2dp_sink_status_t sink;
        swtbt_stack_a2dp_sink_status_get(&sink);
        status.streaming = sink.streaming != 0U;
        status.sample_rate_hz = sink.sample_rate;
        status.channels = sink.channels;
        status.volume_0_127 = sink.volume_0_127;
        status.packets = sink.packets;
        status.dropped_frames = sink.dropped_frames;
        status.xruns = sink.xruns;
        status.errors = sink.errors;
    } else if (s_role == IM_BT_ROLE_SOURCE) {
        swtbt_a2dp_source_status_t source;
        swtbt_stack_a2dp_status_get(&source);
        swtbt_stack_demo_link_snapshot_t profile;
        swtbt_stack_a2dp_get_snapshot_on_host(&profile);
        status.a2dp_ready = profile.phase == BTSTACK_DEMO_LINK_READY;
        status.a2dp_idle = source.idle != 0U;
        if (status.a2dp_idle && s_source_stop_pending != 0U) {
            s_source_stop_completed = s_source_stop_pending;
            s_source_stop_pending = 0U;
        }
        status.a2dp_stop_completed = s_source_stop_completed;
        status.streaming = source.streaming != 0U;
        status.sample_rate_hz = source.sample_rate;
        status.channels = source.channels;
    }
    status.role = s_role;
    status.target_role = s_target_role;
    status.role_state = s_role_state;
    status.last_error = s_role_error;
    status.disconnect_reason = s_event_disconnect_reason;
    /* Connecting, connected, pairing or tearing down: the Classic module only
     * accepts a bond change while its link state is idle. */
    status.link_busy = link.phase != BTSTACK_DEMO_LINK_IDLE;
    status.generation = swtbt_stack_demo_dispatch_generation();
    if (s_scan_stop_seen && swtbt_stack_scan_idle_on_host()) {
        __atomic_store_n(&s_scan_stop_pending, false, __ATOMIC_RELEASE);
        s_scan_stop_seen = false;
    }
    status.scanning =
        !swtbt_stack_scan_idle_on_host() || __atomic_load_n(&s_scan_stop_pending, __ATOMIC_ACQUIRE);
    swtbt_stack_linked_list_iterator_t iterator;
    hci_connections_get_iterator(&iterator);
    while (swtbt_stack_linked_list_iterator_has_next(&iterator)) {
        hci_connection_t *connection =
            (hci_connection_t *)swtbt_stack_linked_list_iterator_next(&iterator);
        if (hci_is_le_connection_type(connection->address_type)) {
            status.connection_busy = true;
        }
    }
    status.state = s_role_state == IM_BT_ROLE_ERROR ? IM_BT_STATE_ERROR
                   : !s_enabled                     ? IM_BT_STATE_OFF
                   : status.streaming               ? IM_BT_STATE_STREAMING
                   : status.connected               ? IM_BT_STATE_CONNECTED
                                                    : IM_BT_STATE_IDLE;
    os_enter_critical();
    s_status_cache = status;
    os_exit_critical();
}

static bool skw6621_profiles_idle(void)
{
    swtbt_stack_demo_link_snapshot_t classic;
    swtbt_stack_classic_get_snapshot_on_host(&classic);
    return classic.phase == BTSTACK_DEMO_LINK_IDLE && !swtbt_stack_a2dp_active_on_host() &&
           swtbt_stack_a2dp_sink_idle_on_host() && !swtbt_stack_avrcp_active_on_host() &&
           swtbt_stack_scan_idle_on_host() && sdp_client_ready() &&
           *avdtp_get_connections() == NULL &&
           im_bt_skw6621_audio_idle_on_host();
}

static void skw6621_finish_role(error_code_t result)
{
    s_role_error = result;
    s_role_state = result == IM_OK ? IM_BT_ROLE_READY : IM_BT_ROLE_ERROR;
    if (result != IM_OK) {
        s_enabled = 0U;
        s_discoverable = false;
    }
    s_role_changing = false;
    /* A failed cleanup stays gated. Only another explicit, safe retry can
     * expose a new endpoint. BLE/control work is never gated here. */
    swtbt_stack_demo_dispatch_gate_classic(result != IM_OK);
    skw6621_publish_status();
    /* Publish completion and its wakeup together. A caller that timed out
     * must not drain the next request's semaphore before this post arrives. */
    os_enter_critical();
    __atomic_store_n(&s_role_pending, false, __ATOMIC_RELEASE);
    os_semaphore_post(&s_role_done);
    os_exit_critical();
}

static const char *skw6621_local_name(void)
{
    char suffix[IM_BT_NAME_SUFFIX_MAX];

    /* Application names are applied verbatim; the suffix only keeps the
     * factory default unique per chip. */
    if (s_local_name[0] != '\0') {
        return s_local_name;
    }

    /* Same address suffix as BLE so both names identify the same board. */
    if (skw6621_bt_id_get_public_string(suffix, sizeof(suffix)) != IM_OK) {
        return IM_BT_DEFAULT_NAME;
    }
    (void)snprintf(s_generated_name, sizeof(s_generated_name), "%s-%s",
                   IM_BT_DEFAULT_NAME, suffix);
    return s_generated_name;
}

static error_code_t skw6621_bt_name_suffix_get(char *suffix_out, size_t suffix_size)
{
    return skw6621_bt_id_get_public_string(suffix_out, suffix_size);
}

/* Host task: apply the stored name. gap_set_local_name() also refreshes the
 * EIR name while no custom EIR is installed, so the next inquiry shows it. */
static void skw6621_name_on_host(const void *data, uint16_t size)
{
    (void)data;
    (void)size;
    if (s_role == IM_BT_ROLE_NONE) {
        return;
    }
    gap_set_local_name(skw6621_local_name());
}

static void skw6621_role_tick(swtbt_stack_timer_source_t *timer)
{
    uint32_t now = swtbt_stack_run_loop_get_time_ms();
    if (s_role_changing) {
        if ((int32_t)(now - s_role_deadline) >= 0 ||
            __atomic_load_n(&s_role_cancelled, __ATOMIC_ACQUIRE)) {
            skw6621_finish_role(IM_ERR_TIMEOUT);
        } else if (skw6621_profiles_idle()) {
            error_code_t ret = IM_OK;
            if (s_role == IM_BT_ROLE_SINK) {
                ret = swtbt_stack_a2dp_sink_deinit_on_host();
            } else if (s_role == IM_BT_ROLE_SOURCE) {
                ret = swtbt_stack_a2dp_deinit_on_host();
            }
            if (ret == IM_OK) {
                s_role = IM_BT_ROLE_NONE;
                a2dp_deinit();
                /* Only a role change rebuilds the endpoint. A disable
                 * operation uses the current role as its target as well. */
                ret = s_target_role == IM_BT_ROLE_SINK ? swtbt_stack_a2dp_sink_init(skw6621_local_name())
                                                       : swtbt_stack_a2dp_init();
                if (ret == IM_OK) {
                    s_role = s_target_role;
                    gap_set_local_name(skw6621_local_name());
                    /*
                     * Sink: audio rendering, major Audio/Video, minor
                     * Loudspeaker. Do not set the Capturing service bit:
                     * Android otherwise classifies the product as a
                     * microphone/call endpoint instead of a media speaker.
                     */
                    gap_set_class_of_device(s_role == IM_BT_ROLE_SINK ? 0x240414U : 0x200400U);
                    s_enabled = s_role_resume ? 1U : 0U;
                    s_discoverable = s_role_resume && s_role == IM_BT_ROLE_SINK;
                    gap_discoverable_control(s_discoverable);
                    gap_connectable_control(s_discoverable);
                }
            }
            skw6621_finish_role(ret);
        } else if (!s_acl_close_requested && (int32_t)(now - s_role_grace) >= 0) {
            s_acl_close_requested = true;
            swtbt_stack_classic_disconnect_on_host();
        }
    }
    skw6621_publish_status();
    swtbt_stack_run_loop_set_timer(timer, 50U);
    swtbt_stack_run_loop_add_timer(timer);
}

void im_bt_skw6621_stack_init(void)
{
    /* Shared initialization is called once by the Host, including when BLE
     * starts it before the Bluetooth application's prepare(). */
    sdp_init();
    avdtp_init();
    swtbt_stack_avrcp_init();
    if (s_event_cb != NULL) {
        skw6621_bt_add_event_handler_on_host(NULL, 0U);
    }
    s_started = 1U;
    swtbt_stack_run_loop_set_timer_handler(&s_role_timer, skw6621_role_tick);
    swtbt_stack_run_loop_set_timer(&s_role_timer, 50U);
    swtbt_stack_run_loop_add_timer(&s_role_timer);
}

typedef struct {
    im_bt_role_t role;
    bool enable;
    bool change;
} skw6621_role_request_t;

static void skw6621_role_request_on_host(const void *data, uint16_t size)
{
    const skw6621_role_request_t *request = data;
    if (size != sizeof(*request)) {
        skw6621_finish_role(IM_ERR_INVALID_PARAM);
        return;
    }
    s_target_role = request->role;
    if (request->enable && !request->change && s_role == request->role &&
        s_role_state == IM_BT_ROLE_READY) {
        s_enabled = 1U;
        s_discoverable = s_role == IM_BT_ROLE_SINK;
        gap_set_local_name(skw6621_local_name());
        gap_discoverable_control(s_discoverable);
        gap_connectable_control(s_discoverable);
        skw6621_finish_role(IM_OK);
        return;
    }
    s_role_resume = request->enable;
    s_source_stop_pending = 0U;
    s_role_changing = true;
    s_role_state = IM_BT_ROLE_SWITCHING;
    __atomic_store_n(&s_scan_stop_pending, false, __ATOMIC_RELEASE);
    s_scan_stop_seen = false;
    swtbt_stack_demo_dispatch_gate_classic(1);
    s_role_deadline = swtbt_stack_run_loop_get_time_ms() + IM_SKW6621_ROLE_TIMEOUT_MS;
    s_role_grace = swtbt_stack_run_loop_get_time_ms() + IM_SKW6621_ROLE_GRACE_MS;
    s_acl_close_requested = false;
    s_discoverable = false;
    gap_discoverable_control(0);
    gap_connectable_control(0);
    swtbt_stack_scan_stop_on_host();
    swtbt_stack_a2dp_media_stop();
    if (s_role == IM_BT_ROLE_SINK) {
        swtbt_stack_a2dp_sink_stop_on_host();
    } else if (s_role == IM_BT_ROLE_SOURCE) {
        swtbt_stack_a2dp_disconnect_on_host();
    }
    swtbt_stack_avrcp_disconnect_on_host();
    skw6621_publish_status();
}

static error_code_t skw6621_role_request(im_bt_role_t role, bool enable, bool change)
{
    skw6621_role_request_t request = {.role = role, .enable = enable, .change = change};
    error_code_t ret;
    if (os_mutex_try_lock(&s_role_lock) == 0) {
        return IM_ERR_BUSY;
    }
    if (__atomic_load_n(&s_role_pending, __ATOMIC_ACQUIRE)) {
        os_mutex_unlock(&s_role_lock);
        return IM_ERR_BUSY;
    }
    if (!s_role_sem_ready) {
        if (os_semaphore_init(&s_role_done, 0U) != 0) {
            os_mutex_unlock(&s_role_lock);
            return IM_ERR_NO_MEMORY;
        }
        s_role_sem_ready = true;
    }
    ret = skw6621_bt_init();
    for (uint32_t i = 0U; ret == IM_OK && hci_get_state() != HCI_STATE_WORKING; i++) {
        if (i >= IM_SKW6621_BT_READY_RETRY_COUNT) {
            ret = IM_ERR_TIMEOUT;
            break;
        }
        os_msleep(IM_SKW6621_BT_READY_RETRY_MS);
    }
    if (ret == IM_OK) {
        while (os_semaphore_try_wait(&s_role_done) == 0) {
        }
        __atomic_store_n(&s_role_cancelled, false, __ATOMIC_RELEASE);
        __atomic_store_n(&s_role_pending, true, __ATOMIC_RELEASE);
        ret = skw6621_post_result(swtbt_stack_demo_dispatch_post(skw6621_role_request_on_host,
                                                                 &request, sizeof(request)));
        if (ret != IM_OK) {
            __atomic_store_n(&s_role_pending, false, __ATOMIC_RELEASE);
        } else if (os_semaphore_wait_timeout(&s_role_done, IM_SKW6621_ROLE_TIMEOUT_MS + 1000U)) {
            os_enter_critical();
            if (__atomic_load_n(&s_role_pending, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&s_role_cancelled, true, __ATOMIC_RELEASE);
                ret = IM_ERR_TIMEOUT;
            } else {
                ret = s_role_error;
            }
            os_exit_critical();
        } else {
            ret = s_role_error;
        }
    }
    os_mutex_unlock(&s_role_lock);
    return ret;
}

static im_bt_role_t skw6621_default_role(void)
{
#if defined(CONFIG_WIRELESS_SKW6621_BT_SOURCE)
    return IM_BT_ROLE_SOURCE;
#else
    return IM_BT_ROLE_SINK;
#endif
}

static error_code_t skw6621_bt_role_set(im_bt_role_t role)
{
    im_bt_status_t status;
    os_enter_critical();
    status = s_status_cache;
    os_exit_critical();
    if (status.role == role && status.role_state == IM_BT_ROLE_READY &&
        !__atomic_load_n(&s_role_pending, __ATOMIC_ACQUIRE)) {
        return IM_OK;
    }
    return skw6621_role_request(role, status.enabled, true);
}

static error_code_t skw6621_bt_name_set(const char *name)
{
    size_t length = strlen(name);
    error_code_t ret;

    if (length >= IM_BT_LOCAL_NAME_MAX) {
        return IM_ERR_INVALID_PARAM;
    }
    memcpy(s_local_name, name, length + 1U);
    ret = skw6621_post_result(
        swtbt_stack_demo_dispatch_post_classic(skw6621_name_on_host, NULL, 0U));
    /* No host yet: the name is stored and applied by the next enable or role
     * switch, so a deferred apply is not an error. */
    if (ret == IM_ERR_NOT_READY) {
        ret = IM_OK;
    }
    return ret;
}

static error_code_t skw6621_bt_enable(void)
{
    im_bt_role_t role;
    os_enter_critical();
    role = s_status_cache.role;
    os_exit_critical();
    return skw6621_role_request(role != IM_BT_ROLE_NONE ? role : skw6621_default_role(), true,
                                false);
}

static error_code_t skw6621_bt_disable(void)
{
    im_bt_status_t status;
    os_enter_critical();
    status = s_status_cache;
    os_exit_critical();
    if (!s_started || (status.role == IM_BT_ROLE_NONE && status.role_state == IM_BT_ROLE_READY)) {
        return IM_OK;
    }
    return skw6621_role_request(
        status.role != IM_BT_ROLE_NONE ? status.role : skw6621_default_role(), false, false);
}

static void skw6621_discoverable_on_host(const void *data, uint16_t size)
{
    if (size != sizeof(bool) || s_role != IM_BT_ROLE_SINK || !im_bt_skw6621_accept_on_host()) {
        return;
    }
    s_discoverable = *(const bool *)data;
    if (s_discoverable) {
        /* A phone that reconnects must find the speaker again after any link
         * loss, including a page-scan-only reconnect. */
        gap_set_page_scan_activity(0x0100U, 0x0040U);
        gap_set_page_scan_type(PAGE_SCAN_MODE_INTERLACED);
        gap_connectable_control(1);
    }
    gap_discoverable_control(s_discoverable);
    if (!s_discoverable) {
        gap_connectable_control(0);
    }
    skw6621_publish_status();
}

static error_code_t skw6621_bt_discoverable_set(bool enable)
{
    if (__atomic_load_n(&s_role_pending, __ATOMIC_ACQUIRE)) {
        return IM_ERR_BUSY;
    }
    return skw6621_post_result(swtbt_stack_demo_dispatch_post_classic(skw6621_discoverable_on_host,
                                                                      &enable, sizeof(enable)));
}

static error_code_t skw6621_control_ready(bool source)
{
    im_bt_status_t status;
    os_enter_critical();
    status = s_status_cache;
    os_exit_critical();
    if (__atomic_load_n(&s_role_pending, __ATOMIC_ACQUIRE) ||
        status.role_state == IM_BT_ROLE_ERROR) {
        return IM_ERR_BUSY;
    }
    if (!status.enabled) {
        return IM_ERR_NOT_READY;
    }
    if (source && status.role != IM_BT_ROLE_SOURCE) {
        return IM_ERR_UNSUPPORTED;
    }
    if (source && status.connection_busy) {
        return IM_ERR_BUSY;
    }
    return IM_OK;
}

static error_code_t skw6621_bt_connect(const uint8_t *address)
{
    error_code_t ready = skw6621_control_ready(false);
    if (ready != IM_OK) {
        return ready;
    }
    IM_PARAM_CHECK(address != NULL);
    return skw6621_post_result(swtbt_stack_classic_connect(address));
}

static error_code_t skw6621_bt_disconnect(void)
{
    im_bt_status_t status;
    error_code_t ready = skw6621_control_ready(false);
    if (ready != IM_OK) {
        return ready;
    }
    os_enter_critical();
    status = s_status_cache;
    os_exit_critical();
    if (!status.connected && !status.link_busy) {
        return IM_OK;
    }
    return skw6621_post_result(swtbt_stack_classic_disconnect());
}

static error_code_t skw6621_bt_pair(const uint8_t *address)
{
    error_code_t ready = skw6621_control_ready(false);
    if (ready != IM_OK) {
        return ready;
    }
    return skw6621_post_result(swtbt_stack_classic_pair(address));
}

static error_code_t skw6621_bt_forget(const uint8_t *address)
{
    error_code_t ready = skw6621_control_ready(false);
    if (ready != IM_OK) {
        return ready;
    }
    IM_PARAM_CHECK(address != NULL);
    return skw6621_post_result(swtbt_stack_classic_forget(address));
}

static error_code_t skw6621_bt_scan_start(uint32_t duration_ms)
{
    error_code_t ready = skw6621_control_ready(true);
    if (ready != IM_OK) {
        return ready;
    }
    uint32_t seconds;
    int result;

    if (!s_started || (s_enabled == 0U)) {
        return IM_ERR_NOT_READY;
    }
    if (duration_ms == 0U) {
        seconds = 10U;
    } else {
        seconds = (duration_ms + 999U) / 1000U;
    }

    if (os_mutex_lock_timeout(&s_scan_lock, IM_SKW6621_BT_SCAN_LOCK_TIMEOUT_MS) == 0) {
        s_scan_count = 0U;
        os_mutex_unlock(&s_scan_lock);
    }

    result = swtbt_stack_scan_start(BTSTACK_SCAN_CLASSIC, seconds);
    return skw6621_post_result(result);
}

static void skw6621_scan_stop_on_host(const void *data, uint16_t size)
{
    (void)data;
    (void)size;
    swtbt_stack_scan_stop_on_host();
    s_scan_stop_seen = true;
    skw6621_publish_status();
}

static error_code_t skw6621_bt_scan_stop(void)
{
    error_code_t ready = skw6621_control_ready(false);
    if (ready != IM_OK) {
        return ready;
    }
    if (!s_started) {
        return IM_ERR_NOT_READY;
    }
    __atomic_store_n(&s_scan_stop_pending, true, __ATOMIC_RELEASE);
    error_code_t ret = skw6621_post_result(
        swtbt_stack_demo_dispatch_post_classic(skw6621_scan_stop_on_host, NULL, 0U));
    if (ret != IM_OK) {
        __atomic_store_n(&s_scan_stop_pending, false, __ATOMIC_RELEASE);
    }
    return ret;
}

static error_code_t skw6621_bt_scan_results_get(im_bt_scan_result_t *results_out,
                                                uint32_t max_results, uint32_t *count_out)
{
    uint32_t i;

    IM_PARAM_CHECK(count_out != NULL);
    if (os_mutex_lock_timeout(&s_scan_lock, IM_SKW6621_BT_SCAN_LOCK_TIMEOUT_MS) != 0) {
        return IM_ERR_BUSY;
    }

    *count_out = s_scan_count;
    for (i = 0U; (i < s_scan_count) && (i < max_results); i++) {
        results_out[i] = s_scan_results[i];
    }
    os_mutex_unlock(&s_scan_lock);
    return IM_OK;
}

static error_code_t skw6621_bt_a2dp_connect(const uint8_t *address)
{
    error_code_t ready = skw6621_control_ready(true);
    if (ready != IM_OK) {
        return ready;
    }
    IM_PARAM_CHECK(address != NULL);
    return skw6621_post_result(swtbt_stack_a2dp_connect(address));
}

/* The Source helper above is role-specific. The product Sink uses the same
 * Host dispatch, but opens AVDTP with the Sink role. */
static void skw6621_sink_connect_on_host(const void *data, uint16_t size)
{
    if (size != IM_BT_ADDR_LEN || data == NULL) {
        return;
    }
    (void)swtbt_stack_a2dp_sink_connect_on_host((const uint8_t *)data);
}

static error_code_t skw6621_bt_a2dp_sink_connect(const uint8_t *address)
{
    IM_PARAM_CHECK(address != NULL);
    if (s_role != IM_BT_ROLE_SINK || s_role_state != IM_BT_ROLE_READY ||
        !s_enabled || !s_started || __atomic_load_n(&s_role_pending, __ATOMIC_ACQUIRE)) {
        return IM_ERR_NOT_READY;
    }
    return skw6621_post_result(
        swtbt_stack_demo_dispatch_post_classic(skw6621_sink_connect_on_host, address,
                                               IM_BT_ADDR_LEN));
}

static error_code_t skw6621_bt_a2dp_play(void)
{
    error_code_t ready = skw6621_control_ready(true);
    if (ready != IM_OK) {
        return ready;
    }
    return skw6621_post_result(swtbt_stack_a2dp_play());
}

static error_code_t skw6621_bt_a2dp_pause(void)
{
    error_code_t ready = skw6621_control_ready(true);
    if (ready != IM_OK) {
        return ready;
    }
    return skw6621_post_result(swtbt_stack_a2dp_pause());
}

static error_code_t skw6621_bt_a2dp_stop(void)
{
    error_code_t ready = skw6621_control_ready(true);
    if (ready != IM_OK) {
        return ready;
    }
    return skw6621_post_result(swtbt_stack_a2dp_stop());
}

static void skw6621_source_stop_on_host(const void *data, uint16_t size)
{
    if (size != sizeof(uint32_t) || s_role != IM_BT_ROLE_SOURCE ||
        !im_bt_skw6621_accept_on_host()) {
        return;
    }
    s_source_stop_pending = *(const uint32_t *)data;
    (void)swtbt_stack_a2dp_stop_on_host();
    skw6621_publish_status();
}

static error_code_t skw6621_bt_a2dp_stop_request(uint32_t *request_out)
{
    IM_PARAM_CHECK(request_out != NULL);
    error_code_t ret = skw6621_control_ready(true);
    if (ret != IM_OK) {
        return ret;
    }
    os_enter_critical();
    uint32_t request = ++s_source_stop_next;
    if (request == 0U) {
        request = ++s_source_stop_next;
    }
    os_exit_critical();
    ret = skw6621_post_result(swtbt_stack_demo_dispatch_post_classic(skw6621_source_stop_on_host,
                                                                     &request, sizeof(request)));
    if (ret == IM_OK) {
        *request_out = request;
    }
    return ret;
}

static void skw6621_volume_on_host(const void *data, uint16_t size)
{
    if (size == sizeof(uint8_t) && s_role == IM_BT_ROLE_SINK && im_bt_skw6621_accept_on_host()) {
        swtbt_stack_a2dp_sink_set_volume(*(const uint8_t *)data);
    }
}

static error_code_t skw6621_bt_volume_set(uint8_t volume_0_127)
{
    error_code_t ret = skw6621_control_ready(false);
    if (ret != IM_OK) {
        return ret;
    }
    if (s_role != IM_BT_ROLE_SINK) {
        return IM_ERR_UNSUPPORTED;
    }
    return skw6621_post_result(swtbt_stack_demo_dispatch_post_classic(
        skw6621_volume_on_host, &volume_0_127, sizeof(volume_0_127)));
}

static error_code_t skw6621_bt_status_get(im_bt_status_t *status_out)
{
    IM_PARAM_CHECK(status_out != NULL);
    os_enter_critical();
    *status_out = s_status_cache;
    os_exit_critical();
    status_out->scanning |= __atomic_load_n(&s_scan_stop_pending, __ATOMIC_ACQUIRE);
    return IM_OK;
}

static const im_bt_ops_t s_skw6621_bt_ops = {
    .name = "skw6621",
    .init = skw6621_bt_init,
    .deinit = skw6621_bt_deinit,
    .enable = skw6621_bt_enable,
    .disable = skw6621_bt_disable,
    .discoverable_set = skw6621_bt_discoverable_set,
    .connect = skw6621_bt_connect,
    .disconnect = skw6621_bt_disconnect,
    .pair = skw6621_bt_pair,
    .forget = skw6621_bt_forget,
    .volume_set = skw6621_bt_volume_set,
    .status_get = skw6621_bt_status_get,
    .event_cb_set = skw6621_bt_event_cb_set,
    .scan_start = skw6621_bt_scan_start,
    .scan_stop = skw6621_bt_scan_stop,
    .scan_results_get = skw6621_bt_scan_results_get,
    .name_set = skw6621_bt_name_set,
    .name_suffix_get = skw6621_bt_name_suffix_get,
    .role_set = skw6621_bt_role_set,
    .a2dp_connect = skw6621_bt_a2dp_connect,
    .a2dp_sink_connect = skw6621_bt_a2dp_sink_connect,
    .a2dp_play = skw6621_bt_a2dp_play,
    .a2dp_pause = skw6621_bt_a2dp_pause,
    .a2dp_stop = skw6621_bt_a2dp_stop,
    .a2dp_stop_request = skw6621_bt_a2dp_stop_request,
};

void im_bt_skw6621_register(void)
{
    error_code_t ret;

    skw6621_bt_id_init();
    ret = im_bt_register_ops(&s_skw6621_bt_ops);

    if (ret != IM_OK) {
        IM_LOGE("[skw] BT backend registration failed ret=%d", (int)ret);
    }
}
