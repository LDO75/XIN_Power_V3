#include "fan_control.h"

#include "power_config.h"
#include "tim.h"

#define FAN_DUTY_MAX_PERCENT 100U

static uint8_t s_duty_percent;
static uint8_t s_start_temp_c = POWER_CFG_FAN_START_DEFAULT_C;
static uint8_t s_stop_temp_c = POWER_CFG_FAN_STOP_DEFAULT_C;
static uint16_t s_freq_hz = 1000U;
static int8_t s_manual_duty = -1;
static bool s_pwm_ready;
static bool s_fan_running;

static uint8_t FanControl_ClampStartC(uint8_t c)
{
  if (c < POWER_CFG_FAN_START_MIN_C) { return POWER_CFG_FAN_START_MIN_C; }
  if (c > POWER_CFG_FAN_START_MAX_C) { return POWER_CFG_FAN_START_MAX_C; }
  return c;
}

static uint8_t FanControl_ClampStopC(uint8_t c, uint8_t start_c)
{
  uint8_t max_stop = (start_c > (POWER_CFG_FAN_STOP_MIN_C + POWER_CFG_FAN_MIN_GAP_C))
                         ? (uint8_t)(start_c - POWER_CFG_FAN_MIN_GAP_C)
                         : POWER_CFG_FAN_STOP_MIN_C;
  if (max_stop > POWER_CFG_FAN_STOP_MAX_C) { max_stop = POWER_CFG_FAN_STOP_MAX_C; }
  if (c < POWER_CFG_FAN_STOP_MIN_C) { return POWER_CFG_FAN_STOP_MIN_C; }
  if (c > max_stop) { return max_stop; }
  return c;
}

static void FanControl_ApplyDutyForce(uint8_t duty, bool force)
{
  uint8_t dc_duty = (duty > 0U) ? FAN_DUTY_MAX_PERCENT : 0U;
  uint32_t period;
  uint32_t compare;

  if (!s_pwm_ready || (!force && (dc_duty == s_duty_percent)))
  {
    return;
  }

  period = __HAL_TIM_GET_AUTORELOAD(&htim3) + 1U;
  compare = (dc_duty > 0U) ? period : 0U;
  __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_1, compare);
  s_duty_percent = dc_duty;
}

static void FanControl_ApplyDuty(uint8_t duty)
{
  FanControl_ApplyDutyForce(duty, false);
}

void FanControl_SetFrequencyHz(uint16_t hz)
{
  uint32_t psc;
  uint32_t arr;

  if (hz < 20U) { hz = 20U; }
  if (hz > 25000U) { hz = 25000U; }

  if (hz <= 150U)
  {
    /* 144 MHz / 1440 = 100 kHz tick (4000 steps @ 25 Hz, 5000 steps @ 20 Hz) */
    psc = 1439U;
    arr = (100000UL / hz) - 1U;
  }
  else if (hz <= 2500U)
  {
    /* 144 MHz / 144 = 1 MHz tick */
    psc = 143U;
    arr = (1000000UL / hz) - 1U;
  }
  else
  {
    /* 144 MHz direct */
    psc = 0U;
    arr = (144000000UL / hz) - 1U;
    if (arr > 65535U) { arr = 65535U; }
  }

  __HAL_TIM_SET_PRESCALER(&htim3, psc);
  __HAL_TIM_SET_AUTORELOAD(&htim3, arr);
  htim3.Instance->EGR = TIM_EGR_UG;
  s_freq_hz = hz;
  FanControl_ApplyDutyForce(s_duty_percent, true);
}

uint16_t FanControl_GetFrequencyHz(void)
{
  return s_freq_hz;
}

bool FanControl_Init(void)
{
  __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_1, 0U);
  s_duty_percent = 0U;
  s_fan_running = false;
  s_manual_duty = -1;
  s_pwm_ready = (HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_1) == HAL_OK);
  return s_pwm_ready;
}

void FanControl_SetStartTempC(uint8_t start_c)
{
  s_start_temp_c = FanControl_ClampStartC(start_c);
  s_stop_temp_c = FanControl_ClampStopC(s_stop_temp_c, s_start_temp_c);
}

uint8_t FanControl_GetStartTempC(void)
{
  return s_start_temp_c;
}

void FanControl_SetStopTempC(uint8_t stop_c)
{
  s_stop_temp_c = FanControl_ClampStopC(stop_c, s_start_temp_c);
}

uint8_t FanControl_GetStopTempC(void)
{
  return s_stop_temp_c;
}

void FanControl_SetThresholdsC(uint8_t start_c, uint8_t stop_c)
{
  s_start_temp_c = FanControl_ClampStartC(start_c);
  s_stop_temp_c = FanControl_ClampStopC(stop_c, s_start_temp_c);
}

void FanControl_SetManualDuty(int8_t duty_pct)
{
  if (duty_pct < 0)
  {
    s_manual_duty = -1;
    return;
  }
  if (duty_pct == 0)
  {
    s_manual_duty = 0;
    s_fan_running = false;
  }
  else
  {
    s_manual_duty = (int8_t)FAN_DUTY_MAX_PERCENT;
    s_fan_running = true;
  }
}

int8_t FanControl_GetManualDuty(void)
{
  return s_manual_duty;
}

uint8_t FanControl_CalculateDuty(int16_t temperature_decic,
                                 bool temperature_valid)
{
  int16_t start_decic = (int16_t)s_start_temp_c * 10;
  int16_t stop_decic = (int16_t)s_stop_temp_c * 10;

  if (s_manual_duty >= 0)
  {
    return (s_manual_duty > 0) ? FAN_DUTY_MAX_PERCENT : 0U;
  }
  if (!temperature_valid)
  {
    s_fan_running = true;
    return FAN_DUTY_MAX_PERCENT;
  }
  if (!s_fan_running)
  {
    if (temperature_decic >= start_decic)
    {
      s_fan_running = true;
    }
    else
    {
      return 0U;
    }
  }
  else if (temperature_decic <= stop_decic)
  {
    s_fan_running = false;
    return 0U;
  }

  /* Pure DC 0%/100% hysteresis control: always 100% full-on while running. */
  return FAN_DUTY_MAX_PERCENT;
}

void FanControl_UpdateAt(int16_t temperature_decic,
                         bool temperature_valid,
                         uint32_t now_ms)
{
  (void)now_ms;
  FanControl_ApplyDuty(FanControl_CalculateDuty(temperature_decic, temperature_valid));
}

void FanControl_Update(int16_t temperature_decic,
                       bool temperature_valid)
{
  FanControl_UpdateAt(temperature_decic, temperature_valid, HAL_GetTick());
}

uint8_t FanControl_GetDutyPercent(void)
{
  return s_duty_percent;
}
