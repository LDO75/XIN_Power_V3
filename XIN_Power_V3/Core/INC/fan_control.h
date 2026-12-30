#ifndef __FAN_CONTROL_H__
#define __FAN_CONTROL_H__

#include <stdbool.h>
#include <stdint.h>

/** @brief 启动 PB4/TIM3_CH1 风扇纯直流 0%/100% 滞回控制，初始状态为 0%（关闭）。 */
bool FanControl_Init(void);

/** @brief 设置起转温度（30~65 °C），自动确保停转温度低于起转温度至少 1 °C。 */
void FanControl_SetStartTempC(uint8_t start_c);
uint8_t FanControl_GetStartTempC(void);

/** @brief 设置停转温度（25~64 °C，严格小于当前起转温度）。 */
void FanControl_SetStopTempC(uint8_t stop_c);
uint8_t FanControl_GetStopTempC(void);

/** @brief 同时设置起转温度（30~65 °C）与停转温度（25~64 °C，自动约束 stop < start）。 */
void FanControl_SetThresholdsC(uint8_t start_c, uint8_t stop_c);

/** @brief 手动覆盖输出：>0 强制 100% 纯直流全速，0 强制关闭，-1 恢复自动滞回温控。 */
void FanControl_SetManualDuty(int8_t duty_pct);
int8_t FanControl_GetManualDuty(void);

/** @brief 保留定时器频率接口以兼容既有协议（纯直流模式下 0%/100% 无 PWM 边沿）。 */
void FanControl_SetFrequencyHz(uint16_t hz);
uint16_t FanControl_GetFrequencyHz(void);

/** @brief 计算目标状态（纯直流 0%/100% 滞回，无 PWM 调速）。 */
uint8_t FanControl_CalculateDuty(int16_t temperature_decic,
                                 bool temperature_valid);

/** @brief 按当前时间片更新风扇纯直流 0%/100% 输出。 */
void FanControl_UpdateAt(int16_t temperature_decic,
                         bool temperature_valid,
                         uint32_t now_ms);

/** @brief 兼容旧接口：内部调用 HAL_GetTick()。 */
void FanControl_Update(int16_t temperature_decic,
                       bool temperature_valid);

uint8_t FanControl_GetDutyPercent(void);

#endif /* __FAN_CONTROL_H__ */
