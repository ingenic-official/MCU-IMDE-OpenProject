/**
 * @file ogc_uvc_service.h
 * @brief Dual-camera UVC service and diagnostic preview API.
 */
#ifndef OPEN_GESTURE_CAM_UVC_SERVICE_H
#define OPEN_GESTURE_CAM_UVC_SERVICE_H

#include <stdbool.h>
#include <stddef.h>

#include "im_error.h"

typedef enum {
    OGC_UVC_MODE_DUAL = 0,
    OGC_UVC_MODE_CIM0,
    OGC_UVC_MODE_CIM1,
} ogc_uvc_mode_t;

error_code_t ogc_uvc_start(ogc_uvc_mode_t mode);
void ogc_uvc_stop(void);
bool ogc_uvc_background_active(void);
bool ogc_uvc_worker_failed(void);
void ogc_uvc_poll(void);
void ogc_uvc_status(char *buffer, size_t capacity);
error_code_t ogc_uvc_preview_start(void);
void ogc_uvc_preview_stop(void);

#endif /* OPEN_GESTURE_CAM_UVC_SERVICE_H */
