// Delivers the queue to wattwatch and takes in what its answer says: how far it has stored, the time, the read plan,
// a newer firmware. One post per reading while all is well; the backlog in batches after an outage.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "relay.h"

static const char *TAG = "uplink";
enum { BODY_MAX = 16 * 1024, ANSWER_MAX = 2048, STATUS_EVERY_MS = 60000 };

atomic_uint reads_missed, last_cycle_ms;
atomic_bool uplink_ok;

static TaskHandle_t task;
static SemaphoreHandle_t plan_lock;
static plan_t plan;
static char body[BODY_MAX], answer[ANSWER_MAX];
static size_t answer_len;
static esp_http_client_handle_t client;

int64_t uptime_ms(void) { return esp_timer_get_time() / 1000; }
int64_t clock_ms(void) {
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec * 1000ll + t.tv_usec / 1000;
}
bool clock_set(void) { return clock_ms() > 1700000000000ll; }  // kept by the RTC across restarts, not power cuts

bool current_plan(plan_t *out) {
    xSemaphoreTake(plan_lock, portMAX_DELAY);
    *out = plan;
    xSemaphoreGive(plan_lock);
    return out->reads > 0;
}

void uplink_wake(void) { if (task) xTaskNotifyGive(task); }

static const char *reset_reason(void) {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    default: return "other";
    }
}

static esp_err_t on_http(esp_http_client_event_t *e) {
    if (e->event_id == HTTP_EVENT_ON_DATA && answer_len + e->data_len < sizeof answer) {
        memcpy(answer + answer_len, e->data, e->data_len);
        answer_len += e->data_len;
    }
    return ESP_OK;
}

static size_t compose(unsigned *n) {
    enum { STATUS_MAX = 512 };
    inverter_status_t inv = inverter_status();
    plan_t p;
    current_plan(&p);
    size_t len = snprintf(body, sizeof body, "{\"v\":1,\"plan\":\"%s\",\"readings\":[", p.id);
    *n = 0;
    if (clock_set()) len += queue_json(body + len, sizeof body - len - STATUS_MAX, n);  // before that, just say hello
    len += snprintf(body + len, sizeof body - len,
        "],\"relay\":{\"id\":\"%s\",\"fw\":\"%s\",\"uptime\":%lld,\"reset\":\"%s\",\"heap\":%lu,\"wifi_rssi\":%d,"
        "\"ble\":%s,\"ble_rssi\":%d,\"ble_name\":\"%s\",\"ble_links\":%lu,\"queued\":%lu,\"lost\":%lu,\"missed\":%u,"
        "\"cycle_ms\":%u}}",
        relay_id, firmware_version(), (long long)(uptime_ms() / 1000), reset_reason(),
        (unsigned long)esp_get_minimum_free_heap_size(), net_rssi(), inv.linked ? "true" : "false", inv.rssi,
        inv.name, (unsigned long)inv.links, (unsigned long)store_pending() - *n, (unsigned long)queue_lost(),
        atomic_load(&reads_missed), atomic_load(&last_cycle_ms));
    return len;
}

static bool post(size_t len) {
    if (!client) {
        const esp_http_client_config_t cfg = {
            .url = settings.url, .method = HTTP_METHOD_POST, .timeout_ms = 10000, .event_handler = on_http,
            .keep_alive_enable = true, .buffer_size = 1024, .buffer_size_tx = 512,
        };
        char bearer[sizeof settings.token + 8];
        client = esp_http_client_init(&cfg);
        if (!client) return false;
        snprintf(bearer, sizeof bearer, "Bearer %s", settings.token);
        esp_http_client_set_header(client, "Authorization", bearer);
        esp_http_client_set_header(client, "Content-Type", "application/json");
    }
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {  // the second one for a connection the server had closed
        answer_len = 0;
        esp_http_client_set_post_field(client, body, len);
        err = esp_http_client_perform(client);
        if (err == ESP_OK) break;
        esp_http_client_close(client);
    }
    answer[answer_len] = 0;
    int code = err == ESP_OK ? esp_http_client_get_status_code(client) : 0;
    if (code == 200) return true;
    static int last_code = -1;
    if (code != last_code) ESP_LOGW(TAG, "post failed: %s %d %.80s", esp_err_to_name(err), code, code ? answer : "");
    last_code = code;
    return false;
}

static void take_in(const answer_t *a) {
    if (a->time > 0) {
        double off = a->time * 1000 - clock_ms();
        if (fabs(off) > 2000) {
            struct timeval t = {.tv_sec = (time_t)a->time, .tv_usec = (suseconds_t)(fmod(a->time, 1) * 1e6)};
            settimeofday(&t, NULL);
            ESP_LOGI(TAG, "clock set (was %.0f s off)", off / 1000);
        }
    }
    static bool told;
    if (a->plan_refused && !told) ESP_LOGE(TAG, "refused wattwatch's read plan: too many or too frequent reads");
    told = a->plan_refused;
    if (a->has_plan) {
        ESP_LOGI(TAG, "plan %s: %lu reads, every %lu s", a->plan.id, (unsigned long)a->plan.reads,
                 (unsigned long)a->plan.interval_ms / 1000);
        xSemaphoreTake(plan_lock, portMAX_DELAY);
        plan = a->plan;
        xSemaphoreGive(plan_lock);
        plan_save(&a->plan);
    }
}

static void run(void *arg) {
    (void)arg;
    static answer_t a;
    int64_t last_try = -STATUS_EVERY_MS;
    unsigned failures = 0;
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        update_check_deadline();
        if (!net_wait(5000)) {
            atomic_store(&uplink_ok, false);
            continue;
        }
        int64_t since = uptime_ms() - last_try;
        bool due = failures ? since >= (failures < 4 ? 2000 : 10000)
                            : store_pending() || !clock_set() || since >= STATUS_EVERY_MS;
        if (!due) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(failures ? 500 : 5000));
            continue;
        }
        unsigned n;
        size_t len = compose(&n);
        last_try = uptime_ms();
        bool ok = post(len) && answer_parse(answer, &a);
        atomic_store(&uplink_ok, ok);
        if (!ok) {
            failures++;
            continue;
        }
        if (failures) ESP_LOGI(TAG, "wattwatch is back; %lu readings to deliver", (unsigned long)store_pending());
        failures = 0;
        take_in(&a);
        if (n) queue_confirm(a.seq);
        update_confirm_running();
        if (a.firmware[0] && !store_pending()) update_to(a.firmware);
    }
}

void uplink_start(void) {
    plan_lock = xSemaphoreCreateMutex();
    if (!plan_load(&plan)) memset(&plan, 0, sizeof plan);
    xTaskCreatePinnedToCore(run, "uplink", 6144, NULL, 4, &task, 0);
}
