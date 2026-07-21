#pragma once

#include <stdint.h>
#include "driver/gpio.h"
#include "hal/twai_types_deprecated.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TWAI_CAN_DEFAULT_PIN_TX         GPIO_NUM_11
#define TWAI_CAN_DEFAULT_PIN_RX         GPIO_NUM_10
#define TWAI_CAN_DEFAULT_BITRATE_BPS    1000000UL
#define TWAI_CAN_DEFAULT_TX_QUEUE_LEN   16
#define TWAI_CAN_DEFAULT_RX_QUEUE_LEN   16

typedef struct {
    gpio_num_t pin_tx;
    gpio_num_t pin_rx;
    uint32_t bitrate_bps;
    uint32_t tx_queue_len;
    uint32_t rx_queue_len;
    twai_mode_t mode;
} twai_can_config_t;

esp_err_t twai_can_init(const twai_can_config_t *config);
esp_err_t twai_can_deinit(void);

esp_err_t twai_can_transmit(const twai_message_t *message, TickType_t ticks_to_wait);
esp_err_t twai_can_receive(twai_message_t *message, TickType_t ticks_to_wait);

#ifdef __cplusplus
}
#endif
