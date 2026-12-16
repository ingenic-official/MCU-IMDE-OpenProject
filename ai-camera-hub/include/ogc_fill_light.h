/**
 * @file ogc_fill_light.h
 * @brief OpenGestureCam fill light module on the EVB CON3 connector.
 *
 * The selected module uses active-high IRLED (PB23) and WLED (PB26).
 */
#ifndef OGC_FILL_LIGHT_H
#define OGC_FILL_LIGHT_H

#include <stdbool.h>

#include "im_error.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fill-light controls on the CON3 connector. */
typedef enum {
    OGC_FILL_LIGHT_IR = 0, /**< Infrared light */
    OGC_FILL_LIGHT_WHITE,  /**< White light */
} ogc_fill_light_t;

/**
 * @brief Switch one fill light on or off.
 * @param led Fill light to drive.
 * @param on true to drive its control pad high, false to leave it dark.
 * @return IM_OK on success; IM_ERR_INVALID_PARAM for an unknown light, or the
 *         GPIO error.
 * @note Call from task context. Each output is configured on first use.
 */
error_code_t ogc_fill_light_set(ogc_fill_light_t led, bool on);

#ifdef __cplusplus
}
#endif

#endif /* OGC_FILL_LIGHT_H */
