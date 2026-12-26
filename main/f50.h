#pragma once

#include "esp_http_server.h"

// F50 Type-C 输出初始化：IO8(EN2) 经 Q2 驱动 U11 高边 P-MOS 通断；IO6 读 CH224A PD_PG（低电平 = PD 就绪）。上电默认打开
void f50_init(void);

// 把 F50 输出接口注册到已有 HTTP 服务：
//   GET  /f50          查询状态 -> {"on":0/1,"pd":0/1}
//                       on = 输出开关；pd = 1 表示 CH224A 的 PG 已拉低（前级 PD 握手成功）
//   POST /f50?on=1|0   设置开关（不带参数则只查询），返回设置后的状态 JSON
void f50_http_register(httpd_handle_t server);

// OTA 重启前调用：若 F50 输出正开着，用 RTC 域 pad hold 锁住 EN2 引脚电平，
// 使 esp_restart()/看门狗复位期间（直到新固件重新配置引脚前）F50 不断电。
// 新固件启动时 f50_init() 配置好 IO8 后解除锁定。
void f50_prepare_restart(void);

// 过流保护触发时由 power_mon 调用：强制关闭 F50 输出（重开需用户在页面/接口重新开启）
void f50_fault_off(void);
