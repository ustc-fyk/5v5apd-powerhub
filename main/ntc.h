#pragma once

#include <stdbool.h>

// NTC 测温：J6 外接 10 kΩ B3950 探头。
// 分压：3V3 — R29 10k — NTC 节点(→J6-1) — 探头 — GND，节点经 R30 1k → IO1(ADC1_CH0)。
// 未接探头时节点被 R29 拉到 3V3 满量程，读取判为无效
void ntc_init(void);

// 读一次温度（℃）。探头未接 / 短路 / ADC 未就绪时返回 false
bool ntc_get_temp(float *temp_c);

typedef struct {
    int init_err;   // 0 = 正常，否则为 ADC 初始化失败的 esp_err_t 错误码
    int raw;        // 最近一次 ADC 原始码
    int mv;         // 最近一次换算电压（mV）
    int good;       // 最近一次 8 次采样里成功的次数
} ntc_diag_t;

// 诊断信息：排查接线 / ADC 初始化问题
void ntc_get_diag(ntc_diag_t *out);
