#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "relay.h"

static const char *TAG = "queue";
static const esp_partition_t *part;
static SemaphoreHandle_t lock;
static uint32_t count;    // readings added in this boot
static uint32_t undated;  // readings dropped because nobody can say when they were taken

static bool part_read(uint32_t at, void *out, size_t len) { return esp_partition_read(part, at, out, len) == ESP_OK; }
static bool part_write(uint32_t at, const void *p, size_t len) { return esp_partition_write(part, at, p, len) == ESP_OK; }
static bool part_erase(uint32_t s) {
    return esp_partition_erase_range(part, s * STORE_SECTOR, STORE_SECTOR) == ESP_OK;
}

bool queue_init(void) {
    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "queue");
    lock = xSemaphoreCreateMutex();
    if (!part) return false;
    const store_flash_t flash = {part->size / STORE_SECTOR, part_read, part_write, part_erase};
    int64_t t = uptime_ms();
    bool ok = store_init(&flash);
    ESP_LOGI(TAG, "%u readings waiting (checked %u sectors in %d ms)", (unsigned)store_pending(),
             (unsigned)flash.sectors, (int)(uptime_ms() - t));
    return ok;
}

bool queue_add(const uint8_t *payload, size_t len, int64_t taken) {
    xSemaphoreTake(lock, portMAX_DELAY);
    store_meta_t m = {
        .seq = (uint64_t)boot_number << 24 | ++count,
        .time_ms = clock_set() ? clock_ms() - (uptime_ms() - taken) : 0,
        .uptime_ms = taken,
        .boot = boot_number,
    };
    bool ok = store_append(&m, payload, len);
    xSemaphoreGive(lock);
    if (!ok) ESP_LOGE(TAG, "could not write a reading to flash");
    return ok;
}

// The age of a reading: by the uptime within one boot, by the clock across boots; -1 if neither tells.
static int64_t age_of(const store_meta_t *m) {
    int64_t age = -1;
    if (m->boot == boot_number) age = uptime_ms() - m->uptime_ms;
    else if (m->time_ms && clock_set()) age = clock_ms() - m->time_ms;
    if (age < 0 && m->time_ms) age = 0;
    return age > 89ll * 86400 * 1000 ? -1 : age;
}

size_t queue_json(char *out, size_t max, unsigned *n) {
    static uint8_t payload[STORE_MAX_PAYLOAD];
    size_t used = 0, len;
    store_meta_t m;
    *n = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    store_cursor_t c = store_begin();
    while (*n < 32 && (len = store_next(&c, &m, payload, sizeof payload))) {
        int64_t age = age_of(&m);
        if (age < 0) {  // from an earlier start whose clock was never set: nobody can say when it was
            ESP_LOGW(TAG, "dropping a reading without a time");
            if (*n) break;  // deliver what comes before it first
            store_confirm(m.seq);
            undated++;
            continue;
        }
        if (max - used < 2) break;
        if (*n) out[used] = ',';
        size_t j = reading_json(out + used + (*n > 0), max - used - 1, m.seq, age, payload, len);
        if (!j) break;
        used += j + (*n > 0);
        ++*n;
    }
    xSemaphoreGive(lock);
    out[used] = 0;
    return used;
}

void queue_confirm(uint64_t seq) {
    xSemaphoreTake(lock, portMAX_DELAY);
    store_confirm(seq);
    xSemaphoreGive(lock);
}

uint32_t queue_lost(void) { return store_lost() + undated; }
