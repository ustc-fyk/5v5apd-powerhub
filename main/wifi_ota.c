#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_https_ota.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "wifi_config.h"
#include "wifi_ota.h"
#include "fan.h"
#include "f50.h"
#include "sysinfo.h"
#include "history.h"

static const char *TAG = "ota";

#define OTA_URL_MAX_LEN  192

static int s_retry_count;
static httpd_handle_t s_httpd;

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        // 固定 IP：关联上 AP 后停掉 DHCP 客户端，改用 wifi_config.h 里的静态地址
        esp_netif_t *netif = (esp_netif_t *)arg;
        esp_netif_ip_info_t ip = {0};
        esp_netif_str_to_ip4(WIFI_STATIC_IP, &ip.ip);
        esp_netif_str_to_ip4(WIFI_STATIC_NETMASK, &ip.netmask);
        esp_netif_str_to_ip4(WIFI_STATIC_GW, &ip.gw);
        esp_netif_dhcpc_stop(netif);
        ESP_ERROR_CHECK(esp_netif_set_ip_info(netif, &ip));
        ESP_LOGI(TAG, "使用静态 IP %s / %s，网关 %s", WIFI_STATIC_IP, WIFI_STATIC_NETMASK, WIFI_STATIC_GW);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)event_data;
        s_retry_count++;
        ESP_LOGW(TAG, "Wi-Fi 未连接 (reason=%d)，第 %d 次重连…", d->reason, s_retry_count);
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)event_data;
        s_retry_count = 0;
        ESP_LOGI(TAG, "Wi-Fi 已连接，IP: " IPSTR "，等待电脑发来更新请求", IP2STR(&e->ip_info.ip));
    }
}

// 按给定 URL 做一次 OTA：下载、校验、写入备用分区。返回 true 表示新固件已就绪（调用方随后重启）
static bool ota_download_and_flash(const char *url, char *msg, size_t msg_len)
{
    const esp_app_desc_t *running = esp_app_get_description();
    esp_http_client_config_t http_cfg = {
        .url = url,
        .timeout_ms = 15000,
    };
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };

    esp_https_ota_handle_t handle = NULL;
    esp_err_t err = esp_https_ota_begin(&ota_cfg, &handle);
    if (err != ESP_OK) {
        snprintf(msg, msg_len, "FAIL 连不上固件地址 %s（%s）", url, esp_err_to_name(err));
        return false;
    }

    esp_app_desc_t incoming;
    err = esp_https_ota_get_img_desc(handle, &incoming);
    if (err != ESP_OK) {
        snprintf(msg, msg_len, "FAIL 读取固件描述失败（%s）", esp_err_to_name(err));
        esp_https_ota_abort(handle);
        return false;
    }

    if (memcmp(incoming.app_elf_sha256, running->app_elf_sha256, sizeof(running->app_elf_sha256)) == 0) {
        snprintf(msg, msg_len, "NOCHANGE 板子运行的就是这份固件（编译于 %s %s），无需升级", running->date, running->time);
        esp_https_ota_abort(handle);
        return false;
    }

    ESP_LOGI(TAG, "发现新固件（编译于 %s %s），当前运行（%s %s），开始下载…",
             incoming.date, incoming.time, running->date, running->time);
    while (1) {
        err = esp_https_ota_perform(handle);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
    }
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(handle)) {
        snprintf(msg, msg_len, "FAIL 下载固件失败（%s）", esp_err_to_name(err));
        esp_https_ota_abort(handle);
        return false;
    }
    err = esp_https_ota_finish(handle);
    if (err != ESP_OK) {
        snprintf(msg, msg_len, "FAIL 固件校验失败（%s）", esp_err_to_name(err));
        return false;
    }
    snprintf(msg, msg_len, "OK 升级成功，板子即将重启进入新固件");
    return true;
}

// POST /update，请求体 = 固件 URL，例如 http://192.168.0.138:8000/powerhub.bin
static esp_err_t update_handler(httpd_req_t *req)
{
    char url[OTA_URL_MAX_LEN];
    char msg[160];

    if (req->content_len <= 0 || req->content_len >= OTA_URL_MAX_LEN) {
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "FAIL 请求体应为一个固件 URL（不超过 191 字节）");
    }
    int received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, url + received, req->content_len - received);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            return ESP_FAIL;
        }
        received += r;
    }
    url[received] = '\0';
    while (received > 0 && (url[received - 1] == '\n' || url[received - 1] == '\r' || url[received - 1] == ' ')) {
        url[--received] = '\0';
    }
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "FAIL 固件地址必须以 http:// 或 https:// 开头");
    }

    ESP_LOGI(TAG, "收到更新请求：%s", url);
    bool updated = ota_download_and_flash(url, msg, sizeof(msg));
    if (updated) {
        ESP_LOGI(TAG, "%s", msg);
    } else {
        ESP_LOGW(TAG, "%s", msg);
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    esp_err_t ret = httpd_resp_sendstr(req, msg);
    if (updated) {
        // 锁定 F50 输出引脚，重启期间不让 F50 断电
        f50_prepare_restart();
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
    return ret;
}

static void ota_httpd_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = OTA_HTTP_PORT;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    // 全板只有 16 个 lwIP socket（sdkconfig LWIP_MAX_SOCKETS）：httpd 内部占 3 个，这里把会话上限压到 8，
    // 留 5 个余量，否则浏览器多开连接把 socket 占满时 /update 自己发起 OTA 连接会 socket() 失败（ESP_ERR_HTTP_CONNECT）
    cfg.max_open_sockets = 8;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动 OTA HTTP 服务失败: %s", esp_err_to_name(err));
        return;
    }
    static const httpd_uri_t update_uri = {
        .uri = "/update",
        .method = HTTP_POST,
        .handler = update_handler,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(s_httpd, &update_uri);
    fan_http_register(s_httpd);
    f50_http_register(s_httpd);
    sysinfo_http_register(s_httpd);
    history_http_register(s_httpd);
    ESP_LOGI(TAG, "HTTP 服务已启动：控制网页 http://%s:%d/，固件升级 POST http://%s:%d/update",
             WIFI_STATIC_IP, OTA_HTTP_PORT, WIFI_STATIC_IP, OTA_HTTP_PORT);
}

void wifi_ota_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, sta_netif, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASSWORD,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ota_httpd_start();
}
