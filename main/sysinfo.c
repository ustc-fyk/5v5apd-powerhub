#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "driver/temperature_sensor.h"
#include "sysinfo.h"
#include "power_mon.h"
#include "ch224.h"
#include "ntc.h"
#include "viewers.h"
#include "trace.h"

static const char *TAG = "sysinfo";

// S3 片内温度传感器 -10~80 ℃ 档精度 ±1 ℃（芯片内部温度，不是环境温度）
static temperature_sensor_handle_t s_tsens;

void sysinfo_init(void)
{
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    esp_err_t err = temperature_sensor_install(&cfg, &s_tsens);
    if (err == ESP_OK) {
        err = temperature_sensor_enable(s_tsens);
    }
    if (err != ESP_OK) {
        s_tsens = NULL;
        ESP_LOGW(TAG, "片内温度传感器初始化失败：%s，不显示芯片温度", esp_err_to_name(err));
    }
}

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT";
    case ESP_RST_SW:        return "SW";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    case ESP_RST_EFUSE:     return "EFUSE";
    case ESP_RST_PWR_GLITCH:return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:return "CPU_LOCKUP";
    default:                return "UNKNOWN";
    }
}

static esp_err_t status_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, false)) {
        return ESP_OK;
    }
    power_mon_touch();

    const esp_app_desc_t *app = esp_app_get_description();

    int rssi = 0;
    char ssid[33] = "";
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        rssi = ap.rssi;  // 0 = 未连接（真实 RSSI 是负数）
        snprintf(ssid, sizeof(ssid), "%.32s", (const char *)ap.ssid);
    }

    char ip_str[16] = "";
    esp_netif_t *sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info;
    if (sta_netif != NULL && esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
        esp_ip4addr_ntoa(&ip_info.ip, ip_str, sizeof(ip_str));
    }

    float chip_temp = 0.0f;
    bool temp_ok = false;
    if (s_tsens != NULL && temperature_sensor_get_celsius(s_tsens, &chip_temp) == ESP_OK) {
        temp_ok = true;
    }

    ch224_info_t pd;
    ch224_get(&pd);

    float ntc_temp = 0.0f;
    bool ntc_ok = ntc_get_temp(&ntc_temp);
    ntc_diag_t nd;
    ntc_get_diag(&nd);

    char buf[768];
    int n = snprintf(buf, sizeof(buf),
        "{\"ver\":\"%s\",\"dbg\":10,\"build\":\"%s %s\",\"uptime_s\":%lld,\"rssi\":%d,\"reset\":\"%s\","
        "\"boot\":%u,\"stage\":%u,\"pstage\":%u,\"ctor\":%u,"
        "\"heap\":%" PRIu32 ",\"heap_min\":%" PRIu32 ",\"chip_temp\":%.1f,\"chip_temp_ok\":%d,"
        "\"ntc_temp\":%.1f,\"ntc_ok\":%d,\"ntc_mv\":%d,\"ntc_raw\":%d,\"ntc_good\":%d,\"ntc_err\":%d,"
        "\"ip\":\"%s\",\"ssid\":\"%s\",\"ocp\":%d,\"ocp_limit\":%d,"
        "\"ch224\":{\"ok\":%d,\"addr\":%u,\"status\":%u,\"pd\":%d,\"qc2\":%d,\"qc3\":%d,\"bc\":%d,"
        "\"epr_act\":%d,\"epr_exist\":%d,\"avs_exist\":%d,\"max_cur_ma\":%d}}",
        app->version, app->date, app->time,
        (long long)(esp_timer_get_time() / 1000000),
        rssi, reset_reason_str(esp_reset_reason()),
        (unsigned)g_boot_count, (unsigned)g_boot_stage, (unsigned)g_prev_stage,
        (unsigned)g_ctor_count,
        (uint32_t)esp_get_free_heap_size(), (uint32_t)esp_get_minimum_free_heap_size(),
        (double)chip_temp, temp_ok ? 1 : 0,
        (double)ntc_temp, ntc_ok ? 1 : 0, nd.mv, nd.raw, nd.good, nd.init_err,
        ip_str, ssid,
        power_mon_ocp_tripped() ? 1 : 0, power_mon_ocp_limit_ma(),
        pd.ok ? 1 : 0, (unsigned)pd.addr, (unsigned)pd.status,
        pd.pd ? 1 : 0, pd.qc2 ? 1 : 0, pd.qc3 ? 1 : 0, pd.bc ? 1 : 0,
        pd.epr_act ? 1 : 0, pd.epr_exist ? 1 : 0, pd.avs_exist ? 1 : 0, pd.max_cur_ma);
    if (n < 0) {
        return ESP_FAIL;
    }
    if (n >= (int)sizeof(buf)) {
        n = (int)sizeof(buf) - 1;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n);
}

void sysinfo_http_register(httpd_handle_t server)
{
    static const httpd_uri_t status_uri = {
        .uri = "/status",
        .method = HTTP_GET,
        .handler = status_handler,
        .user_ctx = NULL,
    };
    esp_err_t err = httpd_register_uri_handler(server, &status_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册 /status 失败：%s", esp_err_to_name(err));
    }
}
