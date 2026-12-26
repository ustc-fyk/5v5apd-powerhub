#pragma once

#include <stdbool.h>
#include "driver/i2c_master.h"

// 初始化 I2C（IO4 SDA / IO5 SCL）和 INA219（U4，地址 0x40），并启动后台采样任务：
// 平时（无人看网页）每 5 秒触发一次单次采样省电；最近 5 秒内有网页/接口访问时，
// 每 250 ms 采一次并做滑动平均，供页面平滑显示
void power_mon_init(void);

// HTTP 接口每次收到网页请求时调用：记录访问时间并唤醒采样任务提升采样频率
void power_mon_touch(void);

typedef struct {
    bool ok;      // 是否检测到 INA219 并采样成功
    int vbus_mv;  // 5V_BUS 母线电压（mV，平滑后）
    int cur_ma;   // 四路输出总电流（mA，平滑后；RS1=10mΩ 跨在 5V→5V_BUS）
    int pwr_mw;   // 功率（mW ≈ 电压 × 电流）
} power_mon_values_t;

// 取最近一次平滑后的读数快照
void power_mon_get(power_mon_values_t *out);

// 共享 I2C 总线句柄（power_mon_init() 创建后可用），给同一总线上的 CH224A 使用。
// ESP-IDF 的 i2c_master 驱动内部有总线锁，多个设备并发访问是线程安全的
i2c_master_bus_handle_t power_mon_i2c_bus(void);

// 过流保护：INA219 原始电流连续 ≥ 阈值 1.5 s → 关闭 F50 输出并锁存（页面会显示“已动作”）
int power_mon_ocp_limit_ma(void);
bool power_mon_ocp_tripped(void);

// 用户手动重新开启 F50 时调用：清除过流锁存（若仍过流，1.5 s 后会再次触发）
void power_mon_ocp_clear(void);
