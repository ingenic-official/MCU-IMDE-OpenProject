/**
 * @file im_bt.h
 * @brief Chip-independent Bluetooth driver abstraction.
 *
 * A Bluetooth controller driver (the vendor stack adapter) implements
 * im_bt_ops_t and publishes it with im_bt_register_ops(). This layer only
 * dispatches to that table; it has no policy and does not persist anything.
 *
 * The shell command and the application HMI use the capability layer
 * (components/bt, im_bt_service.h) for the persisted switch and boot policy,
 * and fall back to these calls for profile actions.
 *
 * The current SKW6621 adapter switches between A2DP Sink and Source at runtime.
 * AIC8800 can provide the same table later; entries
 * a backend does not support are left NULL and report IM_ERR_UNSUPPORTED.
 */
#ifndef IM_BT_H
#define IM_BT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "im_error.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Bluetooth device address length. Byte order follows the driver. */
#define IM_BT_ADDR_LEN 6U

/** Maximum device name kept in a scan result, including the terminator. */
#define IM_BT_NAME_LEN 32U

/** Local (advertised) name buffer, including the terminator. */
#define IM_BT_LOCAL_NAME_MAX 64U

/** Name suffix buffer: "AA:BB:CC:DD:EE:FF" plus the terminator. */
#define IM_BT_NAME_SUFFIX_MAX 18U

/** Factory local name used when no application name is configured. */
#define IM_BT_DEFAULT_NAME "IMSPEED"

/** Runtime A2DP role; NONE means that no endpoint is registered. */
typedef enum {
    IM_BT_ROLE_NONE = 0,
    IM_BT_ROLE_SINK,
    IM_BT_ROLE_SOURCE,
} im_bt_role_t;

typedef enum {
    IM_BT_ROLE_READY = 0,
    IM_BT_ROLE_SWITCHING,
    IM_BT_ROLE_ERROR,
} im_bt_role_state_t;

/** @brief Service state reported to the shell and the application UI. */
typedef enum {
    IM_BT_STATE_OFF = 0,   /**< Classic service disabled; shared Host may remain up. */
    IM_BT_STATE_IDLE,      /**< Host is running, no peer connected. */
    IM_BT_STATE_CONNECTED, /**< A peer is connected. */
    IM_BT_STATE_STREAMING, /**< A peer is streaming audio. */
    IM_BT_STATE_ERROR,     /**< The driver reported a fault. */
} im_bt_state_t;

/** @brief Snapshot of the service state and audio counters. */
typedef struct {
    im_bt_state_t state;
    bool enabled;                 /**< Classic service enabled, independent of BLE. */
    bool discoverable;            /**< The device accepts incoming connections. */
    bool connected;               /**< An ACL link is established. */
    bool streaming;               /**< An audio stream is running. */
    bool a2dp_ready;              /**< Source endpoint is negotiated and ready for file audio. */
    bool a2dp_idle;               /**< Open Source stream; no start/suspend is in flight. */
    uint32_t a2dp_stop_completed; /**< Last acknowledged Source stop request ID. */
    bool peer_valid;              /**< peer[] holds a valid address. */
    uint8_t peer[IM_BT_ADDR_LEN];
    uint32_t sample_rate_hz; /**< Active stream sample rate; 0 when idle. */
    uint8_t channels;        /**< Active stream channels; 0 when idle. */
    uint8_t volume_0_127;    /**< Absolute volume reported by the peer. */
    uint32_t packets;        /**< Media packets received. */
    uint32_t dropped_frames; /**< PCM frames dropped by the sink. */
    uint32_t xruns;          /**< Playback underruns recovered. */
    uint32_t errors;         /**< Driver-level errors. */
    im_bt_role_t role;
    im_bt_role_t target_role;
    im_bt_role_state_t role_state;
    error_code_t last_error;
    /** Last HCI disconnect reason, or 0 when no link-down was reported. */
    uint8_t disconnect_reason;
    uint32_t generation; /**< Invalidates requests from an old session. */
    bool scanning;
    bool role_persist_failed;
    bool connection_busy; /**< Shared connection slot is occupied by LE. */
    /** A Classic link is up or in transition; backends refuse bond changes
     *  until it clears. */
    bool link_busy;
} im_bt_status_t;

/** @brief One Classic device found by an inquiry. */
typedef struct {
    uint8_t addr[IM_BT_ADDR_LEN]; /**< Peer address. */
    char name[IM_BT_NAME_LEN];    /**< Name from EIR, empty when unavailable. */
    uint32_t class_of_device;     /**< Class of Device. */
    int8_t rssi;                  /**< RSSI in dBm; valid when rssi_valid. */
    bool rssi_valid;              /**< rssi holds a measured value. */
} im_bt_scan_result_t;

/**
 * @brief Link event reported by the backend.
 */
typedef enum {
    IM_BT_EVENT_LINK_UP = 0, /**< An ACL link was established. */
    IM_BT_EVENT_LINK_DOWN,   /**< The ACL link was released. */
    IM_BT_EVENT_LINK_SECURE, /**< Authentication finished; peer[] is valid. */
} im_bt_event_type_t;

/** @brief One backend event. */
typedef struct {
    im_bt_event_type_t type;
    uint8_t peer[IM_BT_ADDR_LEN]; /**< Peer address; valid for LINK_UP. */
    /** HCI disconnection reason; meaningful for LINK_DOWN. */
    uint8_t disconnect_reason;
    uint32_t generation;
} im_bt_event_t;

/**
 * @brief Event callback.
 *
 * The backend invokes this on its own task context. The callback must not
 * block and must not call back into im_bt_*: several backends deliver events
 * from the host thread that also executes the requests, so a synchronous call
 * would deadlock. Defer the work to another task.
 */
typedef void (*im_bt_event_cb_t)(const im_bt_event_t *event, void *user_ctx);

/**
 * @brief Bluetooth controller driver operations.
 *
 * The table must stay valid for the lifetime of the program. Optional
 * operations may be NULL; the corresponding im_bt_* call then returns
 * IM_ERR_UNSUPPORTED.
 */
typedef struct {
    const char *name; /**< Backend name, for example "skw6621". */

    /** @brief Bring up the controller and its host stack. */
    error_code_t (*init)(void);
    /** @brief Release the host resources when the backend supports it. */
    error_code_t (*deinit)(void);
    /** @brief Enable Classic service; incoming policy depends on the role. */
    error_code_t (*enable)(void);
    /** @brief Disable Classic service without stopping a shared BLE Host. */
    error_code_t (*disable)(void);
    /** @brief Enable or disable discoverable/connectable mode. */
    error_code_t (*discoverable_set)(bool enable);
    /** @brief Connect to a peer, address in the driver byte order. */
    error_code_t (*connect)(const uint8_t *address);
    /** @brief Disconnect the current peer. */
    error_code_t (*disconnect)(void);
    /** @brief Pair with a peer, or with the current link when address is NULL. */
    error_code_t (*pair)(const uint8_t *address);
    /** @brief Remove the stored bond of a peer. */
    error_code_t (*forget)(const uint8_t *address);
    /** @brief Apply the absolute volume received over AVRCP. */
    error_code_t (*volume_set)(uint8_t volume_0_127);
    /** @brief Fill a state snapshot. */
    error_code_t (*status_get)(im_bt_status_t *status_out);
    /**
     * @brief Install the link-event callback (optional).
     *
     * The backend keeps the pointers and reports links through them. NULL
     * when the backend cannot report events.
     */
    error_code_t (*event_cb_set)(im_bt_event_cb_t callback, void *user_ctx);
    /**
     * @brief Start a Classic inquiry (optional).
     *
     * Results are collected by the backend; poll im_bt_scan_results_get().
     * @param duration_ms How long to scan; 0 means a backend default.
     */
    error_code_t (*scan_start)(uint32_t duration_ms);
    /** @brief Stop a running inquiry without discarding the results. */
    error_code_t (*scan_stop)(void);
    /**
     * @brief Copy the devices found so far (optional).
     *
     * @param results_out Caller array, may be NULL when max_results is 0
     * @param max_results Capacity of @p results_out
     * @param count_out Receives the total number of devices found
     */
    error_code_t (*scan_results_get)(im_bt_scan_result_t *results_out, uint32_t max_results,
                                     uint32_t *count_out);
    /** @brief Establish A2DP on the current secure link (Source role). */
    error_code_t (*a2dp_connect)(const uint8_t *address);
    /** @brief Establish AVDTP signaling on a secure link (Sink role). */
    error_code_t (*a2dp_sink_connect)(const uint8_t *address);
    /** @brief Start streaming the source audio (Source role). */
    error_code_t (*a2dp_play)(void);
    /** @brief Pause the source stream. */
    error_code_t (*a2dp_pause)(void);
    /** @brief Stop the source stream and rewind. */
    error_code_t (*a2dp_stop)(void);
    /**
     * @brief Set the Classic local (advertised) name (optional).
     *
     * The backend copies the string; an empty name restores the role default.
     * The name is re-applied on every role change and at enable time, so it
     * survives switching between Sink and Source.
     */
    error_code_t (*name_set)(const char *name);
    /**
     * @brief Copy the backend's chip-unique name suffix (optional).
     *
     * The backend appends this suffix to the factory default name, so the
     * application can display the same string it applies. Explicit names from
     * name_set() are used verbatim.
     *
     * @param[out] suffix_out Receives "AA:BB:CC:DD:EE:FF" plus the terminator.
     * @param suffix_size     Capacity of @p suffix_out in bytes; must be at
     *                        least IM_BT_NAME_SUFFIX_MAX.
     * @return IM_OK on success, IM_ERR_INVALID_PARAM when @p suffix_out is
     *         NULL or the buffer is too small, otherwise a backend error.
     */
    error_code_t (*name_suffix_get)(char *suffix_out, size_t suffix_size);
    /** Blocking task-context role change; never call from the Host task. */
    error_code_t (*role_set)(im_bt_role_t role);
    /** Queue a tagged Source stop; completion is reported in the status copy. */
    error_code_t (*a2dp_stop_request)(uint32_t *request_out);
} im_bt_ops_t;

/** Switch roles, preserving the enabled state. May block during cleanup. */
error_code_t im_bt_role_set(im_bt_role_t role);
error_code_t im_bt_a2dp_stop_request(uint32_t *request_out);

/**
 * @brief Set the Classic local name; "" restores the automatic factory name.
 *
 * @param name Non-NULL printable UTF-8 string shorter than IM_BT_LOCAL_NAME_MAX
 *             bytes (a Chinese character is three bytes)
 * @return IM_OK, IM_ERR_INVALID_PARAM, IM_ERR_NOT_READY without a backend,
 *         or IM_ERR_UNSUPPORTED when the backend has no name_set
 */
error_code_t im_bt_name_set(const char *name);

/**
 * @brief Copy the backend's chip-unique name suffix.
 *
 * Callers that show the applied name should append "-<suffix>" to the factory
 * default when no explicit name is configured.
 *
 * @param[out] suffix_out Receives the suffix, for example "AA:BB:CC:DD:EE:FF".
 * @param suffix_size     Capacity of @p suffix_out in bytes; must hold the
 *                        suffix plus the terminator (see
 *                        IM_BT_NAME_SUFFIX_MAX).
 * @return IM_OK on success, IM_ERR_INVALID_PARAM when @p suffix_out is NULL or
 *         the buffer is too small, IM_ERR_NOT_READY when no backend is
 *         registered, IM_ERR_UNSUPPORTED when the backend has no
 *         name_suffix_get, or a backend error when the identity read fails.
 */
error_code_t im_bt_name_suffix_get(char *suffix_out, size_t suffix_size);

/**
 * @brief Register the Bluetooth controller driver operations.
 *
 * @param ops Driver operations; must stay valid for the program lifetime.
 * @return IM_OK on success, IM_ERR_INVALID_PARAM when ops is NULL.
 */
error_code_t im_bt_register_ops(const im_bt_ops_t *ops);

/** @brief Return the registered backend name, or NULL when none is registered. */
const char *im_bt_backend_name(void);

/**
 * @brief Install a link-event callback on the registered backend.
 *
 * The callback runs on the backend's task context; see im_bt_event_cb_t for
 * the restrictions. Replacing an existing callback is allowed.
 *
 * @param callback Event callback
 * @param user_ctx Context passed back to the callback
 * @return IM_OK on success, IM_ERR_INVALID_PARAM when callback is NULL,
 *         IM_ERR_NOT_READY when no backend is registered, or
 *         IM_ERR_UNSUPPORTED when the backend cannot report events
 */
error_code_t im_bt_register_event_cb(im_bt_event_cb_t callback, void *user_ctx);

/** @brief Start a Classic inquiry (see im_bt_ops_t.scan_start). */
error_code_t im_bt_scan_start(uint32_t duration_ms);

/** @brief Stop a running inquiry. */
error_code_t im_bt_scan_stop(void);

/** @brief Copy the devices found by the current/last inquiry. */
error_code_t im_bt_scan_results_get(im_bt_scan_result_t *results_out, uint32_t max_results,
                                    uint32_t *count_out);

/** @brief Establish A2DP on the current secure link (Source role). */
error_code_t im_bt_a2dp_connect(const uint8_t *address);

/** @brief Establish AVDTP signaling on a secure link (Sink role). */
error_code_t im_bt_a2dp_sink_connect(const uint8_t *address);

/** @brief Start the source stream. */
error_code_t im_bt_a2dp_play(void);

/** @brief Pause the source stream. */
error_code_t im_bt_a2dp_pause(void);

/** @brief Stop the source stream. */
error_code_t im_bt_a2dp_stop(void);

/**
 * @brief Initialise the backend and its host stack.
 *
 * Idempotent: repeated calls only initialise once.
 *
 * @return IM_OK on success, the backend error, or IM_ERR_NOT_READY.
 */
error_code_t im_bt_init(void);

/** @brief Release the backend host resources. */
error_code_t im_bt_deinit(void);

/**
 * @brief Enable Bluetooth (init when needed) and start advertising.
 *
 * @return IM_OK on success, the backend error, or IM_ERR_NOT_READY.
 */
error_code_t im_bt_enable(void);

/** @brief Disconnect the peer and disable advertising. */
error_code_t im_bt_disable(void);

/**
 * @brief Enable or disable discoverable/connectable mode.
 *
 * @param enable true to advertise, false to stop advertising.
 * @return IM_OK on success, IM_ERR_UNSUPPORTED when the backend has no entry.
 */
error_code_t im_bt_discoverable_set(bool enable);

/**
 * @brief Connect to a peer.
 *
 * @param address Six bytes in the backend byte order.
 * @return IM_OK when the request is queued, otherwise an error code.
 */
error_code_t im_bt_connect(const uint8_t *address);

/** @brief Disconnect the current peer. */
error_code_t im_bt_disconnect(void);

/**
 * @brief Pair with a peer.
 *
 * @param address Six bytes, or NULL to authenticate the current link.
 * @return IM_OK when the request is queued, otherwise an error code.
 */
error_code_t im_bt_pair(const uint8_t *address);

/**
 * @brief Remove the stored bond of a peer.
 *
 * @param address Six bytes in the backend byte order.
 * @return IM_OK when the request is queued, otherwise an error code.
 */
error_code_t im_bt_forget(const uint8_t *address);

/**
 * @brief Apply the absolute volume (0..127).
 *
 * @return IM_OK on success, IM_ERR_UNSUPPORTED when not implemented.
 */
error_code_t im_bt_volume_set(uint8_t volume_0_127);

/**
 * @brief Fill a service state snapshot.
 *
 * @param status_out Receives the snapshot.
 * @return IM_OK on success, IM_ERR_NOT_READY when no backend is registered.
 */
error_code_t im_bt_status_get(im_bt_status_t *status_out);

/** @brief Return true when a backend is registered. */
bool im_bt_is_registered(void);

#ifdef __cplusplus
}
#endif

#endif /* IM_BT_H */
