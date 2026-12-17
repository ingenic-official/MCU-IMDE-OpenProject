#ifndef IM_MSC_DEVICE_H
#define IM_MSC_DEVICE_H

#include <stdbool.h>
#include <stdint.h>
#include <common/im_error.h>
#include <drivers/g32s10/msc/hal_msc.h>
#include <drivers/g32s10/msc/msc_pinmux.h>
#include <drivers/imsis/im_gpio.h>

typedef struct im_msc_device im_msc_device_t;
struct msc_host;
struct msc_card;
struct sdio_func;
typedef struct sdio_func im_msc_sdio_function_t;

typedef struct {
    im_msc_device_t *device;
    struct msc_host *host;
    struct msc_card *card;
    im_msc_sdio_function_t *func0;
    im_msc_sdio_function_t *func1;
    uint32_t block_size;
    int bus_number;
} im_msc_device_sdio_t;

typedef enum {
    IM_MSC_DEVICE_SD = 0,
    IM_MSC_DEVICE_EMMC,
    IM_MSC_DEVICE_SDIO,
} im_msc_device_type_t;

/* OCR ranges implemented by the G32S10 MSC power path. */
#define IM_MSC_OCR_165_195 (1UL << 7)
#define IM_MSC_OCR_29_30   (1UL << 16)
#define IM_MSC_OCR_30_31   (1UL << 17)
#define IM_MSC_OCR_32_33   (1UL << 20)
#define IM_MSC_OCR_33_34   (1UL << 21)

/**
 * Requested SD/eMMC operating mode; the protocol may fall back according to
 * card support.
 */
typedef enum {
    IM_MSC_SPEED_LEGACY = 0,
    IM_MSC_SPEED_SD_HS,
    IM_MSC_SPEED_SD_SDR12,
    IM_MSC_SPEED_SD_SDR25,
    IM_MSC_SPEED_SD_SDR50,
    IM_MSC_SPEED_SD_SDR104,
    IM_MSC_SPEED_SD_DDR50,
    IM_MSC_SPEED_EMMC_HS,
    IM_MSC_SPEED_EMMC_DDR52,
    IM_MSC_SPEED_EMMC_HS200,
    IM_MSC_SPEED_MODE_COUNT,
} im_msc_speed_mode_t;

typedef enum {
    IM_MSC_DEVICE_UNREGISTERED = 0,
    IM_MSC_DEVICE_REGISTERED,
    IM_MSC_DEVICE_STARTING,
    IM_MSC_DEVICE_READY,
    IM_MSC_DEVICE_STOPPING,
    IM_MSC_DEVICE_FAILED,
} im_msc_device_state_t;

typedef enum {
    IM_MSC_MEDIA_ABSENT = 0,
    IM_MSC_MEDIA_PROBING,
    IM_MSC_MEDIA_AVAILABLE,
    IM_MSC_MEDIA_REMOVING,
    IM_MSC_MEDIA_ERROR,
} im_msc_media_state_t;

typedef enum {
    IM_MSC_SIGNAL_VOLTAGE_3V3 = 0,
    IM_MSC_SIGNAL_VOLTAGE_1V8,
    IM_MSC_SIGNAL_VOLTAGE_1V2,
} im_msc_signal_voltage_t;

typedef struct {
    im_msc_speed_mode_t speed_mode;
    uint8_t bus_width;
    uint32_t target_frequency_hz;
    uint32_t actual_frequency_hz;
    im_msc_signal_voltage_t signal_voltage;
} im_msc_io_state_t;

typedef struct {
    uint8_t bus_width;
    im_msc_speed_mode_t speed_mode;
    hal_msc_dma_mode_t dma_mode;
    im_gpio_signal_t detect;
    im_gpio_signal_t voltage_1v8;
    im_gpio_pull_t detect_pull;
    hal_gpio_irq_trigger_t detect_trigger;
    uint32_t detect_debounce_us;
} im_msc_sd_config_t;

typedef struct {
    uint8_t bus_width;
    im_msc_speed_mode_t speed_mode;
    /* Fixed VCCQ selected by the eMMC board circuit. */
    im_msc_signal_voltage_t io_voltage;
} im_msc_emmc_config_t;

typedef struct {
    uint8_t bus_width;
    bool high_speed;
    hal_msc_dma_mode_t dma_mode;
    /** Invalid signal selects controller-native SDIO IRQ; valid selects GPIO. */
    im_gpio_signal_t irq_gpio;
    hal_gpio_irq_trigger_t irq_trigger;
} im_msc_sdio_config_t;

typedef struct {
    /** Tagged union discriminator for the protocol-specific configuration. */
    im_msc_device_type_t type;
    /** Host voltage ranges supplied during OCR negotiation. */
    uint32_t ocr_avail;
    uint32_t max_frequency_hz;
    /**
     * Optional controller bus pin description.
     *
     * NULL means the selected BSP has already configured the MSC CLK/CMD/DAT
     * pins, typically through board_pinmux.c, so the MSC middleware will not
     * claim, reconfigure, or release those bus pins.
     *
     * Non-NULL points to the CLK/CMD/DAT pins that the middleware should claim
     * and configure when the controller starts; those pins are released again
     * when the controller is stopped/deinitialized.
     */
    const msc_bus_pins_t *bus_pins;
    im_gpio_signal_t reset;
    im_gpio_signal_t power;
    union {
        im_msc_sd_config_t sd;
        im_msc_emmc_config_t emmc;
        im_msc_sdio_config_t sdio;
    } variant;
} im_msc_device_config_t;

/**
 * @brief Register one board SD/eMMC device without starting its controller.
 * @note G32S10 accepts 1-bit and 4-bit bus widths. An 8-bit configuration
 *       returns IM_ERR_UNSUPPORTED.
 */
error_code_t im_msc_device_register(
    uint32_t ctrl_id, const im_msc_device_config_t *config);
error_code_t im_msc_device_unregister(uint32_t ctrl_id);
error_code_t im_msc_device_start(uint32_t ctrl_id);
error_code_t im_msc_device_start_with_dma(
    uint32_t ctrl_id, hal_msc_dma_mode_t dma_mode);
error_code_t im_msc_device_stop(uint32_t ctrl_id);
error_code_t im_msc_device_start_all(void);
error_code_t im_msc_device_deinit_all(void);
im_msc_device_t *im_msc_device_get(uint32_t ctrl_id);
error_code_t im_msc_device_registered_config_get(
    uint32_t ctrl_id, im_msc_device_config_t *config_out);
error_code_t im_msc_device_runtime_config_get(
    uint32_t ctrl_id, im_msc_device_config_t *config_out);
/**
 * Return one borrowed SDIO function after the unified device is ready.
 * The WiFi adapter must release IRQ ownership before device stop; the function
 * pointer is invalid once stop begins.
 */
error_code_t im_msc_device_sdio_function_get(
    im_msc_device_t *device, uint8_t function_number,
    im_msc_sdio_function_t **function_out);
/**
 * @brief Initialize a borrowed SDIO client context and enumerate function 1.
 * @param sdio SDIO context; set @ref im_msc_device_sdio_t::bus_number before
 *             calling. The other members are populated by this function and
 *             do not need to be initialized by the caller.
 * @return IM_OK on success; otherwise an error code. Returns
 *         IM_ERR_INVALID_PARAM for a NULL context or invalid bus number,
 *         IM_ERR_NOT_FOUND when the controller is not registered,
 *         IM_ERR_UNSUPPORTED when the controller is not configured for SDIO,
 *         IM_ERR_NOT_READY when function 1 or its host is unavailable, or a
 *         controller/probe error returned by the start operation.
 * @note The caller must power on the SDIO device before calling this function.
 *       If the device is registered but not started, this function starts it
 *       and performs the initial SDIO probe.
 * @note This function may acquire locks, start the MSC controller, perform
 *       SDIO I/O, and wait for task completion. Call it only from task context;
 *       it is not safe to call from an ISR or other non-task context.
 * @note The context borrows the device, host, card, and function objects owned
 *       by the MSC subsystem. Do not free or modify those objects through this
 *       context.
 */
error_code_t im_msc_device_sdio_init(im_msc_device_sdio_t *sdio);
/**
 * @brief Clear a borrowed SDIO client context without stopping the MSC device.
 * @param sdio SDIO context to clear.
 * @return IM_OK on success; IM_ERR_INVALID_PARAM when @p sdio is NULL.
 * @note This function only invalidates the borrowed @c device, @c host, @c
 *       card, @c func0, and @c func1 pointers and resets @c block_size to
 *       zero. The @c bus_number member is preserved.
 * @note Any previously obtained function, card, or host pointer must not be
 *       used after this function returns. The pointed-to objects remain owned
 *       by the MSC subsystem; this function does not free them, release SDIO
 *       IRQ ownership, or stop the device.
 * @note Call it only from task context after the caller has stopped using the
 *       borrowed SDIO objects and released any associated IRQ ownership. It
 *       is not safe to call from an ISR or concurrently with SDIO operations.
 */
error_code_t im_msc_device_sdio_deinit(im_msc_device_sdio_t *sdio);
/**
 * @brief Stop, update, and restart one device for FPGA validation.
 * @note bus_width accepts 1 or 4; 8 returns IM_ERR_UNSUPPORTED on G32S10.
 * @note SD UHS and eMMC DDR52/HS200 modes require a 4-bit bus.
 */
error_code_t im_msc_device_test_reconfigure(
    uint32_t ctrl_id, im_msc_speed_mode_t speed_mode, uint32_t speed_hz,
    uint8_t bus_width,
    hal_msc_dma_mode_t dma_mode, bool *hardware_changed_out);
error_code_t im_msc_device_ctrl_id_get(
    const im_msc_device_t *device, uint32_t *ctrl_id_out);
/** Return the negotiated protocol and applied controller I/O state. */
error_code_t im_msc_device_io_state_get(
    uint32_t ctrl_id, im_msc_io_state_t *state_out);

#endif
