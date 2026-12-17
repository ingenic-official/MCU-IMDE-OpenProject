/*
 * A2DP Sink demo.
 *
 * The prebuilt libbtstack_swt.a contains the AVDTP core but not the A2DP
 * Sink role module (a2dp_sink.c) nor an SBC decoder.  This file provides the
 * role glue on the exported AVDTP/A2DP APIs:
 *
 *   phone (Source) --AVDTP--> acceptor in libbtstack_swt.a
 *                              |
 *                              +-- avdtp_register_media_handler --> media
 *                              +-- a2dp_config_process_* --> A2DP subevents
 *
 * The media handler strips the RTP and SBC payload headers, decodes the SBC
 * frames with the vendored OI decoder and pushes mono PCM into the Audio Core
 * "pwma-playback" device.
 *
 * All protocol callbacks run on the BTstack Host task.  Audio stream writes
 * are non-blocking and happen there as well; the PWMA DMA transport consumes
 * from the ring buffer in the background.
 */

#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"

#include "im_bt_audio_sink.h"

#include "im_bt_skw6621.h"
#include "swtbt_stack_a2dp_sink.h"
#include "swtbt_stack_sbc_decode.h"

/* a2dp.h is not part of the delivered SDK headers; these are the stable
 * 1.6.2 entry points exported by libbtstack_swt.a. */
void a2dp_init(void);
void a2dp_create_sdp_record(uint8_t *service, uint32_t service_record_handle,
                            uint16_t service_class_uuid, uint16_t supported_features,
                            const char *service_name, const char *service_provider_name);
void a2dp_register_sink_packet_handler(swtbt_stack_packet_handler_t callback);
void a2dp_config_process_avdtp_event_handler(avdtp_role_t role, uint8_t *packet, uint16_t size);

#define IM_BT_A2DP_SINK_SERVICE_CLASS_AUDIO_SINK 0x110Bu

typedef enum {
    SINK_STATE_IDLE,
    SINK_STATE_CONNECTED,
    SINK_STATE_CONFIGURED,
    SINK_STATE_STREAMING,
} sink_state_t;

static struct {
    sink_state_t state;
    uint8_t initialized;
    uint8_t configured;
    uint8_t streaming;
    uint16_t cid;
    hci_con_handle_t handle;
    uint8_t local_seid;
    bd_addr_t peer;
    uint16_t sample_rate;
    uint8_t source_channels;
    uint8_t num_blocks;
    uint8_t num_subbands;
    uint8_t bitpool;

    uint8_t audio_open;

    swtbt_sbc_decoder_t decoder;

    uint32_t packets;
    uint32_t sbc_frames;
    uint32_t pcm_frames;
    uint32_t dropped_frames;
    uint32_t errors;
    uint32_t xruns;
    uint32_t ring_full;
    uint32_t peak_window;
    uint8_t volume_0_127;
    uint8_t decode_error_logged;
    uint8_t media_entry_logged;
    uint8_t media_drop_logged;
    error_code_t close_error;
} sink;

static uint8_t s_sink_sdp_record[256];
static avdtp_stream_endpoint_t *s_sink_sep;
static uint32_t s_sink_record_handle;
static bool s_sink_stopping;
static uint8_t s_sink_sbc_configuration[4];
static const uint8_t s_sink_sbc_capabilities[] = {
    /*
     * Advertise the SBC modes real phones select. The previous 48 kHz mono
     * only mask failed negotiation with sources that require 44.1 kHz
     * stereo. The product port resamples and downmixes decoded PCM for PWMA.
     */
    ((AVDTP_SBC_16000 | AVDTP_SBC_44100 | AVDTP_SBC_48000) << 4) |
        AVDTP_SBC_MONO | AVDTP_SBC_STEREO | AVDTP_SBC_JOINT_STEREO,
    (AVDTP_SBC_BLOCK_LENGTH_16 | AVDTP_SBC_BLOCK_LENGTH_12 |
     AVDTP_SBC_BLOCK_LENGTH_8 | AVDTP_SBC_BLOCK_LENGTH_4) << 4 |
        (AVDTP_SBC_SUBBANDS_8 | AVDTP_SBC_SUBBANDS_4) << 2 |
        AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS,
    2, 53};

static void sink_pcm_callback(const int16_t *pcm, uint32_t samples_per_channel, uint8_t channels,
                              uint32_t sample_rate, void *context);

static bool address_valid(const bd_addr_t address)
{
    uint8_t any_set = 0U;
    uint8_t any_clear = 0U;
    uint8_t i;

    if (address == NULL) {
        return false;
    }
    for (i = 0U; i < 6U; i++) {
        any_set |= address[i];
        any_clear |= (uint8_t)~address[i];
    }
    return any_set != 0U && any_clear != 0U;
}

static const char *sink_state_name(void)
{
    switch (sink.state) {
    case SINK_STATE_CONNECTED:
        return "connected";
    case SINK_STATE_CONFIGURED:
        return "configured";
    case SINK_STATE_STREAMING:
        return "streaming";
    case SINK_STATE_IDLE:
    default:
        return "idle";
    }
}

static void sink_decoder_reset(void)
{
    if (swtbt_sbc_decoder_init(&sink.decoder, sink_pcm_callback, NULL) != 0) {
        sink.errors++;
        printf("[swtbt_stack_a2dp_sink] SBC decoder init failed\n");
    }
}

static error_code_t sink_audio_close(void)
{
    error_code_t ret;

    if (!sink.audio_open) {
        return IM_OK;
    }
    ret = im_bt_audio_sink_close();
    sink.close_error = ret;
    if (ret != IM_OK) {
        sink.errors++;
        printf("[swtbt_stack_a2dp_sink] audio close failed ret=%d\n", (int)ret);
        return ret;
    }
    sink.audio_open = 0U;
    return IM_OK;
}

static error_code_t sink_audio_stop(void)
{
    /*
     * IMAF mixer streams do not reliably resume after pause. Retire the old
     * Player input and create a fresh stream on the next A2DP START.
     */
    return sink_audio_close();
}

static error_code_t sink_audio_open(void)
{
    error_code_t ret;

    if (sink.audio_open) {
        return IM_OK;
    }

    ret = im_bt_audio_sink_open(sink.sample_rate, sink.source_channels);
    if (ret != IM_OK) {
        printf("[swtbt_stack_a2dp_sink] audio open failed ret=%d\n", (int)ret);
        return ret;
    }
    sink.audio_open = 1U;

    ret = im_bt_audio_sink_set_volume(sink.volume_0_127);
    if (ret != IM_OK) {
        sink.errors++;
        printf("[swtbt_stack_a2dp_sink] volume apply failed ret=%d\n", (int)ret);
    }

    printf("[swtbt_stack_a2dp_sink] playback opened rate=%u ch=%u\n", sink.sample_rate,
           sink.source_channels);
    return IM_OK;
}

static void sink_audio_push(const int16_t *pcm, uint32_t num_frames)
{
    error_code_t ret;

    if ((!sink.audio_open) || (num_frames == 0U)) {
        return;
    }

    /*
     * The product port owns a bounded handoff queue. This call must never
     * wait on the Player from the BTstack Host task: audio backpressure here
     * delays HCI/L2CAP processing and can contribute to dropped ACLs. The
     * dedicated PCM worker performs the bounded Player wait.
     */
    ret = im_bt_audio_sink_write(pcm, num_frames, 0U);
    if (ret == IM_ERR_NOT_READY) {
        /* The stream ran dry; this block is lost and the following packets
         * refill it. */
        sink.dropped_frames += num_frames;
        sink.xruns++;
        printf("[swtbt_stack_a2dp_sink] playback XRUN; refilling\n");
        return;
    }
    if (ret == IM_ERR_BUSY) {
        /* Ring full: the producer is ahead of the DMA. */
        sink.dropped_frames += num_frames;
        sink.ring_full++;
        return;
    }
    if (ret != IM_OK) {
        sink.errors++;
        return;
    }
    sink.pcm_frames += num_frames;
}

static void sink_pcm_callback(const int16_t *pcm, uint32_t samples_per_channel, uint8_t channels,
                              uint32_t sample_rate, void *context)
{
    (void)context;
    (void)sample_rate;

    if (samples_per_channel > SWTBT_SBC_MAX_SAMPLES) {
        samples_per_channel = SWTBT_SBC_MAX_SAMPLES;
    }
    if (channels == 0U) {
        return;
    }
    sink.peak_window += samples_per_channel;

    /* Downmix, AVRCP volume and the playback stream are owned by the
     * im_bt_audio_sink port. */
    sink_audio_push(pcm, samples_per_channel);
}

static void sink_media_drop(const char *reason)
{
    sink.errors++;
    if (!sink.media_drop_logged) {
        sink.media_drop_logged = 1U;
        printf("[swtbt_stack_a2dp_sink] media dropped: %s\n", reason);
    }
}

static void sink_media_handler(uint8_t local_seid, uint8_t *packet, uint16_t size)
{
    avdtp_media_packet_header_t media_header;
    avdtp_sbc_codec_header_t sbc_header;
    uint32_t pos = 12U; /* fixed RTP header */
    uint32_t payload_bytes;

    (void)local_seid;

    if (!sink.initialized || s_sink_stopping || local_seid != sink.local_seid ||
        im_bt_skw6621_role_on_host() != IM_BT_ROLE_SINK) {
        return;
    }

    if (!sink.media_entry_logged) {
        sink.media_entry_logged = 1U;
        if (size >= 4U) {
            printf(
                "[swtbt_stack_a2dp_sink] media handler entered size=%u head=%02x %02x %02x %02x\n",
                size, packet[0], packet[1], packet[2], packet[3]);
        } else {
            printf("[swtbt_stack_a2dp_sink] media handler entered size=%u\n", size);
        }
    }

    if (size < 13U) {
        sink_media_drop("short packet");
        return;
    }

    /* RTP header (12 bytes, no CSRC/extension) followed by the one-byte
     * SBC media payload header.  RTP byte 0 is V(7:6) P(5) X(4) CC(3:0);
     * the BTstack reference demo's bit positions are not RFC-accurate (they
     * never validate them), so parse them here per RFC 3550. */
    media_header.version = (packet[0] >> 6) & 0x03U;
    media_header.padding = (packet[0] >> 5) & 0x01U;
    media_header.extension = (packet[0] >> 4) & 0x01U;
    media_header.csrc_count = packet[0] & 0x0FU;
    if ((media_header.version != 2U) || media_header.extension || (media_header.csrc_count != 0U)) {
        /* Phones do not use CSRC/extension for A2DP; drop instead of
         * guessing header lengths. */
        sink_media_drop("rtp csrc/extension");
        return;
    }
    media_header.sequence_number = big_endian_read_16(packet, 2);
    media_header.timestamp = big_endian_read_32(packet, 4);
    (void)media_header;

    sbc_header.fragmentation = get_bit16(packet[pos], 7);
    sbc_header.starting_packet = get_bit16(packet[pos], 6);
    sbc_header.last_packet = get_bit16(packet[pos], 5);
    sbc_header.num_frames = packet[pos] & 0x0FU;
    pos++;

    if (sbc_header.fragmentation) {
        /* A fragmented SBC frame would need reassembly; current phones send
         * complete frames in one RTP packet. */
        sink_media_drop("fragmented SBC frame");
        return;
    }
    if (size <= pos) {
        sink_media_drop("empty SBC payload");
        return;
    }

    sink.packets++;
    sink.sbc_frames += sbc_header.num_frames ? sbc_header.num_frames : 1U;
    payload_bytes = (uint32_t)size - pos;

    if (sink.packets == 1U) {
        printf("[swtbt_stack_a2dp_sink] first media packet size=%u sbc=%u frames=%u\n", size,
               payload_bytes, sbc_header.num_frames);
    } else if ((sink.packets % 500U) == 0U) {
        printf("[swtbt_stack_a2dp_sink] packets=%lu sbc_frames=%lu pcm=%lu "
               "dropped=%lu xruns=%lu ring_full=%lu errors=%lu "
               "window=%lu\n",
               (unsigned long)sink.packets, (unsigned long)sink.sbc_frames,
               (unsigned long)sink.pcm_frames, (unsigned long)sink.dropped_frames,
               (unsigned long)sink.xruns, (unsigned long)sink.ring_full, (unsigned long)sink.errors,
               (unsigned long)sink.peak_window);
        sink.peak_window = 0U;
    }

    if (!sink.audio_open) {
        error_code_t ret = sink_audio_open();
        if (ret != IM_OK) {
            sink.errors++;
        }
    }

    if (swtbt_sbc_decoder_decode(&sink.decoder, &packet[pos], payload_bytes) < 0) {
        sink.errors++;
        if (!sink.decode_error_logged) {
            sink.decode_error_logged = 1U;
            printf("[swtbt_stack_a2dp_sink] SBC decode failed (%u bytes)\n", payload_bytes);
        }
    }
}

static void sink_avdtp_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet,
                               uint16_t size)
{
    (void)channel;
    if (packet_type != HCI_EVENT_PACKET || size < 3U || size < (uint16_t)packet[1] + 2U) {
        return;
    }
    if (hci_event_packet_get_type(packet) != HCI_EVENT_AVDTP_META) {
        return;
    }
    a2dp_config_process_avdtp_event_handler(AVDTP_ROLE_SINK, packet, size);
}

static void sink_reset_stream(void)
{
    (void)sink_audio_stop();
    sink.configured = 0U;
    sink.streaming = 0U;
    sink.sbc_frames = 0U;
    sink_decoder_reset();
}

static void sink_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet,
                                uint16_t size)
{
    (void)channel;
    if (!sink.initialized || size < 3U || size < (uint16_t)packet[1] + 2U) {
        return;
    }
    if (packet_type != HCI_EVENT_PACKET) {
        return;
    }
    if (hci_event_packet_get_type(packet) != HCI_EVENT_A2DP_META) {
        return;
    }

    if (size < 5U) {
        return;
    }
    uint8_t subevent = hci_event_a2dp_meta_get_subevent_code(packet);
    if (subevent != A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED &&
        little_endian_read_16(packet, 3) != sink.cid) {
        return;
    }
    if (s_sink_stopping && subevent != A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED &&
        subevent != A2DP_SUBEVENT_STREAM_RELEASED &&
        subevent != A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED) {
        return;
    }
    if (subevent != A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED && size < 6U) {
        return;
    }
    switch (subevent) {
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED: {
        bd_addr_t peer;
        hci_connection_t *connection;
        uint16_t cid;
        if (size < 14U || a2dp_subevent_signaling_connection_established_get_status(packet) != 0U) {
            break;
        }
        cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet);
        hci_con_handle_t handle =
            a2dp_subevent_signaling_connection_established_get_con_handle(packet);
        a2dp_subevent_signaling_connection_established_get_bd_addr(packet, peer);
        connection = hci_connection_for_handle(handle);
        if (connection == NULL || connection->address_type != BD_ADDR_TYPE_ACL ||
            bd_addr_cmp(connection->address, peer) != 0 || (sink.cid && sink.cid != cid)) {
            (void)avdtp_disconnect(cid);
            break;
        }
        if (gap_security_level(handle) < LEVEL_2) {
            printf("[swtbt_stack_a2dp_sink] reject A2DP before secure handle=0x%04x\n",
                   (unsigned int)handle);
            (void)avdtp_disconnect(cid);
            break;
        }
        sink.cid = cid;
        sink.handle = handle;
        bd_addr_copy(sink.peer, peer);
        sink.state = SINK_STATE_CONNECTED;
        if (s_sink_stopping || !im_bt_skw6621_accept_on_host()) {
            (void)avdtp_disconnect(sink.cid);
        }
        printf("[swtbt_stack_a2dp_sink] signaling connected peer=%s cid=0x%04x\n",
               bd_addr_to_str(sink.peer), sink.cid);
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
        printf("[swtbt_stack_a2dp_sink] signaling released\n");
        (void)sink_audio_close();
        sink_reset_stream();
        sink.state = SINK_STATE_IDLE;
        sink.cid = 0U;
        sink.handle = HCI_CON_HANDLE_INVALID;
        break;

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
        if (size < 18U || packet[5] != sink.local_seid) {
            break;
        }
        sink.sample_rate =
            a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(packet);
        sink.source_channels =
            a2dp_subevent_signaling_media_codec_sbc_configuration_get_num_channels(packet);
        sink.num_blocks =
            a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet);
        sink.num_subbands =
            a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet);
        sink.bitpool =
            a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet);
        sink.configured = 1U;
        sink.state = SINK_STATE_CONFIGURED;
        printf(
            "[swtbt_stack_a2dp_sink] SBC configured %u Hz %u ch block=%u subband=%u bitpool=%u\n",
            sink.sample_rate, sink.source_channels, sink.num_blocks, sink.num_subbands,
            sink.bitpool);
        /* Reconfigured mid-session: the decoder and PWMA stream must follow
         * the new sample rate, so drop the open stream here. */
        sink_decoder_reset();
        if (sink_audio_close() != IM_OK) {
            printf("[swtbt_stack_a2dp_sink] profile retained after audio close failure\n");
        }
        break;

    case A2DP_SUBEVENT_STREAM_ESTABLISHED:
        if (size < 14U ||
            a2dp_subevent_stream_established_get_local_seid(packet) != sink.local_seid) {
            break;
        }
        printf("[swtbt_stack_a2dp_sink] stream open state=0x%02x\n",
               a2dp_subevent_stream_established_get_status(packet));
        break;

    case A2DP_SUBEVENT_STREAM_STARTED:
        if (packet[5] != sink.local_seid) {
            break;
        }
        sink.streaming = 1U;
        sink.state = SINK_STATE_STREAMING;
        sink.media_entry_logged = 0U;
        sink.media_drop_logged = 0U;
        sink.decode_error_logged = 0U;
        sink.peak_window = 0U;
        printf("[swtbt_stack_a2dp_sink] waiting for phone media packets\n");
        if (sink.configured) {
            if (sink_audio_open() != IM_OK) {
                sink.errors++;
            }
        }
        printf("[swtbt_stack_a2dp_sink] stream started; phone PCM -> PWMA\n");
        break;

    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        if (packet[5] != sink.local_seid) {
            break;
        }
        sink.streaming = 0U;
        sink.state = SINK_STATE_CONFIGURED;
        if (sink_audio_stop() != IM_OK) {
            printf("[swtbt_stack_a2dp_sink] profile retained after audio stop failure\n");
        }
        printf("[swtbt_stack_a2dp_sink] stream suspended\n");
        break;

    case A2DP_SUBEVENT_STREAM_STOPPED:
    case A2DP_SUBEVENT_STREAM_RELEASED:
        if (packet[5] != sink.local_seid) {
            break;
        }
        sink.streaming = 0U;
        sink.state = SINK_STATE_CONNECTED;
        if (sink_audio_stop() != IM_OK) {
            printf("[swtbt_stack_a2dp_sink] profile retained after audio stop failure\n");
        }
        printf("[swtbt_stack_a2dp_sink] stream stopped/released\n");
        break;

    default:
        (void)size;
        break;
    }
}

uint8_t swtbt_stack_a2dp_sink_connect_on_host(const bd_addr_t address)
{
    hci_connection_t *connection;
    uint16_t cid = 0U;
    uint8_t status;

    if (!sink.initialized || !address_valid(address)) {
        return ERROR_CODE_INVALID_HCI_COMMAND_PARAMETERS;
    }
    connection =
        hci_connection_for_bd_addr_and_type(address, BD_ADDR_TYPE_ACL);
    if (connection == NULL || gap_security_level(connection->con_handle) < LEVEL_2) {
        printf("[swtbt_stack_a2dp_sink] connect rejected: no secure ACL peer=%s\n",
               bd_addr_to_str(address));
        return ERROR_CODE_COMMAND_DISALLOWED;
    }
    if (sink.cid != 0U) {
        if (bd_addr_cmp(sink.peer, address) == 0) {
            return ERROR_CODE_SUCCESS;
        }
        printf("[swtbt_stack_a2dp_sink] connect rejected: cid=0x%04x busy\n",
               (unsigned int)sink.cid);
        return ERROR_CODE_COMMAND_DISALLOWED;
    }

    /*
     * A2DP may be initiated by either side after discovery. Some phones
     * complete ACL/SSP but do not open the AVDTP signaling PSM (0x0019)
     * unless the audio sink initiates it. Do that explicitly here; the
     * callback above still accepts a phone-initiated channel unchanged.
     */
    status = avdtp_connect(address, AVDTP_SINK, &cid);
    if (status == ERROR_CODE_SUCCESS) {
        avdtp_connection_t *avdtp_connection =
            avdtp_get_connection_for_avdtp_cid(cid);

        if (avdtp_connection == NULL) {
            printf("[swtbt_stack_a2dp_sink] signaling request lost cid=0x%04x\n",
                   (unsigned int)cid);
            return ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER;
        }
        /*
         * This mirrors the public BTstack Sink API. It tells the shared A2DP
         * configuration state machine that this Sink initiated signaling, so
         * after CONNECTION_ESTABLISHED it performs Discover SEP, reads the
         * phone's capabilities, selects a codec configuration and opens the
         * stream. Without this latch, the connection stays at "signaling
         * connected" and the phone removes it as an unusable media output.
         */
        avdtp_connection->a2dp_sink_config_process.outgoing_active = true;
        sink.handle = connection->con_handle;
        bd_addr_copy(sink.peer, address);
        printf("[swtbt_stack_a2dp_sink] requesting signaling peer=%s cid=0x%04x\n",
               bd_addr_to_str(address), (unsigned int)cid);
    } else {
        sink.errors++;
        printf("[swtbt_stack_a2dp_sink] signaling request failed status=0x%02x\n",
               status);
    }
    return status;
}

error_code_t swtbt_stack_a2dp_sink_init(const char *display_name)
{
    avdtp_stream_endpoint_t *sep;
    uint8_t status;

    if (sink.initialized) {
        return IM_OK;
    }

    memset(&sink, 0, sizeof(sink));
    sink.handle = HCI_CON_HANDLE_INVALID;
    sink.state = SINK_STATE_IDLE;
    /* Report unity on first connect; the phone replaces it with its own
     * absolute volume as soon as AVRCP is up. */
    sink.volume_0_127 = 127U;

    a2dp_init();
    avdtp_init();
    s_sink_stopping = false;

    /* The SDK enables HCI CMD/EVT/ACL dumps and INFO/DEBUG protocol logs by
     * default; together they flood the console. Keep only errors. */
    hci_dump_enable_packet_log(false);
    hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_DEBUG, 0);
    hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_INFO, 0);

    /* Default local configuration when the peer omits an explicit choice. */
    s_sink_sbc_configuration[0] =
        (uint8_t)((AVDTP_SBC_44100 << 4) | AVDTP_SBC_JOINT_STEREO);
    s_sink_sbc_configuration[1] =
        (uint8_t)((AVDTP_SBC_BLOCK_LENGTH_16 << 4) | (AVDTP_SBC_SUBBANDS_8 << 2) |
                  AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS);
    s_sink_sbc_configuration[2] = 2U;
    s_sink_sbc_configuration[3] = 53U;

    sep = avdtp_create_stream_endpoint(AVDTP_SINK, AVDTP_AUDIO);
    if (sep == NULL) {
        printf("[swtbt_stack_a2dp_sink] stream endpoint allocation failed\n");
        return IM_ERR_NO_MEMORY;
    }
    s_sink_sep = sep;
    /* The library's monotonically assigned ID reaches reserved SEID 0x3f.
     * There is exactly one live SEP, so safely reuse valid local SEID 1. */
    sep->sep.seid = 1U;
    avdtp_register_media_transport_category(sep);
    avdtp_register_media_codec_category(sep, AVDTP_AUDIO, AVDTP_CODEC_SBC, s_sink_sbc_capabilities,
                                        sizeof(s_sink_sbc_capabilities));
    sep->media_codec_configuration_info = s_sink_sbc_configuration;
    sep->media_codec_configuration_len = sizeof(s_sink_sbc_configuration);
    /* Do NOT call avdtp_finalize_stream_endpoint() here: despite its name it
     * unregisters and frees the endpoint (it is the deinit counterpart).
     * Keeping the SEP in the AVDTP list is what makes Discover report it. */
    sink.local_seid = avdtp_stream_endpoint_seid(sep);

    avdtp_register_sink_packet_handler(sink_avdtp_handler);
    avdtp_register_media_handler(sink_media_handler);
    a2dp_register_sink_packet_handler(sink_packet_handler);

    memset(s_sink_sdp_record, 0, sizeof(s_sink_sdp_record));
    uint32_t record_handle = sdp_create_service_record_handle();
    if ((display_name == NULL) || (display_name[0] == '\0')) {
        display_name = "IMSPEED";
    }
    a2dp_create_sdp_record(s_sink_sdp_record, record_handle,
                           IM_BT_A2DP_SINK_SERVICE_CLASS_AUDIO_SINK,
                           AVDTP_SINK_FEATURE_MASK_SPEAKER, display_name,
                           display_name);
    status = sdp_register_service(s_sink_sdp_record);
    if (status != ERROR_CODE_SUCCESS) {
        printf("[swtbt_stack_a2dp_sink] SDP registration failed status=0x%02x\n", status);
        (void)swtbt_stack_a2dp_sink_deinit_on_host();
        return IM_ERR_NO_MEMORY;
    }
    s_sink_record_handle = record_handle;

    sink_decoder_reset();
    sink.initialized = 1U;
    printf("[swtbt_stack_a2dp_sink] ready: A2DP Sink SBC -> PWMA playback\n");
    return IM_OK;
}

void swtbt_stack_a2dp_sink_stop_on_host(void)
{
    s_sink_stopping = true;
    if (sink_audio_stop() != IM_OK) {
        printf("[swtbt_stack_a2dp_sink] profile retained after audio stop failure\n");
        return;
    }
    if (sink.cid != 0U) {
        (void)avdtp_disconnect(sink.cid);
    }
}

bool swtbt_stack_a2dp_sink_idle_on_host(void)
{
    return sink.cid == 0U;
}

error_code_t swtbt_stack_a2dp_sink_deinit_on_host(void)
{
    if (!swtbt_stack_a2dp_sink_idle_on_host()) {
        return IM_ERR_BUSY;
    }
    error_code_t ret =
        (sink.audio_open || sink.close_error != IM_OK) ? im_bt_audio_sink_close() : IM_OK;
    if (ret != IM_OK) {
        return ret;
    }
    avdtp_register_media_handler(NULL);
    avdtp_register_sink_packet_handler(NULL);
    a2dp_register_sink_packet_handler(NULL);
    if (s_sink_record_handle != 0U) {
        sdp_unregister_service(s_sink_record_handle);
        s_sink_record_handle = 0U;
    }
    if (s_sink_sep != NULL) {
        avdtp_finalize_stream_endpoint(s_sink_sep);
        s_sink_sep = NULL;
    }
    memset(&sink, 0, sizeof(sink));
    return IM_OK;
}

void swtbt_stack_a2dp_sink_set_volume(uint8_t volume_0_127)
{
    if (volume_0_127 > 127U) {
        volume_0_127 = 127U;
    }
    printf("[swtbt_stack_a2dp_sink] volume %u/127\n", volume_0_127);
    sink.volume_0_127 = volume_0_127;
    (void)im_bt_audio_sink_set_volume(volume_0_127);
}

void swtbt_stack_a2dp_sink_status_get(swtbt_a2dp_sink_status_t *status_out)
{
    if (status_out == NULL) {
        return;
    }
    memset(status_out, 0, sizeof(*status_out));
    status_out->state = sink.state;
    status_out->initialized = sink.initialized;
    status_out->cid = sink.cid;
    status_out->local_seid = sink.local_seid;
    status_out->peer_valid = (sink.cid != 0U);
    if (status_out->peer_valid) {
        memcpy(status_out->peer, sink.peer, sizeof(status_out->peer));
    }
    status_out->sample_rate = sink.sample_rate;
    status_out->channels = sink.source_channels;
    status_out->streaming = sink.streaming;
    status_out->volume_0_127 = sink.volume_0_127;
    status_out->packets = sink.packets;
    status_out->sbc_frames = sink.sbc_frames;
    status_out->pcm_frames = sink.pcm_frames;
    status_out->dropped_frames = sink.dropped_frames;
    status_out->xruns = sink.xruns;
    status_out->ring_full = sink.ring_full;
    status_out->errors = sink.errors;
    status_out->peak = 0U;
}

void swtbt_stack_a2dp_sink_status(void)
{
    printf("[swtbt_stack_a2dp_sink] state=%s initialized=%u cid=0x%04x seid=0x%02x "
           "peer=%s rate=%u ch=%u streaming=%u packets=%lu sbc_frames=%lu "
           "pcm_frames=%lu dropped=%lu xruns=%lu ring_full=%lu errors=%lu\n",
           sink_state_name(), sink.initialized, sink.cid, sink.local_seid,
           sink.cid ? bd_addr_to_str(sink.peer) : "none", sink.sample_rate, sink.source_channels,
           sink.streaming, (unsigned long)sink.packets, (unsigned long)sink.sbc_frames,
           (unsigned long)sink.pcm_frames, (unsigned long)sink.dropped_frames,
           (unsigned long)sink.xruns, (unsigned long)sink.ring_full, (unsigned long)sink.errors);
}
