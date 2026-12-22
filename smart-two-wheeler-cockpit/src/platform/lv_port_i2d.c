/**
 * @file lv_port_i2d.c
 * @brief PSRAM A/B test wiring for I2D's bounded read outstanding.
 */
#include "lv_port_i2d.h"

#include "im_i2d.h"
#include "ll_i2d.h"

error_code_t lv_port_i2d_init(im_i2d_config_t *config,
                              im_i2d_t **handle,
                              uint32_t outstanding_limit)
{
    if ((config == NULL) || (handle == NULL) ||
        (outstanding_limit < 1U) || (outstanding_limit > 255U)) {
        return IM_ERR_INVALID_PARAM;
    }

    im_i2d_config_struct_init(config);
    config->instance = IM_I2D_INSTANCE_0;
    config->hal_init.outstanding_limit = outstanding_limit;
    config->hal_init.outstanding_irq_enable = false;
    /*
     * The LVGL display port owns cache maintenance: it cleans each rendered
     * source rectangle and prepares the off-screen destination once before an
     * I2D copy. Letting I2D repeat the same L1/L2 maintenance here made every
     * DIRECT sync touch the PSRAM backing range several times.
     */
    config->manage_cache = false;
    return im_i2d_init(handle, config);
}

uint32_t lv_port_i2d_outstanding_get(void)
{
    return ll_i2d_get_outstanding(I2D) & I2D_OUTSTANDING_LIMIT_MASK;
}
