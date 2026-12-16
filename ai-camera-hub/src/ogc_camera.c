/** Camera modules attached to G32S103 EVB CON1 and CON2 by OpenGestureCam. */
#include "ogc_camera.h"
#include "board_pins.h"
#include "im_camera_vic.h"
#include "im_i2c_dev.h"
#include "im_gpio.h"
#include "im_hal_i2c_bus.h"
#include "im_log.h"
#include "im_time.h"
#include "sensor_gc0308.h"
#include "sensor_sc035_mipi.h"

#define CAMERA_I2C_BUS_ID 1U
#define CAMERA_I2C_BUS_NAME "camera-i2c1"
#define CAMERA_I2C_CLOCK_HZ 24000000U
#define CAMERA_I2C_BITRATE_HZ 50000U
#define CAMERA_POWER_SETTLE_MS 50U
#define GC0308_I2C_ADDRESS 0x21U
#define GC0308_I2C_DEVICE_NAME "gc0308-cim1"
#define SC035_MIPI_I2C_ADDRESS 0x30U
#define SC035_MIPI_I2C_DEVICE_NAME "sc035-cim0"

static hal_i2c_init_t s_i2c_init;
static im_i2c_bus_t s_i2c_bus;
static im_i2c_device_t *s_gc0308_device;
static im_i2c_device_t *s_sc035_device;
static bool s_power_enabled;
static bool s_sensor_registered[OGC_CAMERA_COUNT];
static const im_gpio_signal_t s_power = BOARD_CAM_PWR_EN;
static const im_gpio_signal_t s_sc035_xshutdn = BOARD_CIM0_PWDN;

static error_code_t board_camera_gpio_prepare(void)
{
    error_code_t ret;

    /*
     * IMVF/VIC setup may claim the shared camera pins before the first
     * sensor registration. Re-apply the board GPIO functions here so the
     * supply and SC035 XSHUTDN lines remain directly controllable.
     */
    ret = im_gpio_signal_init(&s_power);
    if (ret == IM_OK) {
        ret = im_gpio_signal_init(&s_sc035_xshutdn);
    }
    return ret;
}

static error_code_t board_camera_power_enable(void)
{
    error_code_t ret;

    if (s_power_enabled) {
        return IM_OK;
    }
    ret = board_camera_gpio_prepare();
    if (ret != IM_OK) {
        IM_LOGE("camera: initialize camera GPIOs failed ret=%d", (int)ret);
        return ret;
    }
    ret = im_gpio_signal_enable(&s_power);
    if (ret != IM_OK) {
        IM_LOGE("camera: enable power GPIO failed ret=%d", (int)ret);
        return ret;
    }
    sys_time_delay_ms(CAMERA_POWER_SETTLE_MS);
    s_power_enabled = true;
    return IM_OK;
}

static error_code_t board_camera_i2c_register(void)
{
    error_code_t ret;

    if (s_i2c_bus.is_registered) {
        return IM_OK;
    }

    hal_i2c_struct_init(&s_i2c_init);
    s_i2c_init.i2cx = I2C1;
    s_i2c_init.role = HAL_I2C_ROLE_MASTER;
    s_i2c_init.address_mode = HAL_I2C_ADDRESS_MODE_7BIT;
    s_i2c_init.speed = HAL_I2C_SPEED_STANDARD;
    s_i2c_init.input_clock_hz = CAMERA_I2C_CLOCK_HZ;
    s_i2c_init.bitrate_hz = CAMERA_I2C_BITRATE_HZ;
    s_i2c_init.restart_enable = true;

    ret = im_hal_i2c_bus_register(&s_i2c_bus,
                                  CAMERA_I2C_BUS_ID,
                                  CAMERA_I2C_BUS_NAME,
                                  &s_i2c_init);
    if (ret != IM_OK && ret != IM_ERR_ALREADY_EXISTS) {
        IM_LOGE("camera: register I2C bus failed ret=%d", (int)ret);
        return ret;
    }
    return IM_OK;
}

static error_code_t board_camera_device_get(im_i2c_device_t **device_out,
                                            im_i2c_device_t **cached_device,
                                            uint8_t address,
                                            const char *name)
{
    error_code_t ret;

    if (device_out == NULL || cached_device == NULL) {
        return IM_ERR_INVALID_PARAM;
    }

    ret = board_camera_power_enable();
    if (ret != IM_OK) {
        IM_LOGE("camera: power enable failed ret=%d", (int)ret);
        return ret;
    }
    ret = board_camera_i2c_register();
    if (ret != IM_OK) {
        IM_LOGE("camera: I2C bus setup failed ret=%d", (int)ret);
        return ret;
    }
    if (*cached_device == NULL) {
        ret = im_i2c_device_register(cached_device,
                                     CAMERA_I2C_BUS_ID,
                                     address,
                                     name);
        if (ret != IM_OK) {
            IM_LOGE("camera: register I2C device %s failed ret=%d",
                    name, (int)ret);
            return ret;
        }
    }
    *device_out = *cached_device;
    return IM_OK;
}

static error_code_t board_gc0308_get_i2c_device(im_i2c_device_t **device_out)
{
    return board_camera_device_get(device_out,
                                   &s_gc0308_device,
                                   GC0308_I2C_ADDRESS,
                                   GC0308_I2C_DEVICE_NAME);
}

static error_code_t board_sc035_mipi_get_i2c_device(im_i2c_device_t **device_out)
{
    return board_camera_device_get(device_out,
                                   &s_sc035_device,
                                   SC035_MIPI_I2C_ADDRESS,
                                   SC035_MIPI_I2C_DEVICE_NAME);
}

static error_code_t board_gc0308_configure(camera_sensor_port_config_t *config_out)
{
    im_i2c_device_t *device;
    error_code_t ret;

    if (config_out == NULL) {
        return IM_ERR_INVALID_PARAM;
    }
    ret = board_gc0308_get_i2c_device(&device);
    if (ret != IM_OK) {
        return ret;
    }
    *config_out = (camera_sensor_port_config_t){
        .i2c_device = device,
        .power_enable_signal = IM_GPIO_SIGNAL(IM_GPIO_PORT_INVALID, 0U, false),
        .reset_signal = BOARD_CIM1_RST,
        .standby_signal = BOARD_CIM1_PWDN,
        .mclk_hz = 24000000U,
        .mclk_index = OGC_CAMERA_INDEX_CIM1,
    };
    return IM_OK;
}

static error_code_t board_sc035_mipi_configure(camera_sensor_port_config_t *config_out)
{
    im_i2c_device_t *device;
    error_code_t ret;

    if (config_out == NULL) {
        return IM_ERR_INVALID_PARAM;
    }
    ret = board_sc035_mipi_get_i2c_device(&device);
    if (ret != IM_OK) {
        return ret;
    }
    *config_out = (camera_sensor_port_config_t){
        .i2c_device = device,
        /*
         * CON2 exposes only the sensor XSHUTDN control on PB21. The driver
         * applies its reset and standby sequences to this single line.
         */
        .power_enable_signal = IM_GPIO_SIGNAL(IM_GPIO_PORT_INVALID, 0U, false),
        .reset_signal = BOARD_CIM0_PWDN,
        .standby_signal = BOARD_CIM0_PWDN,
        .mclk_hz = 24000000U,
        .mclk_index = OGC_CAMERA_INDEX_CIM0,
    };
    return IM_OK;
}

error_code_t ogc_camera_register(uint32_t camera_index)
{
    camera_sensor_ops_t sensor_ops;
    camera_sensor_port_config_t port_config;
    error_code_t ret;

    if (camera_index >= OGC_CAMERA_COUNT) {
        return IM_ERR_INVALID_PARAM;
    }
    if (s_sensor_registered[camera_index]) {
        return IM_OK;
    }

    if (camera_index == OGC_CAMERA_INDEX_CIM0) {
        sc035_mipi_get_sensor_ops(&sensor_ops);
        ret = board_sc035_mipi_configure(&port_config);
        if (ret != IM_OK) {
            IM_LOGE("camera: configure SC035 port failed ret=%d",
                    (int)ret);
            return ret;
        }
    } else {
        ret = gc0308_dvp_get_sensor_ops(0U, &sensor_ops);
        if (ret != IM_OK) {
            IM_LOGE("camera: load GC0308 sensor ops failed ret=%d",
                    (int)ret);
            return ret;
        }
        if (ret == IM_OK) {
            ret = board_gc0308_configure(&port_config);
            if (ret != IM_OK) {
                IM_LOGE("camera: configure GC0308 port failed ret=%d",
                        (int)ret);
                return ret;
            }
        }
    }
    if (ret != IM_OK) {
        IM_LOGE("camera: configure port failed ret=%d", (int)ret);
        return ret;
    }

    ret = camera_register_device(camera_index, &sensor_ops, &port_config);
    if ((ret != IM_OK) && (ret != IM_ERR_ALREADY_REGISTERED)) {
        IM_LOGE("camera: sensor register index=%u failed ret=%d",
                (unsigned int)camera_index, (int)ret);
        return ret;
    }
    if (ret == IM_ERR_ALREADY_REGISTERED) {
        ret = IM_OK;
    }
    if (ret == IM_OK) {
        s_sensor_registered[camera_index] = true;
    }
    return ret;
}
