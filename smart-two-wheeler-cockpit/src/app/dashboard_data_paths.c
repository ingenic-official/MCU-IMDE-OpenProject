#include "dashboard_data_paths.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "dfs_posix.h"
#include "im_log.h"

static bool s_fs_ready;
static bool s_data_ready;

bool dashboard_fs_path_valid(void)
{
    struct stat st;

    if (s_fs_ready) {
        return true;
    }
    if ((stat(DASHBOARD_FS_ROOT, &st) != 0) || !S_ISDIR(st.st_mode)) {
        return false;
    }
    s_fs_ready = true;
    IM_LOGI("Dashboard: /fs filesystem ready");
    return true;
}

bool dashboard_fs_build_path(char *out, size_t out_size,
                             const char *relative)
{
    const size_t root_len = sizeof(DASHBOARD_FS_ROOT) - 1U;
    size_t rel_len;
    int written;

    if ((out == NULL) || (out_size == 0U) || (relative == NULL)) {
        return false;
    }
    if (!dashboard_fs_path_valid()) {
        return false;
    }
    while (*relative == '/') {
        relative++;
    }
    rel_len = strlen(relative);
    if (rel_len == 0U) {
        written = snprintf(out, out_size, "%s", DASHBOARD_FS_ROOT);
    } else {
        if (rel_len + root_len + 2U > out_size) {
            return false;
        }
        written = snprintf(out, out_size, "%s/%s",
                           DASHBOARD_FS_ROOT, relative);
    }
    return (written > 0) && ((size_t)written < out_size);
}

const char *dashboard_fs_root(void)
{
    return DASHBOARD_FS_ROOT;
}

bool dashboard_fs_is_regular_file(const char *relative,
                                  uint32_t *size_out)
{
    struct stat status;
    char path[DFS_PATH_MAX];

    if (!dashboard_fs_build_path(path, sizeof(path), relative)) {
        return false;
    }
    if ((stat(path, &status) != 0) || !S_ISREG(status.st_mode)) {
        return false;
    }
    if (size_out != NULL) {
        *size_out = (uint32_t)status.st_size;
    }
    return true;
}

bool dashboard_data_path_valid(void)
{
    struct stat st;

    if (s_data_ready) {
        return true;
    }
    if ((stat(DASHBOARD_DATA_ROOT, &st) != 0) || !S_ISDIR(st.st_mode)) {
        return false;
    }
    s_data_ready = true;
    IM_LOGI("Dashboard: /data filesystem ready");
    return true;
}

bool dashboard_data_build_path(char *out, size_t out_size,
                               const char *relative)
{
    size_t rel_len;
    int written;

    if ((out == NULL) || (out_size == 0U) || (relative == NULL)) {
        return false;
    }
    if (!dashboard_data_path_valid()) {
        return false;
    }
    while (*relative == '/') {
        relative++;
    }
    rel_len = strlen(relative);
    if (rel_len == 0U) {
        written = snprintf(out, out_size, "%s", DASHBOARD_DATA_ROOT);
    } else {
        if (rel_len + sizeof(DASHBOARD_DATA_ROOT) + 1U > out_size) {
            return false;
        }
        written = snprintf(out, out_size, "%s/%s",
                           DASHBOARD_DATA_ROOT, relative);
    }
    return (written > 0) && ((size_t)written < out_size);
}

const char *dashboard_data_root(void)
{
    return DASHBOARD_DATA_ROOT;
}
