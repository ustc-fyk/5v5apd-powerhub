#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "f50.h"
#include "power_mon.h"
#include "viewers.h"

static const char *TAG = "f50";

// F50 Type-C 输出：IO8(EN2) 高 → Q2 AO3400A 导通 → R36 拉低 U11 AO4407A 栅极 → VOUT_C 输出 5V
// （5V_BUS → U11 → F2 3A 自恢复保险丝 → J3 VBUS）；IO8 低/悬空时 R15/R35 保证关断
// PD_PG：CH224A(U2) 的 PG 脚，开漏、低电平有效，R4 4.7k 外部上拉到 3V3
#define F50_EN_GPIO     GPIO_NUM_8
#define F50_PD_GPIO     GPIO_NUM_6
#define F50_DEFAULT_ON  1   // 上电默认打开：J3 给 F50 供电时，板子重启后网络才能自己回来

static SemaphoreHandle_t s_lock;
static bool s_on;
static bool s_drive_ok;
static bool s_pd_ok;

static bool pd_ready(void)
{
    return s_pd_ok && gpio_get_level(F50_PD_GPIO) == 0;
}

static esp_err_t send_state(httpd_req_t *req)
{
    char buf[48];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = snprintf(buf, sizeof(buf), "{\"on\":%d,\"pd\":%d}", s_on ? 1 : 0, pd_ready() ? 1 : 0);
    xSemaphoreGive(s_lock);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
}

static void f50_apply(bool on)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was = s_on;
    s_on = s_drive_ok && on;
    if (s_drive_ok) {
        gpio_set_level(F50_EN_GPIO, s_on ? 1 : 0);
    }
    if (s_on != was) {
        ESP_LOGI(TAG, "F50 输出 %s", s_on ? "开启" : "关闭");
    }
    xSemaphoreGive(s_lock);
}

static esp_err_t f50_get_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, false)) {
        return ESP_OK;
    }
    return send_state(req);
}

static esp_err_t f50_post_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, false)) {
        return ESP_OK;
    }
    char query[32];
    char val[8];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "on", val, sizeof(val)) == ESP_OK) {
        bool want_on = atoi(val) != 0;
        if (want_on) {
            power_mon_ocp_clear();  // 用户手动开启 = 清除过流锁存；若仍过流，1.5 s 后会再次触发
        }
        f50_apply(want_on);
    }
    return send_state(req);
}

void f50_fault_off(void)
{
    f50_apply(false);
}

void f50_prepare_restart(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool hold = s_drive_ok && s_on;
    xSemaphoreGive(s_lock);
    if (!hold) {
        return;
    }
    // IO8 是 RTC GPIO：gpio_hold_en 写 RTC 域 pad hold 位，芯片复位（RTC_SW_CPU_RST / 看门狗）期间不释放，
    // 只有上电冷启动才会清掉。锁定的是当前 pad 状态（输出 + 高电平），数字域复位不影响。
    if (gpio_hold_en(F50_EN_GPIO) == ESP_OK) {
        ESP_LOGI(TAG, "已锁定 IO%d 为高电平，重启期间 F50 保持供电", (int)F50_EN_GPIO);
    } else {
        ESP_LOGW(TAG, "锁定 IO%d 失败，重启期间 F50 会掉电一下", (int)F50_EN_GPIO);
    }
}

void f50_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_on = false;

    // 上电即打开输出（F50_DEFAULT_ON=1）；初始化失败时保持硬件默认的关断状态
    gpio_config_t en = {
        .pin_bit_mask = 1ULL << F50_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    bool en_ok = (gpio_config(&en) == ESP_OK);
    if (en_ok) {
        en_ok = (gpio_set_level(F50_EN_GPIO, F50_DEFAULT_ON ? 1 : 0) == ESP_OK);
    }
    if (en_ok) {
        // 若上次是 OTA 重启，IO8 还处于 f50_prepare_restart() 加的锁定中：
        // 先把输出配置成默认电平再解锁，解锁瞬间引脚电平不变，F50 不掉电
        gpio_hold_dis(F50_EN_GPIO);
    }
    s_drive_ok = en_ok;
    s_on = en_ok && F50_DEFAULT_ON;
    if (!en_ok) {
        ESP_LOGE(TAG, "EN2(IO%d) 初始化失败，F50 输出保持关闭", (int)F50_EN_GPIO);
    }

    gpio_config_t pg = {
        .pin_bit_mask = 1ULL << F50_PD_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,    // 板上 R4 4.7k 外部上拉
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    s_pd_ok = (gpio_config(&pg) == ESP_OK);
    if (!s_pd_ok) {
        ESP_LOGW(TAG, "PD_PG(IO%d) 初始化失败，PD 状态将一直显示未就绪", (int)F50_PD_GPIO);
    }
    ESP_LOGI(TAG, "F50 输出就绪：上电默认%s（IO%d 开关 / IO%d 读 PD_PG）",
             F50_DEFAULT_ON ? "开启" : "关闭", (int)F50_EN_GPIO, (int)F50_PD_GPIO);
}

void f50_http_register(httpd_handle_t server)
{
    static const httpd_uri_t uris[] = {
        { .uri = "/f50", .method = HTTP_GET, .handler = f50_get_handler, .user_ctx = NULL },
        { .uri = "/f50", .method = HTTP_POST, .handler = f50_post_handler, .user_ctx = NULL },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "注册 %s 失败：%s", uris[i].uri, esp_err_to_name(err));
        }
    }
}
