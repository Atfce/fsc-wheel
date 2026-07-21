#pragma once

#include <stddef.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LED_CHAIN_DEFAULT_GPIO            GPIO_NUM_12
#define LED_CHAIN_DEFAULT_WS2812_COUNT    10
#define LED_CHAIN_DEFAULT_WS2811_COUNT    8
#define LED_CHAIN_DEFAULT_RESOLUTION_HZ   10000000UL
#define LED_CHAIN_DEFAULT_BRIGHTNESS      32

typedef enum {
    LED_CHAIN_SEGMENT_WS2812 = 0,
    LED_CHAIN_SEGMENT_WS2811,
} led_chain_segment_t;

typedef enum {
    LED_CHAIN_COLOR_ORDER_RGB = 0,
    LED_CHAIN_COLOR_ORDER_GRB,
    LED_CHAIN_COLOR_ORDER_BRG,
} led_chain_color_order_t;

typedef struct {
    gpio_num_t gpio_num;
    uint16_t ws2812_count;
    uint16_t ws2811_count;
    uint32_t resolution_hz;
    uint8_t global_brightness;
    led_chain_color_order_t ws2812_order;
    led_chain_color_order_t ws2811_order;
} led_chain_config_t;

esp_err_t led_chain_init(const led_chain_config_t *config);
esp_err_t led_chain_deinit(void);

size_t led_chain_get_total_leds(void);
esp_err_t led_chain_get_segment_range(led_chain_segment_t segment, size_t *start_index, size_t *count);

esp_err_t led_chain_set_global_brightness(uint8_t brightness);
esp_err_t led_chain_set_pixel(size_t index, uint8_t r, uint8_t g, uint8_t b);
esp_err_t led_chain_fill_range(size_t start_index, size_t count, uint8_t r, uint8_t g, uint8_t b);
esp_err_t led_chain_fill_segment(led_chain_segment_t segment, uint8_t r, uint8_t g, uint8_t b);
esp_err_t led_chain_clear(void);
esp_err_t led_chain_refresh(void);

#ifdef __cplusplus
}
#endif
