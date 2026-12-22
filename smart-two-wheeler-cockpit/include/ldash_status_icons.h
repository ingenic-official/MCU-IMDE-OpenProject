#ifndef LDASH_STATUS_ICONS_H
#define LDASH_STATUS_ICONS_H

#include "lvgl.h"

typedef struct {
    const char *name;
    uint32_t color;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} ldash_status_icon_t;

enum {
    LDASH_STATUS_TURN_LEFT = 0,
    LDASH_STATUS_TURN_RIGHT,
    LDASH_STATUS_BLUETOOTH,
    LDASH_STATUS_GPS,
    LDASH_STATUS_BATTERY_LOW,
    LDASH_STATUS_BATTERY_CHARGE,
    LDASH_STATUS_BATTERY_TEMP,
    LDASH_STATUS_TYRE_PRESSURE,
    LDASH_STATUS_ABS_FAULT,
    LDASH_STATUS_ABS_OFF,
    LDASH_STATUS_TRACTION_CONTROL,
    LDASH_STATUS_HIGH_BEAM,
    LDASH_STATUS_COUNT,
};

extern const ldash_status_icon_t ldash_status_icons[LDASH_STATUS_COUNT];
extern const lv_image_dsc_t * const
    ldash_status_icon_images[LDASH_STATUS_COUNT];

#endif
