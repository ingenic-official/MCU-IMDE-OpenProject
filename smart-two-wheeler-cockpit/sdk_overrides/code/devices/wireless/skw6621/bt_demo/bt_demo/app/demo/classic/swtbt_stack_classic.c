/* Classic ACL/security test. All state and GAP calls run on the Host. */
#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "demo/common/swtbt_stack_demo_dispatch.h"
#include "demo/common/swtbt_stack_demo_gap.h"
#include "im_bt_skw6621.h"
#include "swtbt_stack_classic.h"

#define IM_BT_CLASSIC_CONNECT_TIMEOUT_MS 30000U
#define IM_BT_CLASSIC_PAIR_TIMEOUT_MS 45000U
#define IM_BT_CLASSIC_SECURITY_TIMEOUT_MS 10000U
#define IM_BT_CLASSIC_DISCONNECT_TIMEOUT_MS 10000U

typedef enum {
    CLASSIC_IDLE,
    CLASSIC_CONNECTING,
    CLASSIC_CONNECTED,
    CLASSIC_PAIRING,
    CLASSIC_DISCONNECTING,
    CLASSIC_FAULT
} classic_state_t;

typedef enum {
    REQUEST_CONNECT,
    REQUEST_PAIR,
    REQUEST_DISCONNECT,
    REQUEST_STATUS,
    REQUEST_BONDS,
    REQUEST_FORGET,
    REQUEST_PIN,
    REQUEST_PASSKEY,
    REQUEST_DISCOVERABLE
} classic_request_type_t;

typedef struct {
    classic_request_type_t type;

    union {
        bd_addr_t address;
        char pin[BTSTACK_CLASSIC_PIN_MAX + 1];
        uint32_t passkey;
        uint8_t enable;
    } value;
} classic_request_t;

typedef char
    classic_request_fits_queue[sizeof(classic_request_t) <= BTSTACK_DEMO_REQUEST_BYTES ? 1 : -1];

static struct {
    classic_state_t state;
    bd_addr_t peer;
    hci_con_handle_t handle;
    uint8_t initialized;
    uint8_t have_peer;
    uint8_t pair_after_connect;
    uint8_t stop_requested;
    uint8_t pin_pending;
    uint8_t passkey_pending;
    uint8_t drop_link_key_after_disconnect;
    uint8_t security_request_pending;
    uint8_t security_level;
    uint8_t last_status;
    char pin[BTSTACK_CLASSIC_PIN_MAX + 1];
} link;

static swtbt_stack_timer_source_t operation_timer;
static swtbt_stack_packet_callback_registration_t hci_registration;

static void begin_disconnect(void);
static void begin_pairing(void);
static void reject_pending_reply(void);
static void request_link_security(void);

static const char *state_name(void)
{
    static const char *names[] = {"idle",    "connecting",    "connected",
                                  "pairing", "disconnecting", "fault"};
    return names[link.state];
}

static int address_valid(const bd_addr_t address)
{
    unsigned int i;
    int zero = 1;
    int broadcast = 1;
    if (address == NULL) {
        return 0;
    }
    for (i = 0; i < 6; i++) {
        if (address[i] != 0) {
            zero = 0;
        }
        if (address[i] != 0xff) {
            broadcast = 0;
        }
    }
    return !zero && !broadcast;
}

static int selected_peer(const bd_addr_t address)
{
    return link.have_peer && bd_addr_cmp(address, link.peer) == 0;
}

static int cached_key(bd_addr_t address)
{
    link_key_t key;
    link_key_type_t type;
    int found = gap_get_link_key_for_bd_addr(address, key, &type);
    memset(key, 0, sizeof(key));
    return found;
}

static void arm_timer(uint32_t milliseconds)
{
    swtbt_stack_run_loop_remove_timer(&operation_timer);
    swtbt_stack_run_loop_set_timer(&operation_timer, milliseconds);
    swtbt_stack_run_loop_add_timer(&operation_timer);
}

static void become_idle(const char *reason, uint8_t status)
{
    swtbt_stack_run_loop_remove_timer(&operation_timer);
    link.state = CLASSIC_IDLE;
    link.handle = HCI_CON_HANDLE_INVALID;
    link.security_level = LEVEL_0;
    link.pair_after_connect = 0;
    link.stop_requested = 0;
    link.pin_pending = 0;
    link.passkey_pending = 0;
    link.drop_link_key_after_disconnect = 0;
    link.security_request_pending = 0;
    link.security_level = LEVEL_0;
    link.last_status = status;
    swtbt_stack_demo_gap_release(BTSTACK_DEMO_GAP_OWNER_CLASSIC);
    printf("[swtbt_stack_classic] idle: %s status=0x%02x\n", reason, status);
}

static void enter_fault(const char *reason, uint8_t status)
{
    swtbt_stack_run_loop_remove_timer(&operation_timer);
    link.state = CLASSIC_FAULT;
    link.stop_requested = 1;
    link.pair_after_connect = 0;
    link.pin_pending = 0;
    link.passkey_pending = 0;
    link.last_status = status;
    printf(
        "[swtbt_stack_classic] fault: %s status=0x%02x; await cleanup or restart Host/controller\n",
        reason, status);
}

static void pairing_failed(const char *reason, uint8_t status)
{
    if ((link.state != CLASSIC_PAIRING) &&
        !((link.state == CLASSIC_CONNECTED) && link.security_request_pending)) {
        return;
    }
    swtbt_stack_run_loop_remove_timer(&operation_timer);
    link.state = CLASSIC_CONNECTED;
    link.pair_after_connect = 0;
    link.security_request_pending = 0;
    link.last_status = status;
    link.security_level = (uint8_t)gap_security_level(link.handle);
    if (status == ERROR_CODE_PIN_OR_KEY_MISSING) {
        link.drop_link_key_after_disconnect = 1;
    }
    printf("[swtbt_stack_classic] pairing failed: %s status=0x%02x; closing ACL\n",
           reason, status);
    /*
     * Do not leave a half-secure ACL looking connected to the phone. A stale
     * peer-side key otherwise occupies the single HCI slot forever: the phone
     * shows a link but can neither re-pair nor open A2DP. Closing it returns
     * us to connectable idle and lets the normal retry/pair path run again.
     */
    link.stop_requested = 1;
    reject_pending_reply();
    begin_disconnect();
}

static void reject_pending_reply(void)
{
    if (link.pin_pending) {
        (void)gap_pin_code_negative(link.peer);
    }
    if (link.passkey_pending) {
        (void)gap_ssp_passkey_negative(link.peer);
    }
    link.pin_pending = 0;
    link.passkey_pending = 0;
}

static void operation_timeout(swtbt_stack_timer_source_t *timer)
{
    (void)timer;
    if ((link.state == CLASSIC_PAIRING) ||
        ((link.state == CLASSIC_CONNECTED) && link.security_request_pending)) {
        printf("[swtbt_stack_classic] pairing timeout; closing ACL\n");
        link.security_request_pending = 0;
        link.stop_requested = 1;
        reject_pending_reply();
        begin_disconnect();
    } else if (link.state == CLASSIC_CONNECTING || link.state == CLASSIC_DISCONNECTING) {
        /* There is no public Classic equivalent of LE gap_connect_cancel().
         * A late successful connection is still closed by packet_handler. */
        enter_fault("operation timeout", ERROR_CODE_CONNECTION_TIMEOUT);
    }
}

static void begin_disconnect(void)
{
    uint8_t status;
    if (link.state == CLASSIC_DISCONNECTING) {
        return;
    }
    if (link.handle == HCI_CON_HANDLE_INVALID) {
        return;
    }
    link.stop_requested = 1;
    link.pair_after_connect = 0;
    reject_pending_reply();
    link.state = CLASSIC_DISCONNECTING;
    arm_timer(IM_BT_CLASSIC_DISCONNECT_TIMEOUT_MS);
    status = gap_disconnect(link.handle);
    if (status != ERROR_CODE_SUCCESS && status != ERROR_CODE_COMMAND_DISALLOWED) {
        enter_fault("disconnect rejected", status);
        return;
    }
    printf("[swtbt_stack_classic] disconnect requested handle=0x%04x; waiting for completion\n",
           link.handle);
}

static void begin_pairing(void)
{
    /* Already sufficient security can produce a synchronous GAP event. */
    link.state = CLASSIC_PAIRING;
    link.pair_after_connect = 0;
    link.last_status = 0;
    arm_timer(IM_BT_CLASSIC_PAIR_TIMEOUT_MS);
    printf("[swtbt_stack_classic] requesting security level 2 for %s\n", bd_addr_to_str(link.peer));
    gap_request_security_level(link.handle, LEVEL_2);
}

static void request_link_security(void)
{
    /*
     * A cached-key reconnect is still a connected ACL. Keeping it in the
     * pairing state made later successful encryption/key notifications look
     * like a second pairing attempt, so the connection state could remain
     * ambiguous until the phone dropped the link.
     */
    link.pair_after_connect = 0;
    link.last_status = 0;
    link.security_request_pending = 1;
    arm_timer(IM_BT_CLASSIC_SECURITY_TIMEOUT_MS);
    printf("[swtbt_stack_classic] verify cached key for %s\n",
           bd_addr_to_str(link.peer));
    gap_request_security_level(link.handle, LEVEL_2);
}

static uint8_t connect_on_host(const bd_addr_t address, int pair)
{
    bd_addr_t local_address;
    uint8_t status;
    if (!im_bt_skw6621_accept_on_host()) {
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    if (link.state == CLASSIC_CONNECTED && selected_peer(address)) {
        if (pair) {
            begin_pairing();
        } else {
            printf("[swtbt_stack_classic] already connected handle=0x%04x\n", link.handle);
        }
        return ERROR_CODE_SUCCESS;
    }
    if (link.state != CLASSIC_IDLE) {
        printf("[swtbt_stack_classic] request rejected: state=%s\n", state_name());
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    if (hci_get_state() != HCI_STATE_WORKING || !hci_classic_supported()) {
        printf("[swtbt_stack_classic] BR/EDR Host not ready\n");
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    gap_local_bd_addr(local_address);
    if (bd_addr_cmp(address, local_address) == 0) {
        printf("[swtbt_stack_classic] cannot connect or pair to the local Bluetooth address\n");
        return ERROR_CODE_INVALID_HCI_COMMAND_PARAMETERS;
    }
    if (!swtbt_stack_demo_gap_acquire(BTSTACK_DEMO_GAP_OWNER_CLASSIC)) {
        printf("[swtbt_stack_classic] GAP busy (%s); stop scan and wait for finished\n",
               swtbt_stack_demo_gap_owner_name());
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    bd_addr_copy(link.peer, address);
    link.have_peer = 1;
    link.handle = HCI_CON_HANDLE_INVALID;
    link.state = CLASSIC_CONNECTING;
    link.pair_after_connect = pair != 0;
    link.stop_requested = 0;
    link.pin_pending = 0;
    link.passkey_pending = 0;
    link.security_level = LEVEL_0;
    link.last_status = 0;
    /* Keep standalone shell ACL/security tests usable while entering the next
     * profile command. This public test helper is global until hci_deinit;
     * production needs an explicit connection/idle policy instead. */
    hci_disable_l2cap_timeout_check();
    arm_timer(IM_BT_CLASSIC_CONNECT_TIMEOUT_MS);
    status = gap_connect(link.peer, BD_ADDR_TYPE_ACL);
    if (status != ERROR_CODE_SUCCESS) {
        become_idle("connect rejected", status);
        return status;
    }
    printf("[swtbt_stack_classic] %s requested peer=%s; bare ACL idle timeout disabled for test\n",
           pair ? "pair/connect" : "connect", bd_addr_to_str(link.peer));
    return ERROR_CODE_SUCCESS;
}

uint8_t swtbt_stack_classic_pair_on_host(const bd_addr_t address)
{
    if (!link.initialized || !address_valid(address)) {
        return ERROR_CODE_INVALID_HCI_COMMAND_PARAMETERS;
    }
    return connect_on_host(address, 1);
}

void swtbt_stack_classic_disconnect_on_host(void)
{
    if (link.state == CLASSIC_CONNECTING ||
        (link.state == CLASSIC_FAULT && link.handle == HCI_CON_HANDLE_INVALID)) {
        link.stop_requested = 1;
        link.pair_after_connect = 0;
        printf("[swtbt_stack_classic] disconnect pending connection completion\n");
    } else if (link.state != CLASSIC_IDLE) {
        begin_disconnect();
    }
}

void swtbt_stack_classic_get_snapshot_on_host(swtbt_stack_demo_link_snapshot_t *snapshot)
{
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->initialized = link.initialized;
    snapshot->handle = link.handle;
    bd_addr_copy(snapshot->peer, link.peer);
    snapshot->security = link.security_level;
    snapshot->last_status = link.last_status;
    if (link.state == CLASSIC_IDLE) {
        snapshot->phase = BTSTACK_DEMO_LINK_IDLE;
    } else if (link.state == CLASSIC_FAULT) {
        snapshot->phase = BTSTACK_DEMO_LINK_FAULT;
    } else if (link.state == CLASSIC_DISCONNECTING || link.stop_requested) {
        snapshot->phase = BTSTACK_DEMO_LINK_CLOSING;
    } else if (link.state == CLASSIC_CONNECTED) {
        snapshot->phase = BTSTACK_DEMO_LINK_READY;
    } else {
        snapshot->phase = BTSTACK_DEMO_LINK_PENDING;
    }
}

static int accept_incoming(bd_addr_t address, hci_link_type_t type)
{
    if (im_bt_skw6621_role_on_host() == IM_BT_ROLE_SINK) {
        /* A2DP Sink: the phone is the initiator. Accept one ACL while idle and
         * adopt it from the connection-complete event. Log a rejection, otherwise
         * the peer only sees a silent timeout ("no response from device"). */
        int accept = im_bt_skw6621_accept_on_host() && type == HCI_LINK_TYPE_ACL &&
                     !link.stop_requested && link.state == CLASSIC_IDLE &&
                     link.handle == HCI_CON_HANDLE_INVALID;
        if (!accept) {
            printf("[swtbt_stack_classic] reject incoming ACL from %s state=%s handle=0x%04x "
                   "stop=%u\n",
                   bd_addr_to_str(address), state_name(), (unsigned int)link.handle,
                   (unsigned int)link.stop_requested);
        }
        return accept;
    }
    /* Only the explicitly selected outgoing test peer may collide/reconnect.
     * Profile integration can extend this policy when incoming is required. */
    return im_bt_skw6621_accept_on_host() && type == HCI_LINK_TYPE_ACL && selected_peer(address) &&
           link.state != CLASSIC_IDLE && link.state != CLASSIC_FAULT && !link.stop_requested;
}

static int pairing_peer(const bd_addr_t address)
{
    return selected_peer(address) && link.handle != HCI_CON_HANDLE_INVALID &&
           (link.state == CLASSIC_CONNECTED || link.state == CLASSIC_PAIRING ||
            link.state == CLASSIC_DISCONNECTING);
}

static void adopt_remote_pairing(void)
{
    if (link.state == CLASSIC_CONNECTED) {
        link.state = CLASSIC_PAIRING;
        arm_timer(IM_BT_CLASSIC_PAIR_TIMEOUT_MS);
    }
}

static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    bd_addr_t address;
    uint8_t status;
    (void)channel;
    if (packet_type != HCI_EVENT_PACKET || size < 2 || size < (uint16_t)packet[1] + 2U) {
        return;
    }
    switch (hci_event_packet_get_type(packet)) {
    case HCI_EVENT_CONNECTION_COMPLETE:
        if (size < 13 || hci_event_connection_complete_get_link_type(packet) != HCI_LINK_TYPE_ACL) {
            break;
        }
        hci_event_connection_complete_get_bd_addr(packet, address);
        /* Incoming ACL from the phone: adopt the peer so the following
         * security/link-key events are handled by this module.
         *
         * Do not require the address to be different from the remembered
         * peer: after a failed attempt the phone retries from the same
         * address, and rejecting it here left the ACL up with no host
         * state, so SDP/pairing got no response. */
        int incoming = (im_bt_skw6621_role_on_host() == IM_BT_ROLE_SINK &&
                        im_bt_skw6621_accept_on_host() && !link.stop_requested &&
                        link.state == CLASSIC_IDLE && link.handle == HCI_CON_HANDLE_INVALID &&
                        hci_event_connection_complete_get_status(packet) == ERROR_CODE_SUCCESS);
        if (incoming) {
            bd_addr_copy(link.peer, address);
            link.have_peer = 1;
            printf("[swtbt_stack_classic] incoming ACL from %s\n", bd_addr_to_str(link.peer));
        }
        if (!incoming && (!selected_peer(address) || (link.state != CLASSIC_CONNECTING &&
                                                      !(link.state == CLASSIC_FAULT &&
                                                        link.handle == HCI_CON_HANDLE_INVALID)))) {
            if (hci_event_connection_complete_get_status(packet) == 0U) {
                (void)gap_disconnect(hci_event_connection_complete_get_connection_handle(packet));
            }
            printf("[swtbt_stack_classic] ignore ACL complete from %s state=%s handle=0x%04x\n",
                   bd_addr_to_str(address), state_name(), (unsigned int)link.handle);
            break;
        }
        status = hci_event_connection_complete_get_status(packet);
        if (status) {
            become_idle("connection failed", status);
            break;
        }
        swtbt_stack_run_loop_remove_timer(&operation_timer);
        link.handle = hci_event_connection_complete_get_connection_handle(packet);
        link.state = CLASSIC_CONNECTED;
        link.security_level = (uint8_t)gap_security_level(link.handle);
        printf("[swtbt_stack_classic] ACL connected peer=%s handle=0x%04x\n",
               bd_addr_to_str(link.peer), link.handle);
        if (link.stop_requested) {
            begin_disconnect();
        } else if (link.pair_after_connect) {
            begin_pairing();
        } else if (incoming && link.security_level < LEVEL_2) {
            /*
             * A phone initiated reconnect can arrive with an unauthenticated
             * ACL. Ask the stack to verify the stored link key before A2DP
             * opens. If the phone has a stale key after a firmware identity
             * change, this also drives the normal pairing failure path instead
             * of leaving a half-secure ACL around.
             */
            request_link_security();
        }
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        if (size < 6 || link.handle == HCI_CON_HANDLE_INVALID ||
            hci_event_disconnection_complete_get_connection_handle(packet) != link.handle) {
            break;
        }
        status = hci_event_disconnection_complete_get_status(packet);
        if (status) {
            enter_fault("disconnect completion failed", status);
        } else {
            bd_addr_t peer;

            bd_addr_copy(peer, link.peer);
            printf("[swtbt_stack_classic] ACL disconnected reason=0x%02x\n",
                   hci_event_disconnection_complete_get_reason(packet));
            if (link.drop_link_key_after_disconnect) {
                const bool cached_before = cached_key(peer);

                link.drop_link_key_after_disconnect = 0;
                gap_drop_link_key_for_bd_addr(peer);
                printf("[swtbt_stack_classic] stale link key remove peer=%s before=%u after=%u\n",
                       bd_addr_to_str(peer), cached_before ? 1U : 0U,
                       cached_key(peer) ? 1U : 0U);
            }
            become_idle("disconnected", 0);
        }
        break;
    case GAP_EVENT_SECURITY_LEVEL:
        if (size < 6 || link.handle == HCI_CON_HANDLE_INVALID ||
            gap_event_security_level_get_handle(packet) != link.handle) {
            break;
        }
        status = gap_event_security_level_get_status(packet);
        if (status) {
            link.security_request_pending = 0;
            pairing_failed("security level", status);
        } else if (link.state == CLASSIC_PAIRING || link.state == CLASSIC_CONNECTED) {
            link.security_level = gap_event_security_level_get_security_level(packet);
            if (link.security_level >= LEVEL_2) {
                const uint8_t encryption_key_size =
                    gap_encryption_key_size(link.handle);
                const bool authenticated = gap_authenticated(link.handle);

                swtbt_stack_run_loop_remove_timer(&operation_timer);
                link.state = CLASSIC_CONNECTED;
                link.pin_pending = 0;
                link.passkey_pending = 0;
                link.security_request_pending = 0;
                link.drop_link_key_after_disconnect = 0;
                link.last_status = 0;
                printf("[swtbt_stack_classic] pairing/security complete level=%u key_bytes=%u "
                       "authenticated=%u cached_key=%s; ACL retained\n",
                       link.security_level, encryption_key_size,
                       authenticated ? 1U : 0U,
                       cached_key(link.peer) ? "yes" : "no");
            }
        }
        break;
    case HCI_EVENT_ENCRYPTION_CHANGE:
        if (size >= 6 && link.handle != HCI_CON_HANDLE_INVALID &&
            hci_event_encryption_change_get_connection_handle(packet) ==
                link.handle) {
            status = hci_event_encryption_change_get_status(packet);
            if ((status == ERROR_CODE_SUCCESS) &&
                hci_event_encryption_change_get_encryption_enabled(packet)) {
                swtbt_stack_run_loop_remove_timer(&operation_timer);
                link.state = CLASSIC_CONNECTED;
                link.security_request_pending = 0;
                link.last_status = 0;
                link.security_level = LEVEL_2;
            }
            printf("[swtbt_stack_classic] encryption change status=0x%02x enabled=%u "
                   "key_bytes=%u\n",
                   status,
                   hci_event_encryption_change_get_encryption_enabled(packet),
                   gap_encryption_key_size(link.handle));
        }
        break;
    case HCI_EVENT_LINK_SUPERVISION_TIMEOUT_CHANGED:
        if (size >= 6 && link.handle != HCI_CON_HANDLE_INVALID &&
            hci_event_link_supervision_timeout_changed_get_handle(packet) ==
                link.handle) {
            const uint16_t timeout_slots =
                hci_event_link_supervision_timeout_changed_get_link_supervision_timeout(
                    packet);

            printf("[swtbt_stack_classic] supervision changed slots=0x%04x "
                   "ms=%lu\n",
                   timeout_slots,
                   (unsigned long)((uint32_t)timeout_slots * 5U / 8U));
        }
        break;
    case GAP_EVENT_PAIRING_STARTED:
        if (size < 12 || gap_event_pairing_started_get_con_handle(packet) != link.handle) {
            break;
        }
        gap_event_pairing_started_get_bd_addr(packet, address);
        if (pairing_peer(address) && !link.stop_requested) {
            adopt_remote_pairing();
            printf("[swtbt_stack_classic] pairing started SSP=%u\n",
                   gap_event_pairing_started_get_ssp(packet));
        }
        break;
    case GAP_EVENT_PAIRING_COMPLETE:
        if (size < 11 || gap_event_pairing_complete_get_con_handle(packet) != link.handle) {
            break;
        }
        gap_event_pairing_complete_get_bd_addr(packet, address);
        if (!pairing_peer(address)) {
            break;
        }
        status = gap_event_pairing_complete_get_status(packet);
        if (status) {
            pairing_failed("pairing complete", status);
        }
        /* A successful event can precede link-key storage and encryption. */
        else if (link.state == CLASSIC_PAIRING) {
            printf("[swtbt_stack_classic] pairing exchange complete; waiting for security level\n");
        }
        break;
    case HCI_EVENT_SIMPLE_PAIRING_COMPLETE:
        if (size < 9) {
            break;
        }
        hci_event_simple_pairing_complete_get_bd_addr(packet, address);
        if (pairing_peer(address) && hci_event_simple_pairing_complete_get_status(packet)) {
            pairing_failed("simple pairing", hci_event_simple_pairing_complete_get_status(packet));
        }
        break;
    case HCI_EVENT_AUTHENTICATION_COMPLETE:
        if (size >= 5 && link.handle != HCI_CON_HANDLE_INVALID &&
            hci_event_authentication_complete_get_connection_handle(packet) == link.handle) {
            status = hci_event_authentication_complete_get_status(packet);
            if (status) {
                pairing_failed("authentication", status);
            } else if (link.security_request_pending) {
                swtbt_stack_run_loop_remove_timer(&operation_timer);
                link.state = CLASSIC_CONNECTED;
                link.security_request_pending = 0;
                link.last_status = 0;
                printf("[swtbt_stack_classic] cached-key authentication complete\n");
            }
        }
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        if (size < 12) {
            break;
        }
        hci_event_user_confirmation_request_get_bd_addr(packet, address);
        if (!pairing_peer(address)) {
            break;
        }
        if (link.stop_requested) {
            (void)gap_ssp_confirmation_negative(address);
        } else {
            adopt_remote_pairing();
            status = (uint8_t)gap_ssp_confirmation_response(address);
            printf("[swtbt_stack_classic] selected-peer SSP Just Works reply status=0x%02x\n",
                   status);
        }
        break;
    case HCI_EVENT_PIN_CODE_REQUEST:
        if (size < 8) {
            break;
        }
        hci_event_pin_code_request_get_bd_addr(packet, address);
        if (!pairing_peer(address)) {
            break;
        }
        if (link.stop_requested) {
            (void)gap_pin_code_negative(address);
        } else {
            adopt_remote_pairing();
            link.pin_pending = 1;
            status = (uint8_t)gap_pin_code_response(address, link.pin);
            if (!status) {
                link.pin_pending = 0;
            }
            printf("[swtbt_stack_classic] legacy PIN reply status=0x%02x (configured PIN)\n",
                   status);
        }
        break;
    case HCI_EVENT_USER_PASSKEY_REQUEST:
        if (size < 8) {
            break;
        }
        hci_event_user_passkey_request_get_bd_addr(packet, address);
        if (!pairing_peer(address)) {
            break;
        }
        if (link.stop_requested) {
            (void)gap_ssp_passkey_negative(address);
        } else {
            adopt_remote_pairing();
            link.passkey_pending = 1;
            printf("[swtbt_stack_classic] enter: swtbt_stack_classic passkey <6 digits>\n");
        }
        break;
    case HCI_EVENT_LINK_KEY_NOTIFICATION:
        if (size < 25) {
            break;
        }
        reverse_bd_addr(&packet[2], address);
        if (selected_peer(address)) {
            link.drop_link_key_after_disconnect = 0;
            printf("[swtbt_stack_classic] link key notification type=0x%02x cached_key=%s\n",
                   packet[24], cached_key(link.peer) ? "yes" : "no");
        }
        break;
    case HCI_EVENT_COMMAND_STATUS:
        if (size >= 6 && hci_event_command_status_get_status(packet)) {
            uint16_t opcode = hci_event_command_status_get_command_opcode(packet);
            status = hci_event_command_status_get_status(packet);
            if (opcode == HCI_OPCODE_HCI_CREATE_CONNECTION && link.state == CLASSIC_CONNECTING) {
                become_idle("controller rejected connection", status);
            } else if (opcode == HCI_OPCODE_HCI_DISCONNECT && link.state == CLASSIC_DISCONNECTING) {
                enter_fault("controller rejected disconnect", status);
            } else if (opcode == HCI_OPCODE_HCI_AUTHENTICATION_REQUESTED) {
                pairing_failed("controller rejected authentication", status);
            }
        }
        break;
    case BTSTACK_EVENT_STATE:
        if (size < 3) {
            break;
        }
        if (swtbt_stack_event_state_get_state(packet) == HCI_STATE_OFF) {
            become_idle("stack off", 0);
        } else if (swtbt_stack_event_state_get_state(packet) != HCI_STATE_WORKING &&
                   link.state != CLASSIC_IDLE) {
            enter_fault("stack left WORKING", ERROR_CODE_COMMAND_DISALLOWED);
        }
        break;
    case HCI_EVENT_HARDWARE_ERROR:
        if (size >= 3) {
            enter_fault("controller hardware error", packet[2]);
        }
        break;
    default:
        break;
    }
}

static void print_status(void)
{
    int ready = hci_get_state() == HCI_STATE_WORKING;
    printf("[swtbt_stack_classic] state=%s peer=%s handle=0x%04x security=%u cached_key=%s "
           "last_status=0x%02x stop_pending=%u GAP_owner=%s\n",
           state_name(), link.have_peer ? bd_addr_to_str(link.peer) : "none", link.handle,
           link.security_level, ready && link.have_peer && cached_key(link.peer) ? "yes" : "no",
           link.last_status, link.stop_requested, swtbt_stack_demo_gap_owner_name());
}

static void print_bonds(void)
{
    swtbt_stack_link_key_iterator_t iterator;
    bd_addr_t address;
    link_key_t key;
    link_key_type_t type;
    unsigned int count = 0;
    if (!gap_link_key_iterator_init(&iterator)) {
        printf("[swtbt_stack_classic] link-key storage unavailable\n");
        return;
    }
    while (gap_link_key_iterator_get_next(&iterator, address, key, &type)) {
        printf("[swtbt_stack_classic] bond #%u peer=%s type=0x%02x\n", ++count,
               bd_addr_to_str(address), type);
    }
    gap_link_key_iterator_done(&iterator);
    memset(key, 0, sizeof(key));
    printf("[swtbt_stack_classic] bonds=%u storage=link-key-db\n", count);
}

static void handle_request(const void *data, uint16_t size)
{
    classic_request_t request;
    uint8_t status;
    if (size != sizeof(request)) {
        return;
    }
    memcpy(&request, data, sizeof(request));
    switch (request.type) {
    case REQUEST_CONNECT:
        connect_on_host(request.value.address, 0);
        break;
    case REQUEST_PAIR:
        if (!address_valid(request.value.address)) {
            if (link.state != CLASSIC_CONNECTED) {
                printf("[swtbt_stack_classic] pair needs an address or a connected ACL\n");
                break;
            }
            bd_addr_copy(request.value.address, link.peer);
        }
        connect_on_host(request.value.address, 1);
        break;
    case REQUEST_DISCONNECT:
        swtbt_stack_classic_disconnect_on_host();
        break;
    case REQUEST_STATUS:
        print_status();
        break;
    case REQUEST_BONDS:
        if (hci_get_state() == HCI_STATE_WORKING) {
            print_bonds();
        } else {
            printf("[swtbt_stack_classic] Host not ready\n");
        }
        break;
    case REQUEST_FORGET:
        if (link.state != CLASSIC_IDLE ||
            swtbt_stack_demo_gap_owner() != BTSTACK_DEMO_GAP_OWNER_NONE) {
            printf("[swtbt_stack_classic] forget rejected: disconnect and stop scans first\n");
        } else if (hci_get_state() != HCI_STATE_WORKING) {
            printf("[swtbt_stack_classic] Host not ready\n");
        } else {
            gap_drop_link_key_for_bd_addr(request.value.address);
            printf("[swtbt_stack_classic] local bond removed peer=%s\n",
                   bd_addr_to_str(request.value.address));
        }
        break;
    case REQUEST_PIN:
        memcpy(link.pin, request.value.pin, sizeof(link.pin));
        printf("[swtbt_stack_classic] PIN configured length=%u\n", (unsigned int)strlen(link.pin));
        if (link.state == CLASSIC_PAIRING && link.pin_pending) {
            status = (uint8_t)gap_pin_code_response(link.peer, link.pin);
            if (!status) {
                link.pin_pending = 0;
            }
            printf("[swtbt_stack_classic] PIN reply status=0x%02x\n", status);
        }
        break;
    case REQUEST_PASSKEY:
        if (link.state != CLASSIC_PAIRING || !link.passkey_pending) {
            printf("[swtbt_stack_classic] no pending passkey request\n");
        } else {
            status = (uint8_t)gap_ssp_passkey_response(link.peer, request.value.passkey);
            if (!status) {
                link.passkey_pending = 0;
            }
            printf("[swtbt_stack_classic] passkey reply status=0x%02x\n", status);
        }
        break;
    case REQUEST_DISCOVERABLE:
        if (hci_get_state() != HCI_STATE_WORKING) {
            printf("[swtbt_stack_classic] Host not ready\n");
        } else {
            gap_discoverable_control(request.value.enable ? 1 : 0);
            gap_connectable_control(request.value.enable ? 1 : 0);
            printf("[swtbt_stack_classic] discoverable=%u\n", request.value.enable);
        }
        break;
    default:
        break;
    }
}

static int post_request(classic_request_type_t type)
{
    classic_request_t request;
    memset(&request, 0, sizeof(request));
    request.type = type;
    return swtbt_stack_demo_dispatch_post_classic(handle_request, &request, sizeof(request));
}

static int post_address(classic_request_type_t type, const bd_addr_t address)
{
    classic_request_t request;
    if (address != NULL && !address_valid(address)) {
        return BTSTACK_DEMO_POST_INVALID;
    }
    memset(&request, 0, sizeof(request));
    request.type = type;
    if (address != NULL) {
        bd_addr_copy(request.value.address, address);
    }
    return swtbt_stack_demo_dispatch_post_classic(handle_request, &request, sizeof(request));
}

int swtbt_stack_classic_connect(const bd_addr_t address)
{
    if (address == NULL) {
        return BTSTACK_DEMO_POST_INVALID;
    }
    return post_address(REQUEST_CONNECT, address);
}

int swtbt_stack_classic_pair(const bd_addr_t address)
{
    return post_address(REQUEST_PAIR, address);
}

int swtbt_stack_classic_disconnect(void)
{
    return post_request(REQUEST_DISCONNECT);
}

int swtbt_stack_classic_status(void)
{
    return post_request(REQUEST_STATUS);
}

int swtbt_stack_classic_bonds(void)
{
    return post_request(REQUEST_BONDS);
}

int swtbt_stack_classic_forget(const bd_addr_t address)
{
    if (address == NULL) {
        return BTSTACK_DEMO_POST_INVALID;
    }
    return post_address(REQUEST_FORGET, address);
}

int swtbt_stack_classic_set_pin(const char *pin)
{
    classic_request_t request;
    unsigned int i;
    if (pin == NULL || *pin == '\0') {
        return BTSTACK_DEMO_POST_INVALID;
    }
    memset(&request, 0, sizeof(request));
    request.type = REQUEST_PIN;
    for (i = 0; i <= BTSTACK_CLASSIC_PIN_MAX; i++) {
        if (pin[i] == '\0') {
            break;
        }
        if (i == BTSTACK_CLASSIC_PIN_MAX || pin[i] < '0' || pin[i] > '9') {
            return BTSTACK_DEMO_POST_INVALID;
        }
        request.value.pin[i] = pin[i];
    }
    return swtbt_stack_demo_dispatch_post_classic(handle_request, &request, sizeof(request));
}

int swtbt_stack_classic_set_discoverable(bool enable)
{
    classic_request_t request;
    memset(&request, 0, sizeof(request));
    request.type = REQUEST_DISCOVERABLE;
    request.value.enable = enable ? 1U : 0U;
    return swtbt_stack_demo_dispatch_post_classic(handle_request, &request, sizeof(request));
}

int swtbt_stack_classic_passkey(uint32_t passkey)
{
    classic_request_t request;
    if (passkey > 999999U) {
        return BTSTACK_DEMO_POST_INVALID;
    }
    memset(&request, 0, sizeof(request));
    request.type = REQUEST_PASSKEY;
    request.value.passkey = passkey;
    return swtbt_stack_demo_dispatch_post_classic(handle_request, &request, sizeof(request));
}

bool swtbt_stack_classic_get_link_on_host(bd_addr_t address, hci_con_handle_t *handle)
{
    if (link.state != CLASSIC_CONNECTED || link.handle == HCI_CON_HANDLE_INVALID ||
        link.stop_requested) {
        return false;
    }
    if (address != NULL) {
        bd_addr_copy(address, link.peer);
    }
    if (handle != NULL) {
        *handle = link.handle;
    }
    return true;
}

void swtbt_stack_classic_init(void)
{
    if (link.initialized) {
        return;
    }
    link.initialized = 1;
    link.handle = HCI_CON_HANDLE_INVALID;
    memcpy(link.pin, "0000", 5);
    operation_timer.process = operation_timeout;
    hci_registration.callback = packet_handler;
    hci_add_event_handler(&hci_registration);
    gap_set_bondable_mode(1);
    gap_ssp_set_enable(1);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_ssp_set_authentication_requirement(
        SSP_IO_AUTHREQ_MITM_PROTECTION_NOT_REQUIRED_GENERAL_BONDING);
    /* This product has no pairing UI: Just Works requests must be accepted by
     * the stack itself. The confirmation handler below remains as a fallback. */
    gap_ssp_set_auto_accept(1);
    /* BTstack's 20 s baseband default is too slow for a music source that
     * drops its A2DP link and immediately pages the speaker again. 8 s keeps
     * recovery responsive while still tolerating normal RF fades. */
    gap_set_link_supervision_timeout(0x1F40U);
    gap_register_classic_connection_filter(accept_incoming);
    /* Reconnect is driven by page scan. The BTstack default listens for only
     * about 11 ms per 1.28 s, which lets a phone page us several times before
     * the ACL is accepted. Use an interlaced, 40 ms window. */
    gap_set_page_scan_activity(0x0100U, 0x0040U);
    gap_set_page_scan_type(PAGE_SCAN_MODE_INTERLACED);
    /* Advertise an Audio/Video loudspeaker so phones show the board in the
     * discoverable device list and select the A2DP Sink profile. */
    gap_set_local_name(IM_BT_DEFAULT_NAME);
    /* Audio + Rendering service classes, A/V major, minor = Loudspeaker.
     * Windows uses the minor class to pick the profiles it connects; the old
     * value (minor 2) declared a Hands-free device, which made Windows try
     * HFP and report that it could not connect.
     *
     * Do not use 0x2C0414 here: it also sets the Capturing service bit.
     * Android then presents the product as a microphone/call device rather
     * than an A2DP media speaker. */
    gap_set_class_of_device(0x240414U);
    /* Page/inquiry scan is not enabled here on purpose. The BLE backend starts
     * the shared host at boot, so doing it here would make the board pairable
     * before the capability layer has registered its link-key store. */
}
