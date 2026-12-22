#include "dashboard_mpu6050.h"

#include <stddef.h>

#include "hal_gpio.h"
#include "im_gpio.h"
#include "im_gpio_i2c.h"
#include "im_error.h"
#include "im_time.h"

#define MPU6050_ADDR_PRIMARY       0x68U
#define MPU6050_ADDR_ALTERNATE     0x69U
#define MPU6050_REG_SMPLRT_DIV     0x19U
#define MPU6050_REG_CONFIG         0x1AU
#define MPU6050_REG_GYRO_CONFIG    0x1BU
#define MPU6050_REG_ACCEL_CONFIG   0x1CU
#define MPU6050_REG_DATA_START     0x3BU
#define MPU6050_REG_PWR_MGMT_1     0x6BU
#define MPU6050_REG_WHO_AM_I       0x75U
#define MPU6050_WHO_AM_I_VALUE     0x68U

#define MPU6050_SAMPLE_PERIOD_US   20000ULL
#define MPU6050_UNHEALTHY_US 100000ULL
#define MPU6050_RECOVER_PERIOD_US 1000000ULL
#define MPU6050_FAULT_READS 5U

typedef struct {
    im_gpio_i2c_t bus;
    bool bus_requested;
    bool bus_initialized;
    bool initialized;
    bool calibrating;
    bool healthy;
    bool bus_ready;
    error_code_t init_error;
    error_code_t transfer_error;
    uint8_t address;
    uint8_t who_am_i;
    uint32_t sample_count;
    uint32_t errors;
    uint32_t consecutive_failures;
    uint64_t next_sample_us;
    uint64_t last_sample_us;
    uint64_t recovery_retry_us;
    int32_t raw_x_dps_x10;
    int32_t raw_y_dps_x10;
    int32_t raw_z_dps_x10;
    dashboard_mpu_motion_status_t motion;
} mpu6050_state_t;

static mpu6050_state_t s_mpu;

static error_code_t pin_request(im_gpio_port_t port, uint8_t pin)
{
    return im_gpio_request_pin(port, pin, "mpu6050-soft-i2c");
}

static error_code_t pin_release(im_gpio_port_t port, uint8_t pin)
{
    return im_gpio_release_pin(port, pin);
}

static error_code_t gpio_i2c_pin_init(im_gpio_port_t port, uint8_t pin)
{
    im_gpio_pin_config_t config = {
        .port = port,
        .pin_index = pin,
        .function = IM_GPIO_FUNCTION_INPUT,
        .pull = IM_GPIO_PULL_UP,
        .slew = IM_GPIO_SLEW_LOW,
        .drive_strength = IM_GPIO_DRIVE_STRENGTH_10MA,
        .schmitt = true,
    };

    return im_gpio_configure_pin(&config);
}

static error_code_t mpu_i2c_write(uint8_t reg, uint8_t value)
{
    const uint8_t data[2] = {reg, value};
    const im_gpio_i2c_msg_t message = {
        .direction = IM_GPIO_I2C_DIRECTION_WRITE,
        .write_data = data,
        .read_data = NULL,
        .data_len = sizeof(data),
    };

    return im_gpio_i2c_master_transfer(&s_mpu.bus, s_mpu.address,
                                      &message, 1U, 5U);
}

static error_code_t mpu_i2c_read(uint8_t reg, uint8_t *data, size_t length)
{
    const im_gpio_i2c_msg_t messages[2] = {
        {
            .direction = IM_GPIO_I2C_DIRECTION_WRITE,
            .write_data = &reg,
            .read_data = NULL,
            .data_len = 1U,
        },
        {
            .direction = IM_GPIO_I2C_DIRECTION_READ,
            .write_data = NULL,
            .read_data = data,
            .data_len = length,
        },
    };

    return im_gpio_i2c_master_transfer(&s_mpu.bus, s_mpu.address,
                                      messages, 2U, 5U);
}

static error_code_t mpu_start(uint64_t now_us)
{
    error_code_t ret;
    uint8_t value;
    uint8_t addresses[] = {MPU6050_ADDR_PRIMARY, MPU6050_ADDR_ALTERNATE};

    if (!s_mpu.bus_initialized) {
        if (!s_mpu.bus_requested) {
            ret = pin_request(IM_GPIO_PORT_A, 0U);
            if (ret != IM_OK) {
                return ret;
            }
            ret = pin_request(IM_GPIO_PORT_A, 1U);
            if (ret != IM_OK) {
                (void)pin_release(IM_GPIO_PORT_A, 0U);
                return ret;
            }
            ret = gpio_i2c_pin_init(IM_GPIO_PORT_A, 0U);
            if (ret == IM_OK) {
                ret = gpio_i2c_pin_init(IM_GPIO_PORT_A, 1U);
            }
            if (ret != IM_OK) {
                (void)pin_release(IM_GPIO_PORT_A, 0U);
                (void)pin_release(IM_GPIO_PORT_A, 1U);
                return ret;
            }
            s_mpu.bus_requested = true;
        }

        im_gpio_i2c_struct_init(&s_mpu.bus);
        s_mpu.bus.scl_gpiox = hal_gpio_get_port(HAL_GPIO_PORT_A);
        s_mpu.bus.scl_pin_mask = GPIO_PIN_0;
        s_mpu.bus.sda_gpiox = hal_gpio_get_port(HAL_GPIO_PORT_A);
        s_mpu.bus.sda_pin_mask = GPIO_PIN_1;
        s_mpu.bus.bitrate_hz = 100000U;
        s_mpu.bus.clock_stretch_timeout_us = 1000U;
        ret = im_gpio_i2c_init(&s_mpu.bus);
        if (ret != IM_OK) {
            return ret;
        }
        s_mpu.bus_initialized = true;
    }

    s_mpu.address = 0U;
    for (size_t i = 0U; i < sizeof(addresses) / sizeof(addresses[0]); i++) {
        s_mpu.address = addresses[i];
        ret = mpu_i2c_read(MPU6050_REG_WHO_AM_I, &value, 1U);
        if (ret == IM_OK && value == MPU6050_WHO_AM_I_VALUE) {
            s_mpu.who_am_i = value;
            break;
        }
        s_mpu.who_am_i = ret == IM_OK ? value : 0U;
        s_mpu.address = 0U;
    }
    if (s_mpu.address == 0U) {
        return IM_ERR_NOT_FOUND;
    }

    /* Wake in PLL mode, ±500 dps, 42 Hz DLPF, 50 Hz software cadence. */
    ret = mpu_i2c_write(MPU6050_REG_PWR_MGMT_1, 0x01U);
    if (ret == IM_OK) {
        ret = mpu_i2c_write(MPU6050_REG_SMPLRT_DIV, 4U);
    }
    if (ret == IM_OK) {
        ret = mpu_i2c_write(MPU6050_REG_CONFIG, 0x03U);
    }
    if (ret == IM_OK) {
        ret = mpu_i2c_write(MPU6050_REG_GYRO_CONFIG, 0x08U);
    }
    if (ret == IM_OK) {
        ret = mpu_i2c_write(MPU6050_REG_ACCEL_CONFIG, 0x00U);
    }
    if (ret != IM_OK) {
        return ret;
    }
    s_mpu.initialized = true;
    s_mpu.bus_ready = true;
    s_mpu.init_error = IM_OK;
    s_mpu.transfer_error = IM_OK;
    s_mpu.calibrating = true;
    s_mpu.consecutive_failures = 0U;
    dashboard_mpu_motion_reset(now_us);
    s_mpu.healthy = false;
    return IM_OK;
}

static int16_t be16(const uint8_t *data)
{
    return (int16_t)((uint16_t)data[0] << 8U | data[1]);
}

static int32_t gyro_axis_dps_x10(const uint8_t *data, size_t offset)
{
    /*
     * Data order is AX, AY, AZ, TEMP, GX, GY, GZ. At ±500 dps one LSB is
     * 65.5 mdps, so dps_x10 = raw * 10 / 65.5 = raw * 20 / 131.
     */
    const int32_t raw = be16(&data[offset]);
    return (raw * 20) / 131;
}

void dashboard_mpu6050_init(uint64_t now_us)
{
    s_mpu.next_sample_us = now_us;
    s_mpu.recovery_retry_us = now_us;
    s_mpu.initialized = false;
    s_mpu.calibrating = false;
    s_mpu.healthy = false;
    s_mpu.sample_count = 0U;
    s_mpu.errors = 0U;
    s_mpu.consecutive_failures = 0U;
    s_mpu.last_sample_us = now_us;
    s_mpu.raw_x_dps_x10 = 0;
    s_mpu.raw_y_dps_x10 = 0;
    s_mpu.raw_z_dps_x10 = 0;
    dashboard_mpu_motion_reset(now_us);
    s_mpu.init_error = IM_OK;
    s_mpu.transfer_error = IM_OK;
}

void dashboard_mpu6050_poll(uint64_t now_us, int32_t vehicle_speed_mmps)
{
    uint64_t next_sample_us;

    if ((!s_mpu.initialized) && now_us < s_mpu.recovery_retry_us) {
        return;
    }
    if ((!s_mpu.initialized) || now_us >= s_mpu.next_sample_us) {
        uint8_t data[14];
        error_code_t ret;

        if (!s_mpu.initialized) {
            ret = mpu_start(now_us);
            s_mpu.bus_ready = s_mpu.bus_initialized;
            s_mpu.init_error = ret;
            if (ret != IM_OK) {
                s_mpu.errors++;
                s_mpu.recovery_retry_us =
                    now_us + MPU6050_RECOVER_PERIOD_US;
                return;
            }
        }
        ret = mpu_i2c_read(MPU6050_REG_DATA_START, data, sizeof(data));
        if (ret != IM_OK) {
            s_mpu.errors++;
            s_mpu.transfer_error = ret;
            s_mpu.consecutive_failures++;
            if (s_mpu.consecutive_failures >= MPU6050_FAULT_READS) {
                /*
                 * Five failed 50 Hz reads are 100 ms without a valid sample.
                 * Drop the configured state so recovery performs full address
                 * probing, WHO_AM_I validation, register setup, and a fresh
                 * calibration window instead of trusting the old bias.
                 */
                (void)im_gpio_i2c_recover(&s_mpu.bus, 5U);
                s_mpu.initialized = false;
                s_mpu.raw_x_dps_x10 = 0;
                s_mpu.raw_y_dps_x10 = 0;
                s_mpu.raw_z_dps_x10 = 0;
                dashboard_mpu_motion_invalidate();
                s_mpu.healthy = false;
                s_mpu.recovery_retry_us = now_us + 200000ULL;
            }
            if ((now_us - s_mpu.last_sample_us) >= MPU6050_UNHEALTHY_US) {
                s_mpu.healthy = false;
            }
            s_mpu.next_sample_us = now_us + MPU6050_SAMPLE_PERIOD_US;
            return;
        }
        s_mpu.last_sample_us = now_us;
        s_mpu.consecutive_failures = 0U;
        s_mpu.sample_count++;
        s_mpu.raw_x_dps_x10 = gyro_axis_dps_x10(data, 8U);
        s_mpu.raw_y_dps_x10 = gyro_axis_dps_x10(data, 10U);
        s_mpu.raw_z_dps_x10 = gyro_axis_dps_x10(data, 12U);
        dashboard_mpu_motion_update(now_us,
                                    vehicle_speed_mmps,
                                    be16(&data[0]),
                                    be16(&data[2]),
                                    be16(&data[4]),
                                    s_mpu.raw_x_dps_x10,
                                    s_mpu.raw_y_dps_x10,
                                    s_mpu.raw_z_dps_x10);
        dashboard_mpu_motion_get_status(&s_mpu.motion);
        s_mpu.calibrating = !s_mpu.motion.calibrated;
        s_mpu.healthy = s_mpu.initialized && s_mpu.motion.calibrated;
        s_mpu.transfer_error = IM_OK;
        next_sample_us = s_mpu.next_sample_us + MPU6050_SAMPLE_PERIOD_US;
        s_mpu.next_sample_us = next_sample_us > now_us ?
            next_sample_us : now_us + MPU6050_SAMPLE_PERIOD_US;
    }
}

void dashboard_mpu6050_get_status(dashboard_imu_status_t *status)
{
    if (status == NULL) {
        return;
    }
    status->initialized = s_mpu.initialized;
    dashboard_mpu_motion_get_status(&s_mpu.motion);
    status->calibrated = s_mpu.initialized && s_mpu.motion.calibrated;
    status->healthy = s_mpu.healthy;
    status->address = s_mpu.address;
    status->who_am_i = s_mpu.who_am_i;
    status->yaw_rate_dps = s_mpu.motion.filtered_yaw_dps_x10 / 10;
    status->raw_x_dps_x10 = s_mpu.raw_x_dps_x10;
    status->raw_y_dps_x10 = s_mpu.raw_y_dps_x10;
    status->raw_z_dps_x10 = s_mpu.raw_z_dps_x10;
    status->bias_dps_x10 = s_mpu.motion.bias_dps_x10;
    status->corrected_dps_x10 = s_mpu.motion.corrected_yaw_dps_x10;
    status->calibration_samples =
        s_mpu.motion.calibration_gyro_samples != 0U ?
            s_mpu.motion.calibration_gyro_samples :
            s_mpu.motion.calibration_accel_samples;
    status->sample_count = s_mpu.sample_count;
    status->errors = s_mpu.errors;
    status->last_error = s_mpu.init_error != IM_OK ?
        s_mpu.init_error : s_mpu.transfer_error;
    status->turn = s_mpu.motion.turn;
    status->candidate_turn = s_mpu.motion.candidate_turn;
    status->turn_elapsed_ms = s_mpu.motion.turn_elapsed_ms;
    status->gravity_x_q10 = s_mpu.motion.gravity_x_q10;
    status->gravity_y_q10 = s_mpu.motion.gravity_y_q10;
    status->gravity_z_q10 = s_mpu.motion.gravity_z_q10;
    status->heading_mdeg = s_mpu.motion.heading_mdeg;
    status->candidate_angle_mdeg = s_mpu.motion.candidate_angle_mdeg;
    status->vehicle_speed_mmps = s_mpu.motion.vehicle_speed_mmps;
    status->calibration_accel_samples =
        s_mpu.motion.calibration_accel_samples;
    status->calibration_gyro_samples =
        s_mpu.motion.calibration_gyro_samples;
    status->rest_tracking_samples =
        s_mpu.motion.rest_tracking_samples;
}

