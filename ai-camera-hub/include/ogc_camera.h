/** Camera modules used by OpenGestureCam. */
#ifndef OGC_CAMERA_H
#define OGC_CAMERA_H

#include <stdint.h>

#include "im_error.h"

#define OGC_CAMERA_INDEX_CIM0 0U
#define OGC_CAMERA_INDEX_CIM1 1U
#define OGC_CAMERA_COUNT 2U

/** Register a project's sensor on its camera port before IMVF opens it. */
error_code_t ogc_camera_register(uint32_t camera_index);

#endif /* OGC_CAMERA_H */
