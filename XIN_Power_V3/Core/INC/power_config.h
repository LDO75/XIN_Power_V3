/**
  ******************************************************************************
  * @file    power_config.h
  * @brief   XIN Power V3 量程、保护阈值与风扇控制配置。
  ******************************************************************************
  */

#ifndef __POWER_CONFIG_H__
#define __POWER_CONFIG_H__

/* 用户可调范围：2.40-32.00 V / 0.10-8.00 A */
#define POWER_CFG_VOLTAGE_MIN_MV              2400U
#define POWER_CFG_VOLTAGE_MAX_MV             32000U
#define POWER_CFG_CURRENT_MIN_MA                100U
#define POWER_CFG_CURRENT_MAX_MA               8000U

/* 硬件安全保护基准（适配酷态科 140 W / 28 V 5 A PD3.1） */
#define POWER_CFG_INPUT_TRIP_MA                 4800U
#define POWER_CFG_OUTPUT_TRIP_MA                8800U

/* 功率区 NTC 与 2 线风扇 PWM 温控参数 */
#define POWER_CFG_FAN_START_DEFAULT_C             40U
#define POWER_CFG_FAN_HYST_C                       5U
#define POWER_CFG_FAN_STOP_DEFAULT_C              35U
#define POWER_CFG_FAN_STOP_C                      35U
#define POWER_CFG_FAN_FULL_SPAN_C                 20U
#define POWER_CFG_FAN_MIN_DUTY_PCT                35U
#define POWER_CFG_FAN_KICK_MS                    400U
#define POWER_CFG_FAN_START_MIN_C                 30U
#define POWER_CFG_FAN_START_MAX_C                 65U
#define POWER_CFG_FAN_STOP_MIN_C                  25U
#define POWER_CFG_FAN_STOP_MAX_C                  64U
#define POWER_CFG_FAN_MIN_GAP_C                    1U
#define POWER_CFG_FAN_START_STEP_C                 1U

/* 过温保护阈值（OTP，°C，掉电保存） */
#define POWER_CFG_OTP_DEFAULT_C                   75U
#define POWER_CFG_OTP_MIN_C                       50U
#define POWER_CFG_OTP_MAX_C                       95U
#define POWER_CFG_OTP_RECOVER_HYST_C               5U

#endif /* __POWER_CONFIG_H__ */
