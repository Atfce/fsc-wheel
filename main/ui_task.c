#include "ui_task.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "lvgl.h"
#include "drivers/ft6236u_touch.h"
#include "drivers/lcd_st7789.h"
#include "lvgl_port.h"

#define UI_HANDLER_DELAY_MS   5
#define UI_TASK_STACK_SIZE    8192

static const char *TAG = "ui_task";

// 点击按钮时更新计数，顺便验证触摸输入已经打通到 LVGL。
static void demo_button_event_cb(lv_event_t *e)
{
    static uint32_t click_count = 0;
    lv_obj_t *counter_label = (lv_obj_t *)lv_event_get_user_data(e);

    click_count++;
    lv_label_set_text_fmt(counter_label, "Touch count: %lu", (unsigned long)click_count);
}

// 创建一个最小可交互页面，验证显示、旋转和触摸链路。
static void create_demo_ui(uint8_t chip_id, uint8_t fw_ver)
{
    lv_obj_t *screen = lv_scr_act();
    lv_obj_t *title;
    lv_obj_t *chip_label;
    lv_obj_t *counter_label;
    lv_obj_t *button;
    lv_obj_t *button_label;

    lv_obj_set_style_bg_color(screen, lv_color_hex(0x101418), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    title = lv_label_create(screen);
    lv_label_set_text(title, "LVGL 8 Ready");
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    chip_label = lv_label_create(screen);
    lv_label_set_text_fmt(chip_label, "Touch IC: 0x%02X  FW: 0x%02X", chip_id, fw_ver);
    lv_obj_set_style_text_color(chip_label, lv_color_hex(0xA8B3C2), 0);
    lv_obj_align(chip_label, LV_ALIGN_TOP_MID, 0, 60);

    button = lv_btn_create(screen);
    lv_obj_set_size(button, 160, 64);
    lv_obj_align(button, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(button, 20, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x2D7CFF), 0);

    button_label = lv_label_create(button);
    lv_label_set_text(button_label, "Tap Me");
    lv_obj_center(button_label);

    counter_label = lv_label_create(screen);
    lv_label_set_text(counter_label, "Touch count: 0");
    lv_obj_set_style_text_color(counter_label, lv_color_white(), 0);
    lv_obj_align(counter_label, LV_ALIGN_BOTTOM_MID, 0, -36);

    lv_obj_add_event_cb(button, demo_button_event_cb, LV_EVENT_CLICKED, counter_label);
}

static void ui_task(void *arg)
{
    uint8_t touch_chip_id = 0;
    uint8_t touch_fw_ver = 0;
    lcd_st7789_config_t lcd_config = {
        .pin_dc = LCD_ST7789_DEFAULT_PIN_DC,
        .pin_cs = LCD_ST7789_DEFAULT_PIN_CS,
        .pin_scl = LCD_ST7789_DEFAULT_PIN_SCL,
        .pin_sda = LCD_ST7789_DEFAULT_PIN_SDA,
        .pin_rst = LCD_ST7789_DEFAULT_PIN_RST,
        .pin_bl = LCD_ST7789_DEFAULT_PIN_BL,
        .width = LVGL_PORT_HOR_RES,
        .height = LVGL_PORT_VER_RES,
        .backlight_active_low = true,
        .rotation = LCD_ST7789_ROTATION_270,
    };
    ft6236u_config_t touch_config = {
        .i2c_port = FT6236U_DEFAULT_I2C_PORT,
        .pin_sda = FT6236U_DEFAULT_PIN_SDA,
        .pin_scl = FT6236U_DEFAULT_PIN_SCL,
        .pin_rst = FT6236U_DEFAULT_PIN_RST,
        .pin_int = FT6236U_DEFAULT_PIN_INT,
        .width = LVGL_PORT_HOR_RES,
        .height = LVGL_PORT_VER_RES,
        .i2c_freq_hz = FT6236U_DEFAULT_I2C_FREQ_HZ,
        .i2c_addr = FT6236U_DEFAULT_I2C_ADDR,
        .swap_xy = true,
        .mirror_x = false,
        .mirror_y = true,
    };

    (void)arg;

    ESP_LOGI(TAG, "初始化 LCD 驱动");
    ESP_ERROR_CHECK(lcd_st7789_init(&lcd_config));

    ESP_LOGI(TAG, "初始化触摸驱动");
    ESP_ERROR_CHECK(ft6236u_init(&touch_config));
    ESP_ERROR_CHECK(ft6236u_read_chip_id(&touch_chip_id));
    ESP_ERROR_CHECK(ft6236u_read_firmware_version(&touch_fw_ver));
    ESP_LOGI(TAG, "触摸芯片在线: chip_id=0x%02X fw_ver=0x%02X", touch_chip_id, touch_fw_ver);

    ESP_LOGI(TAG, "初始化 LVGL 8");
    ESP_ERROR_CHECK(lvgl_port_init());
    create_demo_ui(touch_chip_id, touch_fw_ver);

    while (1) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(UI_HANDLER_DELAY_MS));
    }
}

esp_err_t ui_task_start(void)
{
    return xTaskCreate(ui_task, "ui_task", UI_TASK_STACK_SIZE, NULL, tskIDLE_PRIORITY + 2, NULL) == pdPASS
               ? ESP_OK
               : ESP_FAIL;
}
