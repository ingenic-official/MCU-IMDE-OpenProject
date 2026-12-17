#include "dashboard_mpu_motion.h"

#include <stddef.h>

#define MPU_MOTION_CAL_ACCEL_SAMPLES 100U
#define MPU_MOTION_CAL_GYRO_SAMPLES 128U
#define MPU_MOTION_CAL_GYRO_TRIM 16U

#define MPU_MOTION_ACCEL_MIN_RAW 11000
#define MPU_MOTION_ACCEL_MAX_RAW 23000
#define MPU_MOTION_CAL_SPREAD_DPS_X10 40

#define MPU_MOTION_ARM_DPS_X10 40
#define MPU_MOTION_ENTER_RATE_DPS_X10 50
#define MPU_MOTION_RELEASE_RATE_DPS_X10 25
#define MPU_MOTION_DEADBAND_DPS_X10 10
#define MPU_MOTION_RATE_DIRECTION_DPS_X10 20
#define MPU_MOTION_ENTER_ANGLE_MDEG 6000
#define MPU_MOTION_RELEASE_ANGLE_MDEG 3000
#define MPU_MOTION_FILTER_SHIFT 2U

#define MPU_MOTION_ENTER_CONFIRM_US 300000ULL
#define MPU_MOTION_RELEASE_CONFIRM_US 350000ULL
#define MPU_MOTION_MIN_HOLD_US 500000ULL
#define MPU_MOTION_OPPOSITE_CONFIRM_US 250000ULL
#define MPU_MOTION_OPPOSITE_ANGLE_MDEG 6000

#define MPU_MOTION_REST_BAND_DPS_X10 40
#define MPU_MOTION_REST_CONFIRM_SAMPLES 50U
#define MPU_MOTION_BIAS_TRACK_DIVISOR 256
#define MPU_MOTION_HEADING_LIMIT_MDEG 180000
#define MPU_MOTION_MAX_TURN_US 3000000ULL

#ifndef MPU_MOTION_YAW_SIGN
/*
 * Bench installation (2026-12-15):
 *   sensor X is the in-screen vertical axis and is normal to the wide edge;
 *   sensor Y is the in-screen horizontal axis and is normal to the narrow edge;
 *   sensor Z is the screen normal.
 *
 * On this bench the screen faces the rider and the motion to detect is
 * rotation in the screen plane. The yaw input is therefore gyro Z directly;
 * the accelerometer remains part of startup-stability and tilt diagnostics,
 * but must not project the turn signal back onto the gravity axis. Positive Z
 * is mapped to RIGHT by default and must be checked with a clockwise rotation.
 */
#define MPU_MOTION_YAW_SIGN 1
#endif

typedef enum {
    MOTION_CAL_ACCEL = 0,
    MOTION_CAL_GYRO,
    MOTION_CAL_READY,
} motion_calibration_phase_t;

typedef struct {
    uint64_t last_sample_us;
    motion_calibration_phase_t calibration_phase;
    int64_t accel_sum[3];
    int16_t accel_min[3];
    int16_t accel_max[3];
    int16_t gyro_samples[MPU_MOTION_CAL_GYRO_SAMPLES];
    uint32_t accel_samples;
    uint32_t gyro_samples_count;
    int32_t gravity_q10[3];
    int32_t bias_dps_x10;
    int64_t bias_track_integral;
    int32_t raw_yaw_dps_x10;
    int32_t corrected_yaw_dps_x10;
    int32_t filtered_yaw_dps_x10;
    int32_t median_samples[3];
    uint32_t median_count;
    int32_t heading_mdeg;
    int32_t candidate_origin_heading_mdeg;
    int32_t turn_origin_heading_mdeg;
    uint32_t rest_tracking_samples;
    dashboard_imu_turn_t candidate_turn;
    dashboard_imu_turn_t active_turn;
    dashboard_imu_turn_t pending_turn;
    uint64_t candidate_since_us;
    uint64_t active_since_us;
    uint64_t release_since_us;
    uint64_t opposite_since_us;
    uint64_t pending_since_us;
    int32_t candidate_angle_mdeg;
    int32_t vehicle_speed_mmps;
    bool release_pending;
} motion_state_t;

static motion_state_t s_motion;

static int32_t abs_i32(int32_t value)
{
    return value < 0 ? -value : value;
}

static int32_t round_shift(int32_t value, uint32_t shift)
{
    const int32_t half = (int32_t)(1U << (shift - 1U));

    return value >= 0 ? (value + half) >> shift :
                        -((-value + half) >> shift);
}

static uint32_t integer_sqrt(uint64_t value)
{
    uint64_t result = 0U;
    uint64_t bit = (uint64_t)1U << 62U;

    while (bit > value) {
        bit >>= 2U;
    }
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1U) + bit;
        } else {
            result >>= 1U;
        }
        bit >>= 2U;
    }
    return (uint32_t)result;
}

static void candidate_reset(void)
{
    s_motion.candidate_turn = DASHBOARD_IMU_TURN_NONE;
    s_motion.candidate_since_us = 0U;
    s_motion.candidate_angle_mdeg = 0;
    s_motion.candidate_origin_heading_mdeg = 0;
}

static void pending_reset(void)
{
    s_motion.pending_turn = DASHBOARD_IMU_TURN_NONE;
    s_motion.pending_since_us = 0U;
}

static void release_reset(void)
{
    s_motion.release_pending = false;
    s_motion.release_since_us = 0U;
}

static void opposite_reset(void)
{
    s_motion.opposite_since_us = 0U;
}

static void turn_state_reset(bool reset_heading)
{
    candidate_reset();
    pending_reset();
    release_reset();
    opposite_reset();
    s_motion.active_turn = DASHBOARD_IMU_TURN_NONE;
    s_motion.active_since_us = 0U;
    if (reset_heading) {
        s_motion.heading_mdeg = 0;
        s_motion.candidate_origin_heading_mdeg = 0;
        s_motion.turn_origin_heading_mdeg = 0;
    }
}

static dashboard_imu_turn_t direction_from_rate(int32_t rate)
{
    if (rate <= -MPU_MOTION_RATE_DIRECTION_DPS_X10) {
        return DASHBOARD_IMU_TURN_LEFT;
    }
    if (rate >= MPU_MOTION_RATE_DIRECTION_DPS_X10) {
        return DASHBOARD_IMU_TURN_RIGHT;
    }
    return DASHBOARD_IMU_TURN_NONE;
}

static int32_t yaw_axis_rate(int32_t x, int32_t y, int32_t z)
{
    (void)x;
    (void)y;
    return z * MPU_MOTION_YAW_SIGN;
}

static int32_t median3(int32_t a, int32_t b, int32_t c)
{
    if (a > b) {
        const int32_t swap = a;

        a = b;
        b = swap;
    }
    if (b > c) {
        b = c;
    }
    return a > b ? a : b;
}

static void insertion_sort(int16_t *values, size_t count)
{
    for (size_t i = 1U; i < count; i++) {
        const int16_t value = values[i];
        size_t j = i;

        while (j != 0U && values[j - 1U] > value) {
            values[j] = values[j - 1U];
            j--;
        }
        values[j] = value;
    }
}

static bool gravity_finish_calibration(void)
{
    const int32_t ax = (int32_t)(s_motion.accel_sum[0] /
                                 MPU_MOTION_CAL_ACCEL_SAMPLES);
    const int32_t ay = (int32_t)(s_motion.accel_sum[1] /
                                 MPU_MOTION_CAL_ACCEL_SAMPLES);
    const int32_t az = (int32_t)(s_motion.accel_sum[2] /
                                 MPU_MOTION_CAL_ACCEL_SAMPLES);
    const uint64_t norm_sq = (uint64_t)((int64_t)ax * ax) +
                             (uint64_t)((int64_t)ay * ay) +
                             (uint64_t)((int64_t)az * az);
    const uint32_t norm = integer_sqrt(norm_sq);

    if (norm < 12000U || norm > 22000U ||
        s_motion.accel_max[0] - s_motion.accel_min[0] > 2500 ||
        s_motion.accel_max[1] - s_motion.accel_min[1] > 2500 ||
        s_motion.accel_max[2] - s_motion.accel_min[2] > 2500) {
        s_motion.accel_samples = 0U;
        s_motion.accel_sum[0] = 0;
        s_motion.accel_sum[1] = 0;
        s_motion.accel_sum[2] = 0;
        s_motion.accel_min[0] = s_motion.accel_min[1] =
            s_motion.accel_min[2] = INT16_MAX;
        s_motion.accel_max[0] = s_motion.accel_max[1] =
            s_motion.accel_max[2] = INT16_MIN;
        return false;
    }
    s_motion.gravity_q10[0] = ax * 1024 / (int32_t)norm;
    s_motion.gravity_q10[1] = ay * 1024 / (int32_t)norm;
    s_motion.gravity_q10[2] = az * 1024 / (int32_t)norm;
    s_motion.calibration_phase = MOTION_CAL_GYRO;
    s_motion.gyro_samples_count = 0U;
    return true;
}

static bool gyro_finish_calibration(void)
{
    const uint32_t trim = MPU_MOTION_CAL_GYRO_TRIM;
    const uint32_t kept = MPU_MOTION_CAL_GYRO_SAMPLES - trim * 2U;
    int64_t sum = 0;

    insertion_sort(s_motion.gyro_samples, MPU_MOTION_CAL_GYRO_SAMPLES);
    if (s_motion.gyro_samples[MPU_MOTION_CAL_GYRO_SAMPLES - 1U - trim] -
            s_motion.gyro_samples[trim] >
        MPU_MOTION_CAL_SPREAD_DPS_X10) {
        s_motion.gyro_samples_count = 0U;
        return false;
    }
    for (uint32_t i = trim; i < MPU_MOTION_CAL_GYRO_SAMPLES - trim; i++) {
        sum += s_motion.gyro_samples[i];
    }
    s_motion.bias_dps_x10 = (int32_t)(sum / (int64_t)kept);
    s_motion.calibration_phase = MOTION_CAL_READY;
    s_motion.filtered_yaw_dps_x10 = 0;
    s_motion.corrected_yaw_dps_x10 = 0;
    s_motion.median_count = 0U;
    s_motion.rest_tracking_samples = 0U;
    s_motion.bias_track_integral = 0;
    turn_state_reset(false);
    return true;
}

static void calibration_update(int16_t ax, int16_t ay, int16_t az,
                               int32_t gx, int32_t gy, int32_t gz)
{
    if (s_motion.calibration_phase == MOTION_CAL_ACCEL) {
        const uint64_t norm_sq = (uint64_t)((int32_t)ax * ax) +
                                 (uint64_t)((int32_t)ay * ay) +
                                 (uint64_t)((int32_t)az * az);
        const uint32_t norm = integer_sqrt(norm_sq);

        if (norm < MPU_MOTION_ACCEL_MIN_RAW ||
            norm > MPU_MOTION_ACCEL_MAX_RAW) {
            return;
        }
        s_motion.accel_sum[0] += ax;
        s_motion.accel_sum[1] += ay;
        s_motion.accel_sum[2] += az;
        {
            const int16_t sample[3] = {ax, ay, az};

            for (uint32_t axis = 0U; axis < 3U; axis++) {
                if (sample[axis] < s_motion.accel_min[axis]) {
                    s_motion.accel_min[axis] = sample[axis];
                }
                if (sample[axis] > s_motion.accel_max[axis]) {
                    s_motion.accel_max[axis] = sample[axis];
                }
            }
        }
        s_motion.accel_samples++;
        if (s_motion.accel_samples == MPU_MOTION_CAL_ACCEL_SAMPLES) {
            (void)gravity_finish_calibration();
        }
        return;
    }
    if (s_motion.calibration_phase == MOTION_CAL_GYRO) {
        const int32_t yaw = yaw_axis_rate(gx, gy, gz);

        if (yaw > INT16_MAX) {
            s_motion.gyro_samples[s_motion.gyro_samples_count] = INT16_MAX;
        } else if (yaw < INT16_MIN) {
            s_motion.gyro_samples[s_motion.gyro_samples_count] = INT16_MIN;
        } else {
            s_motion.gyro_samples[s_motion.gyro_samples_count] = (int16_t)yaw;
        }
        s_motion.gyro_samples_count++;
        if (s_motion.gyro_samples_count == MPU_MOTION_CAL_GYRO_SAMPLES) {
            (void)gyro_finish_calibration();
        }
    }
}

static void rest_bias_track(int32_t raw_yaw)
{
    const int32_t difference = raw_yaw - s_motion.bias_dps_x10;

    if (s_motion.active_turn != DASHBOARD_IMU_TURN_NONE ||
        abs_i32(difference) > MPU_MOTION_REST_BAND_DPS_X10 ||
        abs_i32(s_motion.filtered_yaw_dps_x10) >
            MPU_MOTION_REST_BAND_DPS_X10) {
        s_motion.rest_tracking_samples = 0U;
        s_motion.bias_track_integral = 0;
        return;
    }
    s_motion.rest_tracking_samples++;
    if (s_motion.rest_tracking_samples < MPU_MOTION_REST_CONFIRM_SAMPLES) {
        return;
    }
    /* Keep sub-0.1 dps corrections between samples; ordinary integer division
     * would discard them forever on a low-noise or temperature-stable board. */
    s_motion.bias_track_integral += difference;
    {
        const int32_t step =
            (int32_t)(s_motion.bias_track_integral /
                      MPU_MOTION_BIAS_TRACK_DIVISOR);

        if (step != 0) {
            s_motion.bias_dps_x10 += step;
            s_motion.bias_track_integral -=
                (int64_t)step * MPU_MOTION_BIAS_TRACK_DIVISOR;
        }
    }
}

static void active_update(uint64_t now_us,
                          dashboard_imu_turn_t direction, bool strong)
{
    const int32_t relative_heading_mdeg =
        s_motion.heading_mdeg - s_motion.turn_origin_heading_mdeg;
    const bool crossed_opposite =
        (s_motion.active_turn == DASHBOARD_IMU_TURN_RIGHT &&
         relative_heading_mdeg <= -MPU_MOTION_OPPOSITE_ANGLE_MDEG) ||
        (s_motion.active_turn == DASHBOARD_IMU_TURN_LEFT &&
         relative_heading_mdeg >= MPU_MOTION_OPPOSITE_ANGLE_MDEG);
    const bool opposite_side = strong && crossed_opposite &&
        direction != DASHBOARD_IMU_TURN_NONE &&
        direction != s_motion.active_turn;

    if (opposite_side) {
        if (s_motion.pending_turn != direction ||
            s_motion.pending_since_us == 0U) {
            s_motion.pending_turn = direction;
            s_motion.pending_since_us = now_us;
        } else if ((now_us - s_motion.pending_since_us) >=
                   MPU_MOTION_OPPOSITE_CONFIRM_US) {
            s_motion.active_turn = direction;
            s_motion.active_since_us = now_us;
            pending_reset();
            opposite_reset();
            release_reset();
        }
        return;
    }
    pending_reset();
    opposite_reset();

    /*
     * The user-facing state is heading based: after entering a turn the
     * indicator remains latched while the board stays rotated. It cancels only
     * after returning near the calibration heading and becoming stable.
     */
    if ((now_us - s_motion.active_since_us) >= MPU_MOTION_MAX_TURN_US) {
        turn_state_reset(true);
        return;
    }
    if ((now_us - s_motion.active_since_us) < MPU_MOTION_MIN_HOLD_US) {
        release_reset();
        return;
    }
    if (abs_i32(relative_heading_mdeg) <=
            MPU_MOTION_RELEASE_ANGLE_MDEG &&
        abs_i32(s_motion.filtered_yaw_dps_x10) <=
            MPU_MOTION_RELEASE_RATE_DPS_X10) {
        if (!s_motion.release_pending) {
            s_motion.release_pending = true;
            s_motion.release_since_us = now_us;
        } else if ((now_us - s_motion.release_since_us) >=
                   MPU_MOTION_RELEASE_CONFIRM_US) {
            turn_state_reset(true);
        }
    } else {
        release_reset();
    }
}

static void candidate_update(uint64_t now_us,
                             dashboard_imu_turn_t direction, bool armed,
                             bool strong)
{
    if (!armed) {
        candidate_reset();
        return;
    }
    if (s_motion.candidate_turn != direction) {
        s_motion.candidate_turn = direction;
        s_motion.candidate_since_us = now_us;
        s_motion.candidate_origin_heading_mdeg =
            s_motion.heading_mdeg;
        s_motion.candidate_angle_mdeg = 0;
        return;
    }
    s_motion.candidate_angle_mdeg =
        s_motion.heading_mdeg -
        s_motion.candidate_origin_heading_mdeg;
    if ((now_us - s_motion.candidate_since_us) >=
            MPU_MOTION_ENTER_CONFIRM_US &&
        strong &&
        abs_i32(s_motion.candidate_angle_mdeg) >=
            MPU_MOTION_ENTER_ANGLE_MDEG) {
        s_motion.active_turn = direction;
        s_motion.active_since_us = now_us;
        s_motion.turn_origin_heading_mdeg =
            s_motion.candidate_origin_heading_mdeg;
        s_motion.release_pending = false;
        s_motion.release_since_us = 0U;
        s_motion.opposite_since_us = 0U;
        pending_reset();
        candidate_reset();
    }
}

static void runtime_update(uint64_t now_us, uint32_t delta_us, int32_t raw_yaw)
{
    dashboard_imu_turn_t direction;
    bool armed;
    bool strong;

    rest_bias_track(raw_yaw);
    s_motion.raw_yaw_dps_x10 = raw_yaw;
    s_motion.corrected_yaw_dps_x10 = raw_yaw - s_motion.bias_dps_x10;
    if (abs_i32(s_motion.corrected_yaw_dps_x10) <
        MPU_MOTION_DEADBAND_DPS_X10) {
        s_motion.corrected_yaw_dps_x10 = 0;
    }
    s_motion.median_samples[s_motion.median_count++ % 3U] =
        s_motion.corrected_yaw_dps_x10;
    if (s_motion.median_count < 3U) {
        s_motion.filtered_yaw_dps_x10 = 0;
        return;
    }
    s_motion.corrected_yaw_dps_x10 = median3(
        s_motion.median_samples[0], s_motion.median_samples[1],
        s_motion.median_samples[2]);
    s_motion.filtered_yaw_dps_x10 +=
        round_shift(s_motion.corrected_yaw_dps_x10 -
                    s_motion.filtered_yaw_dps_x10,
                    MPU_MOTION_FILTER_SHIFT);

    s_motion.heading_mdeg +=
        (s_motion.filtered_yaw_dps_x10 * (int32_t)delta_us) / 10000;
    if (s_motion.heading_mdeg > MPU_MOTION_HEADING_LIMIT_MDEG) {
        s_motion.heading_mdeg = MPU_MOTION_HEADING_LIMIT_MDEG;
    } else if (s_motion.heading_mdeg < -MPU_MOTION_HEADING_LIMIT_MDEG) {
        s_motion.heading_mdeg = -MPU_MOTION_HEADING_LIMIT_MDEG;
    }

    direction = direction_from_rate(s_motion.filtered_yaw_dps_x10);
    armed = abs_i32(s_motion.filtered_yaw_dps_x10) >=
            MPU_MOTION_ARM_DPS_X10;
    strong = abs_i32(s_motion.filtered_yaw_dps_x10) >=
             MPU_MOTION_ENTER_RATE_DPS_X10;
    if (s_motion.active_turn == DASHBOARD_IMU_TURN_NONE) {
        candidate_update(now_us, direction, armed, strong);
    } else {
        active_update(now_us, direction, strong);
    }
}

void dashboard_mpu_motion_init(uint64_t now_us)
{
    s_motion = (motion_state_t){0};
    s_motion.last_sample_us = now_us;
    s_motion.gravity_q10[1] = 1024;
    s_motion.accel_min[0] = s_motion.accel_min[1] =
        s_motion.accel_min[2] = INT16_MAX;
    s_motion.accel_max[0] = s_motion.accel_max[1] =
        s_motion.accel_max[2] = INT16_MIN;
    s_motion.calibration_phase = MOTION_CAL_ACCEL;
    turn_state_reset(true);
}

void dashboard_mpu_motion_reset(uint64_t now_us)
{
    dashboard_mpu_motion_init(now_us);
}

void dashboard_mpu_motion_update(uint64_t now_us,
                                 int32_t vehicle_speed_mmps,
                                 int16_t accel_x,
                                 int16_t accel_y,
                                 int16_t accel_z,
                                 int32_t gyro_x_dps_x10,
                                 int32_t gyro_y_dps_x10,
                                 int32_t gyro_z_dps_x10)
{
    uint64_t elapsed_us = now_us - s_motion.last_sample_us;
    uint32_t delta_us;

    if (elapsed_us < 5000ULL) {
        delta_us = 5000U;
    } else if (elapsed_us > 50000ULL) {
        delta_us = 50000U;
    } else {
        delta_us = (uint32_t)elapsed_us;
    }
    s_motion.last_sample_us = now_us;
    s_motion.vehicle_speed_mmps = vehicle_speed_mmps;

    if (s_motion.calibration_phase != MOTION_CAL_READY) {
        calibration_update(accel_x, accel_y, accel_z,
                           gyro_x_dps_x10, gyro_y_dps_x10,
                           gyro_z_dps_x10);
        return;
    }
    runtime_update(now_us, delta_us,
                   yaw_axis_rate(gyro_x_dps_x10, gyro_y_dps_x10,
                                 gyro_z_dps_x10));
}

void dashboard_mpu_motion_invalidate(void)
{
    s_motion.filtered_yaw_dps_x10 = 0;
    s_motion.corrected_yaw_dps_x10 = 0;
    s_motion.median_count = 0U;
    s_motion.rest_tracking_samples = 0U;
    s_motion.bias_track_integral = 0;
    turn_state_reset(true);
}

void dashboard_mpu_motion_get_status(dashboard_mpu_motion_status_t *status)
{
    if (status == NULL) {
        return;
    }
    status->raw_yaw_dps_x10 = s_motion.raw_yaw_dps_x10;
    status->corrected_yaw_dps_x10 = s_motion.corrected_yaw_dps_x10;
    status->filtered_yaw_dps_x10 = s_motion.filtered_yaw_dps_x10;
    status->bias_dps_x10 = s_motion.bias_dps_x10;
    status->gravity_x_q10 = s_motion.gravity_q10[0];
    status->gravity_y_q10 = s_motion.gravity_q10[1];
    status->gravity_z_q10 = s_motion.gravity_q10[2];
    status->heading_mdeg = s_motion.heading_mdeg;
    status->candidate_angle_mdeg = s_motion.candidate_angle_mdeg;
    status->vehicle_speed_mmps = s_motion.vehicle_speed_mmps;
    status->calibration_accel_samples = s_motion.accel_samples;
    status->calibration_gyro_samples = s_motion.gyro_samples_count;
    status->calibration_target =
        s_motion.calibration_phase == MOTION_CAL_ACCEL ?
            MPU_MOTION_CAL_ACCEL_SAMPLES :
            MPU_MOTION_CAL_GYRO_SAMPLES;
    status->rest_tracking_samples = s_motion.rest_tracking_samples;
    status->turn = s_motion.active_turn;
    status->candidate_turn = s_motion.candidate_turn;
    status->turn_elapsed_ms = s_motion.active_turn ==
        DASHBOARD_IMU_TURN_NONE ? 0U :
        (uint32_t)((s_motion.last_sample_us -
                    s_motion.active_since_us) / 1000ULL);
    status->calibrated =
        s_motion.calibration_phase == MOTION_CAL_READY;
}
