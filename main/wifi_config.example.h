#pragma once

// 复制本文件为 wifi_config.h 后填入自己的配置。
// wifi_config.h 已在 .gitignore 中，不会被提交。

// 主 Wi-Fi（2.4 GHz，ESP32-S3 不支持 5 GHz）：优先连接，连上后使用下面的固定 IP
#define WIFI_SSID      "your-wifi-ssid"
#define WIFI_PASSWORD  "your-wifi-password"

// 固定 IP（仅主 Wi-Fi 使用，建议选在路由器 DHCP 池之外，避免和别的设备冲突）
#define WIFI_STATIC_IP       "192.168.0.50"
#define WIFI_STATIC_NETMASK  "255.255.255.0"
#define WIFI_STATIC_GW       "192.168.0.1"

// 备用 Wi-Fi（2.4 GHz）：主 Wi-Fi 约 20 秒连不上时自动连接它，使用 DHCP 自动获取 IP
#define WIFI_FALLBACK_SSID      "your-fallback-ssid"
#define WIFI_FALLBACK_PASSWORD  "your-fallback-password"

// 板子上 HTTP 服务的监听端口：控制网页和 OTA 更新请求都用它
#define OTA_HTTP_PORT  8080
