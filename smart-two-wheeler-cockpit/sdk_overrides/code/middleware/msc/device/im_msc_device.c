#include "im_msc_device_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <lib/im_list.h>
#include "im_check.h"
#include "im_log.h"
#include "msc_ctrl.h"
#include "msc_card_config.h"
#include "msc-sdio.h"
#include "msc-sdio-cis.h"
#include "msc-sdio-io.h"
#include "msc-sdio-irq.h"
#include <drivers/g32s10/gpio/hal_gpio.h>
#include <drivers/g32s10/msc/hal_msc.h>

static error_code_t im_msc_device_card_present(
    struct msc_attachment *attachment, bool *present_out);
static void im_msc_device_board_deinit(struct msc_attachment *attachment);
static error_code_t im_msc_device_start_common(
    uint32_t ctrl_id, bool dma_mode_override, hal_msc_dma_mode_t dma_mode);

static bool im_msc_signal_valid(const im_gpio_signal_t *signal)
{
    return signal != NULL && signal->port != IM_GPIO_PORT_INVALID &&
        signal->pin_index < IM_GPIO_PIN_COUNT;
}

static gpio_regs_t *im_msc_signal_port(const im_gpio_signal_t *signal)
{
    if (signal == NULL)
        return NULL;
    switch (signal->port) {
    case IM_GPIO_PORT_A: return GPIOA;
    case IM_GPIO_PORT_B: return GPIOB;
    case IM_GPIO_PORT_C: return GPIOC;
    case IM_GPIO_PORT_D: return GPIOD;
    case IM_GPIO_PORT_E: return GPIOE;
    default: return NULL;
    }
}

static uint32_t im_msc_signal_pin_mask(const im_gpio_signal_t *signal)
{
    return im_msc_signal_valid(signal) ?
        ((uint32_t)1U << signal->pin_index) : 0U;
}

static bool im_msc_device_is_card(const im_msc_device_t *device)
{
    return device->runtime_config.type == IM_MSC_DEVICE_SD ||
        device->runtime_config.type == IM_MSC_DEVICE_EMMC;
}

static uint8_t im_msc_config_bus_width(const im_msc_device_config_t *config)
{
    return config->type == IM_MSC_DEVICE_SD ? config->variant.sd.bus_width :
        config->variant.emmc.bus_width;
}

static im_msc_speed_mode_t im_msc_config_speed_mode(
    const im_msc_device_config_t *config)
{
    return config->type == IM_MSC_DEVICE_SD ? config->variant.sd.speed_mode :
        config->variant.emmc.speed_mode;
}

static bool im_msc_sd_speed_requires_1v8(im_msc_speed_mode_t speed_mode)
{
    return speed_mode == IM_MSC_SPEED_SD_SDR12 ||
        speed_mode == IM_MSC_SPEED_SD_SDR25 ||
        speed_mode == IM_MSC_SPEED_SD_SDR50 ||
        speed_mode == IM_MSC_SPEED_SD_SDR104 ||
        speed_mode == IM_MSC_SPEED_SD_DDR50;
}

static error_code_t im_msc_device_try_live_sd_uhs_reconfigure(
    im_msc_device_t *device, const im_msc_device_config_t *config,
    hal_msc_dma_mode_t dma_mode)
{
    im_msc_io_state_t state;
    error_code_t status;

    if (device == NULL || config == NULL)
        return IM_ERR_INVALID_PARAM;
    if (config->type != IM_MSC_DEVICE_SD ||
        !im_msc_sd_speed_requires_1v8(im_msc_config_speed_mode(config)) ||
        im_msc_config_bus_width(config) != 4U)
        return IM_ERR_UNSUPPORTED;

    os_mutex_lock(&device->io_lock);
    if (device->state != IM_MSC_DEVICE_READY ||
        device->media_state != IM_MSC_MEDIA_AVAILABLE ||
        device->card == NULL) {
        status = IM_ERR_UNSUPPORTED;
        goto out;
    }
    status = msc_card_io_state_get(device->card, &state);
    if (status != IM_OK)
        goto out;
    if (state.signal_voltage != IM_MSC_SIGNAL_VOLTAGE_1V8 ||
        !im_msc_sd_speed_requires_1v8(state.speed_mode) ||
        state.bus_width != 4U) {
        status = IM_ERR_UNSUPPORTED;
        goto out;
    }
    status = msc_card_switch_sd_uhs(
        device->card, im_msc_config_speed_mode(config),
        config->max_frequency_hz, im_msc_config_bus_width(config));
    if (status != IM_OK)
        goto out;
    status = hal_msc_dma_mode_set(msc_ctrl_get_drv(device->ctrl_id), dma_mode);
out:
    os_mutex_unlock(&device->io_lock);
    if (status == IM_OK) {
        uint32_t capacity;
        uint32_t capacity2;

        os_mutex_lock(&device->lock);
        device->runtime_config.max_frequency_hz = config->max_frequency_hz;
        device->runtime_config.variant.sd.bus_width =
            im_msc_config_bus_width(config);
        device->runtime_config.variant.sd.speed_mode =
            im_msc_config_speed_mode(config);
        if (im_msc_host_capabilities_build(
                &device->runtime_config, &capacity, &capacity2)) {
            device->attachment.capacity = capacity;
            device->attachment.capacity2 = capacity2;
        }
        device->attachment.max_freq_hz = config->max_frequency_hz;
        os_mutex_unlock(&device->lock);
    }
    return status;
}

static void im_msc_detect_worker(void *data)
{
    im_msc_device_t *device = data;

    os_mutex_lock(&device->detect_lock);
    while (!device->detect_stop) {
        bool present = false;
        error_code_t status;
        bool start_media = false;
        bool stop_media = false;

        os_thread_cond_wait(&device->detect_cond, &device->detect_lock);
        if (device->detect_stop)
            break;
        os_mutex_unlock(&device->detect_lock);

        status = im_msc_device_card_present(&device->attachment, &present);
        os_mutex_lock(&device->lock);
        if (status != IM_OK) {
            if (device->state == IM_MSC_DEVICE_READY)
                device->media_state = IM_MSC_MEDIA_ERROR;
        } else if (device->state == IM_MSC_DEVICE_READY) {
            if (present && device->media_state != IM_MSC_MEDIA_AVAILABLE) {
                device->media_state = IM_MSC_MEDIA_PROBING;
                start_media = true;
            } else if (!present &&
                       device->media_state == IM_MSC_MEDIA_AVAILABLE) {
                device->media_state = IM_MSC_MEDIA_REMOVING;
                stop_media = true;
            }
        }
        os_mutex_unlock(&device->lock);
        if (start_media) {
            status = im_msc_media_start(device);
            os_mutex_lock(&device->lock);
            if (status != IM_OK)
                device->media_state = IM_MSC_MEDIA_ERROR;
            os_mutex_unlock(&device->lock);
        } else if (stop_media) {
            (void)im_msc_media_stop(device);
            if (device->runtime_config.type == IM_MSC_DEVICE_SD &&
                im_msc_signal_valid(
                    &device->runtime_config.variant.sd.voltage_1v8))
                (void)im_gpio_signal_disable(
                    &device->runtime_config.variant.sd.voltage_1v8);
        }
        os_mutex_lock(&device->detect_lock);
    }
    os_mutex_unlock(&device->detect_lock);
}

static void im_msc_detect_timer_callback(os_hrtimer_t *timer)
{
    im_msc_device_t *device =
        container_of(timer, im_msc_device_t, detect_timer);

    os_thread_cond_broadcast(&device->detect_cond);
}

static void im_msc_detect_irq(gpio_regs_t *port, uint32_t pin_mask,
                              bool level, void *data)
{
    im_msc_device_t *device = data;

    (void)port;
    (void)pin_mask;
    (void)level;
    (void)os_hrtimer_start(&device->detect_timer,
                           device->runtime_config.variant.sd.detect_debounce_us);
}

static error_code_t im_msc_device_board_init(struct msc_attachment *attachment)
{
    im_msc_device_t *device = attachment->context;
    error_code_t status;

    if (im_msc_signal_valid(&device->runtime_config.power)) {
        status = im_gpio_signal_init(&device->runtime_config.power);
        if (status != IM_OK)
            goto failed;
        device->power_initialized = true;
    }
    if (im_msc_signal_valid(&device->runtime_config.reset)) {
        status = im_gpio_signal_init(&device->runtime_config.reset);
        if (status != IM_OK)
            goto failed;
        device->reset_initialized = true;
    }
    if (device->runtime_config.type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&device->runtime_config.variant.sd.voltage_1v8)) {
        if (!device->voltage_initialized) {
            status = im_gpio_signal_init(
                &device->runtime_config.variant.sd.voltage_1v8);
            if (status != IM_OK)
                goto failed;
            device->voltage_initialized = true;
        }
        status = im_gpio_signal_disable(
            &device->runtime_config.variant.sd.voltage_1v8);
        if (status != IM_OK)
            goto failed;
    }
    if (device->runtime_config.type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&device->runtime_config.variant.sd.detect)) {
        status = im_gpio_signal_input_init(
            &device->runtime_config.variant.sd.detect,
            device->runtime_config.variant.sd.detect_pull);
        if (status != IM_OK)
            goto failed;
        device->detect_initialized = true;
        os_mutex_init(&device->detect_lock);
        os_thread_cond_init(&device->detect_cond);
        device->detect_sync_initialized = true;
        status = os_hrtimer_init(&device->detect_timer,
                                 im_msc_detect_timer_callback);
        if (status != IM_OK)
            goto failed;
        device->detect_timer_initialized = true;
        status = hal_gpio_register_irq_callback(
            im_msc_signal_port(&device->runtime_config.variant.sd.detect),
            im_msc_signal_pin_mask(&device->runtime_config.variant.sd.detect),
            im_msc_detect_irq, device);
        if (status != IM_OK)
            goto failed;
        device->detect_irq_registered = true;
        device->detect_stop = false;
        device->detect_thread = os_thread_create("msc detect", 8192U,
                                              im_msc_detect_worker, device);
        if (device->detect_thread == NULL) {
            status = IM_ERR_NO_MEMORY;
            goto failed;
        }
        status = hal_gpio_enable_irq(
            im_msc_signal_port(&device->runtime_config.variant.sd.detect),
            im_msc_signal_pin_mask(&device->runtime_config.variant.sd.detect),
            device->runtime_config.variant.sd.detect_trigger);
        if (status != IM_OK)
            goto failed;
        device->detect_irq_enabled = true;

        status = im_gpio_signal_irq_port_enable(
            &device->runtime_config.variant.sd.detect);
        if (status != IM_OK)
            goto failed;
    }
    return IM_OK;

failed:
    im_msc_device_board_deinit(attachment);
    return status;
}

static void im_msc_device_board_deinit(struct msc_attachment *attachment)
{
    im_msc_device_t *device = attachment->context;

    if (device->detect_irq_enabled) {
        (void)hal_gpio_disable_irq(
            im_msc_signal_port(&device->runtime_config.variant.sd.detect),
            im_msc_signal_pin_mask(&device->runtime_config.variant.sd.detect));
        device->detect_irq_enabled = false;
    }
    if (device->detect_irq_registered) {
        (void)hal_gpio_register_irq_callback(
            im_msc_signal_port(&device->runtime_config.variant.sd.detect),
            im_msc_signal_pin_mask(&device->runtime_config.variant.sd.detect),
            NULL, NULL);
        device->detect_irq_registered = false;
    }
    if (device->detect_timer_initialized) {
        (void)os_hrtimer_cancel(&device->detect_timer);
        device->detect_timer_initialized = false;
    }
    if (device->detect_sync_initialized) {
        os_mutex_lock(&device->detect_lock);
        device->detect_stop = true;
        os_thread_cond_broadcast(&device->detect_cond);
        os_mutex_unlock(&device->detect_lock);
        if (device->detect_thread != NULL) {
            (void)os_thread_join(device->detect_thread, NULL);
            device->detect_thread = NULL;
        }
        os_thread_cond_uninit(&device->detect_cond);
        os_mutex_uninit(&device->detect_lock);
        device->detect_sync_initialized = false;
    }
    if (device->detect_initialized) {
        (void)im_gpio_signal_deinit(
            &device->runtime_config.variant.sd.detect);
        device->detect_initialized = false;
    }
    if (device->voltage_initialized) {
        (void)im_gpio_signal_disable(
            &device->runtime_config.variant.sd.voltage_1v8);
        (void)im_gpio_signal_deinit(
            &device->runtime_config.variant.sd.voltage_1v8);
        device->voltage_initialized = false;
    }
    if (device->reset_initialized) {
        (void)im_gpio_signal_deinit(&device->runtime_config.reset);
        device->reset_initialized = false;
    }
    if (device->power_initialized) {
        (void)im_gpio_signal_deinit(&device->runtime_config.power);
        device->power_initialized = false;
    }
}

static void im_msc_device_power_on(struct msc_attachment *attachment)
{
    im_msc_device_t *device = attachment->context;

    if (im_msc_signal_valid(&device->runtime_config.power))
        (void)im_gpio_signal_enable(&device->runtime_config.power);
    if (im_msc_signal_valid(&device->runtime_config.reset))
        (void)im_gpio_signal_disable(&device->runtime_config.reset);
}

static void im_msc_device_power_off(struct msc_attachment *attachment)
{
    im_msc_device_t *device = attachment->context;

    if (im_msc_signal_valid(&device->runtime_config.reset))
        (void)im_gpio_signal_enable(&device->runtime_config.reset);
    if (im_msc_signal_valid(&device->runtime_config.power))
        (void)im_gpio_signal_disable(&device->runtime_config.power);
    if (device->runtime_config.type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&device->runtime_config.variant.sd.voltage_1v8))
        (void)im_gpio_signal_disable(
            &device->runtime_config.variant.sd.voltage_1v8);
}

static error_code_t im_msc_device_card_present(
    struct msc_attachment *attachment, bool *present_out)
{
    im_msc_device_t *device = attachment->context;

    if (device == NULL || present_out == NULL)
        return IM_ERR_INVALID_PARAM;
    if (device->runtime_config.type != IM_MSC_DEVICE_SD ||
        !im_msc_signal_valid(&device->runtime_config.variant.sd.detect)) {
        *present_out = true;
        return IM_OK;
    }
    return im_gpio_signal_is_active(
        &device->runtime_config.variant.sd.detect, present_out);
}

static bool im_msc_device_1v8_available(struct msc_attachment *attachment)
{
    im_msc_device_t *device = attachment->context;

    return device != NULL && device->runtime_config.type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&device->runtime_config.variant.sd.voltage_1v8);
}

static error_code_t im_msc_device_1v8_set(struct msc_attachment *attachment,
                                          bool enable)
{
    im_msc_device_t *device = attachment->context;

    if (device == NULL || device->runtime_config.type != IM_MSC_DEVICE_SD ||
        !im_msc_signal_valid(&device->runtime_config.variant.sd.voltage_1v8))
        return IM_ERR_UNSUPPORTED;
    return enable ?
        im_gpio_signal_enable(&device->runtime_config.variant.sd.voltage_1v8) :
        im_gpio_signal_disable(&device->runtime_config.variant.sd.voltage_1v8);
}

bool im_msc_host_capabilities_build(
    const im_msc_device_config_t *config, uint32_t *capacity,
    uint32_t *capacity2)
{
    uint32_t host_capacity = MSC_CARD_CAP_ERASE;
    uint32_t host_capacity2 = 0U;

    if (im_msc_config_bus_width(config) == 4U)
        host_capacity |= MSC_CARD_CAP_4_BIT_DATA;

    switch (im_msc_config_speed_mode(config)) {
    case IM_MSC_SPEED_SD_HS:
        if (config->type != IM_MSC_DEVICE_SD)
            return false;
        host_capacity |= MSC_CARD_CAP_SD_HIGHSPEED;
        break;
    case IM_MSC_SPEED_SD_SDR12:
        if (config->type != IM_MSC_DEVICE_SD ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_UHS_SDR12;
        break;
    case IM_MSC_SPEED_SD_SDR25:
        if (config->type != IM_MSC_DEVICE_SD ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_UHS_SDR25;
        break;
    case IM_MSC_SPEED_SD_SDR50:
        if (config->type != IM_MSC_DEVICE_SD ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_UHS_SDR50;
        break;
    case IM_MSC_SPEED_SD_SDR104:
        if (config->type != IM_MSC_DEVICE_SD ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_UHS_SDR104;
        break;
    case IM_MSC_SPEED_SD_DDR50:
        if (config->type != IM_MSC_DEVICE_SD ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_UHS_DDR50;
        break;
    case IM_MSC_SPEED_EMMC_HS:
        if (config->type != IM_MSC_DEVICE_EMMC)
            return false;
        host_capacity |= MSC_CARD_CAP_EMMC_HIGHSPEED;
        break;
    case IM_MSC_SPEED_EMMC_DDR52:
        if (config->type != IM_MSC_DEVICE_EMMC ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_EMMC_HIGHSPEED |
                         MSC_CARD_CAP_EMMC_DDR52;
        break;
    case IM_MSC_SPEED_EMMC_HS200:
        if (config->type != IM_MSC_DEVICE_EMMC ||
            im_msc_config_bus_width(config) != 4U)
            return false;
        host_capacity |= MSC_CARD_CAP_EMMC_HIGHSPEED;
        host_capacity2 = MSC_CARD_CAP2_HS200;
        break;
    case IM_MSC_SPEED_LEGACY:
        if (config->type != IM_MSC_DEVICE_SD &&
            config->type != IM_MSC_DEVICE_EMMC)
            return false;
        break;
    default:
        return false;
    }
    if (capacity != NULL)
        *capacity = host_capacity;
    if (capacity2 != NULL)
        *capacity2 = host_capacity2;
    return true;
}

static void im_msc_device_attachment_prepare(im_msc_device_t *device)
{
    struct msc_attachment *attachment = &device->attachment;

    attachment->removable = device->runtime_config.type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&device->runtime_config.variant.sd.detect);
    if (device->runtime_config.type == IM_MSC_DEVICE_SD) {
        attachment->name = "SD-Device";
        attachment->type = MSC_ATTACHMENT_SD;
    } else if (device->runtime_config.type == IM_MSC_DEVICE_EMMC) {
        attachment->name = "eMMC-Device";
        attachment->type = MSC_ATTACHMENT_EMMC;
    } else {
        attachment->name = "SDIO-Device";
        attachment->type = MSC_ATTACHMENT_SDIO;
    }
    attachment->index = (int)device->ctrl_id;
    attachment->ocr_avail = device->runtime_config.ocr_avail;
    attachment->max_freq_hz = device->runtime_config.max_frequency_hz;
    attachment->io_voltage = device->runtime_config.type == IM_MSC_DEVICE_EMMC ?
        device->runtime_config.variant.emmc.io_voltage :
        IM_MSC_SIGNAL_VOLTAGE_3V3;
    if (im_msc_device_is_card(device)) {
        (void)im_msc_host_capabilities_build(
            &device->runtime_config, &attachment->capacity,
            &attachment->capacity2);
    } else {
        attachment->capacity = 0U;
        attachment->capacity2 = 0U;
        if (device->runtime_config.variant.sdio.bus_width == 4U)
            attachment->capacity |= MSC_CARD_CAP_4_BIT_DATA;
        if (device->runtime_config.variant.sdio.high_speed)
            attachment->capacity |= MSC_CARD_CAP_SD_HIGHSPEED;
        if (!im_msc_signal_valid(
                &device->runtime_config.variant.sdio.irq_gpio))
            attachment->capacity |= MSC_CARD_CAP_SDIO_IRQ;
    }
    attachment->context = device;
    attachment->device_power_on = im_msc_device_power_on;
    attachment->device_power_off = im_msc_device_power_off;
    attachment->device_card_present = im_msc_device_card_present;
    attachment->device_1v8_available = im_msc_device_1v8_available;
    attachment->device_1v8_set = im_msc_device_1v8_set;
}

static bool im_msc_bus_pin_valid(const hal_gpio_init_t *pin)
{
    return pin != NULL && pin->gpiox != NULL && pin->pin_mask != 0U;
}

static bool im_msc_gpio_pull_valid(im_gpio_pull_t pull)
{
    return pull == IM_GPIO_PULL_NONE ||
        pull == IM_GPIO_PULL_UP ||
        pull == IM_GPIO_PULL_DOWN;
}

static error_code_t im_msc_device_config_validate(
    const im_msc_device_config_t *config)
{
    const uint32_t valid_ocr = IM_MSC_OCR_165_195 | IM_MSC_OCR_29_30 |
                               IM_MSC_OCR_30_31 | IM_MSC_OCR_32_33 |
                               IM_MSC_OCR_33_34;
    uint32_t i;

    if (config == NULL)
        return IM_ERR_INVALID_PARAM;
    if (config->ocr_avail == 0U || (config->ocr_avail & ~valid_ocr) != 0U)
        return IM_ERR_INVALID_PARAM;
    if ((config->type != IM_MSC_DEVICE_SD &&
         config->type != IM_MSC_DEVICE_EMMC &&
         config->type != IM_MSC_DEVICE_SDIO) ||
        config->max_frequency_hz == 0U)
        return IM_ERR_INVALID_PARAM;
    {
        uint8_t bus_width = config->type == IM_MSC_DEVICE_SDIO ?
            config->variant.sdio.bus_width : im_msc_config_bus_width(config);

        if (bus_width == 8U)
            return IM_ERR_UNSUPPORTED;
        if ((bus_width != 1U && bus_width != 4U) ||
            (config->bus_pins != NULL &&
             config->bus_pins->data_count < bus_width))
            return IM_ERR_INVALID_PARAM;
    }
    if (config->type == IM_MSC_DEVICE_SDIO &&
        (config->ocr_avail & ~IM_MSC_OCR_165_195) == 0U)
        return IM_ERR_UNSUPPORTED;
    if (config->type == IM_MSC_DEVICE_SDIO &&
        (int32_t)config->variant.sdio.dma_mode >= HAL_MSC_DMA_MODE_COUNT &&
        (int32_t)config->variant.sdio.dma_mode < HAL_MSC_DMA_PIO_POLL)
        return IM_ERR_INVALID_PARAM;
    if (config->type == IM_MSC_DEVICE_SDIO &&
        im_msc_signal_valid(&config->variant.sdio.irq_gpio) &&
        config->variant.sdio.irq_trigger == HAL_GPIO_IRQ_TRIGGER_NONE)
        return IM_ERR_INVALID_PARAM;
    if (config->type != IM_MSC_DEVICE_SDIO &&
        !im_msc_host_capabilities_build(config, NULL, NULL))
        return IM_ERR_INVALID_PARAM;
    if (config->type == IM_MSC_DEVICE_SD &&
        im_msc_sd_speed_requires_1v8(im_msc_config_speed_mode(config)) &&
        ((config->ocr_avail & IM_MSC_OCR_165_195) == 0U ||
         !im_msc_signal_valid(&config->variant.sd.voltage_1v8)))
        return IM_ERR_UNSUPPORTED;
    if (config->type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&config->variant.sd.detect) &&
        !im_msc_gpio_pull_valid(config->variant.sd.detect_pull))
        return IM_ERR_INVALID_PARAM;
    if (config->type == IM_MSC_DEVICE_EMMC &&
        config->variant.emmc.io_voltage > IM_MSC_SIGNAL_VOLTAGE_1V8)
        return IM_ERR_UNSUPPORTED;
    if (config->type == IM_MSC_DEVICE_EMMC &&
        config->variant.emmc.io_voltage != IM_MSC_SIGNAL_VOLTAGE_1V8 &&
        config->variant.emmc.speed_mode == IM_MSC_SPEED_EMMC_HS200)
        return IM_ERR_UNSUPPORTED;
    if (config->bus_pins != NULL) {
        if ((config->bus_pins->data_count != 1U &&
             config->bus_pins->data_count != 4U) ||
            !im_msc_bus_pin_valid(&config->bus_pins->clk) ||
            !im_msc_bus_pin_valid(&config->bus_pins->cmd))
            return IM_ERR_INVALID_PARAM;
    }
    if (config->type != IM_MSC_DEVICE_SDIO &&
        im_msc_config_bus_width(config) == 8U)
        return IM_ERR_UNSUPPORTED;
    if (config->bus_pins != NULL) {
        for (i = 0U; i < config->bus_pins->data_count; ++i) {
            if (!im_msc_bus_pin_valid(&config->bus_pins->data[i]))
                return IM_ERR_INVALID_PARAM;
        }
    }
    return IM_OK;
}

static void im_msc_device_config_copy(im_msc_device_t *device,
                                      const im_msc_device_config_t *config)
{
    device->runtime_config = *config;
    if (config->bus_pins != NULL) {
        device->bus_pins = *config->bus_pins;
        device->runtime_config.bus_pins = &device->bus_pins;
    } else {
        device->runtime_config.bus_pins = NULL;
    }
    if (config->type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&config->variant.sd.detect)) {
        if (device->runtime_config.variant.sd.detect_trigger ==
            HAL_GPIO_IRQ_TRIGGER_NONE)
            device->runtime_config.variant.sd.detect_trigger =
                HAL_GPIO_IRQ_TRIGGER_EDGE_BOTH;
        if (device->runtime_config.variant.sd.detect_debounce_us == 0U)
            device->runtime_config.variant.sd.detect_debounce_us = 30000U;
    } else if (config->type == IM_MSC_DEVICE_SD) {
        device->runtime_config.variant.sd.detect_trigger =
            HAL_GPIO_IRQ_TRIGGER_NONE;
        device->runtime_config.variant.sd.detect_pull = IM_GPIO_PULL_NONE;
        device->runtime_config.variant.sd.detect_debounce_us = 0U;
    }
    device->registered_config = device->runtime_config;
}

error_code_t im_msc_device_register(
    uint32_t ctrl_id, const im_msc_device_config_t *config)
{
    im_msc_device_t *device;
    error_code_t status = im_msc_device_config_validate(config);

    if (status != IM_OK)
        return status;
    if (!msc_ctrl_exists(ctrl_id))
        return IM_ERR_NO_DEVICE;
    if (msc_ctrl_registered_device_get(ctrl_id) != NULL)
        return IM_ERR_ALREADY_REGISTERED;
    status = msc_ctrl_registered_device_acquire(ctrl_id, sizeof(*device),
                                               (void **)&device);
    if (status != IM_OK)
        return status;
    device->ctrl_id = ctrl_id;
    device->state = IM_MSC_DEVICE_REGISTERED;
    device->media_state = config->type == IM_MSC_DEVICE_SDIO ?
        IM_MSC_MEDIA_ABSENT :
        (config->type == IM_MSC_DEVICE_SD &&
         im_msc_signal_valid(&config->variant.sd.detect) ? IM_MSC_MEDIA_ABSENT :
         IM_MSC_MEDIA_PROBING);
    im_msc_device_config_copy(device, config);
    im_msc_core_device_prepare(device);
    os_mutex_init(&device->lock);
    return IM_OK;
}

error_code_t im_msc_device_unregister(uint32_t ctrl_id)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);
    error_code_t status;

    if (device == NULL)
        return msc_ctrl_exists(ctrl_id) ?
            IM_ERR_NOT_FOUND : IM_ERR_NO_DEVICE;
    os_mutex_lock(&device->lock);
    if (device->state != IM_MSC_DEVICE_REGISTERED &&
        device->state != IM_MSC_DEVICE_FAILED) {
        os_mutex_unlock(&device->lock);
        return IM_ERR_BUSY;
    }
    os_mutex_unlock(&device->lock);
    status = im_msc_device_unregister_claim_begin(device);
    if (status != IM_OK)
        return status;
    if (device->runtime_config.type == IM_MSC_DEVICE_SD &&
        device->voltage_initialized) {
        (void)im_gpio_signal_disable(
            &device->runtime_config.variant.sd.voltage_1v8);
        (void)im_gpio_signal_deinit(
            &device->runtime_config.variant.sd.voltage_1v8);
        device->voltage_initialized = false;
    }
    os_mutex_uninit(&device->lock);
    os_mutex_uninit(&device->io_lock);
    return msc_ctrl_registered_device_release(ctrl_id, device);
}

im_msc_device_t *im_msc_device_get(uint32_t ctrl_id)
{
    return msc_ctrl_registered_device_get(ctrl_id);
}

error_code_t im_msc_device_registered_config_get(
    uint32_t ctrl_id, im_msc_device_config_t *config_out)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);

    if (device == NULL || config_out == NULL)
        return device == NULL ? IM_ERR_NOT_FOUND : IM_ERR_INVALID_PARAM;
    os_mutex_lock(&device->lock);
    *config_out = device->registered_config;
    os_mutex_unlock(&device->lock);
    return IM_OK;
}

error_code_t im_msc_device_runtime_config_get(
    uint32_t ctrl_id, im_msc_device_config_t *config_out)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);

    if (device == NULL || config_out == NULL)
        return device == NULL ? IM_ERR_NOT_FOUND : IM_ERR_INVALID_PARAM;
    os_mutex_lock(&device->lock);
    *config_out = device->runtime_config;
    os_mutex_unlock(&device->lock);
    return IM_OK;
}

error_code_t im_msc_device_sdio_function_get(
    im_msc_device_t *device, uint8_t function_number,
    im_msc_sdio_function_t **function_out)
{
    error_code_t status;

    if (device == NULL || function_out == NULL)
        return IM_ERR_INVALID_PARAM;
    *function_out = NULL;
    os_mutex_lock(&device->io_lock);
    if (device->runtime_config.type != IM_MSC_DEVICE_SDIO)
        status = IM_ERR_UNSUPPORTED;
    else if (device->state != IM_MSC_DEVICE_READY)
        status = IM_ERR_NOT_READY;
    else if (device->card == NULL)
        status = IM_ERR_NO_DEVICE;
    else
        status = msc_card_sdio_function_get(
            device->card, function_number, function_out);
    os_mutex_unlock(&device->io_lock);
    return status;
}

error_code_t im_msc_device_sdio_init(im_msc_device_sdio_t *sdio)
{
    im_msc_device_config_t config;
    im_msc_sdio_function_t *func1;
    error_code_t status;

    IM_PARAM_CHECK(sdio != NULL);
    if (sdio->bus_number < 0) {
        IM_LOGE("msc sdio: invalid controller %d", sdio->bus_number);
        return IM_ERR_INVALID_PARAM;
    }

    sdio->device = im_msc_device_get((uint32_t)sdio->bus_number);
    if (sdio->device == NULL) {
        IM_LOGE("msc sdio: MSC%d is not registered", sdio->bus_number);
        return IM_ERR_NOT_FOUND;
    }

    status = im_msc_device_registered_config_get(
        (uint32_t)sdio->bus_number, &config);
    if (status != IM_OK) {
        IM_LOGE("msc sdio: MSC%d config unavailable ret=%d",
                sdio->bus_number, (int)status);
        return status;
    }
    if (config.type != IM_MSC_DEVICE_SDIO) {
        IM_LOGE("msc sdio: MSC%d is not an SDIO device", sdio->bus_number);
        return IM_ERR_UNSUPPORTED;
    }

    func1 = NULL;
    status = im_msc_device_sdio_function_get(sdio->device, 1U, &func1);
    if (status == IM_ERR_NOT_READY) {
        status = im_msc_device_start((uint32_t)sdio->bus_number);
        if (status == IM_OK) {
            status = im_msc_device_sdio_function_get(
                sdio->device, 1U, &func1);
        }
    }
    if (status != IM_OK) {
        IM_LOGE("msc sdio: MSC%d function 1 unavailable ret=%d",
                sdio->bus_number, (int)status);
        return status;
    }
    if ((func1 == NULL) || (func1->card == NULL) ||
        (func1->card->host == NULL)) {
        IM_LOGE("msc sdio: MSC%d function 1 has no host", sdio->bus_number);
        return IM_ERR_NOT_READY;
    }

    sdio->func1 = func1;
    sdio->func0 = func1;
    sdio->card = func1->card;
    sdio->host = func1->card->host;
    sdio->block_size = func1->cur_blksize;

    IM_LOGI("msc sdio: bound MSC%d host=%p func1 blksize=%lu",
            sdio->bus_number, (void *)sdio->host,
            (unsigned long)sdio->block_size);
    return IM_OK;
}

error_code_t im_msc_device_sdio_deinit(im_msc_device_sdio_t *sdio)
{
    IM_PARAM_CHECK(sdio != NULL);

    sdio->device = NULL;
    sdio->card = NULL;
    sdio->host = NULL;
    sdio->func0 = NULL;
    sdio->func1 = NULL;
    sdio->block_size = 0U;

    return IM_OK;
}

error_code_t im_msc_device_test_reconfigure(
    uint32_t ctrl_id, im_msc_speed_mode_t speed_mode, uint32_t speed_hz,
    uint8_t bus_width,
    hal_msc_dma_mode_t dma_mode, bool *hardware_changed_out)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);
    im_msc_device_config_t config;
    error_code_t status;

    if (hardware_changed_out == NULL)
        return IM_ERR_INVALID_PARAM;
    *hardware_changed_out = false;
    if (device == NULL)
        return IM_ERR_NOT_FOUND;
    config = device->runtime_config;
    if (config.type == IM_MSC_DEVICE_SDIO)
        return IM_ERR_UNSUPPORTED;
    if (config.type == IM_MSC_DEVICE_SD) {
        config.variant.sd.speed_mode = speed_mode;
        config.variant.sd.bus_width = bus_width;
    } else {
        config.variant.emmc.speed_mode = speed_mode;
        config.variant.emmc.bus_width = bus_width;
    }
    config.max_frequency_hz = speed_hz;
    status = im_msc_device_config_validate(&config);
    if (status != IM_OK)
        return status;
    if ((int32_t)dma_mode < (int32_t)HAL_MSC_DMA_PIO_POLL ||
        dma_mode >= HAL_MSC_DMA_MODE_COUNT)
        return IM_ERR_INVALID_PARAM;
    if (device->state == IM_MSC_DEVICE_READY) {
        status = im_msc_device_try_live_sd_uhs_reconfigure(
            device, &config, dma_mode);
        if (status == IM_OK) {
            *hardware_changed_out = true;
            return IM_OK;
        }
        if (status != IM_ERR_UNSUPPORTED)
            return status;

        status = im_msc_device_stop(ctrl_id);
        if (status != IM_OK)
            return status;
        *hardware_changed_out = true;
    }
    os_mutex_lock(&device->lock);
    if (device->state != IM_MSC_DEVICE_REGISTERED &&
        device->state != IM_MSC_DEVICE_FAILED) {
        os_mutex_unlock(&device->lock);
        return IM_ERR_BUSY;
    }
    *hardware_changed_out = true;
    device->runtime_config.max_frequency_hz = speed_hz;
    if (device->runtime_config.type == IM_MSC_DEVICE_SD) {
        device->runtime_config.variant.sd.bus_width = bus_width;
        device->runtime_config.variant.sd.speed_mode = speed_mode;
    } else {
        device->runtime_config.variant.emmc.bus_width = bus_width;
        device->runtime_config.variant.emmc.speed_mode = speed_mode;
    }
    os_mutex_unlock(&device->lock);
    status = im_msc_device_start_common(ctrl_id, true, dma_mode);
    if (status != IM_OK)
        return status;
    if (msc_ctrl_get_drv(ctrl_id) == NULL) {
        status = IM_ERR_NOT_READY;
    } else {
        status = hal_msc_dma_mode_set(msc_ctrl_get_drv(ctrl_id), dma_mode);
    }
    if (status != IM_OK) {
        error_code_t cleanup_status = im_msc_device_stop(ctrl_id);

        printf("MSC%lu: test DMA setup failed (%d)\n",
               (unsigned long)ctrl_id, (int)status);
        if (cleanup_status != IM_OK)
            printf("MSC%lu: test cleanup stop failed (%d)\n",
                   (unsigned long)ctrl_id, (int)cleanup_status);
    }
    return status;
}

error_code_t im_msc_device_test_mode_supported(
    uint32_t ctrl_id, im_msc_speed_mode_t speed_mode, bool *supported_out)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);

    if (device == NULL || supported_out == NULL)
        return IM_ERR_INVALID_PARAM;
    os_mutex_lock(&device->io_lock);
    if (device->state != IM_MSC_DEVICE_READY || device->card == NULL) {
        os_mutex_unlock(&device->io_lock);
        return IM_ERR_NOT_READY;
    }
    *supported_out = msc_card_mode_supported(device->card, speed_mode);
    os_mutex_unlock(&device->io_lock);
    return IM_OK;
}

error_code_t im_msc_device_ctrl_id_get(
    const im_msc_device_t *device, uint32_t *ctrl_id_out)
{
    if (device == NULL || ctrl_id_out == NULL)
        return IM_ERR_INVALID_PARAM;
    *ctrl_id_out = device->ctrl_id;
    return IM_OK;
}

static error_code_t im_msc_device_start_common(
    uint32_t ctrl_id, bool dma_mode_override, hal_msc_dma_mode_t dma_mode)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);
    error_code_t status;
    bool present = true;

    if (device == NULL)
        return IM_ERR_NOT_FOUND;
    os_mutex_lock(&device->lock);
    if (device->state != IM_MSC_DEVICE_REGISTERED &&
        device->state != IM_MSC_DEVICE_FAILED) {
        os_mutex_unlock(&device->lock);
        return IM_ERR_BUSY;
    }
    device->state = IM_MSC_DEVICE_STARTING;
    os_mutex_unlock(&device->lock);

    status = msc_ctrl_start(ctrl_id, device->runtime_config.bus_pins);
    if (status != IM_OK)
        goto failed;
    if (dma_mode_override ||
        device->runtime_config.type == IM_MSC_DEVICE_SDIO) {
        hal_msc_drv_t  *drv = msc_ctrl_get_drv(ctrl_id);
        hal_msc_dma_mode_t applied = dma_mode_override ?
            dma_mode : device->runtime_config.variant.sdio.dma_mode;

        status = drv == NULL ? IM_ERR_NOT_READY :
            hal_msc_dma_mode_set(drv, applied);
        if (status != IM_OK)
            goto stop_controller;
    }
    im_msc_device_attachment_prepare(device);
    status = im_msc_device_board_init(&device->attachment);
    if (status != IM_OK) {
        goto stop_controller;
    }
    if (device->runtime_config.type == IM_MSC_DEVICE_SD &&
        im_msc_signal_valid(&device->runtime_config.variant.sd.detect))
        status = im_msc_device_card_present(&device->attachment, &present);
    if (status != IM_OK)
        goto power_off_board;
    if (device->runtime_config.type == IM_MSC_DEVICE_SDIO) {
        status = msc_card_attach(device->ctrl_id, &device->attachment,
                                 &device->card);
        /* An SDIO host can be started before the WiFi owner appears. */
        if (status == IM_ERR_NO_DEVICE)
            status = IM_OK;
        else if (status != IM_OK)
            goto power_off_board;
        present = false;
    } else if (present) {
        status = im_msc_media_start(device);
        if (status != IM_OK)
            goto power_off_board;
    }
    os_mutex_lock(&device->lock);
    device->state = IM_MSC_DEVICE_READY;
    device->media_state = present && im_msc_device_is_card(device) ?
        IM_MSC_MEDIA_AVAILABLE : IM_MSC_MEDIA_ABSENT;
    os_mutex_unlock(&device->lock);
    return IM_OK;

power_off_board:
    im_msc_device_power_off(&device->attachment);
    (void)msc_ctrl_stop(ctrl_id);
    im_msc_device_board_deinit(&device->attachment);
    goto failed;
stop_controller:
    (void)msc_ctrl_stop(ctrl_id);
failed:
    os_mutex_lock(&device->lock);
    device->state = IM_MSC_DEVICE_FAILED;
    device->media_state = IM_MSC_MEDIA_ERROR;
    os_mutex_unlock(&device->lock);
    return status;
}

error_code_t im_msc_device_start(uint32_t ctrl_id)
{
    return im_msc_device_start_common(ctrl_id, false, HAL_MSC_DMA_PIO_POLL);
}

error_code_t im_msc_device_start_with_dma(
    uint32_t ctrl_id, hal_msc_dma_mode_t dma_mode)
{
    if ((int32_t)dma_mode < (int32_t)HAL_MSC_DMA_PIO_POLL ||
        dma_mode >= HAL_MSC_DMA_MODE_COUNT)
        return IM_ERR_INVALID_PARAM;
    return im_msc_device_start_common(ctrl_id, true, dma_mode);
}

error_code_t im_msc_device_stop(uint32_t ctrl_id)
{
    im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);
    error_code_t status = IM_OK;

    if (device == NULL)
        return IM_ERR_NOT_FOUND;
    os_mutex_lock(&device->lock);
    if (device->state != IM_MSC_DEVICE_READY &&
        !(device->state == IM_MSC_DEVICE_FAILED &&
          msc_ctrl_get_drv(ctrl_id) != NULL)) {
        os_mutex_unlock(&device->lock);
        return IM_ERR_NOT_READY;
    }
    if (device->media_state == IM_MSC_MEDIA_PROBING ||
        device->media_state == IM_MSC_MEDIA_REMOVING) {
        os_mutex_unlock(&device->lock);
        return IM_ERR_BUSY;
    }
    device->state = IM_MSC_DEVICE_STOPPING;
    os_mutex_unlock(&device->lock);
    if (device->runtime_config.type == IM_MSC_DEVICE_SDIO &&
        device->card != NULL) {
        status = msc_card_detach(device->card);
        device->card = NULL;
    } else if (device->media_state == IM_MSC_MEDIA_AVAILABLE)
        status = im_msc_media_stop(device);
    im_msc_device_power_off(&device->attachment);
    {
        error_code_t controller_status = msc_ctrl_stop(ctrl_id);
        if (status == IM_OK && controller_status != IM_OK)
            status = controller_status;
    }
    im_msc_device_board_deinit(&device->attachment);
    os_mutex_lock(&device->lock);
    device->state = status == IM_OK ? IM_MSC_DEVICE_REGISTERED :
                                      IM_MSC_DEVICE_FAILED;
    device->media_state = IM_MSC_MEDIA_ABSENT;
    os_mutex_unlock(&device->lock);
    return status;
}

error_code_t im_msc_device_start_all(void)
{
    uint32_t ctrl_id;
    error_code_t first = IM_OK;

    for (ctrl_id = 0U; ctrl_id < msc_ctrl_count(); ++ctrl_id) {
        im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);

        /* A driver may start its SDIO host while binding to the card. */
        if (device != NULL && device->state != IM_MSC_DEVICE_READY) {
            error_code_t status = im_msc_device_start(ctrl_id);
            if (first == IM_OK && status != IM_OK)
                first = status;
        }
    }
    return first;
}

error_code_t im_msc_device_deinit_all(void)
{
    uint32_t ctrl_id;
    error_code_t first = IM_OK;

    for (ctrl_id = 0U; ctrl_id < msc_ctrl_count(); ++ctrl_id) {
        im_msc_device_t *device = msc_ctrl_registered_device_get(ctrl_id);
        if (device != NULL && device->state == IM_MSC_DEVICE_READY) {
            error_code_t status = im_msc_device_stop(ctrl_id);
            if (first == IM_OK && status != IM_OK)
                first = status;
        }
    }
    return first;
}
