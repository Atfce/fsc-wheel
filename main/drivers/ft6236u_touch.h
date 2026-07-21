#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_types.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FT6236U_DEFAULT_I2C_ADDR            0x38
#define FT6236U_DEFAULT_I2C_PORT            I2C_NUM_0
#define FT6236U_DEFAULT_PIN_SDA             GPIO_NUM_7
#define FT6236U_DEFAULT_PIN_SCL             GPIO_NUM_6
#define FT6236U_DEFAULT_PIN_RST             GPIO_NUM_5
#define FT6236U_DEFAULT_PIN_INT             GPIO_NUM_4
#define FT6236U_DEFAULT_WIDTH               240
#define FT6236U_DEFAULT_HEIGHT              320
#define FT6236U_DEFAULT_I2C_FREQ_HZ         100000

typedef struct {
    i2c_port_num_t i2c_port;
    gpio_num_t pin_sda;
    gpio_num_t pin_scl;
    gpio_num_t pin_rst;
    gpio_num_t pin_int;
    uint16_t width;
    uint16_t height;
    uint32_t i2c_freq_hz;
    uint8_t i2c_addr;
    bool swap_xy;
    bool mirror_x;
    bool mirror_y;
} ft6236u_config_t;

typedef struct {
    bool touched;
    uint8_t point_count;
    uint8_t event;
    uint8_t id;
    uint16_t x;
    uint16_t y;
    uint8_t pressure;
    uint8_t area;
} ft6236u_touch_point_t;

esp_err_t ft6236u_init(const ft6236u_config_t *config);
esp_err_t ft6236u_deinit(void);

esp_err_t ft6236u_read_chip_id(uint8_t *chip_id);
esp_err_t ft6236u_read_firmware_version(uint8_t *fw_ver);
esp_err_t ft6236u_read_touch(ft6236u_touch_point_t *point);
bool ft6236u_irq_is_active(void);

#ifdef __cplusplus
}
#endif
