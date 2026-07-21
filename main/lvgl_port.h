#pragma once

#include "esp_err.h"
#include "drivers/lcd_st7789.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LVGL_PORT_HOR_RES    LCD_ST7789_DEFAULT_HEIGHT
#define LVGL_PORT_VER_RES    LCD_ST7789_DEFAULT_WIDTH

esp_err_t lvgl_port_init(void);

#ifdef __cplusplus
}
#endif
