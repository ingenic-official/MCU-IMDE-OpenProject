#ifndef DASHBOARD_COMMAND_SERVICE_H
#define DASHBOARD_COMMAND_SERVICE_H

#include "im_error.h"

/**
 * Start the product command service.
 *
 * It is the single callback context for KWS and palm events and dispatches
 * them through the power worker. Fixed-wake-word deployments use the default
 * "小飞小飞" phrase; replacement vocabulary only changes the KWS provider.
 */
error_code_t dashboard_command_service_start(void);
void dashboard_command_service_deinit(void);

#endif /* DASHBOARD_COMMAND_SERVICE_H */
