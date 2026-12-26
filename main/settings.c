#include <stdio.h>
#include <string.h>

#include "esp_mac.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "relay.h"

settings_t settings;
uint32_t boot_number;
char relay_id[24];

static void get(nvs_handle_t h, const char *key, char *out, size_t max) {
    if (nvs_get_str(h, key, out, &max) != ESP_OK) out[0] = 0;
}

bool settings_load(void) {
    if (nvs_flash_init() != ESP_OK) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    nvs_handle_t h;
    if (nvs_open("relay", NVS_READONLY, &h) != ESP_OK) return false;
    get(h, "ssid", settings.ssid, sizeof settings.ssid);
    get(h, "password", settings.password, sizeof settings.password);
    get(h, "url", settings.url, sizeof settings.url);
    get(h, "token", settings.token, sizeof settings.token);
    get(h, "inverter", settings.inverter, sizeof settings.inverter);
    nvs_close(h);
    return settings.ssid[0] && settings.url[0] && settings.token[0];
}

void settings_start_boot(uint32_t last_seen) {
    nvs_handle_t h;
    uint32_t boot = 0, tag = 0;
    ESP_ERROR_CHECK(nvs_open("state", NVS_READWRITE, &h));
    nvs_get_u32(h, "boot", &boot);
    if (nvs_get_u32(h, "tag", &tag) != ESP_OK) nvs_set_u32(h, "tag", tag = esp_random() & 0xFFFF);
    boot_number = (boot > last_seen ? boot : last_seen) + 1;
    nvs_set_u32(h, "boot", boot_number);
    nvs_commit(h);
    nvs_close(h);
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(relay_id, sizeof relay_id, "%02x%02x%02x%02x%02x%02x-%04x", m[0], m[1], m[2], m[3], m[4], m[5],
             (unsigned)tag);
}

bool plan_load(plan_t *plan) {
    nvs_handle_t h;
    size_t len = sizeof *plan;
    if (nvs_open("state", NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_blob(h, "plan", plan, &len) == ESP_OK && len == sizeof *plan && plan_valid(plan);
    nvs_close(h);
    return ok;
}

void plan_save(const plan_t *plan) {
    nvs_handle_t h;
    if (nvs_open("state", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "plan", plan, sizeof *plan);
    nvs_commit(h);
    nvs_close(h);
}
