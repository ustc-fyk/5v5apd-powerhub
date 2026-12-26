#pragma once

#include "esp_http_server.h"

// 风扇控制初始化：FAN_5V 电源(IO9)、25 kHz PWM(IO11)、FG 测速(IO12)。上电默认关闭
void fan_init(void);

// 最近一次测得的转速（RPM；风扇关闭时为 0），供历史曲线使用
int fan_get_rpm(void);

// 把风扇网页和接口注册到已有 HTTP 服务：
//   GET  /        风扇控制网页
//   GET  /fan     查询状态 -> {"power":0/1,"duty":0..100,"rpm":N,"ina":0/1,"vbus_mv":N,"cur_ma":N,"pwr_mw":N,"tach_ms":N}
//                 duty 是实际 PWM 占空比；vbus/cur/pwr 是 INA219 平滑后的 5V 母线电压/总电流/功率，
//                 ina=0 表示未检测到 INA219；tach_ms 是最近一次测速窗口的实际毫秒数（诊断用，正常约 1000）
//   POST /fan?power=1&duty=60   设置（参数都可省略），返回设置后的状态 JSON
void fan_http_register(httpd_handle_t server);
