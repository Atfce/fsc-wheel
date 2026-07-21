#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LCD_ST7789_DEFAULT_WIDTH           240
#define LCD_ST7789_DEFAULT_HEIGHT          320
#define LCD_ST7789_DEFAULT_PIN_DC          GPIO_NUM_9
#define LCD_ST7789_DEFAULT_PIN_CS          GPIO_NUM_8
#define LCD_ST7789_DEFAULT_PIN_SCL         GPIO_NUM_18
#define LCD_ST7789_DEFAULT_PIN_SDA         GPIO_NUM_17
#define LCD_ST7789_DEFAULT_PIN_RST         GPIO_NUM_16
#define LCD_ST7789_DEFAULT_PIN_BL          GPIO_NUM_15
#define LCD_ST7789_DEFAULT_SPI_HOST        SPI2_HOST
#define LCD_ST7789_DEFAULT_PCLK_HZ         (40 * 1000 * 1000)
#define LCD_ST7789_DEFAULT_TRANS_QUEUE     10

typedef enum {
    LCD_ST7789_ROTATION_0 = 0,
    LCD_ST7789_ROTATION_90,
    LCD_ST7789_ROTATION_180,
    LCD_ST7789_ROTATION_270,
} lcd_st7789_rotation_t;

typedef bool (*lcd_st7789_flush_done_cb_t)(void *user_ctx);

typedef struct {
    gpio_num_t pin_dc;
    gpio_num_t pin_cs;
    gpio_num_t pin_scl;
    gpio_num_t pin_sda;
    gpio_num_t pin_rst;
    gpio_num_t pin_bl;
    spi_host_device_t spi_host;
    uint16_t width;
    uint16_t height;
    uint32_t pclk_hz;
    size_t trans_queue_depth;
    bool backlight_active_low;
    lcd_st7789_rotation_t rotation;
} lcd_st7789_config_t;

esp_err_t lcd_st7789_init(const lcd_st7789_config_t *config);
esp_err_t lcd_st7789_deinit(void);

esp_err_t lcd_st7789_set_backlight(bool on);
esp_err_t lcd_st7789_fill_color(uint16_t rgb565);
esp_err_t lcd_st7789_fill_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height, uint16_t rgb565);
esp_err_t lcd_st7789_draw_bitmap(uint16_t x, uint16_t y, uint16_t width, uint16_t height, const uint16_t *pixels);
esp_err_t lcd_st7789_register_flush_done_callback(lcd_st7789_flush_done_cb_t cb, void *user_ctx);

#ifdef __cplusplus
}
#endif
