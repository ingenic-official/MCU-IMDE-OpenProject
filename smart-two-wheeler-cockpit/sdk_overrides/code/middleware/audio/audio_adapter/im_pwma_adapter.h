/**
 * @file im_pwma_adapter.h
 * @brief G32S10 PWMA implementation of the common audio controller adapter.
 *
 * The public interface is expressed in audio-domain types only. The PWMA HAL
 * handle and its register-level enumerations stay private to the adapter
 * implementation, so boards do not include or depend on hal_pwma.h.
 */
#ifndef IM_PWMA_ADAPTER_H
#define IM_PWMA_ADAPTER_H

#include "im_types.h"
#include "im_audio_controller_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief PWMA controller instance selector. */
typedef enum {
    IM_PWMA_INSTANCE_0 = 0U,
} im_pwma_instance_t;

/** @brief PWM output level. */
typedef enum {
    IM_PWMA_LEVEL_LOW = 0U,
    IM_PWMA_LEVEL_HIGH,
} im_pwma_level_t;

/** @brief PCM input signedness. */
typedef enum {
    IM_PWMA_DATA_UNSIGNED = 0U,
    IM_PWMA_DATA_SIGNED,
} im_pwma_data_type_t;

/** @brief DMA transfer byte order. */
typedef enum {
    IM_PWMA_ENDIAN_LITTLE = 0U,
    IM_PWMA_ENDIAN_BIG,
} im_pwma_endian_t;

/** @brief Adapter lifecycle state. */
typedef enum {
    IM_PWMA_STATE_RESET = 0U,
    IM_PWMA_STATE_READY,
    IM_PWMA_STATE_ACTIVE,
} im_pwma_state_t;

/** @brief Externally visible PWMA board policy values. */
typedef enum {
    IM_PWMA_PARAM_PRESCAL = 0U,
    IM_PWMA_PARAM_PERIOD_THRESHOLD,
    IM_PWMA_PARAM_DATA_TYPE,
    IM_PWMA_PARAM_ENDIAN,
    IM_PWMA_PARAM_INIT_LEVEL,
    IM_PWMA_PARAM_IDLE_LEVEL,
    IM_PWMA_PARAM_VOLUME_GAIN,
    IM_PWMA_PARAM_VOLUME_DOWN,
} im_pwma_param_t;

/**
 * @brief Control an external amplifier or speaker-enable GPIO.
 * @param user_data Board-specific callback context.
 * @param enabled true to enable the external amplifier, false to disable it.
 * @return IM_OK on success, otherwise an error code.
 */
typedef error_code_t (*im_pwma_speaker_enable_set_t)(void *user_data,
                                                     bool enabled);

/**
 * @brief Persistent PWMA hardware and PCM-storage policy configuration.
 *
 * These fields describe properties that cannot be derived from
 * im_audio_stream_format_t, including PCM signedness and byte order, PWMA
 * timing, output levels, initial volume policy, and optional external speaker
 * control. Per-stream sample rate and precision are derived by
 * configure_stream(). The adapter always uses PWMA DMA mode and keeps
 * PWMA-local interrupts masked; period completion and transfer errors are
 * reported by the DMA transport.
 */
typedef struct {
    /** PCM data signedness selected by the board/PCM source. */
    im_pwma_data_type_t data_type;
    /** PCM data endian selected by the board/PCM source. */
    im_pwma_endian_t endian;
    /** Initial PWM output level. */
    im_pwma_level_t init_level;
    /** Idle output level used while DMA mode has no data. */
    im_pwma_level_t idle_level;
    /** Raw AUDIO_CON.PRESCALE value, 0 through 0xFF. */
    uint32_t prescaler;
    /** Initial raw AUDIO_TH value used by HAL initialization. The adapter
     *  re-derives the final value from the PWMA module clock. */
    uint32_t period_threshold;
    /**
     * PWMA module clock in Hz, before the AUDIO_CON.PRESCALE divider. Used as
     * the rate to program; AUDIO_TH is derived from the rate the PWMA layer
     * reports as in effect. The adapter requires a known module clock and
     * returns IM_ERR_NOT_READY when the effective rate is unavailable.
     */
    uint32_t module_clock_hz;
    /** Raw AUDIO_VOL.GAIN value, 0 through 0xFF. */
    uint32_t volume_gain;
    /** true to select volume-down direction. */
    bool volume_down;
    /** Optional external amplifier/speaker-enable callback. */
    im_pwma_speaker_enable_set_t speaker_enable_set;
    /** Context passed to speaker_enable_set. */
    void *speaker_user_data;
} im_pwma_adapter_config_t;

/** @brief Caller-owned PWMA controller adapter instance. */
typedef struct {
    /** Common controller object exposed to the middleware. */
    im_audio_controller_t controller;
    /** Private HAL handle owned by the adapter. */
    void *hal;
    /** Persistent hardware and PCM-storage policy configuration. */
    im_pwma_adapter_config_t *config;
    /** AUDIO_TH value currently programmed into the hardware. */
    uint32_t period_threshold_applied;
} im_pwma_adapter_t;

/**
 * @brief Register a caller-owned controller adapter on one PWMA instance.
 * @param adapter Adapter object to initialize.
 * @param instance PWMA instance selector.
 * @param config Persistent hardware and PCM-storage policy configuration.
 * @return IM_OK on success; IM_ERR_INVALID_PARAM for a bad argument or an
 *         unsupported instance.
 * @note The adapter creates and owns the PWMA HAL handle. The caller must keep
 *       @p config valid while the adapter is in use.
 */
error_code_t im_pwma_adapter_register(im_pwma_adapter_t *adapter,
                                      im_pwma_instance_t instance,
                                      im_pwma_adapter_config_t *config);

/**
 * @brief Read the current PWMA adapter lifecycle state.
 * @param adapter Registered adapter.
 * @param state_out Receives the state.
 * @return IM_OK on success, otherwise an error code.
 */
error_code_t im_pwma_adapter_state_get(const im_pwma_adapter_t *adapter,
                                       im_pwma_state_t *state_out);

/**
 * @brief Change one PWMA board policy value.
 * @param adapter Registered adapter.
 * @param param Parameter selector.
 * @param value Raw value; the accepted range depends on @p param.
 * @return IM_OK on success; IM_ERR_BUSY when the PWMA path is initialized;
 *         IM_ERR_INVALID_PARAM for an unknown selector or out-of-range value.
 */
error_code_t im_pwma_adapter_param_set(im_pwma_adapter_t *adapter,
                                       im_pwma_param_t param,
                                       uint32_t value);

/**
 * @brief Read back one PWMA board policy value.
 * @param adapter Registered adapter.
 * @param param Parameter selector.
 * @param value_out Receives the current raw value; must not be NULL.
 * @return IM_OK on success, otherwise an error code.
 */
error_code_t im_pwma_adapter_param_get(const im_pwma_adapter_t *adapter,
                                       im_pwma_param_t param,
                                       uint32_t *value_out);

/** @brief Read the effective clock and programmed carrier threshold. */
error_code_t im_pwma_adapter_diag_get(const im_pwma_adapter_t *adapter,
                                      uint32_t *module_clock_hz_out,
                                      uint32_t *prescaler_out,
                                      uint32_t *period_threshold_out);

#ifdef __cplusplus
}
#endif

#endif /* IM_PWMA_ADAPTER_H */
