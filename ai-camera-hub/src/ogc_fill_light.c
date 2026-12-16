/**
 * @file ogc_fill_light.c
 * @brief Active-high fill light module attached to CON3 by OpenGestureCam.
 *
 * CON3 exposes IRLED (PB23) and WLED (PB26) control signals. Their active
 * polarity depends on the external LED module. This API assumes active high.
 */
#include "ogc_fill_light.h"

#include "im_gpio.h"
#include "im_log.h"
#include "im_utils.h"

static const im_gpio_signal_t s_leds[] = {
    [OGC_FILL_LIGHT_IR] = IM_GPIO_SIGNAL(IM_GPIO_PORT_B, 23U, true),
    [OGC_FILL_LIGHT_WHITE] = IM_GPIO_SIGNAL(IM_GPIO_PORT_B, 26U, true),
};

static const char *const s_led_names[] = {
    [OGC_FILL_LIGHT_IR] = "IR",
    [OGC_FILL_LIGHT_WHITE] = "white",
};
static bool s_configured[IM_ARRAY_SIZE(s_leds)];

error_code_t ogc_fill_light_set(ogc_fill_light_t led, bool on)
{
    error_code_t ret;

    if ((uint32_t)led >= IM_ARRAY_SIZE(s_leds)) {
        return IM_ERR_INVALID_PARAM;
    }

    if (!s_configured[led]) {
        ret = im_gpio_signal_init(&s_leds[led]);
        if (ret != IM_OK) {
            return ret;
        }
        s_configured[led] = true;
    }
    ret = on ? im_gpio_signal_enable(&s_leds[led])
             : im_gpio_signal_disable(&s_leds[led]);
    if (ret != IM_OK) {
        IM_LOGE("EVB LED: %s %s failed ret=%d", s_led_names[led], on ? "on" : "off", (int)ret);
        return ret;
    }

    IM_LOGI("EVB LED: %s %s", s_led_names[led], on ? "on" : "off");
    return IM_OK;
}
