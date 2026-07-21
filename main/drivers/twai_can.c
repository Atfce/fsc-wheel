#include "twai_can.h"

#include <limits.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "freertos/queue.h"

typedef struct {
    bool initialized;
    twai_node_handle_t node_handle;
    QueueHandle_t rx_queue;
    twai_can_config_t config;
} twai_can_ctx_t;

static twai_can_ctx_t s_twai_can;
static const char *TAG = "twai_can";

static twai_can_config_t twai_can_default_config(void)
{
    twai_can_config_t config = {
        .pin_tx = TWAI_CAN_DEFAULT_PIN_TX,
        .pin_rx = TWAI_CAN_DEFAULT_PIN_RX,
        .bitrate_bps = TWAI_CAN_DEFAULT_BITRATE_BPS,
        .tx_queue_len = TWAI_CAN_DEFAULT_TX_QUEUE_LEN,
        .rx_queue_len = TWAI_CAN_DEFAULT_RX_QUEUE_LEN,
        .mode = TWAI_MODE_NORMAL,
    };
    return config;
}

static esp_err_t twai_can_validate_config(const twai_can_config_t *config)
{
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "null config");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(config->pin_tx), ESP_ERR_INVALID_ARG, TAG, "invalid tx pin");
    ESP_RETURN_ON_FALSE(GPIO_IS_VALID_GPIO(config->pin_rx), ESP_ERR_INVALID_ARG, TAG, "invalid rx pin");
    ESP_RETURN_ON_FALSE(config->tx_queue_len > 0, ESP_ERR_INVALID_ARG, TAG, "invalid tx queue");
    ESP_RETURN_ON_FALSE(config->rx_queue_len > 0, ESP_ERR_INVALID_ARG, TAG, "invalid rx queue");
    ESP_RETURN_ON_FALSE(config->bitrate_bps == 1000000UL, ESP_ERR_NOT_SUPPORTED, TAG, "only 1Mbps supported");
    return ESP_OK;
}

static int twai_can_ticks_to_timeout_ms(TickType_t ticks_to_wait)
{
    if (ticks_to_wait == portMAX_DELAY) {
        return -1;
    }

    uint64_t timeout_ms = ((uint64_t)ticks_to_wait * 1000ULL + configTICK_RATE_HZ - 1ULL) / configTICK_RATE_HZ;
    if (timeout_ms > INT_MAX) {
        timeout_ms = INT_MAX;
    }
    return (int)timeout_ms;
}

static esp_err_t twai_can_apply_mode(twai_onchip_node_config_t *node_config, twai_mode_t mode)
{
    ESP_RETURN_ON_FALSE(node_config != NULL, ESP_ERR_INVALID_ARG, TAG, "null node config");

    switch (mode) {
    case TWAI_MODE_NORMAL:
        break;
    case TWAI_MODE_NO_ACK:
        node_config->flags.enable_self_test = true;
        break;
    case TWAI_MODE_LISTEN_ONLY:
        node_config->flags.enable_listen_only = true;
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

static esp_err_t twai_can_legacy_to_frame(const twai_message_t *message, twai_frame_t *frame)
{
    ESP_RETURN_ON_FALSE(message && frame, ESP_ERR_INVALID_ARG, TAG, "null message");
    ESP_RETURN_ON_FALSE(message->data_length_code <= TWAI_FRAME_MAX_LEN, ESP_ERR_INVALID_ARG, TAG, "invalid dlc");
    ESP_RETURN_ON_FALSE(!message->ss, ESP_ERR_NOT_SUPPORTED, TAG, "single shot not supported by esp_twai wrapper");
    ESP_RETURN_ON_FALSE(!message->self, ESP_ERR_NOT_SUPPORTED, TAG, "self reception flag not supported by esp_twai wrapper");
    ESP_RETURN_ON_FALSE(!message->dlc_non_comp, ESP_ERR_NOT_SUPPORTED, TAG, "non-classic dlc not supported");

    memset(frame, 0, sizeof(*frame));
    frame->header.id = message->identifier;
    frame->header.dlc = message->data_length_code;
    frame->header.ide = message->extd;
    frame->header.rtr = message->rtr;
    frame->buffer = (uint8_t *)message->data;
    frame->buffer_len = message->data_length_code;
    return ESP_OK;
}

static void twai_can_frame_to_legacy(const twai_frame_t *frame, twai_message_t *message)
{
    uint8_t copy_len = 0;

    memset(message, 0, sizeof(*message));
    message->identifier = frame->header.id;
    message->data_length_code = (uint8_t)frame->header.dlc;
    message->extd = frame->header.ide;
    message->rtr = frame->header.rtr;

    if (frame->buffer && frame->buffer_len > 0) {
        copy_len = (frame->buffer_len > sizeof(message->data)) ? sizeof(message->data) : (uint8_t)frame->buffer_len;
        memcpy(message->data, frame->buffer, copy_len);
    }
}

static IRAM_ATTR bool twai_can_rx_done_cb(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata, void *user_ctx)
{
    uint8_t rx_buffer[TWAI_FRAME_MAX_LEN] = {0};
    twai_frame_t rx_frame = {
        .buffer = rx_buffer,
        .buffer_len = sizeof(rx_buffer),
    };
    twai_message_t message = {0};
    QueueHandle_t rx_queue = (QueueHandle_t)user_ctx;
    BaseType_t task_woken = pdFALSE;

    (void)edata;

    if (twai_node_receive_from_isr(handle, &rx_frame) != ESP_OK) {
        return false;
    }

    twai_can_frame_to_legacy(&rx_frame, &message);
    (void)xQueueSendFromISR(rx_queue, &message, &task_woken);
    return task_woken == pdTRUE;
}

esp_err_t twai_can_init(const twai_can_config_t *config)
{
    twai_onchip_node_config_t node_config = {
        .io_cfg = {
            .tx = GPIO_NUM_NC,
            .rx = GPIO_NUM_NC,
            .quanta_clk_out = GPIO_NUM_NC,
            .bus_off_indicator = GPIO_NUM_NC,
        },
        .bit_timing = {
            .bitrate = TWAI_CAN_DEFAULT_BITRATE_BPS,
        },
        .fail_retry_cnt = -1,
    };
    twai_event_callbacks_t callbacks = {
        .on_rx_done = twai_can_rx_done_cb,
    };
    esp_err_t ret = ESP_OK;

    ESP_RETURN_ON_FALSE(!s_twai_can.initialized, ESP_ERR_INVALID_STATE, TAG, "already initialized");

    s_twai_can.config = config ? *config : twai_can_default_config();
    ESP_RETURN_ON_ERROR(twai_can_validate_config(&s_twai_can.config), TAG, "validate config failed");

    s_twai_can.rx_queue = xQueueCreate(s_twai_can.config.rx_queue_len, sizeof(twai_message_t));
    ESP_RETURN_ON_FALSE(s_twai_can.rx_queue != NULL, ESP_ERR_NO_MEM, TAG, "create rx queue failed");

    node_config.io_cfg.tx = s_twai_can.config.pin_tx;
    node_config.io_cfg.rx = s_twai_can.config.pin_rx;
    node_config.bit_timing.bitrate = s_twai_can.config.bitrate_bps;
    node_config.tx_queue_depth = s_twai_can.config.tx_queue_len;
    ESP_GOTO_ON_ERROR(twai_can_apply_mode(&node_config, s_twai_can.config.mode), err, TAG, "apply mode failed");

    ret = twai_new_node_onchip(&node_config, &s_twai_can.node_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "twai_new_node_onchip failed: %s", esp_err_to_name(ret));
        goto err;
    }

    ret = twai_node_register_event_callbacks(s_twai_can.node_handle, &callbacks, s_twai_can.rx_queue);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "twai_node_register_event_callbacks failed: %s", esp_err_to_name(ret));
        goto err;
    }

    ret = twai_node_enable(s_twai_can.node_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "twai_node_enable failed: %s", esp_err_to_name(ret));
        goto err;
    }

    s_twai_can.initialized = true;
    return ESP_OK;

err:
    if (s_twai_can.node_handle) {
        (void)twai_node_delete(s_twai_can.node_handle);
    }
    if (s_twai_can.rx_queue) {
        vQueueDelete(s_twai_can.rx_queue);
    }
    memset(&s_twai_can, 0, sizeof(s_twai_can));
    return ret;
}

esp_err_t twai_can_deinit(void)
{
    if (!s_twai_can.initialized) {
        return ESP_OK;
    }

    if (s_twai_can.node_handle) {
        (void)twai_node_disable(s_twai_can.node_handle);
        (void)twai_node_delete(s_twai_can.node_handle);
    }
    if (s_twai_can.rx_queue) {
        vQueueDelete(s_twai_can.rx_queue);
    }

    memset(&s_twai_can, 0, sizeof(s_twai_can));
    return ESP_OK;
}

esp_err_t twai_can_transmit(const twai_message_t *message, TickType_t ticks_to_wait)
{
    twai_frame_t frame = {0};

    ESP_RETURN_ON_FALSE(s_twai_can.initialized, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    ESP_RETURN_ON_ERROR(twai_can_legacy_to_frame(message, &frame), TAG, "convert tx frame failed");
    return twai_node_transmit(s_twai_can.node_handle, &frame, twai_can_ticks_to_timeout_ms(ticks_to_wait));
}

esp_err_t twai_can_receive(twai_message_t *message, TickType_t ticks_to_wait)
{
    ESP_RETURN_ON_FALSE(s_twai_can.initialized, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    ESP_RETURN_ON_FALSE(message != NULL, ESP_ERR_INVALID_ARG, TAG, "null rx message");
    return xQueueReceive(s_twai_can.rx_queue, message, ticks_to_wait) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
