#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "ntc.h"

static const char *TAG = "ntc";

#define NTC_ADC_UNIT       ADC_UNIT_1
#define NTC_ADC_CHANNEL    ADC_CHANNEL_0      // IO1 = ADC1_CH0
#define NTC_ADC_ATTEN      ADC_ATTEN_DB_12
#define NTC_ADC_BITWIDTH   ADC_BITWIDTH_12

// 3V3 轨实测 3.24 V；探头 10 kΩ @25 ℃，B25/50 = 3950 K
#define NTC_VCC_MV         3240
#define NTC_R25_OHM        10000.0f
#define NTC_BETA           3950.0f
#define NTC_T25_K          298.15f
#define NTC_SERIES_OHM     10000.0f   // R29 上拉

#define NTC_OPEN_MV        3050       // 高于此值：探头未接（开路，节点被 R29 拉到 3V3）
#define NTC_SHORT_MV       20         // 低于此值：短路
#define NTC_SAMPLES        8

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static SemaphoreHandle_t s_lock;
static int s_init_err;
static int s_last_raw;
static int s_last_mv;
static int s_last_good;

void ntc_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = NTC_ADC_UNIT,
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
    if (err == ESP_OK) {
        adc_oneshot_chan_cfg_t chan_cfg = {
            .atten = NTC_ADC_ATTEN,
            .bitwidth = NTC_ADC_BITWIDTH,
        };
        err = adc_oneshot_config_channel(s_adc, NTC_ADC_CHANNEL, &chan_cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC 初始化失败：%s，NTC 温度不可用", esp_err_to_name(err));
        s_init_err = (int)err;
        s_adc = NULL;
        return;
    }
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = NTC_ADC_UNIT,
        .chan = NTC_ADC_CHANNEL,
        .atten = NTC_ADC_ATTEN,
        .bitwidth = NTC_ADC_BITWIDTH,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) != ESP_OK) {
        s_cali = NULL;
        ESP_LOGW(TAG, "ADC 校准不可用，按线性近似换算电压");
    }
    ESP_LOGI(TAG, "NTC 测温就绪（ADC1_CH0 / IO1，10k B3950 探头）");
}

bool ntc_get_temp(float *temp_c)
{
    if (s_adc == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int sum = 0;
    int good = 0;
    for (int i = 0; i < NTC_SAMPLES; i++) {
        int raw;
        if (adc_oneshot_read(s_adc, NTC_ADC_CHANNEL, &raw) == ESP_OK) {
            sum += raw;
            good++;
        }
    }
    int raw = good ? sum / good : 0;
    int mv = 0;
    if (s_cali != NULL) {
        adc_cali_raw_to_voltage(s_cali, raw, &mv);
    } else {
        mv = raw * 3100 / 4095;
    }
    s_last_raw = raw;
    s_last_mv = mv;
    s_last_good = good;
    xSemaphoreGive(s_lock);

    if (good == 0 || raw >= 4090 || mv >= NTC_OPEN_MV || mv <= NTC_SHORT_MV) {
        return false;
    }
    float r = NTC_SERIES_OHM * (float)mv / (float)(NTC_VCC_MV - mv);
    float t_k = 1.0f / (1.0f / NTC_T25_K + logf(r / NTC_R25_OHM) / NTC_BETA);
    *temp_c = t_k - 273.15f;
    return true;
}

void ntc_get_diag(ntc_diag_t *out)
{
    out->init_err = s_init_err;
    out->raw = s_last_raw;
    out->mv = s_last_mv;
    out->good = s_last_good;
}
