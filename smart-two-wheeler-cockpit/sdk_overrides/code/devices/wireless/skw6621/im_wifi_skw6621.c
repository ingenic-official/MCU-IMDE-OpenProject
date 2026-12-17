/**
 * @file im_wifi_skw6621.c
 * @brief SKW6621 vendor adaptation layer — bridges the SKW6621 vendor SDK to
 *        the proj im_wireless_ops_t interface.
 *
 * This file implements:
 *  - im_wireless_ops_get()           → STA/AP ops table
 *  - im_wifi_skw6621_drv_init()      → power-on → SDIO enum
 *                                      → transport init → control client init
 *  - STA and AP operation callbacks (RSSI = NULL)
 *  - Event callback registration
 *  - SKW6621 STA event → im_wireless_driver_event_t translation
 *  - TSV scan result parsing with frequency-to-channel conversion
 *  - Synthetic SDIO function 0 for vendor library compatibility
 *
 * Ported from fpga_test/.../skw6621/skw6621_device.c
 */
#include "wifi_log.h"
#include "devices/wireless/im_wireless.h"
#include "devices/wireless/im_wireless_power.h"
#include "im_config.h"
#include "im_hrtimer.h"
#include "im_log.h"
#include "im_msc_device.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

#include <os/mutex.h>

#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------------------
 *  Vendor includes
 * -------------------------------------------------------------------------- */

#include "wifi_core_ctrl_client.h"
#include "skw6621_lwip.h"
#include "vendor/skw6621_sdio_compat.h"

#ifdef CONFIG_WIRELESS_SKW6621_BLE
#include "im_ble_skw6621.h"
#endif

#ifdef CONFIG_WIRELESS_SKW6621_BT
#include "im_bt_skw6621.h"
#endif

/* --------------------------------------------------------------------------
 *  External symbols from the vendor precompiled libraries
 * -------------------------------------------------------------------------- */

/**
 * @brief Initialise the vendor SDIO transport.  Called after g_sdio_ptr is set.
 */
extern int skw_sdio_io_init(void);

/* --------------------------------------------------------------------------
 *  Constants
 * -------------------------------------------------------------------------- */

#define SKW6621_STA_VIF_INDEX              0
#define SKW6621_AP_VIF_INDEX               0
#define SKW6621_MIN_PASSPHRASE_LEN          8U
#define SKW6621_MAX_PASSPHRASE_LEN          63U
#define SKW6621_SCAN_RESPONSE_SIZE_BYTES    5001
#define SKW6621_LINK_INFO_RESPONSE_SIZE_BYTES 1024
#define SKW6621_NETWORK_RESPONSE_SIZE_BYTES 2048

/* Safety net for a secured association whose EAPOL result never arrives: the
 * vendor normally reports a disconnect after the 4-way handshake times out,
 * but a stuck stack must not leave the connect request pending forever.  Keep
 * this below the upper layer's generic connect deadline (8 s in the Wi-Fi
 * service component) so the definite EAPOL failure is reported first. */
#define SKW6621_EAPOL_TIMEOUT_MS            6000U

#define SKW6621_AP_DEFAULT_COUNTRY          "CN"
#define SKW6621_AP_DEFAULT_IP_ADDR          "192.168.4.1"
#define SKW6621_AP_DEFAULT_NETMASK          "255.255.255.0"
#define SKW6621_AP_DEFAULT_POOL_START       "192.168.4.2"
#define SKW6621_AP_DEFAULT_POOL_END         "192.168.4.100"
#define SKW6621_AP_DEFAULT_CHANNEL          6U
#define SKW6621_AP_DEFAULT_MAX_STA          WIFI_CORE_CTRL_AP_DEFAULT_MAX_STA

/**
 * lwIP netif name prefix the vendor WiFi stack registers for its wireless
 * interface.  The vendor's skw_netdev_init()/skw_netif_device_init() set the
 * two-character netif name to "wl".  The numeric index is assigned by lwIP at
 * netif_add() time and is not fixed (the loopback "lo0" consumes index 0), so
 * match by prefix rather than a hardcoded name.
 */
#define SKW6621_NETIF_NAME_PREFIX           "wl"

/* --------------------------------------------------------------------------
 *  Driver state
 * -------------------------------------------------------------------------- */

/** Whether the full init sequence has completed. */
static int s_initialized;

/** Current adapter mode.  STA and AP share VIF 0 on SKW6621. */
static im_wireless_mode_t s_mode = IM_WIRELESS_MODE_STA;

/** Whether the SDIO transport layer is ready. */
static int s_transport_ready;

/** Whether a network has been added (wifi_core_ctrl_add_network called). */
static int s_network_added;

/** Network profile currently used for STA connections. */
static int s_sta_network_id = -1;

/** Whether the last join_ap() request carried a passphrase. */
static int s_sta_secured;

/** Whether CONNECT_SUCCESS was already reported for the current link. */
static int s_sta_connect_reported;

/**
 * Whether an association is waiting for the EAPOL result that makes a
 * secured link usable.  Written from the vendor event task and read from the
 * hrtimer interrupt, so it must stay volatile.
 */
static volatile int s_eapol_pending;

/** One-shot timeout for s_eapol_pending. */
static os_hrtimer_t s_eapol_timer;
static int s_eapol_timer_ready;

/** SDIO transport context. */
static im_msc_device_sdio_t s_sdio;

/** Synthetic SDIO function 0 (created from func1, exported to vendor lib). */
static struct sdio_func s_func0;

static struct skw6621_vendor_card s_vendor_card;

/**
 * Global SDIO card pointer — defined in vendor library (libskw_sdio.a).
 */

/** Scan response buffer (TSV text from vendor client). */
static char s_scan_response[SKW6621_SCAN_RESPONSE_SIZE_BYTES];

/** Link info response buffer. */
static char s_link_info_response[SKW6621_LINK_INFO_RESPONSE_SIZE_BYTES];

/** LIST_NETWORKS response used to resolve the profile created by ADD_NETWORK. */
static char s_network_response_before[SKW6621_NETWORK_RESPONSE_SIZE_BYTES];
static char s_network_response_after[SKW6621_NETWORK_RESPONSE_SIZE_BYTES];

/**
 * Copy a control-client response into one of the fixed buffers above.
 *
 * The vendor client returns an allocated string that the caller must release
 * with wifi_core_ctrl_free_result(); the parsers below still work on the
 * fixed buffers, so bound the copy and let the caller free the original.
 */
static void skw6621_result_copy(char *dst, size_t dst_size, const char *src)
{
    size_t len;

    if ((dst == NULL) || (dst_size == 0U)) {
        return;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return;
    }

    len = strlen(src);
    if (len >= dst_size) {
        len = dst_size - 1U;
    }

    memcpy(dst, src, len);
    dst[len] = '\0';
}

/** Mutex protecting all vendor control client calls.
 *  Lock order is s_control_lock -> LOCK_TCPIP_CORE(), never the reverse: the
 *  vendor and lwIP callbacks that run under the core lock must not call the
 *  control ops.  AP stop holds it across the shared-netif DHCP teardown so a
 *  concurrent AP start or STA connect cannot re-setup that netif in between. */
static DEFINE_MUTEX(s_control_lock);

/** Middleware callback registered via skw6621_register_callback(). */
static im_wireless_driver_callback_t s_driver_cb;

static struct netif *skw6621_netif_get(void);

/* --------------------------------------------------------------------------
 *  Callback registry (defined below, declared here for use by the event
 *  handler that precedes their definitions)
 * -------------------------------------------------------------------------- */

static void skw6621_register_callback(im_wireless_driver_callback_t callback);
static im_wireless_driver_callback_t skw6621_get_callback(void);

/* Defined with the STA event handling; init rollback is earlier in the file. */
static void skw6621_eapol_wait_cancel(void);

/* --------------------------------------------------------------------------
 *  External: SDIO config expected by the vendor library
 * -------------------------------------------------------------------------- */

/**
 * @brief SDIO device configuration for the SKW6621 module.
 *
 * The vendor library references this symbol for card capabilities and
 * enumeration parameters.  In the new platform, SDIO enumeration is
 * performed through im_msc_device_sdio_init(); this struct exists for
 * link-time compatibility with libskw_sdio.a.
 */
static int skw6621_sdio_card_detect_change(void);

struct mmc_devices_config skw6621_sdio_config = {
    .name               = "SKW6621_SDIO_WIFI",
    .index              = CONFIG_WIRELESS_SKW6621_BUSNUM,
    .ocr_avail          = MMC_VDD_33_34 | MMC_VDD_32_33,
    .capacity           = MMC_CAP_4_BIT_DATA | MMC_CAP_SD_HIGHSPEED |
                          MMC_CAP_SDIO_IRQ | MMC_CAP_NONREMOVABLE,
    .capacity2          = 0U,
    .max_freq           = 50U * 1000U * 1000U,
    .gpio               = NULL,
    .device_init        = NULL,
    .device_power_on    = NULL,
    .device_power_off   = NULL,
    .device_card_change = skw6621_sdio_card_detect_change,
};

static void skw6621_vendor_card_bind(struct msc_card *card)
{
    uint32_t i;

    memset(&s_vendor_card, 0, sizeof(s_vendor_card));
    s_vendor_card.host = card->host;
    s_vendor_card.sdio_funcs = card->sdio_funcs;
    memcpy(s_vendor_card.cccr, &card->cccr, sizeof(card->cccr));
    memcpy(s_vendor_card.cis, &card->cis, sizeof(card->cis));
    for (i = 0U; i < SDIO_MAX_FUNCS; ++i)
        s_vendor_card.sdio_func[i] = card->sdio_func[i];
    s_vendor_card.sdio_single_irq = card->sdio_single_irq;
    s_vendor_card.num_info = card->num_info;
    s_vendor_card.info = card->info;
    s_vendor_card.tuples = card->tuples;
    s_vendor_card.ops = card->ops;

    g_sdio_ptr = &s_vendor_card;
}

/* --------------------------------------------------------------------------
 *  Synthetic SDIO function 0 — required by vendor transport layer
 * -------------------------------------------------------------------------- */

/**
 * @brief Return a synthetic SDIO function 0 for the vendor library.
 *
 * The vendor transport (libskw_sdio.a) calls this after the MMC core has
 * enumerated function 1.  We clone function 1's metadata and overwrite the
 * function number with 0.  The returned object remains valid for the
 * lifetime of the SKW6621 driver.
 *
 * @param host  Enumerated MMC host.
 * @return Function 0 object, or NULL when the SDIO card is not ready.
 */
struct sdio_func *get_fun0(struct mmc_host *host)
{
    struct mmc_card *card;
    struct sdio_func *func1;

    if ((host == NULL) || (host->card == NULL)) {
        IM_LOGE("[skw] get_fun0: host/card is NULL");
        return NULL;
    }

    card = host->card;
    if ((card->sdio_funcs == 0U) || (card->sdio_func[0] == NULL)) {
        IM_LOGE("[skw] get_fun0: no SDIO function found");
        return NULL;
    }

    func1 = card->sdio_func[0];
    memcpy(&s_func0, func1, sizeof(s_func0));
    s_func0.num = 0;
    s_func0.max_blksize = card->cis.blksize;
    s_func0.cur_blksize = card->cis.blksize;

    IM_LOGI("[skw] func0=%p card=%p func1=%p", (void *)&s_func0,
            (void *)card, (void *)func1);

    return &s_func0;
}

/* --------------------------------------------------------------------------
 *  SDIO card probe (using new platform transport API)
 * -------------------------------------------------------------------------- */

/**
 * @brief Power on and enumerate the SKW6621 SDIO card.
 *
 * @return IM_OK on success, otherwise an error code.
 */
static error_code_t skw6621_sdio_probe(void)
{
    error_code_t ret;
    struct msc_card *card;

    /* 1. Power on the device. */
    ret = im_wireless_power_on();
    if (ret != IM_OK) {
        IM_LOGE("[skw] power on failed: %d", (int)ret);
        return ret;
    }

    /* 2. Bind the vendor transport to the configured MSC SDIO device. */
    s_sdio.bus_number = CONFIG_WIRELESS_SKW6621_BUSNUM;
    ret = im_msc_device_sdio_init(&s_sdio);
    if (ret != IM_OK) {
        IM_LOGE("[skw] SDIO transport init failed: %d", (int)ret);
        im_wireless_power_off();
        return ret;
    }

    card = s_sdio.host != NULL ? s_sdio.host->card : NULL;
    if ((card == NULL) || (card->sdio_funcs == 0U) ||
        (card->sdio_func[0] == NULL)) {
        IM_LOGE("[skw] no SDIO function on card");
        im_msc_device_sdio_deinit(&s_sdio);
        im_wireless_power_off();
        return IM_ERR_NO_DEVICE;
    }

    skw6621_vendor_card_bind(card);

    IM_LOGI("[skw] SDIO card detected: funcs=%lu vendor=0x%04x device=0x%04x "
            "vendor_card=%p",
            (unsigned long)card->sdio_funcs,
            (unsigned int)card->cis.vendor,
            (unsigned int)card->cis.device, (void *)&s_vendor_card);

    return IM_OK;
}

/**
 * @brief Release SDIO transport and power off.
 */
static void skw6621_release_transport(void)
{
    if (s_sdio.host != NULL) {
        im_msc_device_sdio_deinit(&s_sdio);
    }

    g_sdio_ptr = NULL;
    memset(&s_vendor_card, 0, sizeof(s_vendor_card));
    im_wireless_power_off();
    im_wireless_power_deinit();
    s_transport_ready = 0;
}

static void skw6621_init_rollback(void)
{
    skw6621_eapol_wait_cancel();
    s_initialized = 0;
    s_driver_cb = NULL;
    skw6621_release_transport();
    s_network_added = 0;
    s_sta_network_id = -1;
    s_sta_secured = 0;
    s_sta_connect_reported = 0;
    s_mode = IM_WIRELESS_MODE_STA;
}

/**
 * @brief SDIO card-detect callback (SKW6621 is soldered down).
 */
static int skw6621_sdio_card_detect_change(void)
{
    return 1;
}

/* --------------------------------------------------------------------------
 *  EAPOL wait timeout
 * -------------------------------------------------------------------------- */

/**
 * @brief Fail a secured association that never reported an EAPOL result.
 *
 * hrtimer callbacks run in interrupt context, where IM_LOG*() is not allowed.
 * s_eapol_pending is cleared before the driver callback is invoked, so a
 * timeout that lost the race with EAPOL_SUCCESS reports nothing.
 */
static void skw6621_eapol_timeout_cb(os_hrtimer_t *timer)
{
    im_wireless_driver_callback_t cb;

    (void)timer;

    if (!s_initialized || !s_eapol_pending) {
        return;
    }
    s_eapol_pending = 0;

    cb = skw6621_get_callback();
    if (cb != NULL) {
        cb(IM_WIRELESS_DRV_EVENT_CONNECT_FAILED, NULL);
    }
}

static void skw6621_eapol_wait_start(void)
{
    error_code_t ret;

    s_eapol_pending = 1;
    if (!s_eapol_timer_ready) {
        return;
    }

    ret = os_hrtimer_start(&s_eapol_timer,
                           (uint64_t)SKW6621_EAPOL_TIMEOUT_MS * 1000U);
    if (ret != IM_OK) {
        /* Keep waiting for the EAPOL events; only the safety net is lost. */
        IM_LOGE("[skw] EAPOL timeout arm failed: %d", ret);
    }
}

static void skw6621_eapol_wait_cancel(void)
{
    error_code_t ret;

    s_eapol_pending = 0;
    if (!s_eapol_timer_ready) {
        return;
    }

    ret = os_hrtimer_cancel(&s_eapol_timer);
    if (ret != IM_OK) {
        /* The callback is already running; it re-checks s_eapol_pending,
         * which was cleared above, so it reports nothing. */
        IM_LOGD("[skw] EAPOL timeout cancel: %d", ret);
    }
}

/* --------------------------------------------------------------------------
 *  STA event handler — vendor event → driver event
 * -------------------------------------------------------------------------- */

/**
 * @brief Translate SKW6621 STA events to im_wireless_driver_event_t and
 *        forward to the registered middleware callback.
 */
static void skw6621_sta_event_handler(
        void *ctx, enum wifi_core_ctrl_sta_event event,
        int vif_idx, const char *ifname,
        const struct wifi_core_ctrl_sta_event_info *info)
{
    im_wireless_driver_event_t driver_event;

    (void)ctx;
    (void)vif_idx;
    (void)ifname;

    if (!s_initialized) {
        return;
    }

    /* Events are forwarded as they arrive.  The vendor control client reports
     * hostapd's AP BSS transition as a STA CONNECTED event because both roles
     * use VIF 0, but suppressing it here would also swallow SCAN_DONE;
     * filtering by mode is the middleware's job.  Only the association of a
     * secured STA link is withheld, until its EAPOL result arrives. */
    switch (event) {
    case WIFI_CORE_CTRL_STA_CONNECTED:
        /* The vendor reports association before the WPA 4-way handshake, so
         * a secured link is not usable yet.  Hold CONNECT_SUCCESS until the
         * EAPOL result arrives; open networks have no EAPOL exchange and are
         * connected as soon as they associate.  AP mode keeps the previous
         * pass-through behaviour and lets the middleware filter the event. */
        if (!s_sta_secured || (s_mode != IM_WIRELESS_MODE_STA)) {
            s_sta_connect_reported = 1;
            driver_event = IM_WIRELESS_DRV_EVENT_CONNECT_SUCCESS;
            break;
        }
        if (s_sta_connect_reported) {
            /* A duplicate association (e.g. a roam) must not arm the timeout
             * for a link the middleware already considers connected. */
            return;
        }
        skw6621_eapol_wait_start();
        return;
    case WIFI_CORE_CTRL_STA_EAPOL_SUCCESS:
        skw6621_eapol_wait_cancel();
        s_sta_connect_reported = 1;
        driver_event = IM_WIRELESS_DRV_EVENT_CONNECT_SUCCESS;
        break;
    case WIFI_CORE_CTRL_STA_EAPOL_FAILED:
        skw6621_eapol_wait_cancel();
        s_sta_connect_reported = 0;
        if (info != NULL) {
            IM_LOGW("[skw] EAPOL authentication failed result=%d",
                    info->eapol_result);
        }
        driver_event = IM_WIRELESS_DRV_EVENT_CONNECT_FAILED;
        break;
    case WIFI_CORE_CTRL_STA_DISCONNECTED:
        s_sta_connect_reported = 0;
        if (s_eapol_pending) {
            /* The link never became usable and the middleware only forwards
             * DISCONNECTED for an already connected link; report the join
             * failure so the pending connect request completes. */
            skw6621_eapol_wait_cancel();
            driver_event = IM_WIRELESS_DRV_EVENT_CONNECT_FAILED;
            break;
        }
        driver_event = IM_WIRELESS_DRV_EVENT_DISCONNECTED;
        break;
    case WIFI_CORE_CTRL_STA_CONNECT_FAILED:
        skw6621_eapol_wait_cancel();
        s_sta_connect_reported = 0;
        driver_event = IM_WIRELESS_DRV_EVENT_CONNECT_FAILED;
        break;
    case WIFI_CORE_CTRL_STA_SCAN_DONE:
        driver_event = IM_WIRELESS_DRV_EVENT_SCAN_COMPLETE;
        break;
    default:
        return;
    }

    im_wireless_driver_callback_t cb = skw6621_get_callback();
    if (cb != NULL) {
        cb(driver_event, NULL);
    }
}

static const char *skw6621_ap_event_name(enum wifi_core_ctrl_ap_event event)
{
    switch (event) {
    case WIFI_CORE_CTRL_AP_STARTED:
        return "AP_STARTED";
    case WIFI_CORE_CTRL_AP_START_FAILED:
        return "AP_START_FAILED";
    case WIFI_CORE_CTRL_AP_STOPPED:
        return "AP_STOPPED";
    case WIFI_CORE_CTRL_AP_STA_CONNECTED:
        return "AP_STA_CONNECTED";
    case WIFI_CORE_CTRL_AP_STA_DISCONNECTED:
        return "AP_STA_DISCONNECTED";
    case WIFI_CORE_CTRL_AP_STA_REJECTED:
        return "AP_STA_REJECTED";
    case WIFI_CORE_CTRL_AP_DHCP_LEASE_ASSIGNED:
        return "AP_DHCP_LEASE_ASSIGNED";
    case WIFI_CORE_CTRL_AP_CHANNEL_CHANGED:
        return "AP_CHANNEL_CHANGED";
    case WIFI_CORE_CTRL_AP_STA_EAPOL_SUCCESS:
        return "AP_STA_EAPOL_SUCCESS";
    case WIFI_CORE_CTRL_AP_STA_EAPOL_FAILED:
        return "AP_STA_EAPOL_FAILED";
    default:
        return "UNKNOWN";
    }
}

/**
 * @brief Log AP lifecycle and client events from the vendor control client.
 *
 * The common driver event interface currently has no AP-specific event types,
 * so AP events remain available through the driver log only.
 */
static void skw6621_ap_event_handler(
        void *ctx, enum wifi_core_ctrl_ap_event event,
        int vif_idx, const char *ifname,
        const struct wifi_core_ctrl_ap_event_info *info)
{
    (void)ctx;

    if (!s_initialized) {
        return;
    }

    if (info == NULL) {
        IM_LOGI("[skw] AP event=%s vif=%d ifname=%s",
                skw6621_ap_event_name(event), vif_idx,
                ifname != NULL ? ifname : "-");
        return;
    }

    IM_LOGI("[skw] AP event=%s vif=%d ifname=%s status=%d reason=%d "
            "error=%d channel=%u",
            skw6621_ap_event_name(event), vif_idx,
            ifname != NULL ? ifname : "-", info->status_code,
            info->reason, info->error_code, info->channel);
}

/* --------------------------------------------------------------------------
 *  Callback registration (called by middleware)
 * -------------------------------------------------------------------------- */

/**
 * @brief Register the middleware event callback.
 *
 * The callback is invoked from the vendor STA event task and must not
 * block for an unbounded period.  Register NULL to stop forwarding events.
 *
 * @param callback Middleware callback, or NULL.
 */
static void skw6621_register_callback(im_wireless_driver_callback_t callback)
{
    s_driver_cb = callback;
}

/**
 * @brief Return the currently registered middleware callback.
 *
 * @return Registered callback, or NULL.
 */
static im_wireless_driver_callback_t skw6621_get_callback(void)
{
    return s_driver_cb;
}

/* --------------------------------------------------------------------------
 *  Ops: get_init_status
 * -------------------------------------------------------------------------- */

static int skw6621_get_init_status(void)
{
    return s_initialized;
}

/* --------------------------------------------------------------------------
 *  Ops: get_link_info
 * -------------------------------------------------------------------------- */

static error_code_t skw6621_get_link_info(void)
{
    char *result = NULL;
    int ret;

    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_status(SKW6621_STA_VIF_INDEX, &result);
    if (ret >= 0) {
        skw6621_result_copy(s_link_info_response, sizeof(s_link_info_response),
                            result);
        IM_LOGI("[skw] link info:\n%s", s_link_info_response);
    }
    wifi_core_ctrl_free_result(result);
    os_mutex_unlock(&s_control_lock);

    if (ret < 0) {
        IM_LOGE("[skw] get link info failed: %d", ret);
        return IM_ERR_HARDWARE;
    }

    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  Ops: mode_set
 * -------------------------------------------------------------------------- */

static error_code_t skw6621_mode_set(im_wireless_mode_t mode)
{
    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    if ((mode != IM_WIRELESS_MODE_STA) &&
        (mode != IM_WIRELESS_MODE_AP)) {
        IM_LOGE("[skw] mode %d is not supported", (int)mode);
        return IM_ERR_INVALID_PARAM;
    }

    /* A mode switch abandons any secured association still waiting for its
     * EAPOL result. */
    skw6621_eapol_wait_cancel();

    s_mode = mode;
    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  Ops: scan
 * -------------------------------------------------------------------------- */

static error_code_t skw6621_scan(void)
{
    struct wifi_core_ctrl_sta_scan_params params = {
        .freq_mhz  = 0,
        .scan_6ghz = 0,
    };
    int ret;

    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_sta_scan(&params);
    os_mutex_unlock(&s_control_lock);

    if (ret < 0) {
        IM_LOGE("[skw] scan start failed: %d", ret);
        return IM_ERR_HARDWARE;
    }
    IM_LOGI("[skw] scan started");
    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  Scan result parsing helpers
 * -------------------------------------------------------------------------- */

static int skw6621_hex_value(char value)
{
    if ((value >= '0') && (value <= '9')) {
        return value - '0';
    }
    if ((value >= 'a') && (value <= 'f')) {
        return value - 'a' + 10;
    }
    if ((value >= 'A') && (value <= 'F')) {
        return value - 'A' + 10;
    }

    return -1;
}

static int skw6621_parse_bssid(const char *text, unsigned char *bssid_out)
{
    int high;
    int index;
    int low;

    if ((text == NULL) || (bssid_out == NULL) || (strlen(text) != 17U)) {
        return -1;
    }

    for (index = 0; index < WIFI_CORE_CTRL_MAC_ADDR_LEN; index++) {
        high = skw6621_hex_value(text[index * 3]);
        low  = skw6621_hex_value(text[index * 3 + 1]);
        if ((high < 0) || (low < 0)) {
            return -1;
        }
        if ((index < WIFI_CORE_CTRL_MAC_ADDR_LEN - 1) &&
            (text[index * 3 + 2] != ':')) {
            return -1;
        }

        bssid_out[index] = (unsigned char)((high << 4) | low);
    }

    return 0;
}

/**
 * @brief Convert a frequency in MHz to an 802.11 channel number.
 *
 * Covers 2.4 GHz, 5 GHz, and 6 GHz bands.
 */
static unsigned char skw6621_frequency_to_channel(long frequency_mhz)
{
    if (frequency_mhz == 2484) {
        return 14;
    }
    if ((frequency_mhz >= 2412) && (frequency_mhz <= 2472)) {
        return (unsigned char)((frequency_mhz - 2407) / 5);
    }
    if ((frequency_mhz >= 4910) && (frequency_mhz <= 4980)) {
        return (unsigned char)((frequency_mhz - 4000) / 5);
    }
    if ((frequency_mhz >= 5000) && (frequency_mhz <= 5895)) {
        return (unsigned char)((frequency_mhz - 5000) / 5);
    }
    if (frequency_mhz == 5935) {
        return 2;
    }
    if ((frequency_mhz >= 5955) && (frequency_mhz <= 7115)) {
        return (unsigned char)((frequency_mhz - 5950) / 5);
    }

    return 0;
}

static int skw6621_parse_decimal(const char *text, long *value_out)
{
    char *end;
    long value;

    if ((text == NULL) || (text[0] == '\0') || (value_out == NULL)) {
        return -1;
    }

    value = strtol(text, &end, 10);
    if ((end == text) || (*end != '\0')) {
        return -1;
    }

    *value_out = value;
    return 0;
}

/**
 * Return whether a network ID is present in a LIST_NETWORKS response.
 *
 * The response is the standard wpa_supplicant table:
 * "network id / ssid / bssid / flags" followed by tab-separated rows.
 */
static int skw6621_network_id_present(const char *response, int network_id)
{
    const char *line;

    if ((response == NULL) || (network_id < 0)) {
        return 0;
    }

    line = response;
    while (*line != '\0') {
        const char *cursor = line;
        char *end;
        long parsed_id;

        while ((*cursor == ' ') || (*cursor == '\t')) {
            cursor++;
        }

        if ((*cursor >= '0') && (*cursor <= '9')) {
            parsed_id = strtol(cursor, &end, 10);
            if ((end != cursor) &&
                ((*end == '\t') || (*end == ' ') ||
                 (*end == '\r') || (*end == '\n')) &&
                (parsed_id == (long)network_id)) {
                return 1;
            }
        }

        line = strchr(line, '\n');
        if (line == NULL) {
            break;
        }
        line++;
    }

    return 0;
}

/** Find the profile that appeared between two LIST_NETWORKS snapshots. */
static int skw6621_find_new_network_id(const char *before,
                                       const char *after)
{
    const char *line;

    if ((before == NULL) || (after == NULL)) {
        return -1;
    }

    line = after;
    while (*line != '\0') {
        const char *cursor = line;
        char *end;
        long parsed_id;

        while ((*cursor == ' ') || (*cursor == '\t')) {
            cursor++;
        }

        if ((*cursor >= '0') && (*cursor <= '9')) {
            parsed_id = strtol(cursor, &end, 10);
            if ((end != cursor) && (parsed_id >= 0L) &&
                (parsed_id <= (long)INT_MAX) &&
                ((*end == '\t') || (*end == ' ') ||
                 (*end == '\r') || (*end == '\n')) &&
                !skw6621_network_id_present(before, (int)parsed_id)) {
                return (int)parsed_id;
            }
        }

        line = strchr(line, '\n');
        if (line == NULL) {
            break;
        }
        line++;
    }

    return -1;
}

/**
 * @brief Parse one TSV scan line into an im_wireless_scan_result_t.
 *
 * Format: BSSID\tFrequency\tRSSI\tFlags\tSSID
 */
static int skw6621_parse_scan_line(char *line,
                                   im_wireless_scan_result_t *info_out)
{
    char *cursor;
    char *fields[5];
    char *separator;
    long frequency_mhz;
    long rssi;
    size_t ssid_len;
    int field_index;

    if ((line == NULL) || (info_out == NULL)) {
        return -1;
    }

    cursor = line;
    for (field_index = 0; field_index < 4; field_index++) {
        fields[field_index] = cursor;
        separator = strchr(cursor, '\t');
        if (separator == NULL) {
            return -1;
        }
        *separator = '\0';
        cursor = separator + 1;
    }
    fields[4] = cursor;

    memset(info_out, 0, sizeof(*info_out));
    if ((skw6621_parse_bssid(fields[0], info_out->bssid) < 0) ||
        (skw6621_parse_decimal(fields[1], &frequency_mhz) < 0) ||
        (skw6621_parse_decimal(fields[2], &rssi) < 0)) {
        return -1;
    }

    (void)fields[3]; /* Flags — parsed but not exposed. */
    ssid_len = strlen(fields[4]);
    if (ssid_len > sizeof(info_out->ssid) - 1U) {
        ssid_len = sizeof(info_out->ssid) - 1U;
    }
    memcpy(info_out->ssid, fields[4], ssid_len);

    info_out->channel = skw6621_frequency_to_channel(frequency_mhz);

    if (rssi < SCHAR_MIN) {
        rssi = SCHAR_MIN;
    } else if (rssi > SCHAR_MAX) {
        rssi = SCHAR_MAX;
    }
    info_out->rssi = (int8_t)rssi;

    return 0;
}

/* --------------------------------------------------------------------------
 *  Ops: scan_result_report
 * -------------------------------------------------------------------------- */

/*
 * The vendor control channel carries at most 5000 bytes of response
 * (wpa_ctrl_ipc_recv_response() in libwpa_supplicant.a), so a large scan list
 * arrives with its final row cut mid-field. Every complete row is newline
 * terminated, so drop whatever follows the last newline instead of parsing a
 * half-copied SSID as another network.
 */
static void skw6621_trim_partial_scan_row(void)
{
    char *last_newline;

    last_newline = strrchr(s_scan_response, '\n');
    if (last_newline != NULL) {
        last_newline[1] = '\0';
    }
}

static void skw6621_scan_results_report(void)
{
    char *result = NULL;
    int ret;

    if (!s_initialized) {
        return;
    }

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_sta_scan_results(&result);
    if (ret == 0) {
        skw6621_result_copy(s_scan_response, sizeof(s_scan_response), result);
        skw6621_trim_partial_scan_row();
        IM_LOGI("[skw] scan results:\n%s", s_scan_response);
    } else {
        IM_LOGE("[skw] get scan results failed: %d", ret);
    }
    wifi_core_ctrl_free_result(result);
    os_mutex_unlock(&s_control_lock);
}

/* --------------------------------------------------------------------------
 *  Ops: get_scan_info
 * -------------------------------------------------------------------------- */

static error_code_t skw6621_get_scan_info(im_wireless_scan_result_t *results_out,
                                          int max_ap_count, int *count_out)
{
    im_wireless_scan_result_t parsed_info;
    char *result = NULL;
    char *line;
    char *next_line;
    size_t line_len;
    int ap_count;
    int ret;

    if (count_out == NULL) {
        return IM_ERR_INVALID_PARAM;
    }
    *count_out = 0;
    if ((results_out == NULL) || (max_ap_count <= 0)) {
        return IM_ERR_INVALID_PARAM;
    }
    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_sta_scan_results(&result);
    if (ret < 0) {
        wifi_core_ctrl_free_result(result);
        os_mutex_unlock(&s_control_lock);
        IM_LOGE("[skw] get scan results failed: %d", ret);
        return IM_ERR_IO;
    }
    skw6621_result_copy(s_scan_response, sizeof(s_scan_response), result);
    wifi_core_ctrl_free_result(result);
    skw6621_trim_partial_scan_row();

    ap_count = 0;
    line = s_scan_response;
    while ((line != NULL) && (line[0] != '\0') && (ap_count < max_ap_count)) {
        next_line = strchr(line, '\n');
        if (next_line != NULL) {
            *next_line = '\0';
            next_line++;
        }

        line_len = strlen(line);
        if ((line_len > 0U) && (line[line_len - 1U] == '\r')) {
            line[line_len - 1U] = '\0';
        }

        if (skw6621_parse_scan_line(line, &parsed_info) == 0) {
            results_out[ap_count] = parsed_info;
            ap_count++;
        }
        line = next_line;
    }

    os_mutex_unlock(&s_control_lock);

    *count_out = ap_count;
    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  Ops: join_ap
 * -------------------------------------------------------------------------- */

static int skw6621_has_unsupported_quoted_character(const char *value)
{
    while (*value != '\0') {
        if ((*value == '"') || (*value == '\n') || (*value == '\r')) {
            return 1;
        }
        value++;
    }

    return 0;
}

static error_code_t skw6621_join_ap(const char *ssid, const char *pwd,
                                    int channel)
{
    char *list_result = NULL;
    size_t password_len;
    size_t ssid_len;
    int network_id;
    int ret;

    /* The vendor control client exposes no per-profile channel/frequency
     * setter -- only ssid, key_mgmt, psk and proto -- so a forced channel
     * cannot be expressed in the network profile and the device always
     * auto-selects.  A non-zero request is ignored rather than rejected,
     * as permitted by the join_ap contract in im_wireless.h. */
    (void)channel;

    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }
    if (ssid == NULL) {
        return IM_ERR_INVALID_PARAM;
    }

    ssid_len = strlen(ssid);
    password_len = (pwd == NULL) ? 0U : strlen(pwd);
    if ((ssid_len == 0U) ||
        (ssid_len > WIFI_CORE_CTRL_MAX_SSID_LEN) ||
        skw6621_has_unsupported_quoted_character(ssid)) {
        return IM_ERR_INVALID_PARAM;
    }
    if ((password_len > 0U) &&
        ((password_len < SKW6621_MIN_PASSPHRASE_LEN) ||
         (password_len > SKW6621_MAX_PASSPHRASE_LEN) ||
         skw6621_has_unsupported_quoted_character(pwd))) {
        return IM_ERR_INVALID_PARAM;
    }

    /* A passphrase selects WPA-PSK below; without one the profile is open and
     * the association event alone makes the link usable. */
    skw6621_eapol_wait_cancel();
    s_sta_secured = (password_len > 0U) ? 1 : 0;
    s_sta_connect_reported = 0;

    os_mutex_lock(&s_control_lock);

    if (!s_network_added) {
        /* ADD_NETWORK returns only a command status in this vendor API.  Take
         * a snapshot before adding so the newly allocated profile can be
         * identified from the subsequent LIST_NETWORKS response. */
        ret = wifi_core_ctrl_list_networks(SKW6621_STA_VIF_INDEX,
                                            &list_result);
        if (ret < 0) {
            wifi_core_ctrl_free_result(list_result);
            goto unlock;
        }
        skw6621_result_copy(s_network_response_before,
                            sizeof(s_network_response_before), list_result);
        wifi_core_ctrl_free_result(list_result);
        list_result = NULL;

        ret = wifi_core_ctrl_add_network(SKW6621_STA_VIF_INDEX);
        if (ret < 0) {
            goto unlock;
        }

        ret = wifi_core_ctrl_list_networks(SKW6621_STA_VIF_INDEX,
                                            &list_result);
        if (ret < 0) {
            wifi_core_ctrl_free_result(list_result);
            goto unlock;
        }
        skw6621_result_copy(s_network_response_after,
                            sizeof(s_network_response_after), list_result);
        wifi_core_ctrl_free_result(list_result);
        list_result = NULL;

        s_sta_network_id = skw6621_find_new_network_id(
                s_network_response_before, s_network_response_after);
        if (s_sta_network_id < 0) {
            IM_LOGE("[skw] ADD_NETWORK succeeded but profile ID was not found");
            ret = WIFI_CORE_CTRL_AP_ERR_INTERNAL;
            goto unlock;
        }
        IM_LOGI("[skw] STA network profile id=%d", s_sta_network_id);
        s_network_added = 1;
    }

    network_id = s_sta_network_id;
    if (network_id < 0) {
        ret = WIFI_CORE_CTRL_AP_ERR_INTERNAL;
        goto unlock;
    }

    ret = wifi_core_ctrl_set_network_ssid(SKW6621_STA_VIF_INDEX,
                                          network_id, ssid);
    if (ret < 0) {
        goto unlock;
    }

    if (password_len == 0U) {
        ret = wifi_core_ctrl_set_network_key_mgmt(SKW6621_STA_VIF_INDEX,
                                                  network_id,
                                                  "NONE");
    } else {
        ret = wifi_core_ctrl_set_network_key_mgmt(SKW6621_STA_VIF_INDEX,
                                                  network_id,
                                                  "WPA-PSK");
        if (ret < 0) {
            goto unlock;
        }
        ret = wifi_core_ctrl_set_network_psk(SKW6621_STA_VIF_INDEX,
                                             network_id, pwd);
        if (ret < 0) {
            goto unlock;
        }
        ret = wifi_core_ctrl_set_network_proto(SKW6621_STA_VIF_INDEX,
                                               network_id, "RSN");
    }
    if (ret < 0) {
        goto unlock;
    }

    ret = wifi_core_ctrl_enable_network(SKW6621_STA_VIF_INDEX,
                                        network_id);
    if (ret < 0) {
        goto unlock;
    }

    ret = wifi_core_ctrl_select_network(SKW6621_STA_VIF_INDEX,
                                        network_id);

unlock:
    os_mutex_unlock(&s_control_lock);
    if (ret < 0) {
        IM_LOGE("[skw] join network failed: %d", ret);
        return IM_ERR_HARDWARE;
    }
    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  Ops: disconnect
 * -------------------------------------------------------------------------- */

static error_code_t skw6621_disconnect(void)
{
    int ret;

    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    /* An explicit disconnect cancels a pending secured association; the
     * vendor's DISCONNECTED event must not be reported as a join failure. */
    skw6621_eapol_wait_cancel();

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_disconnect(SKW6621_STA_VIF_INDEX);
    os_mutex_unlock(&s_control_lock);

    if (ret < 0) {
        IM_LOGE("[skw] disconnect failed: %d", ret);
        return IM_ERR_HARDWARE;
    }
    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  Ops: AP mode
 * -------------------------------------------------------------------------- */

static int skw6621_ap_channel_is_5ghz(unsigned int channel)
{
    return ((channel >= 36U) && (channel <= 64U)) ||
           ((channel >= 100U) && (channel <= 140U)) ||
           ((channel >= 149U) && (channel <= 165U));
}

static int skw6621_ap_build_config(
        const char *ssid, const char *pwd, int channel, int hidden,
        struct wifi_core_ctrl_ap_config *config)
{
    size_t password_len;
    size_t ssid_len;
    unsigned int ap_channel;
    int is_5ghz;

    if ((ssid == NULL) || (config == NULL)) {
        return WIFI_CORE_CTRL_AP_ERR_INVALID_PARAM;
    }
    if ((hidden != 0) && (hidden != 1)) {
        return WIFI_CORE_CTRL_AP_ERR_INVALID_PARAM;
    }

    ssid_len = strlen(ssid);
    if ((ssid_len == 0U) ||
        (ssid_len > WIFI_CORE_CTRL_MAX_SSID_LEN) ||
        skw6621_has_unsupported_quoted_character(ssid)) {
        return WIFI_CORE_CTRL_AP_ERR_INVALID_SSID;
    }

    password_len = (pwd == NULL) ? 0U : strlen(pwd);
    if ((password_len > 0U) &&
        ((password_len < SKW6621_MIN_PASSPHRASE_LEN) ||
         (password_len > SKW6621_MAX_PASSPHRASE_LEN) ||
         skw6621_has_unsupported_quoted_character(pwd))) {
        return WIFI_CORE_CTRL_AP_ERR_INVALID_PSK;
    }

    if (channel < 0) {
        return WIFI_CORE_CTRL_AP_ERR_INVALID_CHANNEL;
    }
    ap_channel = (unsigned int)channel;
    if ((ap_channel != 0U) &&
        !((ap_channel <= 14U) || skw6621_ap_channel_is_5ghz(ap_channel))) {
        return WIFI_CORE_CTRL_AP_ERR_INVALID_CHANNEL;
    }

    memset(config, 0, sizeof(*config));
    strcpy(config->wireless.ssid, ssid);
    if (password_len > 0U) {
        strcpy(config->wireless.psk, pwd);
        config->wireless.security = WIFI_CORE_CTRL_AP_SECURITY_WPA2_PSK;
    } else {
        config->wireless.security = WIFI_CORE_CTRL_AP_SECURITY_OPEN;
    }

    config->wireless.cipher = WIFI_CORE_CTRL_AP_CIPHER_CCMP;
    is_5ghz = skw6621_ap_channel_is_5ghz(ap_channel);
    config->wireless.band = is_5ghz ? WIFI_CORE_CTRL_AP_BAND_5GHZ :
                                     WIFI_CORE_CTRL_AP_BAND_2GHZ;
    /* 2.4 GHz must stay at 20 MHz.  The vendor control client translates a
     * 40 MHz request into "SET_NETWORK <id> ht40 1", i.e. hostapd's
     * secondary_channel = +1 unconditionally -- it never picks HT40- for
     * channels 10..13 and never validates the pair.  With the current
     * libskw_wifi.a the 2.4 GHz hw mode advertises HT_CAP 20/40 (wcore_fill_hw_mode
     * writes 0x106e), so wpa_supplicant_conf_ap_ht() keeps secondary_channel=1
     * instead of forcing 20 MHz, and hostapd then rejects the pair: on CH11 the
     * secondary frequency (2482 MHz) is not in wcore_cn_2g_channels (CH1..13 only).
     * 5 GHz is unaffected and keeps 80 MHz. */
    config->wireless.bandwidth = is_5ghz ? WIFI_CORE_CTRL_AP_BW_80MHZ :
                                          WIFI_CORE_CTRL_AP_BW_40MHZ;
    config->wireless.channel = ap_channel;
    config->wireless.channel_mode = WIFI_CORE_CTRL_AP_CHANNEL_FIXED;
    strcpy(config->wireless.country_code, SKW6621_AP_DEFAULT_COUNTRY);
    config->wireless.hidden_ssid = (hidden != 0);
    config->wireless.max_sta = SKW6621_AP_DEFAULT_MAX_STA;

    if (ap_channel == 0U) {
        config->wireless.channel_mode = WIFI_CORE_CTRL_AP_CHANNEL_ACS;
        config->wireless.acs.enabled = 1;
        config->wireless.acs.fallback_channel = SKW6621_AP_DEFAULT_CHANNEL;
        config->wireless.acs.prefer_non_overlapping_2ghz = 1;
    }

    strcpy(config->network.ip_addr, SKW6621_AP_DEFAULT_IP_ADDR);
    strcpy(config->network.netmask, SKW6621_AP_DEFAULT_NETMASK);
    config->network.dhcp.enabled = 1;
    strcpy(config->network.dhcp.pool_start, SKW6621_AP_DEFAULT_POOL_START);
    strcpy(config->network.dhcp.pool_end, SKW6621_AP_DEFAULT_POOL_END);
    config->network.dhcp.lease_time_sec = 3600U;
    config->network.forward_mode = WIFI_CORE_CTRL_AP_FORWARD_NONE;
    config->coex.enabled = 0;
    config->coex.channel_policy = WIFI_CORE_CTRL_AP_COEX_CHANNEL_INDEPENDENT;

    return WIFI_CORE_CTRL_AP_OK;
}

static error_code_t skw6621_ap_start(const char *ssid, const char *pwd,
                                     int channel, int hidden)
{
    struct wifi_core_ctrl_ap_config config;
    int ret;

    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    ret = skw6621_ap_build_config(ssid, pwd, channel, hidden, &config);
    if (ret < 0) {
        IM_LOGE("[skw] AP configuration is invalid: %d", ret);
        return IM_ERR_INVALID_PARAM;
    }

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_ap_set_config(SKW6621_AP_VIF_INDEX, &config);
    if (ret >= 0) {
        ret = wifi_core_ctrl_ap_start(SKW6621_AP_VIF_INDEX);
    }
    os_mutex_unlock(&s_control_lock);

    if (ret < 0) {
        IM_LOGE("[skw] AP start failed: %d", ret);
        return IM_ERR_HARDWARE;
    }

    return IM_OK;
}

static error_code_t skw6621_ap_stop(void)
{
    struct netif *netif;
    error_code_t status = IM_OK;
    int ret;

    if (!s_initialized) {
        return IM_ERR_NOT_READY;
    }

    os_mutex_lock(&s_control_lock);
    ret = wifi_core_ctrl_ap_stop(SKW6621_AP_VIF_INDEX);
    if (ret >= 0) {
        /* DISABLE_NETWORK can deinit the AP without reaching the vendor's
         * skw_ops_ap_stop(), which owns DHCP server teardown. AP and STA
         * share this netif: explicitly remove any remaining server before
         * the middleware clears its address and allows STA DHCP to start.
         * This is also safe when the vendor has already stopped DHCP. */
        netif = skw6621_netif_get();
        /* A missing netif means the vendor already removed the interface;
         * that is not a failure of the AP stop itself. */
        if (netif != NULL) {
            status = skw6621_lwip_dhcpd_stop(netif);
        }
    }
    os_mutex_unlock(&s_control_lock);

    if (ret < 0) {
        IM_LOGE("[skw] AP stop failed: %d", ret);
        return IM_ERR_HARDWARE;
    }
    if (status != IM_OK) {
        IM_LOGE("[skw] AP DHCP server cleanup failed: %d", (int)status);
        return status;
    }

    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  drv_deinit
 * -------------------------------------------------------------------------- */

/* Forward declaration — defined after the ops table. */
extern error_code_t im_wifi_skw6621_drv_init(void);

/**
 * @brief Deinitialize the SKW6621 driver.
 *
 * Releases SDIO transport, powers off the chip, and resets all driver state.
 *
 * @return IM_OK on success, otherwise an error code.
 */
static error_code_t skw6621_drv_deinit(void)
{
    if (!s_initialized && !s_transport_ready) {
        return IM_OK;
    }

    /* Drop a pending EAPOL wait before the callback is unregistered. */
    skw6621_eapol_wait_cancel();

    /* Stop event forwarding. */
    s_driver_cb = NULL;

    /* Release SDIO transport and power off. */
    skw6621_release_transport();

    s_network_added = 0;
    s_sta_network_id = -1;
    s_sta_secured = 0;
    s_sta_connect_reported = 0;
    s_initialized = 0;
    s_mode = IM_WIRELESS_MODE_STA;
    IM_LOGI("[skw] SKW6621 driver deinit complete");
    return IM_OK;
}

/* --------------------------------------------------------------------------
 *  netif_get
 * -------------------------------------------------------------------------- */

/**
 * @brief Return the vendor-owned lwIP netif.
 *
 * The vendor WiFi stack creates its own lwIP netif (wired to skw_ndo_xmit) when
 * it brings up the wireless interface.  The netif adapter adopts this netif
 * instead of creating a duplicate, so this op lets it discover the vendor
 * netif.
 *
 * @return Pointer to the vendor netif, or NULL when not yet created.
 */
static struct netif *skw6621_netif_get(void)
{
    struct netif *netif;
    struct netif *found = NULL;

    LOCK_TCPIP_CORE();
    NETIF_FOREACH(netif) {
        if ((netif->name[0] == SKW6621_NETIF_NAME_PREFIX[0]) &&
            (netif->name[1] == SKW6621_NETIF_NAME_PREFIX[1])) {
            found = netif;
            break;
        }
    }
    UNLOCK_TCPIP_CORE();

    return found;
}

/* --------------------------------------------------------------------------
 *  Ops table and factory function
 * -------------------------------------------------------------------------- */

static struct im_wireless_ops s_skw6621_wireless_ops = {
    .get_init_status    = skw6621_get_init_status,
    .get_rssi           = NULL,       /* Not exposed by vendor client API */
    .get_link_info      = skw6621_get_link_info,
    .mode_set           = skw6621_mode_set,
    .scan               = skw6621_scan,
    .scan_result_report = skw6621_scan_results_report,
    .get_scan_info      = skw6621_get_scan_info,
    .join_ap            = skw6621_join_ap,
    .disconnect         = skw6621_disconnect,
    .start_ap           = skw6621_ap_start,
    .stop_ap            = skw6621_ap_stop,
    .register_callback  = skw6621_register_callback,
    .drv_init           = im_wifi_skw6621_drv_init,
    .drv_deinit         = skw6621_drv_deinit,
    .netif_get          = skw6621_netif_get,
};

/**
 * @brief Return the SKW6621 STA/AP operation table.
 *
 * RSSI is not exposed by wifi_core_ctrl_client.h and remains unsupported.
 *
 * @return Pointer to a statically allocated operation table.
 */
const struct im_wireless_ops *im_wireless_ops_get(void)
{
    return &s_skw6621_wireless_ops;
}

/* --------------------------------------------------------------------------
 *  Init / deinit
 * -------------------------------------------------------------------------- */

/**
 * @brief Initialize SKW6621 power, SDIO transport, and WiFi control services.
 *
 * Sequence:
 *  1. Power init/on
 *  2. SDIO card probe via im_msc_device_sdio_init() on the configured MSC
 *  3. SDIO transport init via vendor skw_sdio_io_init()
 *  4. Vendor control client init via wifi_core_ctrl_init()
 *  5. STA and AP event handler registration
 *  6. EAPOL timeout timer for secured associations
 *
 * @return IM_OK on success, otherwise an error code.
 */
error_code_t im_wifi_skw6621_drv_init(void)
{
    int ret;

    if (s_initialized) {
        return IM_OK;
    }

    /* 1. Power on and bind to the configured MSC SDIO device. */
    if (!s_transport_ready) {
        ret = (int)skw6621_sdio_probe();
        if (ret != 0) {
            IM_LOGE("[skw] SDIO probe failed: %d", ret);
            return IM_ERR_HARDWARE;
        }

        /* Set up card-detect callback for vendor library. */
        skw6621_sdio_config.device_card_change =
                skw6621_sdio_card_detect_change;

        /* 2. Initialize vendor SDIO transport. */
        ret = skw_sdio_io_init();
        if (ret < 0) {
            IM_LOGE("[skw] SDIO transport init failed: %d", ret);
            skw6621_init_rollback();
            return IM_ERR_HARDWARE;
        }
        s_transport_ready = 1;
    }

    /* 3. Initialize vendor control client. */
    ret = wifi_core_ctrl_init();
    if (ret < 0) {
        IM_LOGE("[skw] control client init failed: %d", ret);
        skw6621_init_rollback();
        return IM_ERR_HARDWARE;
    }

    /* 4. Register STA event handler. */
    ret = wifi_core_ctrl_sta_event_register(skw6621_sta_event_handler, NULL);
    if (ret < 0) {
        IM_LOGE("[skw] STA event registration failed: %d", ret);
        skw6621_init_rollback();
        return IM_ERR_HARDWARE;
    }

    /* 5. Register AP lifecycle and client event handler. */
    ret = wifi_core_ctrl_ap_event_register(skw6621_ap_event_handler, NULL);
    if (ret < 0) {
        IM_LOGE("[skw] AP event registration failed: %d", ret);
        skw6621_init_rollback();
        return IM_ERR_HARDWARE;
    }

    /* 6. One-shot EAPOL timeout for secured associations.  The hrtimer core
     * may already be up through the vendor workqueue layer; init is
     * idempotent.  Losing the timer only drops the safety net. */
    os_hrtimer_core_init();
    ret = os_hrtimer_init(&s_eapol_timer, skw6621_eapol_timeout_cb);
    if (ret == IM_OK) {
        s_eapol_timer_ready = 1;
    } else {
        IM_LOGE("[skw] EAPOL timeout timer init failed: %d", ret);
    }

    s_network_added = 0;
    s_sta_network_id = -1;
    s_sta_secured = 0;
    s_initialized = 1;
    s_mode = IM_WIRELESS_MODE_STA;

    wifi_log_set_enable(0);

#ifdef CONFIG_WIRELESS_SKW6621_BLE
    if (im_ble_skw6621_register() != IM_OK) {
        IM_LOGE("[skw] BLE backend registration failed");
    }
#endif

#ifdef CONFIG_WIRELESS_SKW6621_BT
    im_bt_skw6621_register();
#endif

    IM_LOGI("[skw] SKW6621 driver init complete");
    return IM_OK;
}
