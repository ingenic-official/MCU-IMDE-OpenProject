/**
 * @file lv_port_i2d.h
 * @brief G32S105 PSRAM A/B test wiring for I2D.
 */
#ifndef G32S105_LV_PORT_I2D_H
#define G32S105_LV_PORT_I2D_H

#include "im_error.h"
#include "im_i2d.h"

#ifdef __cplusplus
extern "C" {
#endif

error_code_t lv_port_i2d_init(im_i2d_config_t *config,
                              im_i2d_t **handle,
                              uint32_t outstanding_limit);
uint32_t lv_port_i2d_outstanding_get(void);

#ifdef __cplusplus
}
#endif

#endif /* G32S105_LV_PORT_I2D_H */
