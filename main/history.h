#pragma once

#include "esp_http_server.h"

// 历史曲线：功耗（INA219 总功率）、风扇转速、NTC 温度，只存 RAM，重启/掉电清空，不做时钟对时
//   平时每 60 秒记录一条，环形缓冲 1440 点 = 最近 24 小时
//   有网页在看时（最近几秒收到过 /history 请求）改为每 5 秒记录一条，另存 720 点 = 最近 1 小时
void history_init(void);

// 注册 GET /history 接口：
//   /history?span=86400 -> 慢速缓冲（60 秒/条，最多 24 小时；span > 3600 用慢速缓冲）
//   /history?span=300   -> 快速缓冲（5 秒/条，最多 1 小时；span ≤ 3600 用快速缓冲）
//   &since=T            -> 只返回时间戳 t > T 的点（增量拉取）
//   返回 {"dt":60|5,"span":N,"uptime":U,"pts":[[t,pwr_mw,rpm,ntc_dc],...]}
//   t 为开机以来的秒数（esp_timer），U 为当前开机秒数；pwr_mw / ntc_dc（0.1 ℃）为 null 表示该值无效
void history_http_register(httpd_handle_t server);
