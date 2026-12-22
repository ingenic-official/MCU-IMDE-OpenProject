/**
 * @file board_sfc.c
 * @brief Product SFC/NAND timing for the G32S105 EVB.
 *
 * The board carries a FORESEE FS35SQA001G 1 Gbit SPI NAND on SFC0. NAND
 * initialization uses the HAL's default 50 MHz SFC device clock, while the
 * NAND layer switches to 100 MHz for normal operation. The SDK performance
 * test on this part measured and verified sample-delay code 5 at 100 MHz
 * (50 MHz NAND SCLK), so keep the initialization delay at 4 and use 5 for the
 * working clock.
 */
#include "board_sfc.h"
#include "im_sfc_device.h"

static const im_sfc_device_config_t s_board_sfc_config = {
    .board = {
        .sample_delay_init = 4U,
        .sample_delay_work = 5U,
        .ce_inactive_level = HAL_SFC_LEVEL_HIGH,
        .hold_inactive_level = HAL_SFC_LEVEL_HIGH,
        .wp_inactive_level = HAL_SFC_LEVEL_HIGH,
    },
    .clock_rate_hz = 0U,
    .param_offset = 0U,
};

error_code_t board_sfc_register_devices(void)
{
    error_code_t ret = im_sfc_device_register(IM_SFC_DEVICE_ID_DEFAULT,
                                              &s_board_sfc_config);

    return (ret == IM_ERR_ALREADY_REGISTERED) ? IM_OK : ret;
}
