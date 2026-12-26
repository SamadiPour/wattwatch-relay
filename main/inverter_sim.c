// A made-up inverter (CONFIG_RELAY_SIMULATE): plausible values, and a power cut every other ten minutes.
#include <string.h>

#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "relay.h"

static uint16_t word(uint16_t a) {
    bool grid = uptime_ms() / 600000 % 2 == 0;
    switch (a) {
    case 0x0042: return grid ? 3 : 5;
    case 0x0050: return grid ? 2290 + esp_random() % 20 : 0;
    case 0x0053: return grid ? -(500 + (int)(esp_random() % 50)) : 0;
    case 0x0058: return 2300;
    case 0x005B: return 480 + esp_random() % 40;
    case 0x0080: return grid ? 540 : 528;
    case 0x0084: case 0x0196: case 0x0197: return 97;
    case 0x0154: return grid ? 4350 : 4550;
    case 0x0331: return 460;
    default: return 0;
    }
}

void inverter_start(void) {}
bool inverter_wait_link(uint32_t ms) { (void)ms; return true; }
void inverter_drop_link(const char *why) { (void)why; }
read_result_t inverter_read(uint16_t start, uint16_t count, uint8_t *out) {
    vTaskDelay(pdMS_TO_TICKS(100));
    for (uint16_t i = 0; i < count; i++) {
        uint16_t w = word(start + i);
        out[2 * i] = w >> 8;
        out[2 * i + 1] = w & 0xFF;
    }
    return READ_OK;
}
inverter_status_t inverter_status(void) { return (inverter_status_t){true, -50, "SIMULATED", 1}; }
