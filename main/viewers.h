#pragma once
#include <stdbool.h>
#include "esp_http_server.h"

// 网页访问门禁：最多同时 2 个页面（按来源 IP 计，同一设备多个标签页算 1 个），
// 第 3 个页面进来时断开最早打开的那个页面：
//   - 页面轮询（/fan /f50 /status /history 及 F50 控制 POST）带 X-Viewer: 1 头
//   - 浏览器首屏 GET / 按 Accept: text/html 识别
//   - 不带这些特征的请求（curl、OTA 推送等）不占名额
// 被挤掉的页面后续轮询返回 503 {"err":"evicted"}，直到它重新打开页面（GET /）。
// 返回 true = 放行；false = 已代回 503，handler 直接 return ESP_OK 即可。
bool viewers_admit(httpd_req_t *req, bool page_load);
