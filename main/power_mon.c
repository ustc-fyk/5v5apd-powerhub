#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "power_mon.h"
#include "f50.h"

static const char *TAG = "power_mon";

// INA219（U4）：I2C 地址 0x40（A0/A1 接地）；I2C 在 IO4(SDA)/IO5(SCL)，板上 R2/R3 4.7k 上拉到 3V3
// 采样电阻 RS1 = 10 mΩ（接在 5V 与 5V_BUS 之间，测四路输出总电流；MCU 自身电流不经过它）：
//   分流电压 LSB 10 µV ÷ 10 mΩ = 1 mA/LSB  → 分流寄存器原始值(mA) 直接就是电流毫安数
//   母线电压 4 mV/LSB
#define PM_SDA_GPIO         GPIO_NUM_4
#define PM_SCL_GPIO         GPIO_NUM_5
#define PM_I2C_ADDR         0x40
#define PM_I2C_SPEED_HZ     100000
#define PM_I2C_TIMEOUT_MS   50

#define INA_REG_CONFIG      0x00
#define INA_REG_SHUNT       0x01
#define INA_REG_BUS         0x02

// 16V 母线量程、PGA ±80 mV（5A×10mΩ=50mV，满量程 8A）、总线/分流 12 位、触发式“分流+母线”单次采样；
// 单次模式转换完自动休眠，空闲时 5 秒才触发一次，比连续转换省电
#define INA_CONFIG          0x099B

#define PM_IDLE_PERIOD_MS   5000
#define PM_ACTIVE_PERIOD_MS 250
#define PM_ACTIVE_WINDOW_MS 5000   // 最近 5 秒内有访问算“有人在看”
#define PM_EMA_ALPHA        0.3f   // 活跃采样时的平滑系数（每 250 ms 一步）
#define PM_SNAP_GAP_MS      1500   // 距上次采样超过这么久就直接取新值（不做平滑）

// 过流保护：INA219 原始电流连续 ≥ 4500 mA 达 1500 ms → 强制关闭 F50 输出并锁存。
// 只切 F50（当前唯一的大功率受控输出，USB-A/CN1 暂未接软件控制），风扇留着散热；
// 触发后页面显示“已动作”，点“开启输出”重新打开 F50 时清除锁存
#define PM_OCP_LIMIT_MA     4500
#define PM_OCP_HOLD_MS      1500

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static TaskHandle_t s_task;
static volatile TickType_t s_last_activity;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static power_mon_values_t s_values;

// 只在采样任务里访问
static bool s_have_sample;
static float s_vbus_mv;
static float s_cur_ma;
static TickType_t s_last_sample_tick;

// 过流保护状态：s_ocp_tripped 由任务写、HTTP 读；s_ocp_clear_req 由 HTTP 置位、任务处理
static bool s_ocp_timing;
static TickType_t s_ocp_start_tick;
static volatile bool s_ocp_tripped;
static volatile bool s_ocp_clear_req;

static esp_err_t ina_write_reg(uint8_t reg, uint16_t val)
{
    uint8_t buf[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
    return i2c_master_transmit(s_dev, buf, sizeof(buf), PM_I2C_TIMEOUT_MS);
}

static esp_err_t ina_read_reg(uint8_t reg, uint16_t *out)
{
    uint8_t buf[2];
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), PM_I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        *out = ((uint16_t)buf[0] << 8) | buf[1];
    }
    return err;
}

static esp_err_t ina_sample(int *vbus_mv, int *cur_ma)
{
    esp_err_t err = ina_write_reg(INA_REG_CONFIG, INA_CONFIG);  // 触发一次“分流+母线”转换
    if (err != ESP_OK) {
        return err;
    }
    // FreeRTOS tick 是 100 Hz，pdMS_TO_TICKS(2) 会取整成 0，这里直接忙等 2 ms
    esp_rom_delay_us(2000);                                     // 两次 12 位转换共约 1.1 ms
    uint16_t bus_raw = 0;
    uint16_t shunt_raw = 0;
    err = ina_read_reg(INA_REG_BUS, &bus_raw);
    if (err != ESP_OK) {
        return err;
    }
    err = ina_read_reg(INA_REG_SHUNT, &shunt_raw);
    if (err != ESP_OK) {
        return err;
    }
    *vbus_mv = (int)(bus_raw >> 3) * 4;
    *cur_ma = (int)(int16_t)shunt_raw;
    return ESP_OK;
}

static bool power_mon_active(void)
{
    return s_ocp_timing || (xTaskGetTickCount() - s_last_activity) <= pdMS_TO_TICKS(PM_ACTIVE_WINDOW_MS);
}

static void power_mon_sample(void)
{
    if (s_ocp_clear_req) {
        s_ocp_clear_req = false;
        if (s_ocp_tripped || s_ocp_timing) {
            ESP_LOGI(TAG, "过流保护状态已清除");
        }
        s_ocp_tripped = false;
        s_ocp_timing = false;
    }

    int raw_v = 0;
    int raw_i = 0;
    if (ina_sample(&raw_v, &raw_i) != ESP_OK) {
        return;  // 读失败：保留上次的值
    }
    TickType_t now = xTaskGetTickCount();
    if (!s_have_sample || (now - s_last_sample_tick) > pdMS_TO_TICKS(PM_SNAP_GAP_MS)) {
        s_vbus_mv = (float)raw_v;
        s_cur_ma = (float)raw_i;
        s_have_sample = true;
    } else {
        s_vbus_mv += ((float)raw_v - s_vbus_mv) * PM_EMA_ALPHA;
        s_cur_ma += ((float)raw_i - s_cur_ma) * PM_EMA_ALPHA;
    }
    s_last_sample_tick = now;

    int vbus = (int)(s_vbus_mv + 0.5f);
    int cur = (int)(s_cur_ma >= 0 ? s_cur_ma + 0.5f : s_cur_ma - 0.5f);
    if (cur < 0) {
        cur = 0;  // INA219 零点有 ±几 mA 偏移，空载时不要显示负电流
    }
    int pwr = (vbus * cur + 500) / 1000;  // 用取整后的电压/电流算功率，避免出现 0 mA 却 -1 mW

    portENTER_CRITICAL(&s_mux);
    s_values.ok = true;
    s_values.vbus_mv = vbus;
    s_values.cur_ma = cur;
    s_values.pwr_mw = pwr;
    portEXIT_CRITICAL(&s_mux);

    // 过流判定用未平滑的原始电流，避免滑动平均拖慢响应
    if (!s_ocp_tripped) {
        if (raw_i >= PM_OCP_LIMIT_MA) {
            if (!s_ocp_timing) {
                s_ocp_timing = true;
                s_ocp_start_tick = now;  // 立即切到 250 ms 活跃采样，持续观察
                ESP_LOGW(TAG, "总电流 %d mA 超过保护阈值 %d mA，持续 %d ms 将触发过流保护",
                         raw_i, PM_OCP_LIMIT_MA, PM_OCP_HOLD_MS);
            } else if ((now - s_ocp_start_tick) >= pdMS_TO_TICKS(PM_OCP_HOLD_MS)) {
                s_ocp_tripped = true;
                s_ocp_timing = false;
                ESP_LOGE(TAG, "过流保护触发：总电流持续 ≥ %d mA，强制关闭 F50 输出（重新开启 F50 可清除）",
                         PM_OCP_LIMIT_MA);
                f50_fault_off();
            }
        } else {
            s_ocp_timing = false;
        }
    }
}

static void power_mon_task(void *arg)
{
    while (1) {
        power_mon_sample();
        uint32_t wait_ticks = pdMS_TO_TICKS(power_mon_active() ? PM_ACTIVE_PERIOD_MS : PM_IDLE_PERIOD_MS);
        // 有人访问网页时会被 power_mon_touch 提前唤醒，立即采样 → 从空闲切到活跃时很快拿到新数据
        ulTaskNotifyTake(pdTRUE, wait_ticks);
    }
}

void power_mon_touch(void)
{
    s_last_activity = xTaskGetTickCount();
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

void power_mon_get(power_mon_values_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_values;
    portEXIT_CRITICAL(&s_mux);
}

i2c_master_bus_handle_t power_mon_i2c_bus(void)
{
    return s_bus;
}

int power_mon_ocp_limit_ma(void)
{
    return PM_OCP_LIMIT_MA;
}

bool power_mon_ocp_tripped(void)
{
    return s_ocp_tripped;
}

void power_mon_ocp_clear(void)
{
    s_ocp_clear_req = true;
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

void power_mon_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PM_SDA_GPIO,
        .scl_io_num = PM_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false,  // 板上 R2/R3 4.7k 外部上拉
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C 总线初始化失败：%s", esp_err_to_name(err));
        return;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PM_I2C_ADDR,
        .scl_speed_hz = PM_I2C_SPEED_HZ,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "添加 INA219 设备失败：%s", esp_err_to_name(err));
        return;
    }

    uint16_t cfg = 0;
    err = ina_read_reg(INA_REG_CONFIG, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读 INA219 失败（地址 0x%02x）：%s", PM_I2C_ADDR, esp_err_to_name(err));
        return;
    }
    err = ina_write_reg(INA_REG_CONFIG, INA_CONFIG);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "配置 INA219 失败：%s", esp_err_to_name(err));
        return;
    }

    xTaskCreate(power_mon_task, "power_mon", 3072, NULL, 3, &s_task);
    ESP_LOGI(TAG, "INA219 就绪（0x%02x）：空闲 %d s 采一次，网页访问时 %d ms 采一次并平滑",
             PM_I2C_ADDR, PM_IDLE_PERIOD_MS / 1000, PM_ACTIVE_PERIOD_MS);
}
