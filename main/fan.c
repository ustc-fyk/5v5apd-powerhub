#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/pulse_cnt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_server.h"
#include "fan.h"
#include "power_mon.h"
#include "viewers.h"

static const char *TAG = "fan";

// 硬件连接：IO9 -> EN3 控制 FAN_5V 负载开关；IO11 -> FAN_CTL 经 U12 缓冲后输出风扇 PWM；
// IO12 <- FAN_FG 风扇测速（开漏，R32 上拉到 3V3）
#define FAN_PWR_GPIO       GPIO_NUM_9
#define FAN_PWM_GPIO       GPIO_NUM_11
#define FAN_FG_GPIO        GPIO_NUM_12

#define FAN_PWM_FREQ_HZ    25000
#define FAN_PWM_RES        LEDC_TIMER_10_BIT
#define FAN_PWM_MAX        (1 << 10)

// 4 线风扇常见规格：每转输出 2 个 FG 脉冲
#define FAN_FG_PULSES_PER_REV  2
#define FAN_TACH_PERIOD_MS     1000

static SemaphoreHandle_t s_lock;
static bool s_power;
static int s_duty;
static int s_rpm;
static int s_tach_ms;
static bool s_drive_ok;
static bool s_tach_ok;
static pcnt_unit_handle_t s_pcnt;
static pcnt_channel_handle_t s_chan;

extern const char fan_html_start[] asm("_binary_fan_html_start");

static void fan_apply_locked(void)
{
    // 关断时 PWM 也归零；上电时先把占空比配好再开 FAN_5V，避免风扇上电瞬间满速
    uint32_t ticks = s_power ? ((uint32_t)s_duty * FAN_PWM_MAX + 50) / 100 : 0;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, ticks);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    gpio_set_level(FAN_PWR_GPIO, s_power ? 1 : 0);
}

// power / duty 传 -1 表示该项不变
static void fan_update(int power, int duty)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was_on = s_power;
    int prev_duty = s_duty;
    if (duty >= 0) {
        s_duty = duty > 100 ? 100 : duty;
    }
    if (power >= 0) {
        s_power = power != 0;
    }
    if (!s_drive_ok) {
        s_power = false;
    }
    if (s_power && !was_on) {
        s_rpm = 0;
        if (s_tach_ok) {
            pcnt_unit_clear_count(s_pcnt);
        }
    } else if (!s_power) {
        s_rpm = 0;
    }
    if (s_drive_ok) {
        fan_apply_locked();
    }
    if (s_power != was_on || s_duty != prev_duty) {
        ESP_LOGI(TAG, "风扇 %s，占空比 %d%%", s_power ? "开启" : "关闭", s_duty);
    }
    xSemaphoreGive(s_lock);
}

static void fan_tach_task(void *arg)
{
    int64_t prev_us = esp_timer_get_time();
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(FAN_TACH_PERIOD_MS));
        int64_t now_us = esp_timer_get_time();
        int elapsed_ms = (int)((now_us - prev_us) / 1000);
        prev_us = now_us;
        int pulses = 0;
        if (pcnt_unit_get_count(s_pcnt, &pulses) != ESP_OK) {
            pulses = 0;
        }
        pcnt_unit_clear_count(s_pcnt);
        if (pulses < 0) {
            pulses = 0;
        }
        // 用实际经过的毫秒数换算，别假设循环正好 1000 ms
        int rpm = elapsed_ms > 0 ? pulses * (60 * 1000) / (FAN_FG_PULSES_PER_REV * elapsed_ms) : 0;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_rpm = s_power ? rpm : 0;
        s_tach_ms = elapsed_ms;
        xSemaphoreGive(s_lock);
    }
}

static esp_err_t fan_pwm_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = FAN_PWM_RES,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = FAN_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) {
        return err;
    }
    ledc_channel_config_t chan = {
        .gpio_num = FAN_PWM_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    return ledc_channel_config(&chan);
}

static esp_err_t fan_tach_init(void)
{
    pcnt_unit_config_t unit_cfg = {
        .low_limit = -10000,
        .high_limit = 10000,
    };
    esp_err_t err = pcnt_new_unit(&unit_cfg, &s_pcnt);
    if (err != ESP_OK) {
        return err;
    }
    // 10 µs 以下的毛刺当噪声滤掉（FG 脉冲最窄约几百 µs 以上）
    pcnt_glitch_filter_config_t filter = {
        .max_glitch_ns = 10000,
    };
    err = pcnt_unit_set_glitch_filter(s_pcnt, &filter);
    if (err != ESP_OK) {
        return err;
    }
    pcnt_chan_config_t chan_cfg = {
        .edge_gpio_num = FAN_FG_GPIO,
        .level_gpio_num = -1,
    };
    err = pcnt_new_channel(s_pcnt, &chan_cfg, &s_chan);
    if (err != ESP_OK) {
        return err;
    }
    err = pcnt_channel_set_edge_action(s_chan, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD);
    if (err != ESP_OK) {
        return err;
    }
    err = pcnt_channel_set_level_action(s_chan, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_KEEP);
    if (err != ESP_OK) {
        return err;
    }
    err = pcnt_unit_enable(s_pcnt);
    if (err != ESP_OK) {
        return err;
    }
    err = pcnt_unit_clear_count(s_pcnt);
    if (err != ESP_OK) {
        return err;
    }
    return pcnt_unit_start(s_pcnt);
}

void fan_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_power = false;
    s_duty = 0;
    s_rpm = 0;

    // 第一步先把 EN3 拉低：保证上电默认风扇断电（R16 本身也是下拉）
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << FAN_PWR_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    bool gpio_ok = (gpio_config(&io) == ESP_OK);
    if (gpio_ok) {
        gpio_ok = (gpio_set_level(FAN_PWR_GPIO, 0) == ESP_OK);
    }
    bool pwm_ok = (fan_pwm_init() == ESP_OK);
    s_drive_ok = gpio_ok && pwm_ok;
    s_tach_ok = (fan_tach_init() == ESP_OK);

    if (!s_drive_ok) {
        ESP_LOGE(TAG, "风扇驱动初始化失败（GPIO %s，PWM %s），保持断电", gpio_ok ? "OK" : "失败", pwm_ok ? "OK" : "失败");
    }
    if (!s_tach_ok) {
        ESP_LOGW(TAG, "FG 测速初始化失败，转速将一直显示 0");
    } else {
        xTaskCreate(fan_tach_task, "fan_tach", 2560, NULL, 3, NULL);
    }
    ESP_LOGI(TAG, "风扇控制就绪：默认关闭（IO%d 电源 / IO%d PWM 25 kHz / IO%d FG 测速）",
             (int)FAN_PWR_GPIO, (int)FAN_PWM_GPIO, (int)FAN_FG_GPIO);
}

int fan_get_rpm(void)
{
    if (s_lock == NULL) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int rpm = s_rpm;
    xSemaphoreGive(s_lock);
    return rpm;
}

static esp_err_t send_fan_state(httpd_req_t *req)
{
    char buf[160];
    power_mon_values_t pm;
    power_mon_get(&pm);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = snprintf(buf, sizeof(buf),
                     "{\"power\":%d,\"duty\":%d,\"rpm\":%d,\"ina\":%d,"
                     "\"vbus_mv\":%d,\"cur_ma\":%d,\"pwr_mw\":%d,\"tach_ms\":%d}",
                     s_power ? 1 : 0, s_duty, s_rpm, pm.ok ? 1 : 0,
                     pm.vbus_mv, pm.cur_ma, pm.pwr_mw, s_tach_ms);
    xSemaphoreGive(s_lock);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t fan_page_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, true)) {
        return ESP_OK;
    }
    power_mon_touch();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, fan_html_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t fan_get_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, false)) {
        return ESP_OK;
    }
    power_mon_touch();
    return send_fan_state(req);
}

static esp_err_t fan_post_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, false)) {
        return ESP_OK;
    }
    power_mon_touch();
    char query[64];
    char val[16];
    int power = -1;
    int duty = -1;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "power", val, sizeof(val)) == ESP_OK) {
            power = atoi(val) != 0 ? 1 : 0;
        }
        if (httpd_query_key_value(query, "duty", val, sizeof(val)) == ESP_OK) {
            duty = atoi(val);
            if (duty < 0) {
                duty = 0;
            }
            if (duty > 100) {
                duty = 100;
            }
        }
    }
    if (power >= 0 || duty >= 0) {
        fan_update(power, duty);
    }
    return send_fan_state(req);
}

void fan_http_register(httpd_handle_t server)
{
    static const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = fan_page_handler, .user_ctx = NULL },
        { .uri = "/fan", .method = HTTP_GET, .handler = fan_get_handler, .user_ctx = NULL },
        { .uri = "/fan", .method = HTTP_POST, .handler = fan_post_handler, .user_ctx = NULL },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "注册 %s 失败：%s", uris[i].uri, esp_err_to_name(err));
        }
    }
}
