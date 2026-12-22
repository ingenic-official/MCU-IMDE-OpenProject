#ifndef DASHBOARD_POWER_SERVICE_H
#define DASHBOARD_POWER_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"

typedef enum {
    DASHBOARD_POWER_OFF = 0,
    DASHBOARD_POWER_BOOTING,
    DASHBOARD_POWER_ACTIVE,
    DASHBOARD_POWER_SHUTTING_DOWN,
    DASHBOARD_POWER_ERROR,
} dashboard_power_state_t;

typedef struct {
    dashboard_power_state_t state;
    bool display_on;
    bool audio_active;
    bool bluetooth_active;
    uint32_t toggle_count;
    int32_t last_error;
} dashboard_power_status_t;

/** Initialise the service in the dark/off state. */
error_code_t dashboard_power_service_start(void);

/** Debounced palm/host/key event: toggle between off and active. */
error_code_t dashboard_power_service_toggle(void);

/** Explicit power request; bypasses trigger debounce for host lifecycle use. */
error_code_t dashboard_power_service_set_active(bool active);

void dashboard_power_service_get_status(dashboard_power_status_t *status);
void dashboard_power_service_deinit(void);

#endif
