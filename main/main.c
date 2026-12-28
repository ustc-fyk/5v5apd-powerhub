#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_ota_ops.h"
#include "wifi_ota.h"
#include "fan.h"
#include "fan_ctrl.h"
#include "f50.h"
#include "power_mon.h"
#include "ch224.h"
#include "sysinfo.h"
#include "ntc.h"
#include "history.h"
#include "trace.h"

RTC_NOINIT_ATTR boot_trace_t g_rtc;

#define BOOT_MAGIC 0x5A5A5A01u

// 构造函数在 app_main 之前运行：只计数，不动 stage
static void __attribute__((constructor)) boot_trace_ctor(void)
{
    if (g_rtc.magic == BOOT_MAGIC) {
        g_rtc.ctor_count++;
    }
}

static const char *TAG = "lesson1";

static QueueHandle_t s_queue;

// 生产者任务：每 500 ms 往队列里放一个递增序号
static void producer_task(void *arg)
{
    uint32_t seq = 0;
    while (1) {
        seq++;
        if (xQueueSend(s_queue, &seq, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "队列满，丢弃 %" PRIu32, seq);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

// 消费者任务：阻塞等队列数据，收到就打印
static void consumer_task(void *arg)
{
    uint32_t seq;
    while (1) {
        if (xQueueReceive(s_queue, &seq, portMAX_DELAY) == pdTRUE) {
            ESP_LOGI(TAG, "收到序号 %" PRIu32 "，内部空闲堆 %" PRIu32 " B",
                     seq, (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
    }
}

void app_main(void)
{
    if (g_rtc.magic != BOOT_MAGIC) {
        g_rtc.magic = BOOT_MAGIC;
        g_rtc.boot_count = 0;
        g_rtc.stage = 0;
        g_rtc.prev_stage = 0;
        g_rtc.ctor_count = 0;
    }
    g_rtc.boot_count++;
    g_rtc.prev_stage = g_rtc.stage;
    g_rtc.stage = 1;

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(nvs_err);
    }

    esp_chip_info_t chip;
    esp_chip_info(&chip);

    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);

    ESP_LOGI(TAG, "===== 5v5APD 电源板 bring-up（RTOS 第 1 课：任务 + 队列）=====");
    ESP_LOGI(TAG, "ESP-IDF %s / target %s", esp_get_idf_version(), CONFIG_IDF_TARGET);
    ESP_LOGI(TAG, "芯片 %d 核，rev v%d.%d，Flash %" PRIu32 " MB，PSRAM %u MB",
             chip.cores, (int)(chip.revision / 100), (int)(chip.revision % 100),
             flash_size / (1024 * 1024),
             (unsigned)(esp_psram_get_size() / (1024 * 1024)));
    ESP_LOGI(TAG, "内部 RAM 空闲 %" PRIu32 " B，PSRAM 空闲 %" PRIu32 " B",
             (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    s_queue = xQueueCreate(5, sizeof(uint32_t));
    if (s_queue == NULL) {
        ESP_LOGE(TAG, "创建队列失败");
        return;
    }

    xTaskCreate(producer_task, "producer", 3072, NULL, 5, NULL);
    xTaskCreate(consumer_task, "consumer", 3072, NULL, 5, NULL);
    ESP_LOGI(TAG, "已创建 producer / consumer 两个任务，开始在队列上传数据");

    // 风扇驱动初始化：FAN_5V 上电默认关闭，之后由 NTC 温度自动控制（fan_ctrl）
    fan_init();
    // F50 Type-C 输出控制：IO8 开关，IO6 读 CH224A PD_PG，上电默认开启
    f50_init();
    // INA219 电流/功率采样（I2C IO4/IO5）：平时每 5 秒一次，有人看网页时 250 ms 一次并平滑；兼过流保护
    power_mon_init();
    // CH224A 协议状态只读（与 INA219 共用 I2C 总线）
    ch224_init();
    // 系统信息（片内温度传感器等），供 /status 使用
    sysinfo_init();
    // NTC 探头测温（J6 外接 10k B3950，ADC1_CH0 / IO1；探头未接时读为无效）
    ntc_init();
    // 风扇自动温控：>42 ℃ 开 50%，>50 ℃ 全速；<45 ℃ 降回 50%，<40 ℃ 关闭；探头异常全速保护
    fan_ctrl_init();
    // 历史曲线：平时每 60 秒记录一次（存 24 小时），打开网页时每 5 秒记录一次（另存 1 小时）
    history_init();

    // 固件启动正常，向 bootloader 确认当前固件有效（取消 OTA 回滚）
    esp_ota_mark_app_valid_cancel_rollback();
    g_boot_stage = 2;

    // 连 Wi-Fi，并启动 OTA HTTP 服务（电脑发来更新请求时才从电脑拉固件）
    wifi_ota_start();
}
