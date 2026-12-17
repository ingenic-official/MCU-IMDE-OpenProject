/*
 * SBC decoder wrapper for the A2DP Sink demo.
 */

#include <string.h>

#include "swtbt_stack_sbc_decode.h"

int swtbt_sbc_decoder_init(swtbt_sbc_decoder_t *decoder,
                           swtbt_sbc_pcm_cb_t callback,
                           void *context)
{
    if ((decoder == NULL) || (callback == NULL)) {
        return -1;
    }

    memset(decoder, 0, sizeof(*decoder));
    decoder->callback = callback;
    decoder->callback_context = context;

    /* 2 channels, interleaved output, plain SBC (no mSBC/enhanced sync). */
    if (OI_CODEC_SBC_DecoderReset(&decoder->context,
                                  decoder->decoder_data,
                                  sizeof(decoder->decoder_data),
                                  SWTBT_SBC_MAX_CHANNELS,
                                  SWTBT_SBC_MAX_CHANNELS,
                                  FALSE) != OI_OK) {
        return -1;
    }

    decoder->ready = 1;
    return 0;
}

int swtbt_sbc_decoder_decode(swtbt_sbc_decoder_t *decoder,
                             const uint8_t *data,
                             size_t data_len)
{
    const OI_BYTE *frame_data;
    OI_UINT32 remaining;
    uint32_t delivered = 0U;

    if ((decoder == NULL) || !decoder->ready || (data == NULL) ||
        (data_len == 0U)) {
        return -1;
    }

    frame_data = (const OI_BYTE *)data;
    remaining = (OI_UINT32)data_len;

    while (remaining > 0U) {
        OI_UINT32 pcm_bytes = (OI_UINT32)sizeof(decoder->pcm);
        uint32_t samples;
        uint32_t output_channels;
        OI_STATUS status;

        status = OI_CODEC_SBC_DecodeFrame(&decoder->context,
                                          &frame_data,
                                          &remaining,
                                          decoder->pcm,
                                          &pcm_bytes);
        if (status != OI_OK) {
            return -1;
        }

        if ((pcm_bytes == 0U) ||
            (pcm_bytes % ((uint32_t)sizeof(decoder->pcm[0]) *
                          decoder->context.common.pcmStride) != 0U)) {
            return -1;
        }
        samples = pcm_bytes /
                  ((uint32_t)sizeof(decoder->pcm[0]) *
                   decoder->context.common.pcmStride);
        if (samples > SWTBT_SBC_MAX_SAMPLES) {
            samples = SWTBT_SBC_MAX_SAMPLES;
        }
        output_channels =
            (uint8_t)decoder->context.common.frameInfo.nrof_channels;
        if ((output_channels == 1U) &&
            (decoder->context.common.pcmStride == 2U)) {
            uint32_t i;

            /*
             * The OI decoder synthesises mono into a stride-2 buffer and
             * duplicates it into the second slot. Compact it before delivery:
             * treating that interleaved duplicate as mono previously sent
             * every other input sample and halved the source duration.
             */
            for (i = 0U; i < samples; ++i) {
                decoder->pcm[i] = decoder->pcm[2U * i];
            }
        }

        decoder->callback(decoder->pcm,
                          samples,
                          (uint8_t)output_channels,
                          (uint32_t)decoder->context.common.frameInfo.frequency,
                          decoder->callback_context);
        delivered += samples;
    }

    return (int)delivered;
}
