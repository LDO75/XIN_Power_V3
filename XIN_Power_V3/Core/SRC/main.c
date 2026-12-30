/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    main.c
  * @brief   XIN Power V3 主入口与硬件底层驱动（DAC7311 / INA226 / ADC）。
  ******************************************************************************
  */
/* USER CODE END Header */

#include "main.h"
#include "rcc.h"
#include "gpio.h"
#include "dma.h"
#include "spi.h"
#include "tim.h"
#include "i2c.h"
#include "adc.h"
#include "usart.h"

#include "buzzer.h"
#include "cst836u.h"
#include "fan_control.h"
#include "lcd.h"
#include "power_config.h"
#include "ui_page.h"

#include <stdio.h>
#include <stdlib.h>

static uint32_t s_reset_csr;
volatile uint32_t diag_stage, diag_count;
static bool diag_lcd;

static void Report(const char *s)
{
  uint16_t n = 0;
  while (s[n]) { ++n; }
  HAL_UART_Transmit(&husart1, (uint8_t *)s, n, 50);
}

static bool Reg16(uint8_t addr, uint8_t index, uint16_t *v)
{
  uint8_t b[2];
  if (HAL_I2C_Mem_Read(&hi2c1, (uint16_t)(addr << 1), index,
                       I2C_MEMADD_SIZE_8BIT, b, 2, 3) != HAL_OK)
  {
    return false;
  }
  *v = (uint16_t)((b[0] << 8) | b[1]);
  return true;
}

static int Analog(uint32_t ch, uint32_t sampleTime)
{
  ADC_ChannelConfTypeDef cfg = {0};
  cfg.Channel = ch;
  cfg.Rank = ADC_REGULAR_RANK_1;
  cfg.SamplingTime = sampleTime;
  if (HAL_ADC_ConfigChannel(&hadc1, &cfg) != HAL_OK) { return -1; }

  unsigned sum = 0;
  for (unsigned i = 0; i <= 1; i++)
  {
    if (HAL_ADC_Start(&hadc1) != HAL_OK ||
        HAL_ADC_PollForConversion(&hadc1, 3) != HAL_OK)
    {
      (void)HAL_ADC_Stop(&hadc1);
      return -1;
    }
    unsigned v = HAL_ADC_GetValue(&hadc1);
    if (HAL_ADC_Stop(&hadc1) != HAL_OK) { return -1; }
    if (i) { sum += v; } /* 切通道后丢弃首帧 */
  }
  return (int)sum;
}

/* 10k 上拉 + 10k B3950 NTC，-20°C 到 125°C，步进 5°C，返回 0.1°C */
static int Temp10(int raw)
{
  static const int lut[] = {
    3740, 3629, 3495, 3337, 3156, 2955, 2738, 2510, 2278, 2048,
    1825, 1614, 1419, 1241, 1081,  940,  815,  707,  613,  532,
     462,  401,  350,  305,  267,  234,  206,  181,  160,  142
  };
  for (unsigned i = 1; i < sizeof(lut) / sizeof(lut[0]); i++)
  {
    int d = lut[i - 1] - lut[i];
    if (raw <= lut[i - 1] && raw >= lut[i])
    {
      return -200 + 50 * ((int)i - 1) + ((lut[i - 1] - raw) * 50 + d / 2) / d;
    }
  }
  return -999;
}

/* DAC7311 (SPI2) 控制与 W25Q256 片选互斥 */
static bool dac_fault;

static void DacIdle(void)
{
  HAL_GPIO_WritePin(P_EN_Port, P_EN_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(GPIOA, GPIO_PIN_11 | GPIO_PIN_12, GPIO_PIN_SET);
  HAL_GPIO_WritePin(GPIOB, FLA_CS_Pin, GPIO_PIN_SET);
}

static bool DacWrite(unsigned ch, uint16_t code)
{
  DacIdle();
  if (code > 4095 || HAL_GPIO_ReadPin(P_EN_Port, P_EN_Pin) ||
      !HAL_GPIO_ReadPin(GPIOB, FLA_CS_Pin) || !HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_11) ||
      !HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_12) || __HAL_SPI_GET_FLAG(&hspi2, SPI_FLAG_BSY))
  {
    return false;
  }
  uint8_t frame[2] = {(uint8_t)(code >> 6), (uint8_t)(code << 2)};
  HAL_GPIO_WritePin(GPIOA, ch ? GPIO_PIN_12 : GPIO_PIN_11, GPIO_PIN_RESET);
  HAL_StatusTypeDef rc = HAL_SPI_Transmit(&hspi2, frame, 2, 10);
  bool ok = (rc == HAL_OK) && !__HAL_SPI_GET_FLAG(&hspi2, SPI_FLAG_BSY);
  DacIdle();
  return ok;
}

static uint32_t flashJedec;

static void ReadFlashId(void)
{
  uint8_t txid[4] = {0x9f, 0xff, 0xff, 0xff}, id[4] = {0};
  DacIdle();
  HAL_GPIO_WritePin(GPIOB, FLA_CS_Pin, GPIO_PIN_RESET);
  HAL_StatusTypeDef result = HAL_SPI_TransmitReceive(&hspi2, txid, id, 4, 5);
  DacIdle();
  if (result == HAL_OK)
  {
    flashJedec = ((uint32_t)id[1] << 16) | ((uint32_t)id[2] << 8) | id[3];
  }
}

/* 2.0-32.0 V 线性前馈 DAC 码值映射（出厂默认，钳位到 12-bit 范围） */
static unsigned factoryRangeCV(unsigned mv)
{
  int64_t delta = ((int64_t)mv - 5000) * 124235;
  int64_t c = (3618567000LL - delta) / 1000000LL;
  if (c < 0) { c = 0; }
  else if (c > 4095) { c = 4095; }
  return (unsigned)c;
}

static void DacStart(void)
{
  DacIdle();
  Studio_SPI2_Init();
  ReadFlashId();
  __HAL_SPI_DISABLE(&hspi2);
  hspi2.Init.CLKPhase = SPI_PHASE_2EDGE;
  hspi2.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_256;
  dac_fault = (HAL_SPI_Init(&hspi2) != HAL_OK) ||
              !DacWrite(1, 614U) || !DacWrite(0, 0U);
}

#include "bench_cv.inc"

/* LCD 传输间隙回调：保持 2 ms 采样与看门狗喂狗 */
void LCD_BackgroundService(void)
{
  if (!v3PanelActive) { return; }
  if (paintingStartup || !running)
  {
    GPIOC->BSRR = (uint32_t)GPIO_PIN_13 << 16;
    IWDG->KR = 0xAAAAU;
  }
  else if (HAL_GetTick() - sampled >= 2U)
  {
    V3ServiceSamples();
  }
}

int main(void)
{
  diag_stage = 1;
  s_reset_csr = RCC->CSR;
  __HAL_RCC_CLEAR_RESET_FLAGS();

  HAL_Init();
  diag_stage = 2;

  Studio_RCC_Init();
  diag_stage = 3;
  Studio_GPIO_Init();
  HAL_GPIO_WritePin(P_EN_Port, P_EN_Pin, GPIO_PIN_RESET);

  Studio_TIM2_Init();
  if (Buzzer_Init())
  {
    Buzzer_SetEnabled(false);
  }
  Studio_TIM1_Init();
  diag_stage = 6;
  Studio_DMA_Init();
  Studio_USART1_Init();
  Studio_USART2_Init();
  diag_stage = 7;
  Studio_SPI1_Init();
  diag_stage = 8;
  Report("LCD INIT\r\n");
  diag_lcd = LCD_Init();
  diag_stage = 9;
  if (!diag_lcd) { Report("LCD INIT FAIL\r\n"); }

  Studio_ADC1_Init();
  diag_stage = 10;
  Studio_I2C1_Init();
  DacStart();
  diag_stage = 11;

  RunPowerPanel();
  for (;;) {}
}

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  if (GPIO_Pin == TP_INT_Pin)
  {
    CST836U_NotifyInterrupt();
  }
}

void Error_Handler(void)
{
  GPIOC->BSRR = (uint32_t)GPIO_PIN_13 << 16;
  __disable_irq();
  while (1) {}
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
  (void)file;
  (void)line;
}
#endif
