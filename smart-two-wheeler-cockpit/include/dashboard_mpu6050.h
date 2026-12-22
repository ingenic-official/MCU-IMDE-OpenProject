#ifndef DASHBOARD_MPU6050_H
#define DASHBOARD_MPU6050_H

#include <stdbool.h>
#include <stdint.h>

#include "dashboard_mpu_motion.h"

typedef struct {
    bool initialized;
    bool calibrated;
    bool healthy;
    uint8_t address;
    uint8_t who_am_i;
    int32_t yaw_rate_dps;
    int32_t raw_x_dps_x10;
    int32_t raw_y_dps_x10;
    int32_t raw_z_dps_x10;
    int32_t bias_dps_x10;
    int32_t corrected_dps_x10;
    uint32_t calibration_samples;
    uint32_t sample_count;
    uint32_t errors;
    int32_t last_error;
    dashboard_imu_turn_t turn;
    dashboard_imu_turn_t candidate_turn;
    uint32_t turn_elapsed_ms;
    int32_t gravity_x_q10;
    int32_t gravity_y_q10;
    int32_t gravity_z_q10;
    int32_t heading_mdeg;
    int32_t candidate_angle_mdeg;
    int32_t vehicle_speed_mmps;
    uint32_t calibration_accel_samples;
    uint32_t calibration_gyro_samples;
    uint32_t rest_tracking_samples;
} dashboard_imu_status_t;

void dashboard_mpu6050_init(uint64_t now_us);
void dashboard_mpu6050_poll(uint64_t now_us, int32_t vehicle_speed_mmps);
void dashboard_mpu6050_get_status(dashboard_imu_status_t *status);

#endif /* DASHBOARD_MPU6050_H */
