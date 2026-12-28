#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "fan.h"
#include "fan_ctrl.h"
#include "ntc.h"

static const char *TAG = "fan_ctrl";

// 温度阈值（℃），按滤波后的温度判断
#define FAN_ON_HALF_C      42.0f   // 升温：高于此值开 50%
#define FAN_ON_FULL_C      50.0f   // 升温：高于此值全速
#define FAN_DOWN_HALF_C    45.0f   // 降温：低于此值从全速降回 50%
#define FAN_OFF_C          40.0f   // 降温：低于此值关闭
#define FAN_BAD_MAX        3       // 连续无效读数达到此次数 → 探头故障，全速保护
#define FAN_SAMPLE_MS      1000
#define FAN_FILTER_ALPHA   0.3f    // 一阶滤波系数（约 3 s 时间常数）

enum {
    FAN_ST_OFF = 0,
    FAN_ST_HALF = 50,
    FAN_ST_FULL = 100,
};

static void fan_ctrl_task(void *arg)
{
    int state = FAN_ST_OFF;
    bool prot = false;
    bool have_filt = false;
    float filt = 0.0f;
    int bad = 0;

    while (1) {
        float t;
        if (!ntc_get_temp(&t)) {
            if (bad < FAN_BAD_MAX) {
                bad++;
            }
            if (bad >= FAN_BAD_MAX) {
                if (!prot) {
                    prot = true;
                    have_filt = false;
                    ESP_LOGW(TAG, "NTC 探头异常，风扇全速保护");
                }
                state = FAN_ST_FULL;
                fan_set(1, FAN_ST_FULL);
            }
        } else {
            if (prot) {
                prot = false;
                ESP_LOGI(TAG, "NTC 探头恢复正常，回到自动温控");
            }
            bad = 0;
            if (!have_filt) {
                filt = t;
                have_filt = true;
            } else {
                filt += FAN_FILTER_ALPHA * (t - filt);
            }
            switch (state) {
            case FAN_ST_OFF:
                if (filt > FAN_ON_HALF_C) {
                    state = FAN_ST_HALF;
                }
                break;
            case FAN_ST_HALF:
                if (filt > FAN_ON_FULL_C) {
                    state = FAN_ST_FULL;
                } else if (filt < FAN_OFF_C) {
                    state = FAN_ST_OFF;
                }
                break;
            case FAN_ST_FULL:
                if (filt < FAN_DOWN_HALF_C) {
                    state = FAN_ST_HALF;
                }
                break;
            default:
                state = FAN_ST_OFF;
                break;
            }
            fan_set(state != FAN_ST_OFF, state);
        }
        vTaskDelay(pdMS_TO_TICKS(FAN_SAMPLE_MS));
    }
}

void fan_ctrl_init(void)
{
    if (xTaskCreate(fan_ctrl_task, "fan_ctrl", 3072, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "创建风扇温控任务失败，风扇将保持关闭");
        return;
    }
    ESP_LOGI(TAG, "风扇自动温控就绪：>%.0f ℃ 50%%，>%.0f ℃ 全速；<%.0f ℃ 50%%，<%.0f ℃ 关闭；探头异常全速保护",
             FAN_ON_HALF_C, FAN_ON_FULL_C, FAN_DOWN_HALF_C, FAN_OFF_C);
}
