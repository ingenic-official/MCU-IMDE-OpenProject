/**
 * @file board_pinmux.c
 * @brief Pin mux for the G32S105 EVB.
 */
#include "bsp_pinmux.h"

#include "im_config.h"
#include "im_gpio.h"
#include "im_utils.h"

static const im_gpio_pinmux_config_t s_board_pinmux[] = {
    /* Hold the panel in reset; leave LCD_3V3 and the backlight off. */
    IM_GPIO_PINMUX_CONFIG("LCD_RST",
                           IM_GPIO_PORT_A, 2U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("LCD_PWR",
                           IM_GPIO_PORT_A, 3U, IM_GPIO_FUNCTION_OUTPUT_HIGH,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("BL_MIPI",
                           IM_GPIO_PORT_A, 4U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("LCD_TE",
                           IM_GPIO_PORT_A, 11U, IM_GPIO_FUNCTION_INPUT,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    /* PA18 powers the single camera; leave the amplifier and eFuse supply off. */
    IM_GPIO_PINMUX_CONFIG("CAM_PWR",
                           IM_GPIO_PORT_A, 18U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("SPK_EN",
                           IM_GPIO_PORT_A, 19U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("EFUSE_EN",
                           IM_GPIO_PORT_A, 21U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),

    /* SFC NAND uses PB00-PB05. */
    IM_GPIO_PINMUX_CONFIG("SFC_CLK",
                           IM_GPIO_PORT_B, 0U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("SFC_CE",
                           IM_GPIO_PORT_B, 1U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("SFC_D0_DT",
                           IM_GPIO_PORT_B, 2U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("SFC_D1_DR",
                           IM_GPIO_PORT_B, 3U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("SFC_D2_WP",
                           IM_GPIO_PORT_B, 4U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("SFC_D3_HOLD",
                           IM_GPIO_PORT_B, 5U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),

    /* SKW6621 combo radio on MSC1 (PA23-PA28), per EVB V1.1 sheet 08. */
    IM_GPIO_PINMUX_CONFIG("MSC1_CLK",
                           IM_GPIO_PORT_A, 23U, IM_GPIO_FUNCTION_1,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_HIGH,
                           IM_GPIO_DRIVE_STRENGTH_20MA, false),
    IM_GPIO_PINMUX_CONFIG("MSC1_CMD",
                           IM_GPIO_PORT_A, 24U, IM_GPIO_FUNCTION_1,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_HIGH,
                           IM_GPIO_DRIVE_STRENGTH_20MA, false),
    IM_GPIO_PINMUX_CONFIG("MSC1_D0",
                           IM_GPIO_PORT_A, 25U, IM_GPIO_FUNCTION_1,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_HIGH,
                           IM_GPIO_DRIVE_STRENGTH_20MA, false),
    IM_GPIO_PINMUX_CONFIG("MSC1_D1",
                           IM_GPIO_PORT_A, 26U, IM_GPIO_FUNCTION_1,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_HIGH,
                           IM_GPIO_DRIVE_STRENGTH_20MA, false),
    IM_GPIO_PINMUX_CONFIG("MSC1_D2",
                           IM_GPIO_PORT_A, 27U, IM_GPIO_FUNCTION_1,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_HIGH,
                           IM_GPIO_DRIVE_STRENGTH_20MA, false),
    IM_GPIO_PINMUX_CONFIG("MSC1_D3",
                           IM_GPIO_PORT_A, 28U, IM_GPIO_FUNCTION_1,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_HIGH,
                           IM_GPIO_DRIVE_STRENGTH_20MA, false),

    /*
     * PD02 drives Q1, the active-low load switch from VCC_3V3 to the module's
     * VDD_3V3. Initialize high so the module stays off until the wireless
     * power sequence enables it. WIFI_CS is a host output; the two wake nets
     * are radio outputs, so their SoC pads must remain high-impedance inputs.
     */
    IM_GPIO_PINMUX_CONFIG("WL_WAKE_HOST",
                           IM_GPIO_PORT_D, 0U, IM_GPIO_FUNCTION_INPUT,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("WIFI_CS",
                           IM_GPIO_PORT_D, 1U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("WIFI_POWER_EN",
                           IM_GPIO_PORT_D, 2U, IM_GPIO_FUNCTION_OUTPUT_HIGH,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("BT_WAKE_HOST",
                           IM_GPIO_PORT_D, 3U, IM_GPIO_FUNCTION_INPUT,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),

    /* The single MIPI camera uses I2C1; leave its differential RX pads in MIPI mode. */
    IM_GPIO_PINMUX_CONFIG("CIM0_MCLK",
                           IM_GPIO_PORT_B, 20U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("CIM0_SDA",
                           IM_GPIO_PORT_B, 24U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("CIM0_SCK",
                           IM_GPIO_PORT_B, 25U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("CIM0_PD",
                           IM_GPIO_PORT_B, 27U, IM_GPIO_FUNCTION_OUTPUT_LOW,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("PWMA",
                           IM_GPIO_PORT_C, 15U, IM_GPIO_FUNCTION_2,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),

    IM_GPIO_PINMUX_CONFIG("UART0_RXD",
                           IM_GPIO_PORT_D, 8U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
    IM_GPIO_PINMUX_CONFIG("UART0_TXD",
                           IM_GPIO_PORT_D, 9U, IM_GPIO_FUNCTION_0,
                           IM_GPIO_PULL_NONE, IM_GPIO_SLEW_LOW,
                           IM_GPIO_DRIVE_STRENGTH_10MA, false),
};

error_code_t bsp_pinmux_init(void)
{
    return im_gpio_apply_pinmux(s_board_pinmux,
                                IM_ARRAY_SIZE(s_board_pinmux));
}
