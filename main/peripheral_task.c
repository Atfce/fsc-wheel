#include "peripheral_task.h"

#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "drivers/led_chain.h"

#define LED_TEST_STEP_DELAY_MS   180
#define LED_TEST_HOLD_DELAY_MS   700
#define PERIPHERAL_TASK_STACK_SIZE 4096

static const char *TAG = "peripheral_task";

// 先按分段点亮不同颜色，快速确认 WS2812 和 WS2811 的物理边界与颜色顺序。
static void led_chain_test_show_segments(void)
{
    ESP_ERROR_CHECK(led_chain_clear());

    ESP_ERROR_CHECK(led_chain_fill_segment(LED_CHAIN_SEGMENT_WS2812, 0x40, 0x00, 0x00));
    ESP_ERROR_CHECK(led_chain_refresh());
    vTaskDelay(pdMS_TO_TICKS(LED_TEST_HOLD_DELAY_MS));

    ESP_ERROR_CHECK(led_chain_clear());
    ESP_ERROR_CHECK(led_chain_fill_segment(LED_CHAIN_SEGMENT_WS2811, 0x00, 0x00, 0x40));
    ESP_ERROR_CHECK(led_chain_refresh());
    vTaskDelay(pdMS_TO_TICKS(LED_TEST_HOLD_DELAY_MS));

    ESP_ERROR_CHECK(led_chain_clear());
    ESP_ERROR_CHECK(led_chain_fill_segment(LED_CHAIN_SEGMENT_WS2812, 0x00, 0x40, 0x00));
    ESP_ERROR_CHECK(led_chain_fill_segment(LED_CHAIN_SEGMENT_WS2811, 0x40, 0x20, 0x00));
    ESP_ERROR_CHECK(led_chain_refresh());
    vTaskDelay(pdMS_TO_TICKS(LED_TEST_HOLD_DELAY_MS));
}

// 再做单点跑马，确认整条灯链的级联方向和灯珠索引顺序。
static void led_chain_test_run_chase(size_t ws2811_start)
{
    size_t total_leds = led_chain_get_total_leds();

    for (size_t i = 0; i < total_leds; ++i) {
        uint8_t r = (i < ws2811_start) ? 0x30 : 0x00;
        uint8_t g = (i < ws2811_start) ? 0x30 : 0x00;
        uint8_t b = (i < ws2811_start) ? 0x00 : 0x30;

        ESP_ERROR_CHECK(led_chain_clear());
        ESP_ERROR_CHECK(led_chain_set_pixel(i, r, g, b));
        ESP_ERROR_CHECK(led_chain_refresh());
        vTaskDelay(pdMS_TO_TICKS(LED_TEST_STEP_DELAY_MS));
    }

    ESP_ERROR_CHECK(led_chain_clear());
}

static void peripheral_task(void *arg)
{
    size_t ws2812_start = 0;
    size_t ws2812_count = 0;
    size_t ws2811_start = 0;
    size_t ws2811_count = 0;
    led_chain_config_t led_config = {
        .gpio_num = LED_CHAIN_DEFAULT_GPIO,
        .ws2812_count = LED_CHAIN_DEFAULT_WS2812_COUNT,
        .ws2811_count = LED_CHAIN_DEFAULT_WS2811_COUNT,
        .resolution_hz = LED_CHAIN_DEFAULT_RESOLUTION_HZ,
        .global_brightness = LED_CHAIN_DEFAULT_BRIGHTNESS,
        .ws2812_order = LED_CHAIN_COLOR_ORDER_GRB,
        .ws2811_order = LED_CHAIN_COLOR_ORDER_RGB,
    };

    (void)arg;

    ESP_LOGI(TAG, "初始化 LED 驱动");
    ESP_ERROR_CHECK(led_chain_init(&led_config));
    ESP_ERROR_CHECK(led_chain_clear());
    ESP_ERROR_CHECK(led_chain_set_global_brightness(48));

    ESP_ERROR_CHECK(led_chain_get_segment_range(LED_CHAIN_SEGMENT_WS2812, &ws2812_start, &ws2812_count));
    ESP_ERROR_CHECK(led_chain_get_segment_range(LED_CHAIN_SEGMENT_WS2811, &ws2811_start, &ws2811_count));

    ESP_LOGI(TAG,
             "启动 LED chain 测试: total=%u, ws2812=[%u..%u], ws2811=[%u..%u]",
             (unsigned)led_chain_get_total_leds(),
             (unsigned)ws2812_start,
             (unsigned)(ws2812_start + ws2812_count - 1),
             (unsigned)ws2811_start,
             (unsigned)(ws2811_start + ws2811_count - 1));

    while (1) {
        led_chain_test_show_segments();
        led_chain_test_run_chase(ws2811_start);
    }
}

esp_err_t peripheral_task_start(void)
{
    return xTaskCreate(peripheral_task, "peripheral_task", PERIPHERAL_TASK_STACK_SIZE, NULL, tskIDLE_PRIORITY + 1, NULL) == pdPASS
               ? ESP_OK
               : ESP_FAIL;
}
