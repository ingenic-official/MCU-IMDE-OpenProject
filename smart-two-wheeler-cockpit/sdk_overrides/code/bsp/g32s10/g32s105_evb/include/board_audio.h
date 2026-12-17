/**
 * @file board_audio.h
 * @brief G32S105 EVB board audio resource registration.
 *
 * Fixed device table order:
 *   - "pwma-playback": PWMA playback (no codec / DAI)
 *   - "icodec-playback": AIC TX, the TFIFO LOOP reference (no codec)
 *   - "icodec-capture": AIC RX + internal codec capture
 *   - "aic-loop": AIC TFIFO LOOP readback, borrows "icodec-playback"
 *
 * In this AIC configuration the TX owns the shared 4-wire clock
 * (playback clock master) and the internal ICOD capture follows it
 * (capture clock slave). ICOD is capture-only: its DAC is never configured,
 * so the AIC TX cannot take its clock from the internal codec.
 */
#ifndef BOARD_G32S105_EVB_AUDIO_H
#define BOARD_G32S105_EVB_AUDIO_H

#include "im_audio_device.h"
#include "im_error.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the board PWMA playback and internal codec capture resources.
 * @return IM_OK on success; otherwise the first registration error.
 * @note Idempotent. Called automatically by audio_init().
 * @note PA19 drives the CS8302M enable input while PWMA playback runs.
 *       Capture uses the SoC MICBIAS pin and does not require the amplifier.
 *       Call after board_pinmux_init(); this layer owns no 5V boost signal.
 * @note Call from task context. The call is not safe for concurrent use.
 */
error_code_t board_audio_register(void);

/**
 * @brief Get the static board audio device table.
 * @return Pointer to the board-owned table; never NULL once the board support
 *         code is linked.
 * @note The table and its entries are static; callers must not modify them.
 */
const board_audio_config_t *board_audio_config_get(void);

/** @brief Copy PWMA clock/threshold programming state for diagnostics. */
error_code_t board_audio_pwma_diag_get(uint32_t *module_clock_hz,
                                       uint32_t *slope_clock_hz,
                                       uint32_t *prescaler,
                                       uint32_t *period_threshold);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_G32S105_EVB_AUDIO_H */
