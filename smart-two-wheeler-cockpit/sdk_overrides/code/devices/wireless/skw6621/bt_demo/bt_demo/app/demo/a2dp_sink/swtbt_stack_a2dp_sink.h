/*
 * A2DP Sink demo: the board receives SBC audio from a phone and plays it on
 * the board PWMA output.
 */
#ifndef SWTBT_STACK_A2DP_SINK_H
#define SWTBT_STACK_A2DP_SINK_H

#include "im_error.h"
#include <stdbool.h>
#include <stdint.h>

#include "bluetooth.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A2DP Sink snapshot for the chip-independent BT service. */
typedef struct {
    uint8_t state; /**< Internal sink state (idle/connected/...). */
    uint8_t initialized;
    uint16_t cid;
    uint8_t local_seid;
    uint8_t peer_valid;
    uint8_t peer[6];
    uint16_t sample_rate;
    uint8_t channels;
    uint8_t streaming;
    uint8_t volume_0_127;
    uint32_t packets;
    uint32_t sbc_frames;
    uint32_t pcm_frames;
    uint32_t dropped_frames;
    uint32_t xruns;
    uint32_t ring_full;
    uint32_t errors;
    uint32_t peak;
} swtbt_a2dp_sink_status_t;

/** Register the A2DP Sink SDP record, stream endpoint and callbacks. */
error_code_t swtbt_stack_a2dp_sink_init(const char *display_name);
/** Establish the AVDTP signaling channel on an already secure Classic ACL. */
uint8_t swtbt_stack_a2dp_sink_connect_on_host(const bd_addr_t address);
error_code_t swtbt_stack_a2dp_sink_deinit_on_host(void);
void swtbt_stack_a2dp_sink_stop_on_host(void);
bool swtbt_stack_a2dp_sink_idle_on_host(void);

/** Fill a sink state and counter snapshot. */
void swtbt_stack_a2dp_sink_status_get(swtbt_a2dp_sink_status_t *status_out);

/** Print the current sink state and media counters (shell helper). */
void swtbt_stack_a2dp_sink_status(void);

/** Register the `swtbt_stack_a2dp_sink` shell command. */
void cmd_swtbt_stack_a2dp_sink_init(void);

/**
 * @brief Apply the AVRCP absolute volume (0..127) to the playback gain.
 *
 * Called by the AVRCP target when the phone changes the speaker volume.  The
 * value scales the decoded PCM before it is written to the PWMA stream.
 */
void swtbt_stack_a2dp_sink_set_volume(uint8_t volume_0_127);

#ifdef __cplusplus
}
#endif

#endif /* SWTBT_STACK_A2DP_SINK_H */
