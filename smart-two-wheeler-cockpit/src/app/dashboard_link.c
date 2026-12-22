/**
 * @file dashboard_link.c
 * @brief V0 telemetry producer and V1 IPC receiver.
 *
 * V0 owns the demonstration data model. V1 receives fixed-size samples by IPC
 * and uses them only to update the display. V1 does not create an independent
 * runtime source; a missing or stale V0 stream remains visible in the monitor.
 */
#include "dashboard_link.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "im_config.h"
#include "im_error.h"
#include "im_time.h"
#include "hal_ipc_msg.h"
#include "hal_v0_core.h"
#include "hal_v0_timer.h"
#include "ipc.h"
#include "ipc_msg.h"
#include "irqflags.h"
#if defined(CONFIG_BUILD_CORE_V0) && defined(CONFIG_DRIVER_GPIO_I2C)
#include "dashboard_mpu6050.h"
#endif
#if defined(CONFIG_BUILD_CORE_V0) && defined(CONFIG_DRIVER_HRTIMER)
#error "Dashboard V0 owns the sole CLINT deadline; HRTIMER must stay disabled"
#endif

static volatile uint32_t s_frames;
static volatile bool s_initialized;
#if defined(CONFIG_BUILD_CORE_V0)
static volatile bool s_christmas_mode_requested;
static volatile bool s_output_enabled;
static uint32_t s_christmas_random;
static uint16_t s_christmas_status;
static uint8_t s_christmas_aux;
static int32_t s_christmas_speed_mmps;
static int32_t s_christmas_power_w;
static int16_t s_christmas_average_speed_mmps;
static int16_t s_christmas_maximum_speed_mmps;
static uint32_t s_christmas_odometer_cm;
static uint32_t s_christmas_trip_cm;
static uint32_t s_christmas_range_m;
static uint32_t s_christmas_peak_power_w;
static uint32_t s_christmas_pack_voltage_mv;
static uint16_t s_christmas_battery_permille;
static uint16_t s_christmas_tire_f_bar_x100;
static uint16_t s_christmas_tire_r_bar_x100;
static uint8_t s_christmas_tire_f_temp_c;
static uint8_t s_christmas_tire_r_temp_c;
static bool s_christmas_values_initialized;
#if defined(CONFIG_DRIVER_GPIO_I2C)
static dashboard_imu_status_t s_imu_status;
#endif
#endif
#if !defined(CONFIG_BUILD_CORE_V0)
static volatile dashboard_link_telemetry_t s_latest;
static volatile uint64_t s_last_rx_us;
static volatile bool s_rx_valid;
static volatile uint32_t s_latest_sequence;
#endif

_Static_assert(sizeof(dashboard_link_telemetry_t) <= IPC_MSG_MAX_PAYLOAD,
               "dashboard telemetry exceeds IPC payload");

#if defined(CONFIG_BUILD_CORE_V0)
typedef struct {
    uint32_t time_ms;
    int32_t power_w;
} dashboard_power_key_t;

/*
 * Rider power demand. Acceleration responds within a fraction of a second,
 * then tapers naturally as aerodynamic loss rises. Braking is command-driven
 * instead of waiting for a long aerodynamic coast.
 */
static const dashboard_power_key_t s_power_keys[] = {
    {     0U,  300},
    {   700U, 3500},
    {  7500U, 3500},
    {  9000U, 2800},
    { 10500U, 1400},
    { 11800U,-4000},
    { 15000U,-1500},
    { 17000U,    0},
    { 18000U,  500},
    { 19000U, 3500},
    { 24500U, 3200},
    { 26500U, 1600},
    { 27800U,-4800},
    { 30500U,-1800},
    { 32000U,    0},
    { 33000U,  600},
    { 34000U, 3500},
    { 39000U, 2800},
    { 41000U, 1000},
    { 42000U,-4200},
    { 45000U,-1500},
    { 47000U, 2100},
    { 50500U, 3050},
    { 54000U, 3350},
    { 57000U, 3450},
    { 60000U,  300},
};

#define DASHBOARD_DEMO_PERIOD_US 60000000ULL
#define DASHBOARD_DEMO_FRAME_US  (1000000U / 50U)
#define DASHBOARD_MMPS_PER_KPH   278
#define DASHBOARD_DRIVE_EFFICIENCY_Q10 922
#define DASHBOARD_REGEN_EFFICIENCY_Q10 666
#define DASHBOARD_ROLLING_FORCE_N 20
#define DASHBOARD_AERO_FORCE_Q10 225
#define DASHBOARD_VEHICLE_MASS_KG 95
#define DASHBOARD_MAX_ACCEL_MMPS2 5000
#define DASHBOARD_BATTERY_UWH 1600000000ULL
#define DASHBOARD_BATTERY_INITIAL_UWH 1376000000ULL
#define DASHBOARD_INITIAL_CONSUMPTION_UWH_PER_KM 25000000U
#define DASHBOARD_PACK_R_MILLIOHM 185U
#define DASHBOARD_INITIAL_KM_CM 440000U
#define DASHBOARD_INITIAL_TRIP_CM 211600U
#define DASHBOARD_INITIAL_DRIVE_TIME_CS 24369U
#define DASHBOARD_TURN_DEMO_START_MS 12000U
#define DASHBOARD_TURN_DEMO_PERIOD_MS 24000U
#define DASHBOARD_TURN_DEMO_HOLD_MS 3000U

static int32_t dashboard_lerp_q10(int32_t from, int32_t to,
                                  uint32_t fraction_q10)
{
    return from + (((to - from) * (int32_t)fraction_q10) >> 10);
}

static int32_t dashboard_power_sample(uint32_t elapsed_ms)
{
    uint32_t index = 0U;
    const uint32_t count = sizeof(s_power_keys) / sizeof(s_power_keys[0]);
    uint32_t span_ms;
    uint32_t position_ms;
    uint32_t fraction_q10;

    while ((index + 2U < count) &&
           (elapsed_ms >= s_power_keys[index + 1U].time_ms)) {
        index++;
    }
    span_ms = s_power_keys[index + 1U].time_ms -
              s_power_keys[index].time_ms;
    position_ms = elapsed_ms - s_power_keys[index].time_ms;
    fraction_q10 = (span_ms == 0U) ? 0U :
        (uint32_t)(((uint64_t)position_ms * 1024ULL) / span_ms);
    return dashboard_lerp_q10(s_power_keys[index].power_w,
                              s_power_keys[index + 1U].power_w,
                              fraction_q10);
}

static uint32_t dashboard_xor_shift32(void)
{
    uint32_t value = s_christmas_random;

    value ^= value << 13;
    value ^= value >> 17;
    value ^= value << 5;
    s_christmas_random = value == 0U ? 0x6d2b79f5U : value;
    return s_christmas_random;
}

static int32_t clamp_i32(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : (value > high ? high : value);
}

typedef struct {
    int32_t speed_mmps;
    int32_t power_w;
    int32_t maximum_speed_mmps;
    int32_t average_speed_mmps_q10;
    int32_t accel_remainder_mmps;
    uint32_t odometer_cm;
    uint32_t trip_cm;
    uint32_t trip_energy_start_uwh;
    uint32_t trip_distance_start_cm;
    uint32_t moving_time_cs;
    uint64_t battery_energy_uwh;
    uint32_t consumption_uwh_per_km;
    uint32_t peak_power_w;
    uint32_t voltage_mv;
    uint16_t battery_permille;
    uint16_t tire_f_bar_x100;
    uint16_t tire_r_bar_x100;
    uint8_t tire_f_temp_c;
    uint8_t tire_r_temp_c;
    uint16_t status_flags;
    uint16_t turn_phase_ms;
    uint32_t sequence;
    uint64_t last_us;
    uint32_t distance_remainder;
} dashboard_vehicle_state_t;

typedef struct {
    int32_t current_q8;
    int32_t start_q8;
    int32_t target_q8;
    int32_t min_q8;
    int32_t max_q8;
    uint32_t seed;
    uint16_t elapsed_ms;
    uint16_t duration_ms;
    uint16_t duration_min_ms;
    uint16_t duration_max_ms;
    int32_t step_q8;
} dashboard_christmas_smooth_t;

enum {
    CHRISTMAS_SPEED = 0,
    CHRISTMAS_POWER,
    CHRISTMAS_AVERAGE,
    CHRISTMAS_TOP,
    CHRISTMAS_ODOMETER,
    CHRISTMAS_TRIP,
    CHRISTMAS_RANGE,
    CHRISTMAS_PEAK,
    CHRISTMAS_VOLTAGE,
    CHRISTMAS_BATTERY,
    CHRISTMAS_TIRE_F_BAR,
    CHRISTMAS_TIRE_R_BAR,
    CHRISTMAS_TIRE_F_TEMP,
    CHRISTMAS_TIRE_R_TEMP,
    CHRISTMAS_SMOOTH_COUNT,
};

static dashboard_christmas_smooth_t s_christmas_smooth[CHRISTMAS_SMOOTH_COUNT];
static uint16_t s_christmas_lamp_countdown[11];
static uint32_t s_christmas_lamp_mask = 1U;
static uint8_t s_christmas_turn_state = UINT8_MAX;

static uint32_t dashboard_random_bounded(uint32_t span)
{
    return span == 0U ? 0U : dashboard_xor_shift32() % span;
}

static uint32_t range_metres(uint64_t battery_energy_uwh,
                             uint32_t consumption_uwh_per_km);

static void dashboard_christmas_smooth_init(
    dashboard_christmas_smooth_t *smooth,
    int32_t value, int32_t min_value, int32_t max_value,
    uint16_t duration_ms, uint16_t duration_jitter_ms,
    int32_t step_q8)
{
    const int32_t q8_limit = INT32_MAX >> 8;

    min_value = clamp_i32(min_value, -q8_limit, q8_limit);
    max_value = clamp_i32(max_value, min_value, q8_limit);
    value = clamp_i32(value, min_value, max_value);
    smooth->current_q8 = (int32_t)((int64_t)value * 256);
    smooth->start_q8 = smooth->current_q8;
    smooth->target_q8 = smooth->current_q8;
    smooth->min_q8 = (int32_t)((int64_t)min_value * 256);
    smooth->max_q8 = (int32_t)((int64_t)max_value * 256);
    smooth->seed = dashboard_xor_shift32() | 1U;
    smooth->elapsed_ms = 0U;
    smooth->duration_ms = duration_ms;
    smooth->duration_min_ms = (duration_ms > duration_jitter_ms) ?
        (uint16_t)(duration_ms - duration_jitter_ms) : 1U;
    smooth->duration_max_ms = duration_ms + duration_jitter_ms;
    smooth->step_q8 = step_q8;
}

static int32_t dashboard_christmas_noise(dashboard_christmas_smooth_t *smooth)
{
    uint32_t value = smooth->seed;
    uint32_t range_steps;
    int32_t sample_steps;

    value ^= value << 13U;
    value ^= value >> 17U;
    value ^= value << 5U;
    smooth->seed = value == 0U ? 0x9e3779b9U : value;
    /*
     * Keep this generator symmetric around zero. The previous expression
     * returned [-step, 0), so every speed target drifted downward until it
     * pinned at zero and every power target did the same. A zero sample is
     * valid and no longer acts as an absorbing state because
     * later target changes have both positive and negative candidates.
     */
    range_steps = (uint32_t)smooth->step_q8 >> 8;
    if (range_steps == 0U) {
        return 0;
    }
    sample_steps = (int32_t)(value % (range_steps * 2U + 1U)) -
        (int32_t)range_steps;
    return sample_steps * 256;
}

static void dashboard_christmas_smooth_step(dashboard_christmas_smooth_t *smooth,
                                             uint32_t delta_ms)
{
    uint32_t elapsed_ms;
    int64_t fraction_q16;
    int64_t ease_q16;

    if ((uint32_t)smooth->elapsed_ms + delta_ms >= smooth->duration_ms) {
        smooth->start_q8 = smooth->current_q8;
        smooth->target_q8 = clamp_i32(
            smooth->current_q8 + dashboard_christmas_noise(smooth),
            smooth->min_q8, smooth->max_q8);
        smooth->elapsed_ms = 0U;
        smooth->duration_ms = (uint16_t)dashboard_random_bounded(
            (uint32_t)smooth->duration_max_ms -
            smooth->duration_min_ms + 1U) +
            smooth->duration_min_ms;
    }
    smooth->elapsed_ms += (uint16_t)delta_ms;
    elapsed_ms = smooth->elapsed_ms < smooth->duration_ms ?
        smooth->elapsed_ms : smooth->duration_ms;
    fraction_q16 = ((int64_t)elapsed_ms << 16) / smooth->duration_ms;
    ease_q16 = (fraction_q16 * fraction_q16 *
                (3 * 65536 - 2 * fraction_q16)) >> 32;
    smooth->current_q8 = smooth->start_q8 +
        (int32_t)(((int64_t)smooth->target_q8 - smooth->start_q8) *
                  ease_q16 >> 16);
}

static void dashboard_christmas_values_init(
    const dashboard_vehicle_state_t *state)
{
    const int32_t initial_speed =
        clamp_i32(state->speed_mmps, 0, 80 * DASHBOARD_MMPS_PER_KPH);
    const int32_t initial_power =
        clamp_i32(state->power_w, 0, 3500);

    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_SPEED],
        initial_speed, 0, 80 * DASHBOARD_MMPS_PER_KPH,
        320U, 180U, 8 * DASHBOARD_MMPS_PER_KPH * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_POWER],
        initial_power, 0, 3500, 320U, 160U, 1200 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_AVERAGE],
        state->speed_mmps,
        0, 80 * DASHBOARD_MMPS_PER_KPH,
        500U, 220U, 6 * DASHBOARD_MMPS_PER_KPH * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_TOP],
        state->maximum_speed_mmps,
        0, 80 * DASHBOARD_MMPS_PER_KPH,
        500U, 220U, 6 * DASHBOARD_MMPS_PER_KPH * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_ODOMETER],
        (int32_t)state->odometer_cm, 0, 9999999,
        650U, 250U, 50000 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_TRIP],
        (int32_t)state->trip_cm, 0, 9999999,
        650U, 250U, 50000 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_RANGE],
        (int32_t)range_metres(state->battery_energy_uwh,
                              state->consumption_uwh_per_km), 0, 450000,
        600U, 250U, 18000 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_PEAK],
        (int32_t)state->peak_power_w, 0, 3500,
        600U, 250U, 1000 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_VOLTAGE],
        (int32_t)state->voltage_mv, 60000, 84000,
        550U, 220U, 1500 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_BATTERY],
        state->battery_permille, 0, 1000,
        700U, 300U, 80 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_TIRE_F_BAR],
        state->tire_f_bar_x100, 180, 310,
        850U, 350U, 20 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_TIRE_R_BAR],
        state->tire_r_bar_x100, 180, 310,
        850U, 350U, 20 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_TIRE_F_TEMP],
        state->tire_f_temp_c, 0, 64,
        850U, 350U, 6 * 256);
    dashboard_christmas_smooth_init(
        &s_christmas_smooth[CHRISTMAS_TIRE_R_TEMP],
        state->tire_r_temp_c, 0, 70,
        850U, 350U, 6 * 256);
    s_christmas_lamp_mask = 1U;
    for (uint32_t i = 0U; i < 11U; i++) {
        s_christmas_lamp_countdown[i] = (uint16_t)
            (60U + dashboard_random_bounded(500U));
    }
    s_christmas_turn_state = 0U;
}

static void dashboard_christmas_lamps_step(uint32_t delta_ms)
{
    uint32_t bit;
    uint32_t i;

    for (i = 0U; i < 11U; i++) {
        if (s_christmas_lamp_countdown[i] <= delta_ms) {
            if (i < 10U) {
                s_christmas_lamp_mask ^= 1UL << i;
            } else {
                s_christmas_turn_state =
                    (uint8_t)dashboard_random_bounded(3U);
            }
            s_christmas_lamp_countdown[i] =
                (uint16_t)(180U + dashboard_random_bounded(520U));
        } else {
            s_christmas_lamp_countdown[i] -= (uint16_t)delta_ms;
        }
    }
    bit = s_christmas_lamp_mask;
    s_christmas_status = DASHBOARD_STATUS_CHRISTMAS_MODE;
    if ((bit & (1UL << 0U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_LOWBEAM;
    }
    if ((bit & (1UL << 1U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_BATTERY_ALERT;
    }
    if ((bit & (1UL << 2U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_ABS_FAULT;
    }
    if ((bit & (1UL << 3U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_ABS_OFF;
    }
    if ((bit & (1UL << 4U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_TYRE_ALERT;
    }
    if ((bit & (1UL << 5U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_WARNING;
    }
    if ((bit & (1UL << 6U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_IMU_VALID;
    }
    if ((bit & (1UL << 7U)) != 0U) {
        s_christmas_status |= DASHBOARD_STATUS_IMU_AUTO_TURN;
    }
    if (s_christmas_turn_state == 1U) {
        s_christmas_status |= DASHBOARD_STATUS_TURN_LEFT;
    } else if (s_christmas_turn_state == 2U) {
        s_christmas_status |= DASHBOARD_STATUS_TURN_RIGHT;
    }
    s_christmas_aux = (uint8_t)(
        ((bit & 8U) ? DASHBOARD_CHRISTMAS_AUX_FRONT_FOG : 0U) |
        ((bit & 16U) ? DASHBOARD_CHRISTMAS_AUX_REAR_FOG : 0U) |
        ((bit & 32U) ? DASHBOARD_CHRISTMAS_AUX_ENGINE : 0U) |
        ((bit & 64U) ? DASHBOARD_CHRISTMAS_AUX_MOTORCYCLE : 0U) |
        ((bit & 128U) ? DASHBOARD_CHRISTMAS_AUX_BLUETOOTH : 0U) |
        ((bit & 256U) ? DASHBOARD_CHRISTMAS_AUX_BATTERY : 0U));
    s_christmas_speed_mmps =
        s_christmas_smooth[CHRISTMAS_SPEED].current_q8 >> 8;
    s_christmas_power_w =
        s_christmas_smooth[CHRISTMAS_POWER].current_q8 >> 8;
    s_christmas_average_speed_mmps = (int16_t)
        (s_christmas_smooth[CHRISTMAS_AVERAGE].current_q8 >> 8);
    s_christmas_maximum_speed_mmps = (int16_t)
        (s_christmas_smooth[CHRISTMAS_TOP].current_q8 >> 8);
    s_christmas_odometer_cm = (uint32_t)
        (s_christmas_smooth[CHRISTMAS_ODOMETER].current_q8 >> 8);
    s_christmas_trip_cm = (uint32_t)
        (s_christmas_smooth[CHRISTMAS_TRIP].current_q8 >> 8);
    s_christmas_range_m = (uint32_t)
        (s_christmas_smooth[CHRISTMAS_RANGE].current_q8 >> 8);
    s_christmas_peak_power_w = (uint32_t)
        (s_christmas_smooth[CHRISTMAS_PEAK].current_q8 >> 8);
    s_christmas_pack_voltage_mv = (uint32_t)
        (s_christmas_smooth[CHRISTMAS_VOLTAGE].current_q8 >> 8);
    s_christmas_battery_permille = (uint16_t)
        (s_christmas_smooth[CHRISTMAS_BATTERY].current_q8 >> 8);
    s_christmas_tire_f_bar_x100 = (uint16_t)
        (s_christmas_smooth[CHRISTMAS_TIRE_F_BAR].current_q8 >> 8);
    s_christmas_tire_r_bar_x100 = (uint16_t)
        (s_christmas_smooth[CHRISTMAS_TIRE_R_BAR].current_q8 >> 8);
    s_christmas_tire_f_temp_c = (uint8_t)
        (s_christmas_smooth[CHRISTMAS_TIRE_F_TEMP].current_q8 >> 8);
    s_christmas_tire_r_temp_c = (uint8_t)
        (s_christmas_smooth[CHRISTMAS_TIRE_R_TEMP].current_q8 >> 8);
}

static void dashboard_christmas_values_step(void)
{
    uint32_t i;

    for (i = 0U; i < CHRISTMAS_SMOOTH_COUNT; i++) {
        dashboard_christmas_smooth_step(&s_christmas_smooth[i], 20U);
    }
    dashboard_christmas_lamps_step(20U);
}


static uint64_t abs_i64(int64_t value)
{
    return value < 0 ? (uint64_t)(-value) : (uint64_t)value;
}

static uint32_t voltage_from_soc(uint16_t soc_permille, int32_t power_w);

static void vehicle_state_init(dashboard_vehicle_state_t *state,
                               uint64_t now_us)
{
    s_christmas_random = (uint32_t)(now_us ^ (now_us >> 32)) |
                         0x6d2b79f5U;
    memset(state, 0, sizeof(*state));
    state->odometer_cm = DASHBOARD_INITIAL_KM_CM;
    state->trip_cm = DASHBOARD_INITIAL_TRIP_CM;
    state->moving_time_cs = DASHBOARD_INITIAL_DRIVE_TIME_CS;
    state->battery_energy_uwh = DASHBOARD_BATTERY_INITIAL_UWH;
    state->trip_energy_start_uwh = (uint32_t)DASHBOARD_BATTERY_INITIAL_UWH;
    state->trip_distance_start_cm = DASHBOARD_INITIAL_TRIP_CM;
    state->consumption_uwh_per_km = DASHBOARD_INITIAL_CONSUMPTION_UWH_PER_KM;
    state->maximum_speed_mmps = 68 * DASHBOARD_MMPS_PER_KPH;
    state->peak_power_w = 0U;
    state->battery_permille = 860U;
    state->voltage_mv = voltage_from_soc(state->battery_permille, 0);
    state->tire_f_bar_x100 = 240U;
    state->tire_r_bar_x100 = 250U;
    state->status_flags = DASHBOARD_STATUS_BLUETOOTH |
                          DASHBOARD_STATUS_GPS_FIX;
    state->turn_phase_ms = DASHBOARD_TURN_PHASE_IDLE;
    state->last_us = now_us;
}

static uint32_t range_metres(uint64_t battery_energy_uwh,
                             uint32_t consumption_uwh_per_km)
{
    return consumption_uwh_per_km == 0U ? 0U :
        (uint32_t)(battery_energy_uwh * 1000ULL /
                   consumption_uwh_per_km);
}

static uint32_t voltage_from_soc(uint16_t soc_permille, int32_t power_w)
{
    uint64_t ocv_mv;
    uint64_t current_ma;
    uint64_t drop_mv;

    /* 20S pack approximation: 65.0 V at empty, 84.0 V at full. */
    ocv_mv = 65000ULL +
        (uint64_t)soc_permille * 19000ULL / 1000ULL;
    current_ma = (uint64_t)abs_i64(power_w) * 1000ULL /
                 (ocv_mv == 0U ? 1U : ocv_mv);
    drop_mv = current_ma * DASHBOARD_PACK_R_MILLIOHM / 1000ULL;
    if (power_w >= 0) {
        return (uint32_t)(ocv_mv > drop_mv ? ocv_mv - drop_mv : 65000ULL);
    }
    return (uint32_t)(ocv_mv + drop_mv);
}

static void vehicle_state_step(dashboard_vehicle_state_t *state,
                               uint64_t now_us,
                               uint64_t timeline_start_us)
{
    const uint64_t delta_us = now_us - state->last_us;
    const uint32_t elapsed_ms = (uint32_t)
        (((now_us - timeline_start_us) % DASHBOARD_DEMO_PERIOD_US) /
         1000ULL);
    const int32_t power_w = dashboard_power_sample(elapsed_ms);
    const int32_t old_speed = state->speed_mmps;
    int32_t speed = state->speed_mmps;
    int32_t net_force_n;
    int32_t accel_mmps2;
    uint32_t delta_ms;
    uint32_t speed_mps_q10;
    uint64_t distance_cm;
    int64_t energy_delta_uwh;

    state->last_us = now_us;
    if (delta_us == 0U) {
        return;
    }
    delta_ms = (uint32_t)(((delta_us > 100000ULL ? 100000ULL : delta_us) +
                           500ULL) / 1000ULL);
    speed_mps_q10 = (uint32_t)((speed < 0 ? 0 : speed) * 10U / 1000U);
    net_force_n =
        (power_w >= 0) ?
        (power_w * DASHBOARD_DRIVE_EFFICIENCY_Q10 / 1024 * 10) /
            (int32_t)(speed_mps_q10 < 15U ? 15U : speed_mps_q10) :
        (power_w * DASHBOARD_REGEN_EFFICIENCY_Q10 / 1024 * 10) /
            (int32_t)(speed_mps_q10 < 10U ? 10U : speed_mps_q10);
    net_force_n -= DASHBOARD_ROLLING_FORCE_N;
    net_force_n -= (int32_t)((uint64_t)speed_mps_q10 *
                             speed_mps_q10 * DASHBOARD_AERO_FORCE_Q10 /
                             100000ULL);
    accel_mmps2 = clamp_i32(net_force_n * 1000 / DASHBOARD_VEHICLE_MASS_KG,
                           -DASHBOARD_MAX_ACCEL_MMPS2,
                           DASHBOARD_MAX_ACCEL_MMPS2);
    {
        const int32_t delta_mmps = accel_mmps2 * (int32_t)delta_ms;
        state->accel_remainder_mmps += delta_mmps % 1000;
        speed = clamp_i32(speed + delta_mmps / 1000 +
                          state->accel_remainder_mmps / 1000,
                          0, 80 * DASHBOARD_MMPS_PER_KPH);
        state->accel_remainder_mmps %= 1000;
    }
    if (speed != state->speed_mmps) {
        state->speed_mmps = speed;
        if (speed > state->maximum_speed_mmps) {
            state->maximum_speed_mmps = speed;
        }
    }

    distance_cm = (uint64_t)(uint32_t)(old_speed + speed) * delta_ms;
    state->distance_remainder += distance_cm % 20000ULL;
    {
        const uint32_t delta_cm =
            (uint32_t)(distance_cm / 20000ULL +
                       state->distance_remainder / 20000ULL);
        state->odometer_cm += delta_cm;
        state->trip_cm += delta_cm;
    }
    state->distance_remainder %= 20000ULL;
    if (speed > DASHBOARD_MMPS_PER_KPH) {
        state->moving_time_cs += (delta_ms + 5U) / 10U;
    }
    /* W * ms is mJ; one mJ is 1000 uWh / 3600. */
    energy_delta_uwh = ((int64_t)power_w * (int64_t)delta_ms * 1000 +
                        (power_w >= 0 ? 1800 : -1800)) / 3600;
    if (energy_delta_uwh >= 0) {
        const uint64_t consumed = (uint64_t)energy_delta_uwh;
        state->battery_energy_uwh =
            consumed >= state->battery_energy_uwh ? 0U :
            state->battery_energy_uwh - consumed;
    } else {
        uint64_t recovered = (uint64_t)(-energy_delta_uwh);
        recovered = recovered * DASHBOARD_REGEN_EFFICIENCY_Q10 / 1024U;
        state->battery_energy_uwh =
            (recovered > DASHBOARD_BATTERY_UWH -
             state->battery_energy_uwh) ? DASHBOARD_BATTERY_UWH :
            state->battery_energy_uwh + recovered;
    }
    if ((power_w > 0) && ((uint32_t)power_w > state->peak_power_w)) {
        state->peak_power_w = (uint32_t)power_w;
    }
    state->battery_permille = (uint16_t)
        ((state->battery_energy_uwh * 1000ULL +
          DASHBOARD_BATTERY_UWH / 2U) / DASHBOARD_BATTERY_UWH);
    state->voltage_mv = voltage_from_soc(state->battery_permille, power_w);
    {
        int32_t heat_q10 = speed * 180 /
            DASHBOARD_MMPS_PER_KPH / 24;
        heat_q10 += power_w * 5 / 280;
        state->tire_f_temp_c = (uint8_t)clamp_i32(
            (260 + heat_q10) / 10, 0, 65);
        state->tire_r_temp_c = (uint8_t)clamp_i32(
            (275 + heat_q10 * 112 / 100) / 10, 0, 70);
        /* Keep the displayed one-decimal pressure near 2.4 / 2.5 bar. */
        state->tire_f_bar_x100 = (uint16_t)clamp_i32(
            237 + heat_q10 * 2 / 100, 230, 260);
        state->tire_r_bar_x100 = (uint16_t)clamp_i32(
            247 + heat_q10 * 2 / 100, 240, 270);
    }
    {
        const uint32_t distance_delta_cm =
            state->trip_cm - state->trip_distance_start_cm;
        if (distance_delta_cm >= 10000U) {
            const uint32_t energy_delta_uwh =
                state->trip_energy_start_uwh >
                    state->battery_energy_uwh ?
                (uint32_t)(state->trip_energy_start_uwh -
                           state->battery_energy_uwh) : 0U;
            if (energy_delta_uwh != 0U) {
                const uint32_t instantaneous_uwh_per_km = (uint32_t)
                    (((uint64_t)energy_delta_uwh * 100000ULL) /
                     distance_delta_cm);
                state->consumption_uwh_per_km = (uint32_t)
                    (((uint64_t)state->consumption_uwh_per_km * 95ULL +
                      (uint64_t)instantaneous_uwh_per_km * 5ULL) / 100ULL);
            }
            state->trip_energy_start_uwh =
                (uint32_t)state->battery_energy_uwh;
            state->trip_distance_start_cm = state->trip_cm;
        }
    }
    state->power_w = power_w;
    {
        /*
         * V0 owns both indicator state and the local phase. Until the versioned
         * POSE stream is available, this fixed-width phase is the explicit,
         * temporary bridge for deterministic map lookup in V1.
         */
        state->status_flags = DASHBOARD_STATUS_BLUETOOTH |
                              DASHBOARD_STATUS_GPS_FIX;
        state->turn_phase_ms = DASHBOARD_TURN_PHASE_IDLE;
        if (speed > 60 * DASHBOARD_MMPS_PER_KPH) {
            state->status_flags |= DASHBOARD_STATUS_WARNING;
        }
        if (state->battery_permille < 150U) {
            state->status_flags |= DASHBOARD_STATUS_BATTERY_ALERT;
        }
        /*
         * The calibrated Z-axis MPU6050 is the production turn source. Keep
         * the deterministic 3-second schedule only in builds where the GPIO
         * software-I2C sensor path is disabled.
         */
#if defined(CONFIG_BUILD_CORE_V0) && defined(CONFIG_DRIVER_GPIO_I2C)
        dashboard_mpu6050_get_status(&s_imu_status);
        if (s_imu_status.healthy) {
            state->status_flags |= DASHBOARD_STATUS_IMU_VALID;
        } else {
            state->status_flags |= DASHBOARD_STATUS_IMU_FAULT;
        }
        if (s_imu_status.turn == DASHBOARD_IMU_TURN_LEFT) {
            state->status_flags |= DASHBOARD_STATUS_TURN_LEFT |
                                   DASHBOARD_STATUS_IMU_AUTO_TURN;
            state->turn_phase_ms = (uint16_t)(
                s_imu_status.turn_elapsed_ms %
                DASHBOARD_TURN_PHASE_END_MS);
        } else if (s_imu_status.turn == DASHBOARD_IMU_TURN_RIGHT) {
            state->status_flags |= DASHBOARD_STATUS_TURN_RIGHT |
                                   DASHBOARD_STATUS_IMU_AUTO_TURN;
            state->turn_phase_ms = (uint16_t)(
                s_imu_status.turn_elapsed_ms %
                DASHBOARD_TURN_PHASE_END_MS);
        }
#else
        if (elapsed_ms >= DASHBOARD_TURN_DEMO_START_MS) {
            const uint32_t turn_phase =
                (elapsed_ms - DASHBOARD_TURN_DEMO_START_MS) %
                DASHBOARD_TURN_DEMO_PERIOD_MS;

            if (turn_phase < DASHBOARD_TURN_DEMO_HOLD_MS) {
                state->status_flags |= DASHBOARD_STATUS_TURN_LEFT;
                state->turn_phase_ms = (uint16_t)turn_phase;
            } else if ((turn_phase >=
                        DASHBOARD_TURN_DEMO_PERIOD_MS / 2U) &&
                       (turn_phase <
                        DASHBOARD_TURN_DEMO_PERIOD_MS / 2U +
                        DASHBOARD_TURN_DEMO_HOLD_MS)) {
                state->status_flags |= DASHBOARD_STATUS_TURN_RIGHT;
                state->turn_phase_ms = (uint16_t)
                    (turn_phase - DASHBOARD_TURN_DEMO_PERIOD_MS / 2U);
            }
        }
#endif
        if (!__atomic_load_n(&s_output_enabled, __ATOMIC_ACQUIRE)) {
            state->status_flags &=
                (uint16_t)~(DASHBOARD_STATUS_TURN_LEFT |
                            DASHBOARD_STATUS_TURN_RIGHT);
        }
        if ((state->status_flags &
             (DASHBOARD_STATUS_TURN_LEFT |
              DASHBOARD_STATUS_TURN_RIGHT)) == 0U) {
            state->turn_phase_ms = DASHBOARD_TURN_PHASE_IDLE;
        }
    }
}

static void vehicle_state_fill(const dashboard_vehicle_state_t *state,
                               uint64_t now_us, uint8_t second,
                               dashboard_link_telemetry_t *sample)
{
    uint32_t total_minutes;
    const bool christmas_mode =
        __atomic_load_n(&s_christmas_mode_requested, __ATOMIC_ACQUIRE);
    memset(sample, 0, sizeof(*sample));
    sample->version = DASHBOARD_LINK_VERSION;
    sample->sequence = state->sequence;
    sample->speed_mmps = state->speed_mmps;
    sample->power_w = state->power_w;
    sample->maximum_speed_mmps = state->maximum_speed_mmps;
    /*
     * distance[cm] * 10 / time[cs] = speed[mm/s]. The previous factor of
     * 100 reported a speed ten times too high.
     */
    sample->average_speed_mmps = state->moving_time_cs == 0U ? 0 :
        (int32_t)(((uint64_t)state->trip_cm * 1000ULL) /
                  state->moving_time_cs);
    sample->odometer_cm = state->odometer_cm;
    sample->trip_cm = state->trip_cm;
    sample->range_m = range_metres(state->battery_energy_uwh,
                                   state->consumption_uwh_per_km);
    sample->peak_power_w = state->peak_power_w;
    sample->pack_voltage_mv = state->voltage_mv;
    sample->battery_permille = state->battery_permille;
    sample->tire_f_bar_x100 = state->tire_f_bar_x100;
    sample->tire_r_bar_x100 = state->tire_r_bar_x100;
    sample->tire_f_temp_c = state->tire_f_temp_c;
    sample->tire_r_temp_c = state->tire_r_temp_c;
    sample->status_flags = state->status_flags;
    if (christmas_mode) {
        if (!s_christmas_values_initialized) {
            dashboard_christmas_values_init(state);
            s_christmas_values_initialized = true;
        }
        /*
         * Continuous values are updated on every 50 Hz sample. Binary lamps
         * remain intentionally chattery with independent 240-700 ms holds.
         */
        dashboard_christmas_values_step();
        sample->speed_mmps = s_christmas_speed_mmps;
        sample->power_w = s_christmas_power_w;
        sample->average_speed_mmps = s_christmas_average_speed_mmps;
        sample->maximum_speed_mmps = s_christmas_maximum_speed_mmps;
        sample->odometer_cm = s_christmas_odometer_cm;
        sample->trip_cm = s_christmas_trip_cm;
        sample->range_m = s_christmas_range_m;
        sample->peak_power_w = s_christmas_peak_power_w;
        sample->pack_voltage_mv = s_christmas_pack_voltage_mv;
        sample->battery_permille = s_christmas_battery_permille;
        sample->tire_f_bar_x100 = s_christmas_tire_f_bar_x100;
        sample->tire_r_bar_x100 = s_christmas_tire_r_bar_x100;
        sample->tire_f_temp_c = s_christmas_tire_f_temp_c;
        sample->tire_r_temp_c = s_christmas_tire_r_temp_c;
        sample->status_flags = s_christmas_status;
        sample->flags |= DASHBOARD_TELEMETRY_FLAG_MOVING;
    } else {
        s_christmas_values_initialized = false;
        sample->status_flags &=
            (uint16_t)~DASHBOARD_STATUS_CHRISTMAS_MODE;
    }
    sample->status_flags |= DASHBOARD_STATUS_VALID;
    sample->status_flags &= (uint16_t)~DASHBOARD_STATUS_STALE;
    sample->uptime_ms = (uint32_t)(now_us / 1000ULL);
    sample->second = second;
    sample->turn_phase_ms = state->turn_phase_ms;
    if (christmas_mode) {
        const uint16_t turns = (uint16_t)
            (s_christmas_status &
             (uint16_t)(DASHBOARD_STATUS_TURN_LEFT |
                        DASHBOARD_STATUS_TURN_RIGHT));

        sample->status_flags = (uint16_t)
            ((sample->status_flags & (uint16_t)
              ~(DASHBOARD_STATUS_TURN_LEFT | DASHBOARD_STATUS_TURN_RIGHT)) |
             turns);
        if (turns != 0U) {
            sample->turn_phase_ms = (uint16_t)(state->sequence % 3000U);
        } else {
            sample->turn_phase_ms = DASHBOARD_TURN_PHASE_IDLE;
        }
    }
    if (sample->speed_mmps > DASHBOARD_MMPS_PER_KPH) {
        sample->flags |= DASHBOARD_TELEMETRY_FLAG_MOVING;
    }
    if (christmas_mode) {
        sample->flags |= DASHBOARD_TELEMETRY_FLAG_CHRISTMAS |
                         s_christmas_aux;
    }
    if (!__atomic_load_n(&s_output_enabled, __ATOMIC_ACQUIRE)) {
        sample->status_flags &= (uint16_t)~(DASHBOARD_STATUS_TURN_LEFT |
                                            DASHBOARD_STATUS_TURN_RIGHT);
        sample->turn_phase_ms = DASHBOARD_TURN_PHASE_IDLE;
    }
    total_minutes = ((uint32_t)(now_us / 60000000ULL) +
                     14U * 60U + 11U) % (24U * 60U);
    sample->hour = (uint8_t)(total_minutes / 60U);
    sample->minute = (uint8_t)(total_minutes % 60U);
}

#if defined(CONFIG_BUILD_CORE_V0)
static error_code_t dashboard_link_v0_christmas_cb(uint32_t type,
                                                    const void *payload,
                                                    uint32_t size,
                                                    void *arg)
{
    const uint8_t *request;

    (void)arg;
    if ((type != DASHBOARD_LINK_MSG_CHRISTMAS) ||
        (payload == NULL) || (size != 1U)) {
        return IM_ERR_INVALID_PARAM;
    }
    request = payload;
    __atomic_store_n(&s_christmas_mode_requested,
                     request[0] != 0U, __ATOMIC_RELEASE);
    return IM_OK;
}

static error_code_t dashboard_link_v0_output_cb(uint32_t type,
                                                 const void *payload,
                                                 uint32_t size,
                                                 void *arg)
{
    const uint8_t *request;

    (void)arg;
    if ((type != DASHBOARD_LINK_MSG_OUTPUT) ||
        (payload == NULL) || (size != 1U)) {
        return IM_ERR_INVALID_PARAM;
    }
    request = payload;
    __atomic_store_n(&s_output_enabled,
                     request[0] != 0U, __ATOMIC_RELEASE);
    return IM_OK;
}

static bool dashboard_link_v0_wait_until(uint64_t deadline_us)
{
    while (sys_time_get_us() < deadline_us) {
        irq_flags_t flags;
        error_code_t ret;

        /*
         * Recheck and arm the sole V0 CLINT deadline with local interrupts
         * masked. A timer IRQ delivered between the final time check and WFI
         * would otherwise cancel mtimecmp and leave the core asleep until an
         * unrelated interrupt arrived.
         */
        local_irq_save(flags);
        if (sys_time_get_us() >= deadline_us) {
            local_irq_restore(flags);
            break;
        }
        ret = hal_v0_timer_set_deadline_us(deadline_us);
        if (ret == IM_OK) {
            hal_v0_core_enter_sleep();
            local_irq_restore(flags);
            continue;
        }
        local_irq_restore(flags);
        /*
         * A missing timer is a platform fault. Keep the producer alive with a
         * bounded polling wait until the absolute deadline, then resume the
         * normal loop and retry arming on the next frame.
         */
        while (sys_time_get_us() < deadline_us) {
            sys_time_delay_us(1U);
        }
        return false;
    }
    (void)hal_v0_timer_cancel_deadline();
    return true;
}
#endif

void dashboard_link_v0_run(void)
{
    dashboard_link_telemetry_t sample;
    dashboard_vehicle_state_t state;
    uint64_t next_frame_us;
    uint64_t start_us;

    /*
     * V0 is the telemetry producer in this application. Ring initialization is
     * the only hard requirement: outbound messages use ipc_msg_reply() and do
     * not depend on V0 receiving host notifications. Treat the receive-side IRQ
     * setup as optional so a local notify failure cannot leave V0 spinning
     * before the first dashboard frame is published.
     */
    while (hal_ipc_msg_init() != IM_OK) {
        sys_time_delay_ms(10U);
    }
    {
        const uint64_t seed_us = sys_time_get_us();

        s_christmas_random = (uint32_t)(seed_us ^ (seed_us >> 32)) |
                             0x6d2b79f5U;
    }
    (void)hal_ipc_msg_clear_doorbell(HAL_IPC_MSG_DIR_HOST_TO_CORE);
    (void)hal_ipc_msg_clear_doorbell(HAL_IPC_MSG_DIR_CORE_TO_HOST);
    (void)ipc_init();
    (void)ipc_msg_register_handler(DASHBOARD_LINK_MSG_CHRISTMAS,
                                   dashboard_link_v0_christmas_cb, NULL);
    (void)ipc_msg_register_handler(DASHBOARD_LINK_MSG_OUTPUT,
                                   dashboard_link_v0_output_cb, NULL);
#if defined(CONFIG_BUILD_CORE_V0) && defined(CONFIG_DRIVER_GPIO_I2C)
    dashboard_mpu6050_init(sys_time_get_us());
#endif
    start_us = sys_time_get_us();
    vehicle_state_init(&state, start_us);
    next_frame_us = start_us;
    for (;;) {
        const uint64_t now_us = sys_time_get_us();

#if defined(CONFIG_BUILD_CORE_V0) && defined(CONFIG_DRIVER_GPIO_I2C)
        dashboard_mpu6050_poll(now_us, state.speed_mmps);
#endif
        if (now_us >= next_frame_us) {
            vehicle_state_step(&state, now_us, start_us);
            vehicle_state_fill(&state, now_us,
                               (uint8_t)((now_us / 1000000ULL) % 60ULL),
                               &sample);
            if (ipc_msg_reply(DASHBOARD_LINK_MSG_TELEMETRY,
                              &sample, sizeof(sample)) == IM_OK) {
                state.sequence++;
            }
            next_frame_us += DASHBOARD_DEMO_FRAME_US;
            if (next_frame_us <= now_us) {
                next_frame_us = now_us + DASHBOARD_DEMO_FRAME_US;
            }
        }
#if defined(CONFIG_BUILD_CORE_V0)
        if (!dashboard_link_v0_wait_until(next_frame_us)) {
            sys_time_delay_us(1U);
        }
#else
        {
            const uint64_t wait_now_us = sys_time_get_us();
            const uint64_t wait_us = next_frame_us > wait_now_us ?
                next_frame_us - wait_now_us : 0ULL;

            sys_time_delay_us((uint32_t)(wait_us < 5000ULL ?
                                           wait_us : 5000ULL));
        }
#endif
    }
}

error_code_t dashboard_link_v1_start(void)
{
    return IM_ERR_UNSUPPORTED;
}

error_code_t dashboard_link_v1_set_christmas_mode(bool enabled)
{
    const uint8_t request = enabled ? 1U : 0U;

    return ipc_msg_send_to_core(DASHBOARD_LINK_MSG_CHRISTMAS,
                                &request, sizeof(request));
}

error_code_t dashboard_link_v1_set_output_enabled(bool enabled)
{
    const uint8_t request = enabled ? 1U : 0U;

    return ipc_msg_send_to_core(DASHBOARD_LINK_MSG_OUTPUT,
                                &request, sizeof(request));
}

uint32_t dashboard_link_v1_frames(void)
{
    return 0U;
}

bool dashboard_link_v1_latest(dashboard_link_telemetry_t *sample)
{
    (void)sample;
    return false;
}

bool dashboard_link_v1_is_fresh(void)
{
    return false;
}

uint32_t dashboard_link_v1_sequence(void)
{
    return 0U;
}

uint32_t dashboard_link_v1_age_ms(void)
{
    return UINT32_MAX;
}

#else
static error_code_t dashboard_link_receive_cb(uint32_t type,
                                              const void *payload,
                                              uint32_t size,
                                              void *arg)
{
    const dashboard_link_telemetry_t *sample = payload;
    irq_flags_t flags;
    uint16_t status_flags;

    (void)arg;
    if ((type != DASHBOARD_LINK_MSG_TELEMETRY) ||
        (sample == NULL) || (size != sizeof(*sample)) ||
        (sample->version != DASHBOARD_LINK_VERSION)) {
        return IM_ERR_INVALID_PARAM;
    }
    status_flags = sample->status_flags;
    if (((status_flags & DASHBOARD_STATUS_VALID) == 0U) ||
        ((status_flags & DASHBOARD_STATUS_STALE) != 0U) ||
        (sample->turn_phase_ms >= DASHBOARD_TURN_PHASE_END_MS &&
         sample->turn_phase_ms != DASHBOARD_TURN_PHASE_IDLE)) {
        return IM_ERR_INVALID_PARAM;
    }
    if (((status_flags & DASHBOARD_STATUS_TURN_LEFT) != 0U) &&
        ((status_flags & DASHBOARD_STATUS_TURN_RIGHT) != 0U)) {
        return IM_ERR_INVALID_PARAM;
    }
    if ((status_flags &
         (DASHBOARD_STATUS_TURN_LEFT | DASHBOARD_STATUS_TURN_RIGHT)) == 0U &&
        sample->turn_phase_ms != DASHBOARD_TURN_PHASE_IDLE) {
        return IM_ERR_INVALID_PARAM;
    }
    if (((status_flags & DASHBOARD_STATUS_CHRISTMAS_MODE) != 0U) !=
        ((sample->flags & DASHBOARD_TELEMETRY_FLAG_CHRISTMAS) != 0U)) {
        return IM_ERR_INVALID_PARAM;
    }
    if (((status_flags & DASHBOARD_STATUS_CHRISTMAS_MODE) == 0U) &&
        ((sample->flags & DASHBOARD_CHRISTMAS_AUX_MASK) != 0U)) {
        return IM_ERR_INVALID_PARAM;
    }

    local_irq_save(flags);
    s_latest = *sample;
    s_latest.status_flags |= DASHBOARD_STATUS_VALID;
    s_latest.status_flags &= (uint16_t)~DASHBOARD_STATUS_STALE;
    s_latest_sequence = sample->sequence;
    s_last_rx_us = sys_time_get_us();
    s_rx_valid = true;
    s_frames++;
    local_irq_restore(flags);
    return IM_OK;
}

error_code_t dashboard_link_v1_start(void)
{
    error_code_t ret;

    if (s_initialized) {
        return IM_OK;
    }
    ret = ipc_msg_register_handler(DASHBOARD_LINK_MSG_TELEMETRY,
                                   dashboard_link_receive_cb, NULL);
    if ((ret != IM_OK) && (ret != IM_ERR_ALREADY_REGISTERED)) {
        return ret;
    }
    ret = ipc_init();
    if (ret == IM_OK) {
        s_initialized = true;
    }
    return ret;
}

error_code_t dashboard_link_v1_set_christmas_mode(bool enabled)
{
    const uint8_t request = enabled ? 1U : 0U;

    return ipc_msg_send_to_core(DASHBOARD_LINK_MSG_CHRISTMAS,
                                &request, sizeof(request));
}

error_code_t dashboard_link_v1_set_output_enabled(bool enabled)
{
    const uint8_t request = enabled ? 1U : 0U;

    return ipc_msg_send_to_core(DASHBOARD_LINK_MSG_OUTPUT,
                                &request, sizeof(request));
}

uint32_t dashboard_link_v1_frames(void)
{
    return s_frames;
}

uint32_t dashboard_link_v1_sequence(void)
{
    return s_latest_sequence;
}

bool dashboard_link_v1_latest(dashboard_link_telemetry_t *sample)
{
    irq_flags_t flags;
    bool fresh;
    uint64_t last_rx_us;
    const uint64_t now_us = sys_time_get_us();

    if (sample == NULL) {
        return false;
    }
    local_irq_save(flags);
    *sample = s_latest;
    last_rx_us = s_last_rx_us;
    local_irq_restore(flags);
    fresh = (sample->version == DASHBOARD_LINK_VERSION) &&
            ((now_us - last_rx_us) <=
             ((uint64_t)DASHBOARD_LINK_STALE_TIMEOUT_MS * 1000ULL));
    if (!fresh) {
        sample->status_flags &= (uint16_t)~DASHBOARD_STATUS_VALID;
        sample->status_flags |= DASHBOARD_STATUS_STALE;
    }
    return (sample->status_flags & DASHBOARD_STATUS_VALID) != 0U;
}

bool dashboard_link_v1_is_fresh(void)
{
    irq_flags_t flags;
    bool valid;
    uint64_t last_rx_us;
    const uint64_t now_us = sys_time_get_us();

    local_irq_save(flags);
    valid = s_rx_valid;
    last_rx_us = s_last_rx_us;
    local_irq_restore(flags);
    return valid &&
           ((now_us - last_rx_us) <=
            ((uint64_t)DASHBOARD_LINK_STALE_TIMEOUT_MS * 1000ULL));
}

uint32_t dashboard_link_v1_age_ms(void)
{
    irq_flags_t flags;
    bool valid;
    uint64_t last_rx_us;
    uint64_t age_us;
    const uint64_t now_us = sys_time_get_us();

    local_irq_save(flags);
    valid = s_rx_valid;
    last_rx_us = s_last_rx_us;
    local_irq_restore(flags);
    if (!valid) {
        return UINT32_MAX;
    }
    age_us = now_us - last_rx_us;
    return (uint32_t)((age_us + 999ULL) / 1000ULL);
}

#endif
