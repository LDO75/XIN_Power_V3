/**
  ******************************************************************************
  * @file    ui_layout.c
  * @brief   320x240数控电源UI布局和主题参数。
  ******************************************************************************
  */

#include "ui_layout.h"
#include "lcd.h"

#include <stddef.h>

/*
 * 页面所有主区域的绝对坐标集中在此处。
 * 后续调整一整行或一整列时，只需修改这个结构。
 */
const UI_Layout_t g_ui_layout =
{
  .top_bar = {0U, 0U, 320U, 24U},
  .mode_badge = {4U, 4U, 60U, 16U},
  .input_voltage_label = {72U, 5U, 34U, 14U},
  .input_voltage_value = {106U, 5U, 54U, 14U},
  .top_separator = {160U, 6U, 1U, 12U},
  .temperature_label = {170U, 5U, 50U, 14U},
  .temperature_value = {220U, 5U, 32U, 14U},
  .touch_warning = {252U, 5U, 28U, 14U},
  .output_badge = {280U, 4U, 36U, 16U},
  .voltage_card = {6U, 26U, 153U, 88U},
  .current_card = {162U, 26U, 153U, 88U},
  .voltage_dynamic = {12U, 45U, 141U, 64U},
  .current_dynamic = {168U, 45U, 141U, 64U},
  .stats_panel = {6U, 118U, 308U, 38U},
  .stats_values = {8U, 136U, 304U, 17U},
  .buttons =
  {
    {6U, 162U, 73U, 70U},
    {84U, 162U, 73U, 70U},
    {162U, 162U, 73U, 70U},
    {240U, 162U, 73U, 70U}
  },
  .page_indicator = {145U, 233U, 31U, 7U},
  .secondary_header = {0U, 0U, 320U, 28U},
  .brightness_card = {12U, 34U, 296U, 43U},
  .brightness_minus = {220U, 39U, 34U, 33U},
  .brightness_plus = {262U, 39U, 34U, 33U},
  .buzzer_card = {12U, 80U, 296U, 43U},
  .buzzer_switch = {244U, 88U, 48U, 27U},
  .orientation_card = {12U, 126U, 296U, 43U},
  .orientation_switch = {226U, 134U, 66U, 27U},
  .calibration_card = {12U, 172U, 296U, 43U},
  /* 显示顺序为：设置页、数字页。 */
  .page_dot_x = {155U, 165U},
  .page_dot_y = 236U
};

/*
 * 颜色、线宽和圆角集中在此处。
 * 页面绘制文件不再分散保存RGB数值。
 */
const UI_Theme_t g_ui_theme =
{
  .background = LCD_RGB565(8U, 12U, 18U),
  .top_bar = LCD_RGB565(14U, 21U, 32U),
  .panel = LCD_RGB565(16U, 24U, 36U),
  .panel_voltage_selected = LCD_RGB565(12U, 34U, 42U),
  .panel_current_selected = LCD_RGB565(38U, 28U, 14U),
  .panel_border = LCD_RGB565(46U, 66U, 92U),
  .dark_pill = LCD_RGB565(10U, 15U, 24U),
  .button = LCD_RGB565(22U, 32U, 48U),
  .button_step = LCD_RGB565(26U, 38U, 58U),
  .button_out_off = LCD_RGB565(214U, 52U, 62U),
  .button_out_on = LCD_RGB565(18U, 192U, 108U),
  .voltage = LCD_RGB565(32U, 236U, 200U),
  .current = LCD_RGB565(255U, 196U, 68U),
  .green = LCD_RGB565(24U, 206U, 114U),
  .red = LCD_RGB565(242U, 68U, 78U),
  .purple = LCD_RGB565(196U, 158U, 255U),
  .label = LCD_RGB565(148U, 174U, 202U),
  .text = LCD_RGB565(236U, 244U, 252U),
  .white = LCD_RGB565(255U, 255U, 255U),
  .black = LCD_RGB565(8U, 12U, 18U),
  .cv_background = LCD_RGB565(10U, 46U, 32U),
  .cc_background = LCD_RGB565(56U, 38U, 10U),
  .output_on_background = LCD_RGB565(10U, 48U, 32U),
  .output_off_background = LCD_RGB565(52U, 16U, 20U),
  .panel_border_width = 2U,
  .gauge_height = 4U,
  .card_radius = 7U,
  .inner_radius = 5U,
  .button_radius = 8U
};

/*
 * 页面组件无法覆盖到的窄缝集中在这里。
 * 页面切换只擦除这些区域，避免整屏清空产生黑屏闪烁。
 */
const UI_Rect_t g_ui_numeric_clear_regions[] =
{
  {0U, 24U, 320U, 2U},
  {0U, 114U, 320U, 4U},
  {0U, 156U, 320U, 6U},
  {0U, 232U, 320U, 8U},
  {0U, 26U, 6U, 206U},
  {159U, 26U, 3U, 88U},
  {315U, 26U, 5U, 88U},
  {314U, 118U, 6U, 38U},
  {79U, 162U, 5U, 70U},
  {157U, 162U, 5U, 70U},
  {235U, 162U, 5U, 70U},
  {313U, 162U, 7U, 70U}
};

const uint8_t g_ui_numeric_clear_region_count =
  (uint8_t)(sizeof(g_ui_numeric_clear_regions) / sizeof(g_ui_numeric_clear_regions[0]));

const UI_Rect_t g_ui_settings_clear_regions[] =
{
  {0U, 28U, 320U, 6U},
  {0U, 215U, 320U, 25U},
  {0U, 34U, 12U, 181U},
  {308U, 34U, 12U, 181U},
  {0U, 77U, 320U, 3U},
  {0U, 123U, 320U, 3U},
  {0U, 169U, 320U, 3U}
};

const uint8_t g_ui_settings_clear_region_count =
  (uint8_t)(sizeof(g_ui_settings_clear_regions) / sizeof(g_ui_settings_clear_regions[0]));

/**
 * @brief  判断屏幕坐标是否位于指定布局矩形内。
 * @param  rect 布局矩形指针。
 * @param  x 屏幕X坐标。
 * @param  y 屏幕Y坐标。
 * @retval 位于矩形内时返回true。
 */
bool UI_LayoutContains(const UI_Rect_t *rect, uint16_t x, uint16_t y)
{
  if (rect == NULL)
  {
    return false;
  }

  return ((x >= rect->x) &&
          (y >= rect->y) &&
          (x < (uint16_t)(rect->x + rect->width)) &&
          (y < (uint16_t)(rect->y + rect->height)));
}
