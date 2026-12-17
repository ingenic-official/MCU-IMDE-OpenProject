/**
 * @file lv_port_indev.c
 * @brief Direct GT9xx polling port for the G32S105 EVB and LVGL 9.
 *
 * The SDK touch driver is used once to perform its complete reset and probe
 * sequence, then stopped. Its background scan task did not deliver samples on
 * the EVB. LVGL polls the controller directly from its input timer so there is
 * exactly one consumer of register 0x814E.
 */
#include "lv_port_indev.h"

#include <stdbool.h>
#include <stdint.h>

#include "im_i2c_dev.h"
#include "im_log.h"
#include "lvgl.h"
#include "os.h"

#define GT9XX_I2C_TIMEOUT_MS       50U
#define GT9XX_REG_READ_COOR        0x814EU
#define GT9XX_REG_POINT_DATA       0x814FU
#define GT9XX_STATUS_BUFFER_READY  0x80U
#define GT9XX_STATUS_TOUCH_MASK    0x0FU
#define GT9XX_POINT_BYTES          8U

static im_i2c_device_t *s_i2c_device;
static lv_indev_t *s_indev;
static lv_indev_state_t s_state = LV_INDEV_STATE_RELEASED;
static int32_t s_x;
static int32_t s_y;

static volatile bool s_raw_pressed;
static volatile int32_t s_raw_x;
static volatile int32_t s_raw_y;
static volatile uint32_t s_raw_sequence;
static uint32_t s_read_error_count;


static error_code_t gt9xx_read(uint16_t reg, uint8_t *data, size_t len)
{
    const uint8_t address[2] = {
        (uint8_t)(reg >> 8U),
        (uint8_t)(reg & 0xFFU),
    };
    const im_i2c_msg_t msgs[2] = {
        {
            .direction = IM_I2C_DIRECTION_WRITE,
            .write_data = address,
            .read_data = NULL,
            .data_len = sizeof(address),
        },
        {
            .direction = IM_I2C_DIRECTION_READ,
            .write_data = NULL,
            .read_data = data,
            .data_len = len,
        },
    };

    return im_i2c_device_transfer(s_i2c_device, msgs, 2U,
                                  GT9XX_I2C_TIMEOUT_MS);
}

static error_code_t gt9xx_clear_status(void)
{
    const uint8_t frame[3] = {
        (uint8_t)(GT9XX_REG_READ_COOR >> 8U),
        (uint8_t)(GT9XX_REG_READ_COOR & 0xFFU),
        0U,
    };
    const im_i2c_msg_t msg = {
        .direction = IM_I2C_DIRECTION_WRITE,
        .write_data = frame,
        .read_data = NULL,
        .data_len = sizeof(frame),
    };

    return im_i2c_device_transfer(s_i2c_device, &msg, 1U,
                                  GT9XX_I2C_TIMEOUT_MS);
}

static void touch_poll_direct(void)
{
    uint8_t status = 0U;
    uint8_t point[GT9XX_POINT_BYTES];
    const error_code_t read_ret = gt9xx_read(GT9XX_REG_READ_COOR,
                                             &status, 1U);

    if (read_ret != IM_OK) {
        s_read_error_count++;
        if ((s_read_error_count & 0x3FU) == 1U) {
            IM_LOGW("GT9xx direct: status read failed ret=%d",
                    (int)read_ret);
        }
        return;
    }
    s_read_error_count = 0U;

    if ((status & GT9XX_STATUS_BUFFER_READY) == 0U) {
        return;
    }

    if ((status & GT9XX_STATUS_TOUCH_MASK) == 0U) {
        if (s_raw_pressed) {
            s_raw_pressed = false;
            s_state = LV_INDEV_STATE_RELEASED;
            s_raw_sequence++;
            IM_LOGI("GT9xx direct: release");
        }
    } else if (gt9xx_read(GT9XX_REG_POINT_DATA, point,
                          sizeof(point)) == IM_OK) {
        const bool was_pressed = s_raw_pressed;
        const int32_t x = (int32_t)((uint32_t)point[1] |
                                    ((uint32_t)point[2] << 8U));
        const int32_t y = (int32_t)((uint32_t)point[3] |
                                    ((uint32_t)point[4] << 8U));

        s_raw_pressed = true;
        s_state = LV_INDEV_STATE_PRESSED;
        s_x = x;
        s_y = y;
        s_raw_x = x;
        s_raw_y = y;
        s_raw_sequence++;
        if (!was_pressed) {
            IM_LOGI("GT9xx direct: press=(%d,%d) count=%u",
                    (int)x, (int)y,
                    (unsigned)(status & GT9XX_STATUS_TOUCH_MASK));
        }
    } else {
        IM_LOGW("GT9xx direct: point read failed");
        return;
    }

    if (gt9xx_clear_status() != IM_OK) {
        IM_LOGW("GT9xx direct: status clear failed");
    }
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    const uint32_t now = lv_tick_get();

    (void)indev;
    touch_poll_direct();

    data->state = s_state;
    data->point.x = s_x;
    data->point.y = s_y;
    data->timestamp = now;
    data->continue_reading = false;

}

bool lv_port_indev_debug_get(int32_t *x, int32_t *y, uint32_t *sequence)
{
    if ((x == NULL) || (y == NULL) || (sequence == NULL)) {
        return false;
    }
    *x = s_raw_x;
    *y = s_raw_y;
    *sequence = s_raw_sequence;
    return s_raw_pressed;
}

error_code_t lv_port_indev_init(const touch_panel_t *panel,
                                const touch_panel_config_t *config)
{
    error_code_t ret;

    if ((s_i2c_device != NULL) || (panel == NULL) ||
        (panel->ops == NULL) || (panel->ops->init == NULL) ||
        (panel->ops->deinit == NULL) || (config == NULL) ||
        (config->i2c_device == NULL)) {
        return IM_ERR_INVALID_PARAM;
    }

    /*
     * Let the SDK driver own the one-time reset/address-selection probe, then
     * stop its scan task. The board-owned I2C device remains registered.
     */
    ret = panel->ops->init(panel, config);
    if ((ret != IM_OK) && (ret != IM_ERR_ALREADY_REGISTERED)) {
        return ret;
    }
    panel->ops->deinit(panel);
    s_i2c_device = config->i2c_device;

    s_indev = lv_indev_create();
    if (s_indev == NULL) {
        return IM_ERR_NO_MEMORY;
    }

    lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(s_indev, lv_display_get_default());
    lv_indev_set_read_cb(s_indev, touch_read_cb);
    lv_timer_set_period(lv_indev_get_read_timer(s_indev), 10U);

    IM_LOGI("GT9xx direct: LVGL polling at 10ms");

    return IM_OK;
}
