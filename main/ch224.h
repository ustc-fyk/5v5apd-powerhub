#pragma once

#include <stdbool.h>
#include <stdint.h>

// CH224A PD 受电芯片（U2）只读状态：和 INA219 共用 IO4/IO5 I2C 总线，地址 0x22 或 0x23。
// 手册 V2.0 表 5-3 / 5.2.3：
//   0x09 只读  协议状态：bit0 BC、bit1 QC2、bit2 QC3、bit3 PD、bit4 EPR 激活、bit5 EPR 存在、bit6 AVS 存在
//   0x50 只读  当前 PD 档位最大可用电流，单位 50 mA（仅 PD 握手成功后有效）
//   0x0A 只写  请求电压（0=5V…），本工程不写：请求电压由硬件 CFG1 100k 上拉固定
// 板上 R28 把 CFG1 上拉到 VBUS（手册 5.2.2 的方法 1），请求 5V 并保持 I2C 可读
void ch224_init(void);

typedef struct {
    bool ok;          // I2C 有应答且读到状态寄存器
    uint8_t addr;     // 实际应答的 7 位地址
    uint8_t status;   // 0x09 原始值
    bool bc;          // BC1.2 握手成功
    bool qc2;         // QC2 握手成功
    bool qc3;         // QC3 握手成功
    bool pd;          // PD 握手成功
    bool epr_act;     // EPR 输出激活
    bool epr_exist;   // 适配器支持 EPR
    bool avs_exist;   // 适配器支持 AVS
    int max_cur_ma;   // 适配器当前档位最大电流（mA）；-1 表示未知/无效（未 PD 握手）
} ch224_info_t;

// 现场读取一次 CH224A 状态（不缓存）
void ch224_get(ch224_info_t *out);
