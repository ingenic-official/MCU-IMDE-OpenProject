#ifndef BTSTACK_AVRCP_DEMO_H
#define BTSTACK_AVRCP_DEMO_H

#include <stdbool.h>
#include <stdint.h>
#include "bluetooth.h"
#include "classic/avrcp.h"
#include "demo/common/swtbt_stack_demo_link.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SWTBT_STACK_AVRCP_TEXT_MAX 128U

typedef enum {
    SWTBT_STACK_AVRCP_CONTROL_IDLE = 0,
    SWTBT_STACK_AVRCP_CONTROL_QUEUED,
    SWTBT_STACK_AVRCP_CONTROL_SENT,
    SWTBT_STACK_AVRCP_CONTROL_ACCEPTED,
    SWTBT_STACK_AVRCP_CONTROL_REJECTED,
    SWTBT_STACK_AVRCP_CONTROL_TIMEOUT,
    SWTBT_STACK_AVRCP_CONTROL_LOCAL_ERROR
} swtbt_stack_avrcp_control_state_t;

/*
 * Stable copy of the phone-side player state discovered through the AVRCP
 * Controller role. Text is UTF-8 and always NUL terminated. The *_known flags
 * distinguish unavailable values from numeric zero.
 */
typedef struct {
    bool controller_connected;
    bool status_known;
    bool position_known;
    bool duration_known;
    bool metadata_known;
    bool media_input_ready;
    avrcp_playback_status_t playback_status;
    uint32_t position_ms;
    uint32_t duration_ms;
    uint32_t revision;
    uint32_t track_generation;
    uint32_t control_sequence;
    uint8_t in_flight_operation;
    swtbt_stack_avrcp_control_state_t control_state;
    uint8_t last_control_operation;
    uint8_t last_control_response;
    uint8_t last_control_status;
    uint32_t control_enqueue_count;
    uint32_t control_sent_count;
    uint32_t control_accepted_count;
    uint32_t control_rejected_count;
    uint32_t control_busy_count;
    uint32_t control_timeout_count;
    char title[SWTBT_STACK_AVRCP_TEXT_MAX];
    char artist[SWTBT_STACK_AVRCP_TEXT_MAX];
    char album[SWTBT_STACK_AVRCP_TEXT_MAX];
} swtbt_stack_avrcp_media_snapshot_t;

/* Host-only API. Initialize after the shared SDP server and before power-on.
 * CT and TG share one AVRCP signaling CID and require two connection objects.
 * connect accepts only the paired/encrypted Classic test module's current ACL.
 */
void swtbt_stack_avrcp_init(void);
uint8_t swtbt_stack_avrcp_connect_on_host(const bd_addr_t address);
void swtbt_stack_avrcp_disconnect_on_host(void);
void swtbt_stack_avrcp_status_on_host(void);
uint8_t swtbt_stack_avrcp_volume_on_host(uint8_t volume);
uint8_t swtbt_stack_avrcp_volume_step_on_host(bool up);
void swtbt_stack_avrcp_set_playback_on_host(avrcp_playback_status_t status);
bool swtbt_stack_avrcp_active_on_host(void);
void swtbt_stack_avrcp_get_snapshot_on_host(swtbt_stack_demo_link_snapshot_t *snapshot);
/* HCI OFF cleanup only; pending profile objects are owned by BTstack. */
void swtbt_stack_avrcp_reset_on_host(void);

/* Task-context getter. Safe to call while the BTstack Host updates the state.
 * Passing NULL is a no-op. */
void swtbt_stack_avrcp_get_media_snapshot(swtbt_stack_avrcp_media_snapshot_t *snapshot);
void swtbt_stack_avrcp_metadata_diag(uint16_t *attempts, uint16_t *done_count,
                                     uint16_t *error_count, uint8_t *state,
                                     uint8_t *pending, uint8_t *retry_count);

/* Task-context, asynchronous player controls. These functions only enqueue a
 * copied request through demo_dispatch; success does not mean the phone has
 * completed the operation. Return value is swtbt_stack_demo_post_result. */
int swtbt_stack_avrcp_media_previous(void);
int swtbt_stack_avrcp_media_toggle_play_pause(void);
int swtbt_stack_avrcp_media_next(void);
void swtbt_stack_avrcp_media_cancel_pending(void);
/* Queue a bounded now-playing-info refresh through the Host run loop. */
void swtbt_stack_avrcp_media_refresh(void);

/* Registers the task-context shell adapter; all actions use demo_dispatch. */
void cmd_swtbt_stack_avrcp_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BTSTACK_AVRCP_DEMO_H */
