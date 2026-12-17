/*
 * Reference demo registration — stack init and shell hooks (explicit lists).
 *
 * Both audio roles are compiled. The SKW6621 adapter registers exactly one
 * endpoint at a time and replaces it after confirmed session cleanup.
 *
 * The dual-mode BTstack host is shared with the BLE provisioning backend:
 *
 *   CONFIG_WIRELESS_SKW6621_BT   classic profiles and the vendor demos
 *   CONFIG_WIRELESS_SKW6621_BLE  JZ provisioning GATT service
 *
 * A BLE-only build therefore never registers classic profiles, page scan or
 * SDP records.
 */

#include "demo/swtbt_stack_demos.h"
#include <stdio.h>

#include "demo/common/swtbt_stack_demo_dispatch.h"

#if defined(CONFIG_WIRELESS_SKW6621_BT)
#include "demo/avrcp/swtbt_stack_avrcp.h"
#include "demo/classic/swtbt_stack_classic.h"
#include "demo/scan/classic/swtbt_stack_classic_scan.h"
#include "demo/scan/swtbt_stack_scan.h"
#include "im_bt_skw6621.h"
#if !defined(CONFIG_WIRELESS_SKW6621_BLE)
/* Both GATT demos install their own ATT database.  They are excluded from
 * the build when the provisioning service owns the ATT server. */
#include "demo/gatt_client/swtbt_stack_gattc.h"
#include "demo/gatt_server/swtbt_stack_gatts.h"
#endif
#endif

#if defined(CONFIG_WIRELESS_SKW6621_BLE)
#include "im_ble_skw6621.h"
#endif

#if defined(CONFIG_WIRELESS_SKW6621_BT)
#include "demo/a2dp_sink/swtbt_stack_a2dp_sink.h"
#include "demo/a2dp_source/swtbt_stack_a2dp_source.h"
#endif

void swtbt_stack_demos_init(void)
{
#if defined(CONFIG_WIRELESS_SKW6621_BT)
    /* Persist Classic bonds before HCI power-on, otherwise a phone's cached
     * key no longer matches after a reboot and reconnects drop immediately. */
    im_bt_skw6621_link_key_db_init();
#endif

    if (swtbt_stack_demo_dispatch_init() != BTSTACK_DEMO_POST_OK) {
        printf("[swtbt_stack_demos] request queue creation failed; demo commands unavailable\n");
    }

#if defined(CONFIG_WIRELESS_SKW6621_BT)
    swtbt_stack_scan_init();
    swtbt_stack_classic_init();
    im_bt_skw6621_stack_init();
#endif

#if defined(CONFIG_WIRELESS_SKW6621_BLE)
    /* ATT DB + advertising data; must run on the host task before power-on. */
    im_ble_skw6621_stack_init();
#endif
}

void swtbt_stack_demos_register_shell(void)
{
#if defined(CONFIG_WIRELESS_SKW6621_BT)
#if !defined(CONFIG_WIRELESS_SKW6621_APP_APIS)
    /* Product builds expose only the capability layer's `bt` command. The
     * vendor demo shell is a debugging surface and its command adapters pull
     * additional protocol objects into the image.
     */
    return;
#endif
    cmd_swtbt_stack_scan_init();
    cmd_swtbt_stack_classic_init();
    cmd_swtbt_stack_a2dp_sink_init();
    cmd_swtbt_stack_a2dp_init();
    cmd_swtbt_stack_avrcp_init();
    cmd_swtbt_stack_classic_scan_init();
#if !defined(CONFIG_WIRELESS_SKW6621_BLE)
    cmd_swtbt_stack_gatts_init();
    cmd_swtbt_stack_gattc_init();
#endif
#endif
}
