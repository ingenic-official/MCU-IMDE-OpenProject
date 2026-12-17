/**
 * @file board_audio.c
 * @brief G32S105 EVB static PWMA playback, internal ADC codec and DMA
 *        assembly.
 *
 * The EVB has no external audio codec. Playback is PWMA on PC15, low-pass
 * filtered before the CS8302M class-D amplifier gated by PA19. Capture uses
 * the SoC internal ADC with the differential MICP/MICN microphone input.
 */
#include "board_audio.h"

#include "board_pins.h"
#include "codec_icodec.h"
#include "im_aic_adapter.h"
#include "im_audio_dma_transport.h"
#include "im_audio_transport.h"
#include "im_audio_pdma_backend.h"
#include "im_gpio.h"
#include "im_pwma_adapter.h"
#include "im_utils.h"

#define BOARD_AUDIO_AIC_RESET_TIMEOUT_US 100000U
#define BOARD_AUDIO_FIFO_THRESHOLD 32U
#define BOARD_AUDIO_LOOP_FIFO_THRESHOLD 16U
#define BOARD_AUDIO_PWMA_MAX_CLOCK_HZ 200000000U

static const im_aic_adapter_config_t s_aic_config = {
    .connection = {
        .wire_mode = IM_AIC_WIRE_MODE_4,
        /* ICOD is capture-only; AIC TX owns the shared clock and LOOP
         * reference. Playback audio is routed through PWMA. */
        .playback_codec = IM_AIC_CODEC_EXTERNAL,
        .capture_codec = IM_AIC_CODEC_INTERNAL,
        .playback_clock_role = IM_AIC_CLOCK_MASTER,
        .capture_clock_role = IM_AIC_CLOCK_SLAVE,
    },
    .reset_timeout_us = BOARD_AUDIO_AIC_RESET_TIMEOUT_US,
    .sample_signedness = IM_AIC_SAMPLE_SIGNED,
    .playback_underrun_output = IM_AIC_UNDERRUN_OUTPUT_ZERO,
    .mono_capture_channel = IM_AIC_CAPTURE_LEFT,
    .capture_endian = IM_AIC_ENDIAN_LITTLE,
    /* AIC TX frames are stereo: duplicate each mono sample into L and R so
     * the LOOP reference read from the left slot matches the source PCM. */
    .playback_mono_to_stereo = true,
};
static const im_audio_dai_bus_config_t s_icodec_dai_bus = {
    .format = IM_AUDIO_DAI_FORMAT_I2S,
    .bit_clock_role = IM_AUDIO_DAI_CLOCK_CODEC_MASTER,
    .frame_clock_role = IM_AUDIO_DAI_CLOCK_CODEC_MASTER,
    .bit_clock_polarity = IM_AUDIO_DAI_CLOCK_POLARITY_NORMAL,
    .frame_clock_polarity = IM_AUDIO_DAI_CLOCK_POLARITY_NORMAL,
    .channel_order = IM_AUDIO_DAI_CHANNEL_ORDER_LEFT_FIRST,
    .codec_clock_from_soc = true,
};
/* AIC TX is the clock master for the shared 4-wire bus, so from the DAI bus
 * point of view the codec side is the clock slave. */
static const im_audio_dai_bus_config_t s_icodec_loop_dai_bus = {
    .format = IM_AUDIO_DAI_FORMAT_I2S,
    .bit_clock_role = IM_AUDIO_DAI_CLOCK_CODEC_SLAVE,
    .frame_clock_role = IM_AUDIO_DAI_CLOCK_CODEC_SLAVE,
    .bit_clock_polarity = IM_AUDIO_DAI_CLOCK_POLARITY_NORMAL,
    .frame_clock_polarity = IM_AUDIO_DAI_CLOCK_POLARITY_NORMAL,
    .channel_order = IM_AUDIO_DAI_CHANNEL_ORDER_LEFT_FIRST,
    .codec_clock_from_soc = true,
};
static const codec_icodec_config_t s_icodec_config = {
    .power = {
        .operating_vref_select = 2U,
        .micbias_enabled = true,
    },
    .input = {
        .input = IM_ICODEC_ADC_INPUT_MIC_DIFFERENTIAL,
        .mic_gain = IM_ICODEC_MIC_GAIN_20_DB,
        /* CAGR1.GAIN_MICBIAS, 0 through 7. */
        .micbias_level = 7U,
        .adc_bias_trim = 7U,
        .pga_gain = 25U, /* +19.5 dB: -18 + 25 * 1.5, the g32s10x SDK default. */
    },
    .digital = {
        .hpf_mode = IM_ICODEC_HPF_50_HZ_AT_16_KHZ,
        .output_polarity = IM_ICODEC_POLARITY_NORMAL,
    },
    .adc_clock_polarity = IM_ICODEC_POLARITY_NORMAL,
    .digital_gain = 195U, /* 0 dB. */
};
static im_gpio_signal_t s_speaker_enable = BOARD_AUDIO_POWER_EN;

/**
 * @brief Gate the CS8302M amplifier while PWMA playback runs.
 * @param user_data Board-owned amplifier enable signal.
 * @param enabled true enables the amplifier; false disables it.
 * @return IM_OK on success; otherwise the GPIO error.
 */
static error_code_t board_audio_speaker_enable_set(void *user_data, bool enabled)
{
    const im_gpio_signal_t *speaker_enable = user_data;

    return enabled ? im_gpio_signal_enable(speaker_enable)
                   : im_gpio_signal_disable(speaker_enable);
}

static im_pwma_adapter_config_t s_pwma_config = {
    .data_type = IM_PWMA_DATA_SIGNED,
    .endian = IM_PWMA_ENDIAN_LITTLE,
    .init_level = IM_PWMA_LEVEL_LOW,
    .idle_level = IM_PWMA_LEVEL_LOW,
    .prescaler = 0U,
    /* HAL initialization placeholder; replaced from the actual PWMA clock. */
    .period_threshold = 2U,
    .module_clock_hz = BOARD_AUDIO_PWMA_MAX_CLOCK_HZ,
    .volume_gain = 0U,
    .volume_down = false,
    .speaker_enable_set = board_audio_speaker_enable_set,
    .speaker_user_data = &s_speaker_enable,
};

static im_aic_adapter_t s_aic_adapter;
static codec_icodec_device_t s_icodec;
static im_pwma_adapter_t s_pwma_adapter;
static im_audio_dma_transport_t s_pwma_play_transport;
static im_audio_dma_transport_t s_aic_play_transport;
static im_audio_dma_transport_t s_capture_transport;
static im_audio_dma_transport_t s_aic_loop_transport;
static im_audio_pdma_backend_t s_pwma_play_backend;
static im_audio_pdma_backend_t s_play_backend;
static im_audio_pdma_backend_t s_capture_backend;
static im_audio_pdma_backend_t s_aic_loop_backend;
static im_audio_stream_transport_t s_pwma_play_transport_desc;
static im_audio_stream_transport_t s_aic_play_transport_desc;
static im_audio_stream_transport_t s_capture_transport_desc;
static im_audio_stream_transport_t s_aic_loop_transport_desc;

static audio_device_t s_board_audio_devices[] = {
    {
        .name = "pwma-playback",
        .controller = &s_pwma_adapter.controller,
        .codec = NULL,
        .direction = AUDIO_DIRECTION_PLAYBACK,
        .dai_bus = NULL,
        .transport = &s_pwma_play_transport_desc,
        .clock_domain_id = AUDIO_CLOCK_DOMAIN_LOCAL_MTIME,
    },
    {
        .name = "icodec-playback",
        .controller = &s_aic_adapter.controller,
        .codec = NULL,
        .direction = AUDIO_DIRECTION_PLAYBACK,
        .dai_bus = &s_icodec_loop_dai_bus,
        .transport = &s_aic_play_transport_desc,
        .clock_domain_id = AUDIO_CLOCK_DOMAIN_LOCAL_MTIME,
    },
    {
        .name = "icodec-capture",
        .controller = &s_aic_adapter.controller,
        .codec = &s_icodec.device,
        .direction = AUDIO_DIRECTION_CAPTURE,
        .dai_bus = &s_icodec_dai_bus,
        .transport = &s_capture_transport_desc,
        .clock_domain_id = AUDIO_CLOCK_DOMAIN_LOCAL_MTIME,
    },
    {
        .name = "aic-loop",
        .controller = &s_aic_adapter.controller,
        .codec = NULL,
        .direction = AUDIO_DIRECTION_LOOP,
        .dai_bus = NULL,
        .transport = &s_aic_loop_transport_desc,
        .clock_domain_id = AUDIO_CLOCK_DOMAIN_LOCAL_MTIME,
    },
};
static const board_audio_config_t s_board_audio_config = {
    .devices = s_board_audio_devices,
    .device_count = (uint32_t)IM_ARRAY_SIZE(s_board_audio_devices),
};

const board_audio_config_t *board_audio_config_get(void)
{
    return &s_board_audio_config;
}

error_code_t board_audio_pwma_diag_get(uint32_t *module_clock_hz,
                                       uint32_t *slope_clock_hz,
                                       uint32_t *prescaler,
                                       uint32_t *period_threshold)
{
    uint32_t applied_hz = 0U;
    error_code_t ret;

    if ((module_clock_hz == NULL) || (slope_clock_hz == NULL) ||
        (prescaler == NULL) || (period_threshold == NULL)) {
        return IM_ERR_INVALID_PARAM;
    }
    ret = im_pwma_adapter_diag_get(&s_pwma_adapter, &applied_hz,
                                   prescaler, period_threshold);
    if (ret != IM_OK) {
        return ret;
    }
    *module_clock_hz = applied_hz;
    *slope_clock_hz = applied_hz / (*prescaler + 1U);
    return IM_OK;
}

/* ALREADY means the object from a previous attempt is still registered; the
 * caller retries the whole sequence, so it is equivalent to success here. */
static bool board_audio_register_ok(error_code_t ret)
{
    return (ret == IM_OK) || (ret == IM_ERR_ALREADY_REGISTERED) ||
           (ret == IM_ERR_ALREADY_EXISTS);
}

static error_code_t board_audio_transport_register(im_audio_dma_transport_t *transport,
                                                   im_audio_pdma_backend_t *backend,
                                                   im_audio_stream_transport_t *transport_desc,
                                                   im_audio_controller_t *controller,
                                                   im_audio_stream_t stream,
                                                   uint32_t fifo_threshold)
{
    error_code_t ret;

    ret = im_audio_pdma_backend_init(backend);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    ret = im_audio_dma_transport_register(transport,
                                          controller,
                                          stream,
                                          fifo_threshold,
                                          &im_audio_pdma_backend_ops,
                                          backend);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }

    transport_desc->ops = &im_audio_dma_transport_provider_ops;
    transport_desc->context = transport;
    transport_desc->transfer_mode = IM_AUDIO_TRANSFER_DMA;
    return IM_OK;
}

error_code_t board_audio_register(void)
{
    static bool s_registered;
    error_code_t ret;

    if (s_registered) {
        return IM_OK;
    }

    ret = im_aic_adapter_register(&s_aic_adapter,
                                  IM_AIC_INSTANCE_0,
                                  &s_aic_config);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    {
        const codec_icodec_reset_ops_t reset_ops = {
            .reset_assert = im_aic_adapter_icodec_reset_assert,
            .reset_deassert = im_aic_adapter_icodec_reset_deassert,
            .reset_context = &s_aic_adapter,
        };
        ret = codec_icodec_device_register(&s_icodec,
                                           &reset_ops,
                                           &s_icodec_config);
    }
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    ret = im_pwma_adapter_register(&s_pwma_adapter,
                                   IM_PWMA_INSTANCE_0,
                                   &s_pwma_config);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    ret = board_audio_transport_register(&s_pwma_play_transport,
                                         &s_pwma_play_backend,
                                         &s_pwma_play_transport_desc,
                                         &s_pwma_adapter.controller,
                                         IM_AUDIO_STREAM_PLAYBACK,
                                         0U);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    ret = board_audio_transport_register(&s_aic_play_transport,
                                         &s_play_backend,
                                         &s_aic_play_transport_desc,
                                         &s_aic_adapter.controller,
                                         IM_AUDIO_STREAM_PLAYBACK,
                                         BOARD_AUDIO_FIFO_THRESHOLD);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    ret = board_audio_transport_register(&s_capture_transport,
                                         &s_capture_backend,
                                         &s_capture_transport_desc,
                                         &s_aic_adapter.controller,
                                         IM_AUDIO_STREAM_CAPTURE,
                                         BOARD_AUDIO_FIFO_THRESHOLD);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }
    ret = board_audio_transport_register(&s_aic_loop_transport,
                                         &s_aic_loop_backend,
                                         &s_aic_loop_transport_desc,
                                         &s_aic_adapter.controller,
                                         IM_AUDIO_STREAM_LOOP,
                                         BOARD_AUDIO_LOOP_FIFO_THRESHOLD);
    if (!board_audio_register_ok(ret)) {
        return ret;
    }

    s_registered = true;
    return IM_OK;
}
