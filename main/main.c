#include "esp_check.h"
#include "esp_log.h"
#include "can_task.h"
#include "peripheral_task.h"
#include "ui_task.h"

static const char *TAG = "wheel_main";

void app_main(void)
{
    ESP_LOGI(TAG, "启动 UI 任务");
    ESP_ERROR_CHECK(ui_task_start());

    ESP_LOGI(TAG, "启动 CAN 任务");
    ESP_ERROR_CHECK(can_task_start());

    ESP_LOGI(TAG, "启动 Peripheral 任务");
    ESP_ERROR_CHECK(peripheral_task_start());
}
