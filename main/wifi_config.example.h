#pragma once

// 复制本文件为 wifi_config.h 后填入自己的配置。
// wifi_config.h 已在 .gitignore 中，不会被提交。

// 板子要连接的 2.4 GHz Wi-Fi（ESP32-S3 不支持 5 GHz）
#define WIFI_SSID      "your-wifi-ssid"
#define WIFI_PASSWORD  "your-wifi-password"

// 固定 IP（建议选在路由器 DHCP 池之外，避免和别的设备冲突）
#define WIFI_STATIC_IP       "192.168.0.50"
#define WIFI_STATIC_NETMASK  "255.255.255.0"
#define WIFI_STATIC_GW       "192.168.0.1"

// 板子上 HTTP 服务的监听端口：控制网页和 OTA 更新请求都用它
#define OTA_HTTP_PORT  8080
