#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "history.h"
#include "power_mon.h"
#include "fan.h"
#include "ntc.h"
#include "viewers.h"

static const char *TAG = "history";

#define HIST_FAST_INTERVAL_MS  5000
#define HIST_SLOW_INTERVAL_MS  60000
#define HIST_FAST_CAP          720     // 5 秒 × 720 = 1 小时
#define HIST_SLOW_CAP          1440    // 60 秒 × 1440 = 24 小时
#define HIST_FAST_MAX_SPAN_S   3600    // span ≤ 3600 用快速缓冲
#define HIST_MAX_SPAN_S        86400
#define HIST_ACTIVE_WINDOW_MS  8000    // 最近 8 秒内有 /history 请求算“有人在看网页”

#define HIST_BAD_I32           INT32_MIN
#define HIST_BAD_I16           INT16_MIN

typedef struct {
    uint32_t t;      // 开机以来的秒数
    int32_t pwr_mw;
    int16_t rpm;
    int16_t ntc_dc;  // 0.1 ℃
} hist_sample_t;

typedef struct {
    hist_sample_t *buf;
    size_t cap;
    size_t head;     // 下一个写入位置
    size_t count;    // 当前有效点数
} hist_ring_t;

static hist_sample_t s_fast_buf[HIST_FAST_CAP];
static hist_sample_t s_slow_buf[HIST_SLOW_CAP];
static hist_ring_t s_fast = { .buf = s_fast_buf, .cap = HIST_FAST_CAP };
static hist_ring_t s_slow = { .buf = s_slow_buf, .cap = HIST_SLOW_CAP };
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static volatile TickType_t s_last_req_tick;
static volatile bool s_ever_req;

static void ring_push(hist_ring_t *r, const hist_sample_t *s)
{
    r->buf[r->head] = *s;
    r->head = (r->head + 1) % r->cap;
    if (r->count < r->cap) {
        r->count++;
    }
}

static void take_sample(uint32_t t, hist_sample_t *s)
{
    power_mon_values_t pm;
    power_mon_get(&pm);
    float tc = 0.0f;
    bool ntc_ok = ntc_get_temp(&tc);
    int ntc_dc = (int)lroundf(tc * 10.0f);
    if (ntc_dc < -3000 || ntc_dc > 3000) {
        ntc_ok = false;
    }
    int rpm = fan_get_rpm();
    if (rpm < 0) {
        rpm = 0;
    }
    if (rpm > 32767) {
        rpm = 32767;
    }
    s->t = t;
    s->pwr_mw = pm.ok ? pm.pwr_mw : HIST_BAD_I32;
    s->rpm = (int16_t)rpm;
    s->ntc_dc = ntc_ok ? (int16_t)ntc_dc : HIST_BAD_I16;
}

static void history_task(void *arg)
{
    bool first = true;
    int64_t last_ms = 0;
    int64_t last_slow_ms = -HIST_SLOW_INTERVAL_MS;
    while (1) {
        bool active = s_ever_req &&
                      (xTaskGetTickCount() - s_last_req_tick) <= pdMS_TO_TICKS(HIST_ACTIVE_WINDOW_MS);
        int64_t now_ms = esp_timer_get_time() / 1000;
        int64_t due = first ? 0 : last_ms + (active ? HIST_FAST_INTERVAL_MS : HIST_SLOW_INTERVAL_MS);
        if (now_ms >= due) {
            hist_sample_t s;
            take_sample((uint32_t)(now_ms / 1000), &s);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            ring_push(&s_fast, &s);
            if (now_ms - last_slow_ms >= HIST_SLOW_INTERVAL_MS - 500) {
                ring_push(&s_slow, &s);
                last_slow_ms = now_ms;
            }
            xSemaphoreGive(s_lock);
            if (first) {
                first = false;
                ESP_LOGI(TAG, "历史记录已启动：平时每 %d 秒一条（存 %d 小时），网页打开时每 %d 秒一条（另存 %d 小时）",
                         HIST_SLOW_INTERVAL_MS / 1000, HIST_SLOW_CAP * HIST_SLOW_INTERVAL_MS / 3600000,
                         HIST_FAST_INTERVAL_MS / 1000, HIST_FAST_CAP * HIST_FAST_INTERVAL_MS / 3600000);
            }
            last_ms = now_ms;
            continue;
        }
        uint32_t wait_ms = (uint32_t)(due - now_ms);
        TickType_t wait_ticks = pdMS_TO_TICKS(wait_ms);
        if (wait_ticks < 1) {
            wait_ticks = 1;
        }
        // /history 请求会提前唤醒：网页刚打开时从 60 秒节奏立刻切到 5 秒节奏
        ulTaskNotifyTake(pdTRUE, wait_ticks);
    }
}

void history_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    xTaskCreate(history_task, "history", 3072, NULL, 3, &s_task);
}

static esp_err_t history_handler(httpd_req_t *req)
{
    if (!viewers_admit(req, false)) {
        return ESP_OK;
    }
    power_mon_touch();
    s_last_req_tick = xTaskGetTickCount();
    s_ever_req = true;
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }

    unsigned span = 300;
    uint32_t since = 0;
    char query[96];
    char val[16];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (httpd_query_key_value(query, "span", val, sizeof(val)) == ESP_OK) {
            span = (unsigned)strtoul(val, NULL, 10);
        }
        if (httpd_query_key_value(query, "since", val, sizeof(val)) == ESP_OK) {
            since = (uint32_t)strtoul(val, NULL, 10);
        }
    }
    if (span == 0) {
        span = 300;
    }
    if (span > HIST_MAX_SPAN_S) {
        span = HIST_MAX_SPAN_S;
    }
    bool fast = span <= HIST_FAST_MAX_SPAN_S;

    uint32_t uptime = (uint32_t)(esp_timer_get_time() / 1000000);
    uint32_t cutoff = uptime > span ? uptime - span : 0;

    hist_ring_t *r = fast ? &s_fast : &s_slow;
    hist_sample_t *snap = NULL;
    size_t n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t oldest = (r->head + r->cap - r->count) % r->cap;
    size_t first = 0;
    while (first < r->count) {
        const hist_sample_t *s = &r->buf[(oldest + first) % r->cap];
        if (s->t >= cutoff && (since == 0 || s->t > since)) {
            break;
        }
        first++;
    }
    n = r->count - first;
    if (n > 0) {
        snap = malloc(n * sizeof(hist_sample_t));
        if (snap == NULL) {
            n = 0;
        } else {
            for (size_t i = 0; i < n; i++) {
                snap[i] = r->buf[(oldest + first + i) % r->cap];
            }
        }
    }
    xSemaphoreGive(s_lock);
    uptime = (uint32_t)(esp_timer_get_time() / 1000000);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    int dt_s = (int)((fast ? HIST_FAST_INTERVAL_MS : HIST_SLOW_INTERVAL_MS) / 1000);
    char hdr[128];
    int hdr_len = snprintf(hdr, sizeof(hdr),
                           "{\"dt\":%d,\"span\":%u,\"uptime\":%" PRIu32 ",\"pts\":[",
                           dt_s, span, uptime);
    esp_err_t err = httpd_resp_send_chunk(req, hdr, hdr_len);

    char chunk[1024];
    size_t len = 0;
    for (size_t i = 0; err == ESP_OK && i < n; i++) {
        const hist_sample_t *s = &snap[i];
        char pwr[16];
        char ntc[16];
        if (s->pwr_mw == HIST_BAD_I32) {
            snprintf(pwr, sizeof(pwr), "null");
        } else {
            snprintf(pwr, sizeof(pwr), "%ld", (long)s->pwr_mw);
        }
        if (s->ntc_dc == HIST_BAD_I16) {
            snprintf(ntc, sizeof(ntc), "null");
        } else {
            snprintf(ntc, sizeof(ntc), "%d", (int)s->ntc_dc);
        }
        char pt[64];
        int pl = snprintf(pt, sizeof(pt), "%s[%" PRIu32 ",%s,%d,%s]", i > 0 ? "," : "",
                          s->t, pwr, (int)s->rpm, ntc);
        if (pl <= 0) {
            continue;
        }
        if (len + (size_t)pl > sizeof(chunk) - 1) {
            err = httpd_resp_send_chunk(req, chunk, len);
            len = 0;
        }
        if (err == ESP_OK) {
            memcpy(chunk + len, pt, pl);
            len += pl;
        }
    }
    if (err == ESP_OK && len > 0) {
        err = httpd_resp_send_chunk(req, chunk, len);
    }
    free(snap);
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, "]}", 2);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

void history_http_register(httpd_handle_t server)
{
    static const httpd_uri_t history_uri = {
        .uri = "/history",
        .method = HTTP_GET,
        .handler = history_handler,
        .user_ctx = NULL,
    };
    esp_err_t err = httpd_register_uri_handler(server, &history_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册 /history 失败：%s", esp_err_to_name(err));
    }
}
