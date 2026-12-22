#ifndef DASHBOARD_DATA_PATHS_H
#define DASHBOARD_DATA_PATHS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Read-only resource filesystem supplied by the SDK app partition layout. */
#define DASHBOARD_FS_ROOT "/fs"
#define DASHBOARD_FS_RAS_ROOT DASHBOARD_FS_ROOT "/RAS"
#define DASHBOARD_FS_THEME_PATH DASHBOARD_FS_RAS_ROOT "/theme-default"
#define DASHBOARD_FS_SPLASH_PATH DASHBOARD_FS_RAS_ROOT "/media/boot"
#define DASHBOARD_FS_AUDIO_PATH DASHBOARD_FS_RAS_ROOT "/media/audio"
#define DASHBOARD_FS_MODEL_PATH DASHBOARD_FS_ROOT "/models"

/** Writable persistent filesystem mounted for runtime configuration. */
#define DASHBOARD_DATA_ROOT "/data"
#define DASHBOARD_DATA_CONFIG_PATH DASHBOARD_DATA_ROOT "/config"

bool dashboard_fs_path_valid(void);
bool dashboard_fs_build_path(char *out, size_t out_size,
                             const char *relative);
bool dashboard_fs_is_regular_file(const char *relative,
                                  uint32_t *size_out);
const char *dashboard_fs_root(void);
bool dashboard_data_path_valid(void);
bool dashboard_data_build_path(char *out, size_t out_size,
                               const char *relative);
const char *dashboard_data_root(void);

#endif
