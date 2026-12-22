#ifndef DASHBOARD_SPLASH_H
#define DASHBOARD_SPLASH_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"

/** Play the filesystem-backed boot animation and restore the native dashboard frame. */
error_code_t dashboard_splash_play(void);

/** Start the optional opening animation without blocking the caller.
 * Repeated calls while a splash task is active return IM_OK. */
error_code_t dashboard_splash_start_async(void);

/** Wait until the opening animation's first frame has reached EOD.
 * Returns early with the task error if setup fails before first-frame commit. */
error_code_t dashboard_splash_wait_first_frame(uint32_t timeout_ms);

/** Request cancellation and wait for the splash task to release resources. */
void dashboard_splash_cancel(void);

/** Probe completion; true when the optional splash task is no longer active. */
bool dashboard_splash_is_active(void);

#endif /* DASHBOARD_SPLASH_H */
