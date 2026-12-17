/**
 * @file board_msc.c
 * @brief Optional G32S105 EVB microSD card on MSC0.
 */
#include "board_msc.h"

#include "board_pins.h"
#include "im_msc_device.h"

error_code_t board_msc_register_devices(void)
{
    const im_msc_device_config_t sd = {
        .type = IM_MSC_DEVICE_SD,
        .ocr_avail = IM_MSC_OCR_165_195 |
                     IM_MSC_OCR_32_33 |
                     IM_MSC_OCR_33_34,
        .max_frequency_hz = 50000000U,
        .bus_pins = NULL,
        .variant.sd = {
            .bus_width = 4U,
            .speed_mode = IM_MSC_SPEED_SD_HS,
            .dma_mode = HAL_MSC_DMA_ADMA2_IRQ,
            .detect = BOARD_MSC_CD,
            .detect_pull = IM_GPIO_PULL_UP,
            .detect_trigger = HAL_GPIO_IRQ_TRIGGER_EDGE_BOTH,
            .detect_debounce_us = 30000U,
        },
    };
    error_code_t status = im_msc_device_register(0U, &sd);

    return status == IM_ERR_ALREADY_REGISTERED ? IM_OK : status;
}
