#pragma once

#include "esp_http_server.h"

// 初始化系统信息采集（ESP32-S3 片内温度传感器）
void sysinfo_init(void);

// 注册 GET /status：固件版本/编译时间、运行时间、Wi-Fi RSSI、复位原因、空闲堆、片内温度、
// 过流保护状态、CH224A 协议状态等（JSON）
void sysinfo_http_register(httpd_handle_t server);
