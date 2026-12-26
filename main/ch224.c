#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "ch224.h"
#include "power_mon.h"

static const char *TAG = "ch224";

#define CH224_I2C_ADDR_A        0x22
#define CH224_I2C_ADDR_B        0x23
#define CH224_I2C_SPEED_HZ      100000
#define CH224_I2C_TIMEOUT_MS    50

#define CH224_REG_STATUS        0x09
#define CH224_REG_CURRENT       0x50

static i2c_master_dev_handle_t s_dev;
static uint8_t s_addr;

static esp_err_t ch224_read_reg(uint8_t reg, uint8_t *val)
{
    // CH224A 只支持单字节读写：先写寄存器地址，再读 1 字节
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, CH224_I2C_TIMEOUT_MS);
}

void ch224_init(void)
{
    i2c_master_bus_handle_t bus = power_mon_i2c_bus();
    if (bus == NULL) {
        ESP_LOGW(TAG, "I2C 总线未就绪，CH224A 状态不可读");
        return;
    }

    const uint8_t addrs[2] = { CH224_I2C_ADDR_A, CH224_I2C_ADDR_B };
    for (int i = 0; i < 2; i++) {
        if (i2c_master_probe(bus, addrs[i], CH224_I2C_TIMEOUT_MS) != ESP_OK) {
            continue;
        }
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addrs[i],
            .scl_speed_hz = CH224_I2C_SPEED_HZ,
        };
        if (i2c_master_bus_add_device(bus, &dev_cfg, &s_dev) != ESP_OK) {
            continue;
        }
        s_addr = addrs[i];
        uint8_t status = 0;
        if (ch224_read_reg(CH224_REG_STATUS, &status) == ESP_OK) {
            ESP_LOGI(TAG, "CH224A 已响应（地址 0x%02x），协议状态 0x%02x", s_addr, status);
        } else {
            ESP_LOGW(TAG, "CH224A 地址 0x%02x 有应答，但读状态寄存器失败", s_addr);
        }
        return;
    }
    ESP_LOGW(TAG, "CH224A 在 0x22/0x23 均无 I2C 应答，PD 协议状态不可读（PG 引脚仍可用）");
}

void ch224_get(ch224_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->max_cur_ma = -1;
    if (s_dev == NULL) {
        return;
    }

    uint8_t status = 0;
    if (ch224_read_reg(CH224_REG_STATUS, &status) != ESP_OK) {
        return;
    }
    out->ok = true;
    out->addr = s_addr;
    out->status = status;
    out->bc = (status & 0x01) != 0;
    out->qc2 = (status & 0x02) != 0;
    out->qc3 = (status & 0x04) != 0;
    out->pd = (status & 0x08) != 0;
    out->epr_act = (status & 0x10) != 0;
    out->epr_exist = (status & 0x20) != 0;
    out->avs_exist = (status & 0x40) != 0;

    uint8_t cur = 0;
    if (out->pd && ch224_read_reg(CH224_REG_CURRENT, &cur) == ESP_OK) {
        out->max_cur_ma = (int)cur * 50;
    }
}
