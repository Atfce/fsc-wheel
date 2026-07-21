#include "lcd_st7789.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_lcd_panel_vendor.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#define LCD_CMD_INVON                   0x21

typedef struct {
    uint8_t cmd;
    uint8_t data[16];
    uint8_t data_len;
    uint16_t delay_ms;
} lcd_st7789_init_cmd_t;

typedef struct {
    bool initialized;
    bool bus_initialized;
    lcd_st7789_config_t config;
    esp_lcd_panel_io_handle_t io_handle;
    esp_lcd_panel_handle_t panel_handle;
    lcd_st7789_flush_done_cb_t flush_done_cb;
    void *flush_done_user_ctx;
} lcd_st7789_ctx_t;

static lcd_st7789_ctx_t s_lcd;

static const lcd_st7789_init_cmd_t s_vendor_init_cmds[] = {
    {0xB2, {0x0C, 0x0C, 0x00, 0x33, 0x33}, 5, 0},
    {0xB7, {0x35}, 1, 0},
    {0xBB, {0x16}, 1, 0},
    {0xC0, {0x2C}, 1, 0},
    {0xC2, {0x01}, 1, 0},
    {0xC3, {0x2D}, 1, 0},
    {0xC4, {0x20}, 1, 0},
    {0xC6, {0x0F}, 1, 0},
    {0xD0, {0xA4, 0xA1}, 2, 0},
    {0xE0, {0x00, 0x19, 0x1E, 0x0A, 0x09, 0x15, 0x3D, 0x44, 0x51, 0x12, 0x03, 0x00, 0x3F, 0x3F}, 14, 0},
    {0xE1, {0x00, 0x18, 0x1E, 0x0A, 0x09, 0x25, 0x3F, 0x43, 0x52, 0x33, 0x03, 0x00, 0x3F, 0x3F}, 14, 0},
    {LCD_CMD_INVON, {0}, 0, 0},
};

// 使用 panel IO 的 DMA 完成回调，把 flush ready 通知透传给上层。
static bool lcd_st7789_on_color_trans_done(esp_lcd_panel_io_handle_t panel_io,
                                           esp_lcd_panel_io_event_data_t *edata,
                                           void *user_ctx)
{
    lcd_st7789_ctx_t *ctx = (lcd_st7789_ctx_t *)user_ctx;

    (void)panel_io;
    (void)edata;

    if (ctx->flush_done_cb != NULL) {
        return ctx->flush_done_cb(ctx->flush_done_user_ctx);
    }
    return false;
}

// 返回默认引脚、SPI host 和显示参数，和当前硬件接线保持一致。
static lcd_st7789_config_t lcd_st7789_default_config(void)
{
    lcd_st7789_config_t config = {
        .pin_dc = LCD_ST7789_DEFAULT_PIN_DC,
        .pin_cs = LCD_ST7789_DEFAULT_PIN_CS,
        .pin_scl = LCD_ST7789_DEFAULT_PIN_SCL,
        .pin_sda = LCD_ST7789_DEFAULT_PIN_SDA,
        .pin_rst = LCD_ST7789_DEFAULT_PIN_RST,
        .pin_bl = LCD_ST7789_DEFAULT_PIN_BL,
        .spi_host = LCD_ST7789_DEFAULT_SPI_HOST,
        .width = LCD_ST7789_DEFAULT_WIDTH,
        .height = LCD_ST7789_DEFAULT_HEIGHT,
        .pclk_hz = LCD_ST7789_DEFAULT_PCLK_HZ,
        .trans_queue_depth = LCD_ST7789_DEFAULT_TRANS_QUEUE,
        .backlight_active_low = true,
        .rotation = LCD_ST7789_ROTATION_0,
    };
    return config;
}

// 通过 ST7789 的地址映射能力实现硬件旋转，避免把旋转开销留给 LVGL 软件层。
static esp_err_t lcd_st7789_apply_rotation(lcd_st7789_rotation_t rotation)
{
    bool swap_xy = false;
    bool mirror_x = false;
    bool mirror_y = false;

    switch (rotation) {
    case LCD_ST7789_ROTATION_0:
        break;
    case LCD_ST7789_ROTATION_90:
        swap_xy = true;
        mirror_x = true;
        break;
    case LCD_ST7789_ROTATION_180:
        mirror_x = true;
        mirror_y = true;
        break;
    case LCD_ST7789_ROTATION_270:
        swap_xy = true;
        mirror_y = true;
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_lcd.panel_handle, swap_xy), "lcd_st7789", "set swap_xy failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_lcd.panel_handle, mirror_x, mirror_y), "lcd_st7789", "set mirror failed");
    return ESP_OK;
}

// 快速检查 LCD 相关 GPIO 是否可用。
static esp_err_t lcd_st7789_validate_pins(const lcd_st7789_config_t *config)
{
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_dc), ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid dc pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_cs), ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid cs pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_scl), ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid scl pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_sda), ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid sda pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_rst), ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid rst pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_bl), ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid bl pin");
    return ESP_OK;
}

// 下发参考资料里的厂商寄存器初始化序列，保留之前已经验证能亮屏的参数。
static esp_err_t lcd_st7789_run_vendor_init_sequence(void)
{
    for (size_t i = 0; i < sizeof(s_vendor_init_cmds) / sizeof(s_vendor_init_cmds[0]); ++i) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(s_lcd.io_handle, s_vendor_init_cmds[i].cmd,
                                                      s_vendor_init_cmds[i].data_len ? s_vendor_init_cmds[i].data : NULL,
                                                      s_vendor_init_cmds[i].data_len),
                            "lcd_st7789", "vendor init command failed");
        if (s_vendor_init_cmds[i].delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(s_vendor_init_cmds[i].delay_ms));
        }
    }
    return ESP_OK;
}

// 关闭并释放 panel、IO 和 SPI bus 资源。
static void lcd_st7789_release_resources(void)
{
    if (s_lcd.panel_handle != NULL) {
        (void)esp_lcd_panel_del(s_lcd.panel_handle);
    }
    if (s_lcd.io_handle != NULL) {
        (void)esp_lcd_panel_io_del(s_lcd.io_handle);
    }
    if (s_lcd.bus_initialized) {
        (void)spi_bus_free(s_lcd.config.spi_host);
    }
    memset(&s_lcd, 0, sizeof(s_lcd));
}

// 初始化硬件 SPI + DMA 面板 IO，并完成 ST7789 基础和厂商参数初始化。
esp_err_t lcd_st7789_init(const lcd_st7789_config_t *config)
{
    if (s_lcd.initialized) {
        return ESP_OK;
    }

    s_lcd.config = config ? *config : lcd_st7789_default_config();
    if (s_lcd.config.spi_host == 0) {
        s_lcd.config.spi_host = LCD_ST7789_DEFAULT_SPI_HOST;
    }
    if (s_lcd.config.width == 0) {
        s_lcd.config.width = LCD_ST7789_DEFAULT_WIDTH;
    }
    if (s_lcd.config.height == 0) {
        s_lcd.config.height = LCD_ST7789_DEFAULT_HEIGHT;
    }
    if (s_lcd.config.pclk_hz == 0) {
        s_lcd.config.pclk_hz = LCD_ST7789_DEFAULT_PCLK_HZ;
    }
    if (s_lcd.config.trans_queue_depth == 0) {
        s_lcd.config.trans_queue_depth = LCD_ST7789_DEFAULT_TRANS_QUEUE;
    }

    ESP_RETURN_ON_ERROR(lcd_st7789_validate_pins(&s_lcd.config), "lcd_st7789", "validate pins failed");

    const gpio_config_t bk_gpio_config = {
        .pin_bit_mask = (1ULL << s_lcd.config.pin_bl),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bk_gpio_config), "lcd_st7789", "backlight gpio config failed");
    ESP_RETURN_ON_ERROR(lcd_st7789_set_backlight(false), "lcd_st7789", "backlight off failed");

    const spi_bus_config_t bus_config = {
        .sclk_io_num = s_lcd.config.pin_scl,
        .mosi_io_num = s_lcd.config.pin_sda,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = s_lcd.config.width * s_lcd.config.height * sizeof(uint16_t),
        .flags = SPICOMMON_BUSFLAG_MASTER,
        .isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO,
        .intr_flags = 0,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(s_lcd.config.spi_host, &bus_config, SPI_DMA_CH_AUTO),
                        "lcd_st7789", "spi bus init failed");
    s_lcd.bus_initialized = true;

    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = s_lcd.config.pin_cs,
        .dc_gpio_num = s_lcd.config.pin_dc,
        .spi_mode = 0,
        .pclk_hz = s_lcd.config.pclk_hz,
        .trans_queue_depth = s_lcd.config.trans_queue_depth,
        .on_color_trans_done = NULL,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
        .flags = {
            .dc_high_on_cmd = 0,
            .dc_low_on_data = 0,
            .dc_low_on_param = 0,
            .octal_mode = 0,
            .quad_mode = 0,
            .sio_mode = 0,
            .psram_dma_direct = 0,
            .lsb_first = 0,
            .cs_high_active = 0,
        },
    };
    esp_err_t ret = esp_lcd_new_panel_io_spi(s_lcd.config.spi_host, &io_config, &s_lcd.io_handle);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }

    const esp_lcd_panel_dev_config_t panel_config = {
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = 0,
        .bits_per_pixel = 16,
        .reset_gpio_num = s_lcd.config.pin_rst,
        .vendor_config = NULL,
        .flags = {
            .reset_active_high = 0,
        },
    };
    ret = esp_lcd_new_panel_st7789(s_lcd.io_handle, &panel_config, &s_lcd.panel_handle);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }

    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = lcd_st7789_on_color_trans_done,
    };
    ret = esp_lcd_panel_io_register_event_callbacks(s_lcd.io_handle, &cbs, &s_lcd);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }

    ret = esp_lcd_panel_reset(s_lcd.panel_handle);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }
    ret = esp_lcd_panel_init(s_lcd.panel_handle);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }
    ret = lcd_st7789_run_vendor_init_sequence();
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }
    ret = lcd_st7789_apply_rotation(s_lcd.config.rotation);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }
    ret = esp_lcd_panel_disp_on_off(s_lcd.panel_handle, true);
    if (ret != ESP_OK) {
        lcd_st7789_release_resources();
        return ret;
    }

    s_lcd.initialized = true;
    ESP_RETURN_ON_ERROR(lcd_st7789_set_backlight(true), "lcd_st7789", "backlight on failed");
    return ESP_OK;
}

// 关闭背光并释放硬件资源。
esp_err_t lcd_st7789_deinit(void)
{
    if (!s_lcd.initialized) {
        return ESP_OK;
    }

    (void)lcd_st7789_set_backlight(false);
    lcd_st7789_release_resources();
    return ESP_OK;
}

// 控制背光引脚，兼容低电平有效背光。
esp_err_t lcd_st7789_set_backlight(bool on)
{
    uint32_t level = (s_lcd.config.backlight_active_low ? (on ? 0U : 1U) : (on ? 1U : 0U));
    return gpio_set_level(s_lcd.config.pin_bl, (int)level);
}

// 注册 DMA 刷新完成回调，让 LVGL 在真正传输完成后再复用 draw buffer。
esp_err_t lcd_st7789_register_flush_done_callback(lcd_st7789_flush_done_cb_t cb, void *user_ctx)
{
    s_lcd.flush_done_cb = cb;
    s_lcd.flush_done_user_ctx = user_ctx;
    return ESP_OK;
}

// 用纯色填满整个屏幕，适合快速做上电自检。
esp_err_t lcd_st7789_fill_color(uint16_t rgb565)
{
    return lcd_st7789_fill_rect(0, 0, s_lcd.config.width, s_lcd.config.height, rgb565);
}

// 用同一种 RGB565 颜色填充指定矩形区域。
esp_err_t lcd_st7789_fill_rect(uint16_t x, uint16_t y, uint16_t width, uint16_t height, uint16_t rgb565)
{
    uint32_t pixel_count = (uint32_t)width * (uint32_t)height;
    uint16_t *pixels = NULL;
    esp_err_t ret;

    ESP_RETURN_ON_FALSE(s_lcd.initialized, ESP_ERR_INVALID_STATE, "lcd_st7789", "not initialized");
    ESP_RETURN_ON_FALSE(width > 0 && height > 0, ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid rect size");
    ESP_RETURN_ON_FALSE(x < s_lcd.config.width && y < s_lcd.config.height, ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid rect origin");
    ESP_RETURN_ON_FALSE((x + width) <= s_lcd.config.width, ESP_ERR_INVALID_ARG, "lcd_st7789", "rect exceeds width");
    ESP_RETURN_ON_FALSE((y + height) <= s_lcd.config.height, ESP_ERR_INVALID_ARG, "lcd_st7789", "rect exceeds height");

    pixels = heap_caps_malloc(pixel_count * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(pixels != NULL, ESP_ERR_NO_MEM, "lcd_st7789", "no mem for fill buffer");

    for (uint32_t i = 0; i < pixel_count; ++i) {
        pixels[i] = (uint16_t)((rgb565 >> 8) | (rgb565 << 8));
    }

    ret = esp_lcd_panel_draw_bitmap(s_lcd.panel_handle, x, y, x + width, y + height, pixels);
    if (ret == ESP_OK) {
        ret = esp_lcd_panel_io_tx_param(s_lcd.io_handle, -1, NULL, 0);
    }
    heap_caps_free(pixels);
    return ret;
}

// 直接把一段 RGB565 像素块送到 panel，由底层 SPI DMA 完成搬运。
esp_err_t lcd_st7789_draw_bitmap(uint16_t x, uint16_t y, uint16_t width, uint16_t height, const uint16_t *pixels)
{
    ESP_RETURN_ON_FALSE(s_lcd.initialized, ESP_ERR_INVALID_STATE, "lcd_st7789", "not initialized");
    ESP_RETURN_ON_FALSE(pixels != NULL, ESP_ERR_INVALID_ARG, "lcd_st7789", "null pixels");
    ESP_RETURN_ON_FALSE(width > 0 && height > 0, ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid bitmap size");
    ESP_RETURN_ON_FALSE(x < s_lcd.config.width && y < s_lcd.config.height, ESP_ERR_INVALID_ARG, "lcd_st7789", "invalid bitmap origin");
    ESP_RETURN_ON_FALSE((x + width) <= s_lcd.config.width, ESP_ERR_INVALID_ARG, "lcd_st7789", "bitmap exceeds width");
    ESP_RETURN_ON_FALSE((y + height) <= s_lcd.config.height, ESP_ERR_INVALID_ARG, "lcd_st7789", "bitmap exceeds height");

    return esp_lcd_panel_draw_bitmap(s_lcd.panel_handle, x, y, x + width, y + height, pixels);
}
