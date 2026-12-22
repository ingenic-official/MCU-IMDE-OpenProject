/** @file dashboard_bt_audio_sink.h */
#ifndef DASHBOARD_BT_AUDIO_SINK_H
#define DASHBOARD_BT_AUDIO_SINK_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"

error_code_t dashboard_bt_audio_sink_register(void);
bool im_bt_skw6621_audio_idle_on_host(void);
void dashboard_bt_audio_sink_service_retire(bool immediate);
void dashboard_bt_audio_sink_deinit(void);
void dashboard_bt_audio_sink_get_counters(uint32_t *packets,
                                          uint32_t *dropped_frames,
                                          uint32_t *errors);
uint32_t dashboard_bt_audio_sink_pcm_frames_get(void);
uint32_t dashboard_bt_audio_sink_packets_get(void);
uint32_t dashboard_bt_audio_sink_ring_full_get(void);
void dashboard_bt_audio_sink_handoff_get(uint32_t *queued_frames,
                                          uint32_t *written_frames,
                                          uint32_t *dropped_frames,
                                          uint32_t *accepted_blocks,
                                          uint32_t *busy_blocks,
                                          uint32_t *write_waits);

#endif /* DASHBOARD_BT_AUDIO_SINK_H */
