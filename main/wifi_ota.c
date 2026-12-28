#include <string.h>
#include <stdbool.h>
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
#include "trace.h"

static const char *TAG = "ota";

#define OTA_URL_MAX_LEN  192

// 双网络：优先连主 Wi-Fi（WIFI_SSID，固定 IP）；PRIMARY_WAIT_MS 内连不上就改连备用 Wi-Fi
// （WIFI_FALLBACK_SSID，DHCP）。待在备用网络上时每 FALLBACK_PROBE_MS 扫一次主网络，扫到就切回去。
#define PRIMARY_WAIT_MS      20000
#define FALLBACK_WAIT_MS     15000
#define FALLBACK_PROBE_MS    30000
#define CONNECT_RETRY_MS     500

typedef enum { LINK_IDLE = 0, LINK_CONNECTING, LINK_UP } link_state_t;

typedef struct {
    const char *ssid;
    const char *password;
    const char *static_ip;       // NULL 表示用 DHCP
    const char *static_netmask;
    const char *static_gw;
} wifi_net_t;

static const wifi_net_t s_nets[] = {
    { WIFI_SSID, WIFI_PASSWORD, WIFI_STATIC_IP, WIFI_STATIC_NETMASK, WIFI_STATIC_GW },
    { WIFI_FALLBACK_SSID, WIFI_FALLBACK_PASSWORD, NULL, NULL, NULL },
};
#define NET_PRIMARY   0
#define NET_FALLBACK  1

static httpd_handle_t s_httpd;
static esp_netif_t *s_sta_netif;
static TaskHandle_t s_ctrl_task;
static volatile int s_net_idx;          // 正在连接/已连接的网络下标
static volatile link_state_t s_link;
static volatile bool s_got_ip;

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (s_ctrl_task != NULL) {
            xTaskNotifyGive(s_ctrl_task);
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_net_t *net = &s_nets[s_net_idx];
        esp_netif_ip_info_t ip = {0};
        if (net->static_ip != NULL) {
            // 主网络：关联上 AP 后停掉 DHCP 客户端，改用 wifi_config.h 里的固定地址
            esp_netif_dhcpc_stop(s_sta_netif);
            esp_netif_str_to_ip4(net->static_ip, &ip.ip);
            esp_netif_str_to_ip4(net->static_netmask, &ip.netmask);
            esp_netif_str_to_ip4(net->static_gw, &ip.gw);
            esp_netif_set_ip_info(s_sta_netif, &ip);
            ESP_LOGI(TAG, "使用静态 IP %s / %s，网关 %s", net->static_ip, net->static_netmask, net->static_gw);
        } else {
            // 备用网络：DHCP 自动获取（dhcpc_start 内部会清掉之前设过的固定 IP）
            esp_netif_dhcpc_stop(s_sta_netif);
            esp_netif_dhcpc_start(s_sta_netif);
            ESP_LOGI(TAG, "使用 DHCP 自动获取 IP");
        }
        s_link = LINK_UP;
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)event_data;
        s_link = LINK_IDLE;
        s_got_ip = false;
        ESP_LOGW(TAG, "Wi-Fi 断开 (reason=%d)", d->reason);
        if (s_ctrl_task != NULL) {
            xTaskNotifyGive(s_ctrl_task);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)event_data;
        s_got_ip = true;
        ESP_LOGI(TAG, "已连接 %s，IP: " IPSTR "，等待电脑发来更新请求", s_nets[s_net_idx].ssid, IP2STR(&e->ip_info.ip));
        if (s_ctrl_task != NULL) {
            xTaskNotifyGive(s_ctrl_task);
        }
    }
}

static void sta_set_config(int idx)
{
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, s_nets[idx].ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, s_nets[idx].password, sizeof(cfg.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
}

static void sta_wait_idle(uint32_t timeout_ms)
{
    TickType_t t = xTaskGetTickCount();
    while (s_link != LINK_IDLE && (xTaskGetTickCount() - t) < pdMS_TO_TICKS(timeout_ms)) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
    }
}

// 主动断开当前连接（或中止正在进行的连接尝试），等驱动上报 STA_DISCONNECTED
static void sta_disconnect(void)
{
    if (s_link == LINK_IDLE) {
        return;
    }
    esp_wifi_disconnect();
    sta_wait_idle(3000);
}

// 只扫描主网络 SSID（定向探测，隐藏 SSID 也能扫到）：扫到返回 true
static bool primary_ap_visible(void)
{
    wifi_scan_config_t sc = {
        .ssid = (uint8_t *)s_nets[NET_PRIMARY].ssid,
        .show_hidden = true,
    };
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "扫描主网络失败：%s", esp_err_to_name(err));
        return false;
    }
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    esp_wifi_clear_ap_list();
    return count > 0;
}

static void wifi_ctrl_task(void *arg)
{
    // 等 Wi-Fi 启动完成（WIFI_EVENT_STA_START）
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    g_boot_stage = 4;

    int idx = NET_PRIMARY;
    while (1) {
        // ---- 连接尝试：本轮预算内反复 esp_wifi_connect ----
        sta_disconnect();
        s_net_idx = idx;
        s_got_ip = false;
        sta_set_config(idx);
        ESP_LOGI(TAG, "正在连接 %s …", s_nets[idx].ssid);
        s_link = LINK_CONNECTING;
        esp_wifi_connect();
        g_boot_stage = (idx == NET_PRIMARY) ? 5 : 6;

        TickType_t t0 = xTaskGetTickCount();
        TickType_t budget = pdMS_TO_TICKS(idx == NET_PRIMARY ? PRIMARY_WAIT_MS : FALLBACK_WAIT_MS);
        while (!s_got_ip && (xTaskGetTickCount() - t0) < budget) {
            if (s_link == LINK_IDLE) {
                vTaskDelay(pdMS_TO_TICKS(CONNECT_RETRY_MS));
                s_link = LINK_CONNECTING;
                esp_wifi_connect();
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        }

        if (!s_got_ip) {
            ESP_LOGW(TAG, "%s 连接失败，%s", s_nets[idx].ssid, idx == NET_PRIMARY ? "改连备用网络" : "重新尝试主网络");
            idx = (idx == NET_PRIMARY) ? NET_FALLBACK : NET_PRIMARY;
            continue;
        }
        g_boot_stage = (idx == NET_PRIMARY) ? 7 : 8;

        if (idx == NET_PRIMARY) {
            // 主网络：连着就一直待着，掉线后从头（主网络）重新尝试
            while (s_link == LINK_UP) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            }
            ESP_LOGI(TAG, "主网络断开，准备重连");
            idx = NET_PRIMARY;
        } else {
            // 备用网络：每隔 FALLBACK_PROBE_MS 扫一次主网络，扫到就切回去；掉线也立刻改回主网络
            while (1) {
                TickType_t t1 = xTaskGetTickCount();
                while (s_link == LINK_UP && (xTaskGetTickCount() - t1) < pdMS_TO_TICKS(FALLBACK_PROBE_MS)) {
                    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
                }
                if (s_link != LINK_UP) {
                    idx = NET_PRIMARY;
                    break;
                }
                g_boot_stage = 9;
                bool visible = primary_ap_visible();
                g_boot_stage = 8;
                if (visible) {
                    ESP_LOGI(TAG, "扫到主网络 %s，切回主网络", s_nets[NET_PRIMARY].ssid);
                    sta_disconnect();
                    idx = NET_PRIMARY;
                    break;
                }
            }
        }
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
        g_boot_stage = 20;
        f50_prepare_restart();
        g_boot_stage = 21;
        vTaskDelay(pdMS_TO_TICKS(1000));
        g_boot_stage = 22;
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
    ESP_LOGI(TAG, "HTTP 服务已启动（端口 %d）：控制网页 http://<板子IP>:%d/，固件升级 POST /update",
             OTA_HTTP_PORT, OTA_HTTP_PORT);
}

void wifi_ota_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (xTaskCreate(wifi_ctrl_task, "wifi_ctrl", 4096, NULL, 4, &s_ctrl_task) != pdPASS) {
        ESP_LOGE(TAG, "创建 Wi-Fi 控制任务失败");
        s_ctrl_task = NULL;
    }
    ESP_ERROR_CHECK(esp_wifi_start());

    ota_httpd_start();
    g_boot_stage = 3;
}
