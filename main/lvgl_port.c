#include "lvgl_port.h"

#include <stdbool.h>
#include <stdint.h>
#include "drivers/ft6236u_touch.h"
#include "drivers/lcd_st7789.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"

#define LVGL_TICK_PERIOD_MS          2
#define LVGL_DRAW_BUFFER_LINES       40

static lv_color_t *s_draw_buf_1;
static lv_color_t *s_draw_buf_2;
static lv_disp_draw_buf_t s_lvgl_draw_buf;
static esp_timer_handle_t s_lvgl_tick_timer;
static lv_disp_drv_t s_disp_drv;
static lv_indev_drv_t s_indev_drv;

// SPI LCD 按高字节在前发送 RGB565，这里把 LVGL 的小端像素缓冲做原地换字节。
static void lvgl_port_swap_rgb565_bytes(lv_color_t *color_map, size_t pixel_count)
{
    uint16_t *pixels = (uint16_t *)color_map;

    for (size_t i = 0; i < pixel_count; ++i) {
        pixels[i] = (uint16_t)((pixels[i] >> 8) | (pixels[i] << 8));
    }
}

// 等 SPI DMA 真正发完以后，再告诉 LVGL 这一块 draw buffer 可以复用。
static bool lvgl_port_flush_ready_cb(void *user_ctx)
{
    lv_disp_drv_t *disp_drv = (lv_disp_drv_t *)user_ctx;

    lv_disp_flush_ready(disp_drv);
    return false;
}

// 把 LVGL 给出的脏矩形刷新到 ST7789 显存。
static void lvgl_port_flush_cb(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *color_p)
{
    uint16_t width = (uint16_t)(area->x2 - area->x1 + 1);
    uint16_t height = (uint16_t)(area->y2 - area->y1 + 1);
    size_t pixel_count = (size_t)width * height;

    lvgl_port_swap_rgb565_bytes(color_p, pixel_count);
    ESP_ERROR_CHECK(lcd_st7789_draw_bitmap((uint16_t)area->x1, (uint16_t)area->y1,
                                           width, height, (const uint16_t *)color_p));
}

// 由 LVGL 定时读取当前触摸状态，映射成输入设备数据。
static void lvgl_port_touch_read_cb(lv_indev_drv_t *indev_drv, lv_indev_data_t *data)
{
    static lv_point_t last_point = {0, 0};
    ft6236u_touch_point_t point;

    (void)indev_drv;

    if (ft6236u_read_touch(&point) == ESP_OK && point.touched) {
        last_point.x = (lv_coord_t)point.x;
        last_point.y = (lv_coord_t)point.y;
        data->state = LV_INDEV_STATE_PRESSED;
        data->point = last_point;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
        data->point = last_point;
    }
}

// 给 LVGL 提供系统节拍。
static void lvgl_port_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(LVGL_TICK_PERIOD_MS);
}

// 初始化 LVGL 核心、显示驱动、触摸输入和节拍源。
esp_err_t lvgl_port_init(void)
{
    const esp_timer_create_args_t tick_timer_args = {
        .callback = lvgl_port_tick_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lvgl_tick",
        .skip_unhandled_events = true,
    };

    lv_init();

    s_draw_buf_1 = heap_caps_malloc(LVGL_PORT_HOR_RES * LVGL_DRAW_BUFFER_LINES * sizeof(lv_color_t),
                                    MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_draw_buf_2 = heap_caps_malloc(LVGL_PORT_HOR_RES * LVGL_DRAW_BUFFER_LINES * sizeof(lv_color_t),
                                    MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(s_draw_buf_1 != NULL && s_draw_buf_2 != NULL, ESP_ERR_NO_MEM, "lvgl_port", "alloc draw buffer failed");

    lv_disp_draw_buf_init(&s_lvgl_draw_buf, s_draw_buf_1, s_draw_buf_2,
                          LVGL_PORT_HOR_RES * LVGL_DRAW_BUFFER_LINES);

    lv_disp_drv_init(&s_disp_drv);
    s_disp_drv.hor_res = LVGL_PORT_HOR_RES;
    s_disp_drv.ver_res = LVGL_PORT_VER_RES;
    s_disp_drv.flush_cb = lvgl_port_flush_cb;
    s_disp_drv.draw_buf = &s_lvgl_draw_buf;
    ESP_RETURN_ON_ERROR(lcd_st7789_register_flush_done_callback(lvgl_port_flush_ready_cb, &s_disp_drv),
                        "lvgl_port", "register lcd flush callback failed");
    lv_disp_drv_register(&s_disp_drv);

    lv_indev_drv_init(&s_indev_drv);
    s_indev_drv.type = LV_INDEV_TYPE_POINTER;
    s_indev_drv.read_cb = lvgl_port_touch_read_cb;
    lv_indev_drv_register(&s_indev_drv);

    ESP_RETURN_ON_ERROR(esp_timer_create(&tick_timer_args, &s_lvgl_tick_timer), "lvgl_port", "create tick timer failed");
    ESP_RETURN_ON_ERROR(esp_timer_start_periodic(s_lvgl_tick_timer, LVGL_TICK_PERIOD_MS * 1000ULL),
                        "lvgl_port", "start tick timer failed");
    return ESP_OK;
}
