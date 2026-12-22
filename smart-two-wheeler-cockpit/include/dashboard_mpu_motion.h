#ifndef DASHBOARD_MPU_MOTION_H
#define DASHBOARD_MPU_MOTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DASHBOARD_IMU_TURN_NONE = 0,
    DASHBOARD_IMU_TURN_LEFT,
    DASHBOARD_IMU_TURN_RIGHT,
} dashboard_imu_turn_t;

typedef struct {
    int32_t raw_yaw_dps_x10;
    int32_t corrected_yaw_dps_x10;
    int32_t filtered_yaw_dps_x10;
    int32_t bias_dps_x10;
    int32_t gravity_x_q10;
    int32_t gravity_y_q10;
    int32_t gravity_z_q10;
    int32_t heading_mdeg;
    int32_t candidate_angle_mdeg;
    int32_t vehicle_speed_mmps;
    uint32_t calibration_accel_samples;
    uint32_t calibration_gyro_samples;
    uint32_t calibration_target;
    uint32_t rest_tracking_samples;
    dashboard_imu_turn_t turn;
    dashboard_imu_turn_t candidate_turn;
    uint32_t turn_elapsed_ms;
    bool calibrated;
} dashboard_mpu_motion_status_t;

void dashboard_mpu_motion_init(uint64_t now_us);
void dashboard_mpu_motion_reset(uint64_t now_us);
void dashboard_mpu_motion_update(uint64_t now_us,
                                 int32_t vehicle_speed_mmps,
                                 int16_t accel_x,
                                 int16_t accel_y,
                                 int16_t accel_z,
                                 int32_t gyro_x_dps_x10,
                                 int32_t gyro_y_dps_x10,
                                 int32_t gyro_z_dps_x10);
void dashboard_mpu_motion_invalidate(void);
void dashboard_mpu_motion_get_status(dashboard_mpu_motion_status_t *status);

#endif /* DASHBOARD_MPU_MOTION_H */
