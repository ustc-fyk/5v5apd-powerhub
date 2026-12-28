#pragma once

#include <stdint.h>

// 启动诊断：RTC 内存结构体，软复位 / panic 不清，上电后靠 magic 重新初始化。
// 所有变量放进一个结构体：增删字段不会改变其他字段的地址（.rtc_noinit 按变量排布，
// 以前加一个变量导致整体偏移，旧固件写的 magic 新固件读不到）。
// stage 含义：
//   1 app_main 开始   2 初始化完成并 mark valid   3 wifi_ota_start 返回
//   4 STA_START       5/6 正在连主/备网络         7/8 已连上主/备网络        9 正在扫描主网络
//   20 OTA 回复已发   21 IO8 已锁定               22 即将 esp_restart
typedef struct {
    uint32_t magic;
    uint32_t boot_count;   // app_main 运行次数
    uint32_t stage;        // 当前阶段
    uint32_t prev_stage;   // 本次启动 app_main 时看到的旧 stage（= 上次启动最后到达的阶段）
    uint32_t ctor_count;   // 构造函数运行次数：正常 == boot_count - 1（上电那次 magic 无效不计数）；
                           // 相等则说明有一次启动进了 C 运行时但没到 app_main 就崩了
} boot_trace_t;

extern boot_trace_t g_rtc;

#define g_boot_count (g_rtc.boot_count)
#define g_boot_stage (g_rtc.stage)
#define g_prev_stage (g_rtc.prev_stage)
#define g_ctor_count (g_rtc.ctor_count)
