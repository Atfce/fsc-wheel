#include "can_task.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "drivers/twai_can.h"

#define CAN_RX_WAIT_MS       1000
#define CAN_TASK_STACK_SIZE  4096

static const char *TAG = "can_task";

// 把收到的 CAN 报文整理成单行日志，便于后续先联调总线是否通畅。
static void can_task_log_message(const twai_message_t *message)
{
    char data_str[25] = {0};
    size_t offset = 0;

    for (uint8_t i = 0; i < message->data_length_code && i < 25; ++i) {
        int written = snprintf(&data_str[offset], sizeof(data_str) - offset, "%02X%s",
                               message->data[i], (i + 1U < message->data_length_code) ? " " : "");
        if (written <= 0) {
            break;
        }
        offset += (size_t)written;
        if (offset >= sizeof(data_str)) {
            break;
        }
    }

    ESP_LOGI(TAG,
             "RX id=0x%08lX dlc=%u extd=%u rtr=%u data=[%s]",
             (unsigned long)message->identifier,
             (unsigned)message->data_length_code,
             (unsigned)message->extd,
             (unsigned)message->rtr,
             data_str);
}

static void can_task(void *arg)
{
    twai_can_config_t can_config = {
        .pin_tx = TWAI_CAN_DEFAULT_PIN_TX,
        .pin_rx = TWAI_CAN_DEFAULT_PIN_RX,
        .bitrate_bps = TWAI_CAN_DEFAULT_BITRATE_BPS,
        .tx_queue_len = TWAI_CAN_DEFAULT_TX_QUEUE_LEN,
        .rx_queue_len = TWAI_CAN_DEFAULT_RX_QUEUE_LEN,
        .mode = TWAI_MODE_NORMAL,
    };

    (void)arg;

    ESP_LOGI(TAG, "初始化 TWAI CAN 驱动");
    ESP_ERROR_CHECK(twai_can_init(&can_config));
    ESP_LOGI(TAG, "CAN 接收任务已启动");

    while (1) {
        twai_message_t message = {0};
        esp_err_t ret = twai_can_receive(&message, pdMS_TO_TICKS(CAN_RX_WAIT_MS));

        if (ret == ESP_OK) {
            can_task_log_message(&message);
            continue;
        }

        if (ret != ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "twai_can_receive failed: %s", esp_err_to_name(ret));
        }
    }
}

esp_err_t can_task_start(void)
{
    return xTaskCreate(can_task, "can_task", CAN_TASK_STACK_SIZE, NULL, tskIDLE_PRIORITY + 1, NULL) == pdPASS
               ? ESP_OK
               : ESP_FAIL;
}
