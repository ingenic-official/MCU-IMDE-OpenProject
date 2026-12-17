#ifndef DASHBOARD_SD_H
#define DASHBOARD_SD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "im_error.h"

error_code_t dashboard_sd_start(void);
bool dashboard_sd_is_ready(void);
bool dashboard_sd_mount_path(char *path, size_t path_size);
bool dashboard_sd_wait_ready(uint32_t timeout_ms);
void dashboard_sd_set_fs_drive_ready(bool ready);
bool dashboard_sd_fs_drive_is_ready(void);

#endif
