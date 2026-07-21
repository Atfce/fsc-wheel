#include "led_chain.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "driver/rmt_tx.h"
#include "esp_check.h"

#define LED_CHAIN_BYTES_PER_PIXEL     3
#define LED_CHAIN_RMT_MEM_SYMBOLS     64
#define LED_CHAIN_RMT_QUEUE_DEPTH     4
#define LED_CHAIN_RESET_TIME_US       280

typedef struct {
    bool initialized;
    led_chain_config_t config;
    size_t total_leds;
    uint8_t *logical_rgb;
    uint8_t *wire_bytes;
    rmt_channel_handle_t tx_channel;
    rmt_encoder_handle_t encoder;
    rmt_symbol_word_t bit0;
    rmt_symbol_word_t bit1;
    rmt_symbol_word_t reset;
} led_chain_ctx_t;

static led_chain_ctx_t s_led_chain;

// RMT 简单编码器回调：把 1 个数据字节编码成 8 个波形符号，
// 并在最后一个字节后追加一段低电平复位脉冲。
static size_t led_chain_encode_callback(const void *data, size_t data_size,
                                        size_t symbols_written, size_t symbols_free,
                                        rmt_symbol_word_t *symbols, bool *done, void *arg)
{
    const led_chain_ctx_t *ctx = (const led_chain_ctx_t *)arg;

    if (symbols_free < 8) {
        return 0;
    }

    size_t data_pos = symbols_written / 8;
    const uint8_t *bytes = (const uint8_t *)data;
    if (data_pos < data_size) {
        size_t symbol_pos = 0;
        for (uint8_t bitmask = 0x80; bitmask != 0; bitmask >>= 1) {
            symbols[symbol_pos++] = (bytes[data_pos] & bitmask) ? ctx->bit1 : ctx->bit0;
        }
        return symbol_pos;
    }

    symbols[0] = ctx->reset;
    *done = true;
    return 1;
}

// 构造当前硬件原型的默认灯链配置。
static led_chain_config_t led_chain_default_config(void)
{
    led_chain_config_t config = {
        .gpio_num = LED_CHAIN_DEFAULT_GPIO,
        .ws2812_count = LED_CHAIN_DEFAULT_WS2812_COUNT,
        .ws2811_count = LED_CHAIN_DEFAULT_WS2811_COUNT,
        .resolution_hz = LED_CHAIN_DEFAULT_RESOLUTION_HZ,
        .global_brightness = LED_CHAIN_DEFAULT_BRIGHTNESS,
        .ws2812_order = LED_CHAIN_COLOR_ORDER_GRB,
        .ws2811_order = LED_CHAIN_COLOR_ORDER_RGB,
    };
    return config;
}

// 在分段操作前校验 segment 是否合法。
static esp_err_t led_chain_validate_segment(led_chain_segment_t segment)
{
    if (segment != LED_CHAIN_SEGMENT_WS2812 && segment != LED_CHAIN_SEGMENT_WS2811) {
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

// 应用全局亮度缩放，避免上电测试时电流过大。
static uint8_t led_chain_scale(uint8_t value, uint8_t brightness)
{
    return (uint8_t)(((uint16_t)value * brightness) / 255U);
}

// 预计算逻辑 0、逻辑 1 以及复位锁存时间对应的 RMT 波形符号。
static void led_chain_build_timing_symbols(void)
{
    uint32_t ticks_per_us = s_led_chain.config.resolution_hz / 1000000UL;
    s_led_chain.bit0.level0 = 1;
    s_led_chain.bit0.duration0 = (uint16_t)(ticks_per_us * 3 / 10);
    s_led_chain.bit0.level1 = 0;
    s_led_chain.bit0.duration1 = (uint16_t)(ticks_per_us * 9 / 10);

    s_led_chain.bit1.level0 = 1;
    s_led_chain.bit1.duration0 = (uint16_t)(ticks_per_us * 9 / 10);
    s_led_chain.bit1.level1 = 0;
    s_led_chain.bit1.duration1 = (uint16_t)(ticks_per_us * 3 / 10);

    s_led_chain.reset.level0 = 0;
    s_led_chain.reset.duration0 = (uint16_t)(ticks_per_us * (LED_CHAIN_RESET_TIME_US / 2));
    s_led_chain.reset.level1 = 0;
    s_led_chain.reset.duration1 = (uint16_t)(ticks_per_us * (LED_CHAIN_RESET_TIME_US / 2));
}

// 按目标灯珠要求的颜色顺序，把一个 RGB 像素打包成线上发送格式。
static void led_chain_pack_pixel(uint8_t *dst, uint8_t r, uint8_t g, uint8_t b, led_chain_color_order_t order)
{
    switch (order) {
    case LED_CHAIN_COLOR_ORDER_RGB:
        dst[0] = r;
        dst[1] = g;
        dst[2] = b;
        break;
    case LED_CHAIN_COLOR_ORDER_GRB:
        dst[0] = g;
        dst[1] = r;
        dst[2] = b;
        break;
    case LED_CHAIN_COLOR_ORDER_BRG:
        dst[0] = b;
        dst[1] = r;
        dst[2] = g;
        break;
    default:
        dst[0] = r;
        dst[1] = g;
        dst[2] = b;
        break;
    }
}

// 每次刷新前，根据逻辑 RGB 缓冲区重建实际发送缓冲区。
static esp_err_t led_chain_rebuild_wire_buffer(void)
{
    if (!s_led_chain.initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    for (size_t i = 0; i < s_led_chain.total_leds; ++i) {
        size_t logical_offset = i * LED_CHAIN_BYTES_PER_PIXEL;
        uint8_t r = led_chain_scale(s_led_chain.logical_rgb[logical_offset + 0], s_led_chain.config.global_brightness);
        uint8_t g = led_chain_scale(s_led_chain.logical_rgb[logical_offset + 1], s_led_chain.config.global_brightness);
        uint8_t b = led_chain_scale(s_led_chain.logical_rgb[logical_offset + 2], s_led_chain.config.global_brightness);
        led_chain_color_order_t order = (i < s_led_chain.config.ws2812_count) ?
            s_led_chain.config.ws2812_order : s_led_chain.config.ws2811_order;
        led_chain_pack_pixel(&s_led_chain.wire_bytes[logical_offset], r, g, b, order);
    }

    return ESP_OK;
}

// 分配缓存、创建 RMT 通道和编码器，并在初始化后先清屏一次。
esp_err_t led_chain_init(const led_chain_config_t *config)
{
    if (s_led_chain.initialized) {
        return ESP_OK;
    }

    s_led_chain.config = config ? *config : led_chain_default_config();
    s_led_chain.total_leds = (size_t)s_led_chain.config.ws2812_count + (size_t)s_led_chain.config.ws2811_count;

    ESP_RETURN_ON_FALSE(s_led_chain.total_leds > 0, ESP_ERR_INVALID_ARG, "led_chain", "empty led chain");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(s_led_chain.config.gpio_num), ESP_ERR_INVALID_ARG, "led_chain", "invalid gpio");
    if (s_led_chain.config.resolution_hz == 0) {
        s_led_chain.config.resolution_hz = LED_CHAIN_DEFAULT_RESOLUTION_HZ;
    }
    led_chain_build_timing_symbols();

    size_t buffer_size = s_led_chain.total_leds * LED_CHAIN_BYTES_PER_PIXEL;
    s_led_chain.logical_rgb = calloc(buffer_size, sizeof(uint8_t));
    s_led_chain.wire_bytes = calloc(buffer_size, sizeof(uint8_t));
    if (!s_led_chain.logical_rgb || !s_led_chain.wire_bytes) {
        free(s_led_chain.logical_rgb);
        free(s_led_chain.wire_bytes);
        memset(&s_led_chain, 0, sizeof(s_led_chain));
        return ESP_ERR_NO_MEM;
    }

    rmt_tx_channel_config_t tx_chan_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = s_led_chain.config.gpio_num,
        .mem_block_symbols = LED_CHAIN_RMT_MEM_SYMBOLS,
        .resolution_hz = s_led_chain.config.resolution_hz,
        .trans_queue_depth = LED_CHAIN_RMT_QUEUE_DEPTH,
    };
    esp_err_t ret = rmt_new_tx_channel(&tx_chan_config, &s_led_chain.tx_channel);
    if (ret != ESP_OK) {
        free(s_led_chain.logical_rgb);
        free(s_led_chain.wire_bytes);
        memset(&s_led_chain, 0, sizeof(s_led_chain));
        return ret;
    }

    rmt_simple_encoder_config_t encoder_config = {
        .callback = led_chain_encode_callback,
        .arg = &s_led_chain,
    };
    ret = rmt_new_simple_encoder(&encoder_config, &s_led_chain.encoder);
    if (ret != ESP_OK) {
        (void)rmt_del_channel(s_led_chain.tx_channel);
        free(s_led_chain.logical_rgb);
        free(s_led_chain.wire_bytes);
        memset(&s_led_chain, 0, sizeof(s_led_chain));
        return ret;
    }

    ret = rmt_enable(s_led_chain.tx_channel);
    if (ret != ESP_OK) {
        (void)rmt_del_encoder(s_led_chain.encoder);
        (void)rmt_del_channel(s_led_chain.tx_channel);
        free(s_led_chain.logical_rgb);
        free(s_led_chain.wire_bytes);
        memset(&s_led_chain, 0, sizeof(s_led_chain));
        return ret;
    }

    s_led_chain.initialized = true;
    return led_chain_clear();
}

// 停止发送相关资源，并释放驱动内部申请的内存。
esp_err_t led_chain_deinit(void)
{
    if (!s_led_chain.initialized) {
        return ESP_OK;
    }

    (void)led_chain_clear();
    if (s_led_chain.tx_channel) {
        (void)rmt_disable(s_led_chain.tx_channel);
    }
    if (s_led_chain.encoder) {
        (void)rmt_del_encoder(s_led_chain.encoder);
    }
    if (s_led_chain.tx_channel) {
        (void)rmt_del_channel(s_led_chain.tx_channel);
    }

    free(s_led_chain.logical_rgb);
    free(s_led_chain.wire_bytes);
    memset(&s_led_chain, 0, sizeof(s_led_chain));
    return ESP_OK;
}

// 返回整条级联灯链的总灯珠数量。
size_t led_chain_get_total_leds(void)
{
    return s_led_chain.total_leds;
}

// 把逻辑分段编号转换成起始下标和灯珠数量。
esp_err_t led_chain_get_segment_range(led_chain_segment_t segment, size_t *start_index, size_t *count)
{
    ESP_RETURN_ON_FALSE(s_led_chain.initialized, ESP_ERR_INVALID_STATE, "led_chain", "not initialized");
    ESP_RETURN_ON_ERROR(led_chain_validate_segment(segment), "led_chain", "invalid segment");
    ESP_RETURN_ON_FALSE(start_index && count, ESP_ERR_INVALID_ARG, "led_chain", "null output");

    if (segment == LED_CHAIN_SEGMENT_WS2812) {
        *start_index = 0;
        *count = s_led_chain.config.ws2812_count;
    } else {
        *start_index = s_led_chain.config.ws2812_count;
        *count = s_led_chain.config.ws2811_count;
    }

    return ESP_OK;
}

// 更新全局亮度缩放值，真正生效要等下一次 refresh。
esp_err_t led_chain_set_global_brightness(uint8_t brightness)
{
    ESP_RETURN_ON_FALSE(s_led_chain.initialized, ESP_ERR_INVALID_STATE, "led_chain", "not initialized");
    s_led_chain.config.global_brightness = brightness;
    return ESP_OK;
}

// 按逻辑 RGB 顺序更新单颗灯珠，调用 refresh() 后才会真正发到线上。
esp_err_t led_chain_set_pixel(size_t index, uint8_t r, uint8_t g, uint8_t b)
{
    ESP_RETURN_ON_FALSE(s_led_chain.initialized, ESP_ERR_INVALID_STATE, "led_chain", "not initialized");
    ESP_RETURN_ON_FALSE(index < s_led_chain.total_leds, ESP_ERR_INVALID_ARG, "led_chain", "index out of range");

    size_t offset = index * LED_CHAIN_BYTES_PER_PIXEL;
    s_led_chain.logical_rgb[offset + 0] = r;
    s_led_chain.logical_rgb[offset + 1] = g;
    s_led_chain.logical_rgb[offset + 2] = b;
    return ESP_OK;
}

// 用同一种 RGB 颜色填充一段连续的逻辑灯珠区间。
esp_err_t led_chain_fill_range(size_t start_index, size_t count, uint8_t r, uint8_t g, uint8_t b)
{
    ESP_RETURN_ON_FALSE(s_led_chain.initialized, ESP_ERR_INVALID_STATE, "led_chain", "not initialized");
    ESP_RETURN_ON_FALSE(start_index + count <= s_led_chain.total_leds, ESP_ERR_INVALID_ARG, "led_chain", "range out of bounds");

    for (size_t i = 0; i < count; ++i) {
        ESP_RETURN_ON_ERROR(led_chain_set_pixel(start_index + i, r, g, b), "led_chain", "fill range failed");
    }
    return ESP_OK;
}

// 填充一个预定义分段，调用方不需要自己做下标换算。
esp_err_t led_chain_fill_segment(led_chain_segment_t segment, uint8_t r, uint8_t g, uint8_t b)
{
    size_t start_index = 0;
    size_t count = 0;
    ESP_RETURN_ON_ERROR(led_chain_get_segment_range(segment, &start_index, &count), "led_chain", "get segment failed");
    return led_chain_fill_range(start_index, count, r, g, b);
}

// 清空逻辑帧缓冲，并立即发送一帧全灭数据。
esp_err_t led_chain_clear(void)
{
    ESP_RETURN_ON_FALSE(s_led_chain.initialized, ESP_ERR_INVALID_STATE, "led_chain", "not initialized");
    memset(s_led_chain.logical_rgb, 0, s_led_chain.total_leds * LED_CHAIN_BYTES_PER_PIXEL);
    return led_chain_refresh();
}

// 把当前帧缓冲转换成 RMT 发送数据，并阻塞等待发送完成。
esp_err_t led_chain_refresh(void)
{
    ESP_RETURN_ON_FALSE(s_led_chain.initialized, ESP_ERR_INVALID_STATE, "led_chain", "not initialized");
    ESP_RETURN_ON_ERROR(led_chain_rebuild_wire_buffer(), "led_chain", "build wire data failed");

    rmt_transmit_config_t tx_config = {
        .loop_count = 0,
    };
    ESP_RETURN_ON_ERROR(rmt_transmit(s_led_chain.tx_channel, s_led_chain.encoder,
                                     s_led_chain.wire_bytes,
                                     s_led_chain.total_leds * LED_CHAIN_BYTES_PER_PIXEL,
                                     &tx_config),
                        "led_chain", "rmt transmit failed");
    return rmt_tx_wait_all_done(s_led_chain.tx_channel, -1);
}
