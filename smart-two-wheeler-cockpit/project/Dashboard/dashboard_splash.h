#ifndef DASHBOARD_SPLASH_H
#define DASHBOARD_SPLASH_H

#include <stdbool.h>

#include "im_error.h"

/** Play the SD-card boot animation and restore the native dashboard frame. */
error_code_t dashboard_splash_play(void);

/** Keep the panel dark during UI construction until its first frame exists. */
error_code_t dashboard_splash_backlight_set(bool enabled);

#endif /* DASHBOARD_SPLASH_H */
