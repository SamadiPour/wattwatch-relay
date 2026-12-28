// wattwatch-relay: reads a WattSeek inverter over Bluetooth and hands the raw registers to wattwatch over Wi-Fi.
// This file: start-up, and the task that takes the readings.
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "relay.h"

static const char *TAG = "relay";
enum {
    GIVE_UP_MS = 30 * 60 * 1000,  // nothing from the inverter for this long: restart the radio stacks
    MAX_WAIT = 20,                // readings until a block that failed is tried again, at most
};

static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v & 0xFF; }

static TaskHandle_t reader_task;
static atomic_uint asked;  // a reading is wanted now, with the blocks read at least every n-th time; 0: none

void reader_ask(uint16_t every) {
    unsigned before = atomic_load(&asked);
    while (before < every && !atomic_compare_exchange_weak(&asked, &before, every)) {}
    if (reader_task) xTaskNotifyGive(reader_task);
}

// Takes one reading: every read of the plan that is due (on the grid) or asked for, into one record. False if the
// inverter gave nothing. `reads`: how many it was asked.
static bool take_reading(const plan_t *plan, uint16_t wait[], uint8_t failed[], bool grid, unsigned wanted, uint32_t *reads) {
    static uint8_t payload[STORE_MAX_PAYLOAD];
    size_t len = 0;
    unsigned silent = 0, blocks = 0;
    int64_t started = uptime_ms(), taken = started;
    for (uint32_t i = 0; i < plan->reads; i++) {
        const plan_read_t *r = &plan->read[i];
        bool due = grid && wait[i] <= 1;
        if (grid && !due) wait[i]--;
        // One that failed is not pressed because someone asks: it keeps to its wait.
        if (!due && !(r->every <= wanted && (!failed[i] || wait[i] <= 1))) continue;
        if (len + 4 + 2 * r->count > sizeof payload) break;
        esp_task_wdt_reset();
        ++*reads;
        read_result_t result = inverter_read(r->start, r->count, payload + len + 4);
        if (result == READ_NO_LINK) break;
        if (result == READ_OK) {
            if (!blocks++) taken = uptime_ms();
            put16(payload + len, r->start);
            put16(payload + len + 2, r->count);
            len += 4 + 2 * r->count;
            wait[i] = r->every;
            failed[i] = 0;
            silent = 0;
            continue;
        }
        // Not answered: again with the next reading, then less and less often. Refused: only much later, so an inverter
        // that does not know a block, or is in trouble, is not pressed.
        atomic_fetch_add(&reads_missed, 1);
        if (result == READ_REFUSED) failed[i] = MAX_WAIT;
        if (failed[i] < MAX_WAIT) failed[i]++;
        wait[i] = failed[i];
        ESP_LOGW(TAG, "0x%04X+%u: %s", r->start, r->count, result == READ_REFUSED ? "refused" : result == READ_GARBLED ? "garbled answer" : "no answer");
        if (result == READ_TIMEOUT && ++silent == 3) {
            inverter_drop_link("three reads without an answer");
            break;
        }
    }
    atomic_store(&last_cycle_ms, (unsigned)(uptime_ms() - started));
    if (!blocks) return false;
    queue_add(payload, len, taken);
    uplink_wake();
    ESP_LOGI(TAG, "reading: %u blocks, %u bytes in %u ms; %lu waiting", blocks, (unsigned)len,
             atomic_load(&last_cycle_ms), (unsigned long)store_pending());
    return true;
}

static void reader(void *arg) {
    (void)arg;
    static plan_t plan;
    uint16_t wait[PLAN_MAX_READS] = {0};
    uint8_t failed[PLAN_MAX_READS] = {0};
    char current[sizeof plan.id] = "";
    schedule_t schedule = {0};
    int64_t last_good = uptime_ms();
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        if (uptime_ms() - last_good > GIVE_UP_MS) {
            ESP_LOGE(TAG, "nothing from the inverter for 30 minutes: restarting");
            esp_restart();
        }
        if (!current_plan(&plan)) {  // a new board: wattwatch says what to read
            last_good = uptime_ms();
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (strcmp(current, plan.id)) {
            strcpy(current, plan.id);
            memset(wait, 0, sizeof wait);
            memset(failed, 0, sizeof failed);
        }
        if (!inverter_wait_link(5000)) {
            memset(wait, 0, sizeof wait);  // read everything once the link is back
            continue;
        }
        unsigned wanted = atomic_load(&asked);
        uint32_t left = schedule_wait(&schedule, wanted, uptime_ms());
        if (left) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(left < 1000 ? left : 1000));  // reader_ask ends it
            continue;
        }
        int64_t started = uptime_ms();
        uint32_t reads = 0;
        bool grid = schedule_start(&schedule, plan.interval_ms, started);
        if (take_reading(&plan, wait, failed, grid, wanted, &reads)) last_good = uptime_ms();
        schedule_done(&schedule, started, reads);
        // Also what was asked for meanwhile, unless it is more than this reading had.
        unsigned now_wanted = atomic_load(&asked);
        if (now_wanted <= (wanted ? wanted : 1)) atomic_compare_exchange_strong(&asked, &now_wanted, 0);
    }
}

void app_main(void) {
    esp_log_level_set("NimBLE", ESP_LOG_ERROR);  // it complains that bonding keys are not kept; there are none
    ESP_LOGI(TAG, "wattwatch-relay %s", firmware_version());
    if (!settings_load()) {
        ESP_LOGE(TAG, "not set up: run scripts/provision.py");
        return;
    }
    if (!queue_init()) ESP_LOGE(TAG, "the queue partition does not work: readings are lost while wattwatch is away");
    settings_start_boot(store_last_boot());
    ESP_LOGI(TAG, "relay %s, start %lu", relay_id, (unsigned long)boot_number);
    net_start();
    uplink_start();
    inverter_start();
    led_start();
    xTaskCreatePinnedToCore(reader, "reader", 4096, NULL, 5, &reader_task, 1);
    ask_start();
}
