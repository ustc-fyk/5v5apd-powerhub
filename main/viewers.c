#include <stdint.h>
#include <string.h>
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "viewers.h"

#define VIEWERS_MAX          2
#define VIEWERS_IDLE_MS      8000   // 页面每 0.5 s 轮询一次，超过 8 s 没请求视为已关页/切后台，释放槽
#define VIEWERS_EVICTED_MAX  8

typedef struct {
    uint32_t id;       // 来源标识（IPv4 地址 / IPv6 哈希），0 = 空槽
    int64_t since_ms;  // 本页打开时刻：槽满时先挤最早的
    int64_t seen_ms;   // 最近请求时刻：超时释放槽
} viewer_slot_t;

static viewer_slot_t s_slots[VIEWERS_MAX];
static uint32_t s_evicted[VIEWERS_EVICTED_MAX];   // 被挤掉的来源，重新打开页面前一直拒绝
static size_t s_evicted_next;

// 所有 handler 都在同一个 httpd 任务里串行执行，不需要加锁

static uint32_t hash_bytes(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ b[i]) * 16777619u;
    }
    return h ? h : 1;
}

static uint32_t client_id(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    if (fd < 0) {
        return 0;
    }
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &len) != 0) {
        return 0;
    }
    if (ss.ss_family == AF_INET) {
        uint32_t ip = ((struct sockaddr_in *)&ss)->sin_addr.s_addr;
        return ip ? ip : 1;
    }
    if (ss.ss_family == AF_INET6) {
        return hash_bytes(&((struct sockaddr_in6 *)&ss)->sin6_addr, 16);
    }
    return 0;
}

static bool is_browser_page_load(httpd_req_t *req)
{
    char acc[128];
    if (httpd_req_get_hdr_value_str(req, "Accept", acc, sizeof(acc)) != ESP_OK) {
        return false;
    }
    return strstr(acc, "text/html") != NULL;
}

static bool evicted_find(uint32_t id, bool remove)
{
    for (size_t i = 0; i < VIEWERS_EVICTED_MAX; i++) {
        if (s_evicted[i] == id) {
            if (remove) {
                s_evicted[i] = 0;
            }
            return true;
        }
    }
    return false;
}

static void evicted_add(uint32_t id)
{
    if (evicted_find(id, false)) {
        return;
    }
    s_evicted[s_evicted_next] = id;
    s_evicted_next = (s_evicted_next + 1) % VIEWERS_EVICTED_MAX;
}

static void send_evicted(httpd_req_t *req)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, "{\"err\":\"evicted\",\"max\":2}");
}

bool viewers_admit(httpd_req_t *req, bool page_load)
{
    if (page_load) {
        if (!is_browser_page_load(req)) {
            return true;
        }
    } else if (httpd_req_get_hdr_value_len(req, "X-Viewer") <= 0) {
        return true;
    }
    uint32_t id = client_id(req);
    if (id == 0) {
        return true;
    }
    int64_t now = esp_timer_get_time() / 1000;

    for (int i = 0; i < VIEWERS_MAX; i++) {
        if (s_slots[i].id && now - s_slots[i].seen_ms > VIEWERS_IDLE_MS) {
            s_slots[i].id = 0;
        }
    }

    for (int i = 0; i < VIEWERS_MAX; i++) {
        if (s_slots[i].id == id) {
            s_slots[i].seen_ms = now;
            if (page_load) {
                s_slots[i].since_ms = now;
            }
            return true;
        }
    }

    bool was_evicted = evicted_find(id, page_load);
    if (was_evicted && !page_load) {
        send_evicted(req);
        return false;
    }

    int slot = -1;
    for (int i = 0; i < VIEWERS_MAX; i++) {
        if (s_slots[i].id == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < VIEWERS_MAX; i++) {
            if (s_slots[i].since_ms < s_slots[slot].since_ms) {
                slot = i;
            }
        }
        evicted_add(s_slots[slot].id);
    }
    s_slots[slot].id = id;
    s_slots[slot].since_ms = now;
    s_slots[slot].seen_ms = now;
    return true;
}
