#ifndef DASHBOARD_FS_SD_H
#define DASHBOARD_FS_SD_H

#include "im_error.h"

/** Register LVGL's optional "S:" drive over the mounted SD DFS volume. */
error_code_t dashboard_fs_sd_register(void);

#endif
