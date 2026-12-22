/**
 * @file dashboard_tnpu_manager.h
 * @brief Process-wide TNPU ownership for the dashboard command service.
 */
#ifndef DASHBOARD_TNPU_MANAGER_H
#define DASHBOARD_TNPU_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#include "im_error.h"

/*
 * TNPU is a singleton shared by the KWS and palm/gesture inference workers.
 * Only dashboard_command_service owns its lifecycle; inference providers must
 * release their own model and workspace memory without powering TNPU down.
 */
error_code_t dashboard_tnpu_manager_init(void);
void dashboard_tnpu_manager_deinit(void);
bool dashboard_tnpu_manager_is_ready(void);

/**
 * Serialize complete inference sequences across the shared Uranus/TNPU
 * runtime. KWS and Palm each own independent model handles, but the vendor
 * runtime has process-wide model scheduling state and is not safe to execute
 * two model graphs concurrently.
 *
 * @param timeout_ms  Maximum wait in milliseconds.
 * @return true when the caller owns the inference lock.
 */
bool dashboard_tnpu_manager_inference_lock(uint32_t timeout_ms);
void dashboard_tnpu_manager_inference_unlock(void);

#endif /* DASHBOARD_TNPU_MANAGER_H */
