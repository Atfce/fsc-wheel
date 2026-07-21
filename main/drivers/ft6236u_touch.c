#include "ft6236u_touch.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define FT6236U_REG_DEVICE_MODE             0x00
#define FT6236U_REG_GEST_ID                 0x01
#define FT6236U_REG_TD_STATUS               0x02
#define FT6236U_REG_TOUCH1_XH               0x03
#define FT6236U_REG_CHIP_ID                 0xA3
#define FT6236U_REG_CHIP_ID2                0x9F
#define FT6236U_REG_FW_VER                  0xA6

#define FT6236U_EXPECTED_CHIP_ID            0x64
#define FT6236U_EXPECTED_CHIP_ID2           0x26
#define FT6236U_MAX_TOUCH_POINTS            2
#define FT6236U_READ_FRAME_LEN              16
#define FT6236U_I2C_TIMEOUT_MS              100

typedef struct {
    bool initialized;
    ft6236u_config_t config;
    i2c_master_bus_handle_t bus_handle;
    i2c_master_dev_handle_t dev_handle;
} ft6236u_ctx_t;

static ft6236u_ctx_t s_ft6236u;
static const char *TAG = "ft6236u";

// 返回默认配置，和你当前给出的接线保持一致。
static ft6236u_config_t ft6236u_default_config(void)
{
    ft6236u_config_t config = {
        .i2c_port = FT6236U_DEFAULT_I2C_PORT,
        .pin_sda = FT6236U_DEFAULT_PIN_SDA,
        .pin_scl = FT6236U_DEFAULT_PIN_SCL,
        .pin_rst = FT6236U_DEFAULT_PIN_RST,
        .pin_int = FT6236U_DEFAULT_PIN_INT,
        .width = FT6236U_DEFAULT_WIDTH,
        .height = FT6236U_DEFAULT_HEIGHT,
        .i2c_freq_hz = FT6236U_DEFAULT_I2C_FREQ_HZ,
        .i2c_addr = FT6236U_DEFAULT_I2C_ADDR,
        .swap_xy = false,
        .mirror_x = false,
        .mirror_y = false,
    };
    return config;
}

// 校验 I2C 和 GPIO 参数是否合法。
static esp_err_t ft6236u_validate_config(const ft6236u_config_t *config)
{
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_rst), ESP_ERR_INVALID_ARG, "ft6236u", "invalid rst pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_GPIO(config->pin_int), ESP_ERR_INVALID_ARG, "ft6236u", "invalid int pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_GPIO(config->pin_sda), ESP_ERR_INVALID_ARG, "ft6236u", "invalid sda pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_GPIO(config->pin_scl), ESP_ERR_INVALID_ARG, "ft6236u", "invalid scl pin");
    ESP_RETURN_ON_FALSE(config->i2c_addr > 0 && config->i2c_addr < 0x80, ESP_ERR_INVALID_ARG, "ft6236u", "invalid i2c addr");
    return ESP_OK;
}

// 对触摸控制器执行硬件复位。
static void ft6236u_reset(void)
{
    gpio_set_level(s_ft6236u.config.pin_rst, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(s_ft6236u.config.pin_rst, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
}

// 读取一段寄存器数据。
static esp_err_t ft6236u_read_reg(uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(s_ft6236u.dev_handle, &reg, 1, data, len, FT6236U_I2C_TIMEOUT_MS);
}

// 按屏幕方向配置把原始坐标转换成显示坐标。
static void ft6236u_map_point(ft6236u_touch_point_t *point)
{
    uint16_t x = point->x;
    uint16_t y = point->y;

    if (s_ft6236u.config.swap_xy) {
        uint16_t temp = x;
        x = y;
        y = temp;
    }

    if (s_ft6236u.config.mirror_x && s_ft6236u.config.width > 0) {
        x = (uint16_t)(s_ft6236u.config.width - 1 - x);
    }

    if (s_ft6236u.config.mirror_y && s_ft6236u.config.height > 0) {
        y = (uint16_t)(s_ft6236u.config.height - 1 - y);
    }

    point->x = x;
    point->y = y;
}

// 初始化 GPIO 和 I2C 总线，并确认芯片在线。
esp_err_t ft6236u_init(const ft6236u_config_t *config)
{
    uint8_t chip_id = 0;
    uint8_t chip_id2 = 0;

    if (s_ft6236u.initialized) {
        return ESP_OK;
    }

    s_ft6236u.config = config ? *config : ft6236u_default_config();
    if (s_ft6236u.config.width == 0) {
        s_ft6236u.config.width = FT6236U_DEFAULT_WIDTH;
    }
    if (s_ft6236u.config.height == 0) {
        s_ft6236u.config.height = FT6236U_DEFAULT_HEIGHT;
    }
    if (s_ft6236u.config.i2c_freq_hz == 0) {
        s_ft6236u.config.i2c_freq_hz = FT6236U_DEFAULT_I2C_FREQ_HZ;
    }
    if (s_ft6236u.config.i2c_addr == 0) {
        s_ft6236u.config.i2c_addr = FT6236U_DEFAULT_I2C_ADDR;
    }

    ESP_LOGI(TAG, "init: port=%d addr=0x%02X sda=%d scl=%d rst=%d int=%d freq=%lu",
             s_ft6236u.config.i2c_port, s_ft6236u.config.i2c_addr,
             s_ft6236u.config.pin_sda, s_ft6236u.config.pin_scl,
             s_ft6236u.config.pin_rst, s_ft6236u.config.pin_int,
             (unsigned long)s_ft6236u.config.i2c_freq_hz);

    ESP_RETURN_ON_ERROR(ft6236u_validate_config(&s_ft6236u.config), "ft6236u", "validate config failed");

    const gpio_config_t rst_config = {
        .pin_bit_mask = (1ULL << s_ft6236u.config.pin_rst),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_config), "ft6236u", "config rst pin failed");

    const gpio_config_t int_config = {
        .pin_bit_mask = (1ULL << s_ft6236u.config.pin_int),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&int_config), "ft6236u", "config int pin failed");

    const i2c_master_bus_config_t bus_config = {
        .i2c_port = s_ft6236u.config.i2c_port,
        .sda_io_num = s_ft6236u.config.pin_sda,
        .scl_io_num = s_ft6236u.config.pin_scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags.enable_internal_pullup = 1,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &s_ft6236u.bus_handle), "ft6236u", "new i2c bus failed");

    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = s_ft6236u.config.i2c_addr,
        .scl_speed_hz = s_ft6236u.config.i2c_freq_hz,
        .scl_wait_us = 0,
    };
    esp_err_t ret = i2c_master_bus_add_device(s_ft6236u.bus_handle, &dev_config, &s_ft6236u.dev_handle);
    if (ret != ESP_OK) {
        (void)i2c_del_master_bus(s_ft6236u.bus_handle);
        memset(&s_ft6236u, 0, sizeof(s_ft6236u));
        return ret;
    }

    ft6236u_reset();
    ESP_LOGI(TAG, "after reset: int_level=%d", gpio_get_level(s_ft6236u.config.pin_int));

    ret = ft6236u_read_chip_id(&chip_id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "read chip_id(0x%02X) failed: ret=0x%X", FT6236U_REG_CHIP_ID, (unsigned)ret);
        (void)i2c_master_bus_rm_device(s_ft6236u.dev_handle);
        (void)i2c_del_master_bus(s_ft6236u.bus_handle);
        memset(&s_ft6236u, 0, sizeof(s_ft6236u));
        return ret;
    }

    ret = ft6236u_read_reg(FT6236U_REG_CHIP_ID2, &chip_id2, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "read chip_id2(0x%02X) failed: ret=0x%X", FT6236U_REG_CHIP_ID2, (unsigned)ret);
        (void)i2c_master_bus_rm_device(s_ft6236u.dev_handle);
        (void)i2c_del_master_bus(s_ft6236u.bus_handle);
        memset(&s_ft6236u, 0, sizeof(s_ft6236u));
        return ret;
    }

    ESP_LOGI(TAG, "chip id raw: reg0x%02X=0x%02X reg0x%02X=0x%02X expect=0x%02X/0x%02X",
             FT6236U_REG_CHIP_ID, chip_id, FT6236U_REG_CHIP_ID2, chip_id2,
             FT6236U_EXPECTED_CHIP_ID, FT6236U_EXPECTED_CHIP_ID2);

    if ((chip_id != FT6236U_EXPECTED_CHIP_ID) || (chip_id2 != FT6236U_EXPECTED_CHIP_ID2)) {
        ESP_LOGW(TAG, "chip id mismatch, continue in compatibility mode");
    }

    s_ft6236u.initialized = true;
    return ESP_OK;
}

// 释放 I2C 设备和总线资源。
esp_err_t ft6236u_deinit(void)
{
    if (!s_ft6236u.initialized) {
        return ESP_OK;
    }

    (void)i2c_master_bus_rm_device(s_ft6236u.dev_handle);
    (void)i2c_del_master_bus(s_ft6236u.bus_handle);
    memset(&s_ft6236u, 0, sizeof(s_ft6236u));
    return ESP_OK;
}

// 读取芯片 ID，用于判断 I2C 通讯和芯片类型是否正确。
esp_err_t ft6236u_read_chip_id(uint8_t *chip_id)
{
    ESP_RETURN_ON_FALSE(chip_id != NULL, ESP_ERR_INVALID_ARG, "ft6236u", "null chip_id");
    ESP_RETURN_ON_FALSE(s_ft6236u.dev_handle != NULL, ESP_ERR_INVALID_STATE, "ft6236u", "device not ready");
    return ft6236u_read_reg(FT6236U_REG_CHIP_ID, chip_id, 1);
}

// 读取固件版本寄存器，便于确认芯片在线和后续排查。
esp_err_t ft6236u_read_firmware_version(uint8_t *fw_ver)
{
    ESP_RETURN_ON_FALSE(fw_ver != NULL, ESP_ERR_INVALID_ARG, "ft6236u", "null fw_ver");
    ESP_RETURN_ON_FALSE(s_ft6236u.dev_handle != NULL, ESP_ERR_INVALID_STATE, "ft6236u", "device not ready");
    return ft6236u_read_reg(FT6236U_REG_FW_VER, fw_ver, 1);
}

// 读取当前触摸数据，先实现最常用的第一个触点解析。
esp_err_t ft6236u_read_touch(ft6236u_touch_point_t *point)
{
    uint8_t buf[FT6236U_READ_FRAME_LEN] = {0};
    uint8_t reg = FT6236U_REG_DEVICE_MODE;

    ESP_RETURN_ON_FALSE(point != NULL, ESP_ERR_INVALID_ARG, "ft6236u", "null point");
    ESP_RETURN_ON_FALSE(s_ft6236u.initialized, ESP_ERR_INVALID_STATE, "ft6236u", "not initialized");

    memset(point, 0, sizeof(*point));
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_ft6236u.dev_handle, &reg, 1, buf, sizeof(buf), FT6236U_I2C_TIMEOUT_MS),
                        "ft6236u", "read touch frame failed");

    point->point_count = buf[FT6236U_REG_TD_STATUS] & 0x0F;
    if ((point->point_count == 0x0F) &&
        (buf[1] == 0xFF) &&
        (buf[2] == 0xFF) &&
        (buf[3] == 0xFF) &&
        (buf[4] == 0xFF) &&
        (buf[5] == 0xFF)) {
        point->point_count = 0;
        point->touched = false;
        return ESP_OK;
    }

    if (point->point_count == 0 || point->point_count > FT6236U_MAX_TOUCH_POINTS) {
        point->touched = false;
        return ESP_OK;
    }

    point->event = buf[3] >> 6;
    point->x = (uint16_t)(((buf[3] & 0x0F) << 8) | buf[4]);
    point->id = (uint8_t)(buf[5] >> 4);
    point->y = (uint16_t)(((buf[5] & 0x0F) << 8) | buf[6]);
    point->pressure = buf[7];
    point->area = (uint8_t)(buf[8] >> 4);
    point->touched = true;

    ft6236u_map_point(point);
    return ESP_OK;
}

// 读取 INT 管脚电平，方便你在调试阶段判断有没有触摸中断。
bool ft6236u_irq_is_active(void)
{
    return gpio_get_level(s_ft6236u.config.pin_int) == 0;
}
