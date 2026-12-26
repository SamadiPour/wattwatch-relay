// Firmware from wattwatch (its relay.firmware file), into the other slot. A new version has ten minutes to reach
// wattwatch; if it cannot, the old one comes back and that version is not tried again.
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "relay.h"

static const char *TAG = "update";
enum { TRIAL_MS = 10 * 60 * 1000 };

const char *firmware_version(void) { return esp_app_get_description()->version; }

static bool on_trial(void) {
    static int known = -1;
    esp_ota_img_states_t state;
    if (known < 0)
        known = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
                state == ESP_OTA_IMG_PENDING_VERIFY;
    return known == 1;
}

static bool confirmed;
void update_confirm_running(void) {
    if (!confirmed && on_trial()) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "version %s works, keeping it", firmware_version());
    }
    confirmed = true;
}

void update_check_deadline(void) {
    if (!confirmed && on_trial() && uptime_ms() > TRIAL_MS) esp_ota_mark_app_invalid_rollback_and_reboot();
}

static bool failed_before(const char *version) {
    const esp_partition_t *p = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    return p && esp_ota_get_partition_description(p, &d) == ESP_OK && !strcmp(d.version, version);
}

static bool fetch(esp_http_client_handle_t http, esp_ota_handle_t ota) {
    static char buf[4096];
    if (esp_http_client_open(http, 0) != ESP_OK) return false;
    int64_t size = esp_http_client_fetch_headers(http), got = 0;
    if (esp_http_client_get_status_code(http) != 200 || size <= 0) return false;
    while (got < size) {
        int n = esp_http_client_read(http, buf, sizeof buf);
        if (n <= 0 || esp_ota_write(ota, buf, n) != ESP_OK) return false;
        got += n;
        esp_task_wdt_reset();
    }
    return true;
}

void update_to(const char *version) {
    static int64_t next_try;
    if (uptime_ms() < next_try || !strcmp(version, firmware_version()) || failed_before(version)) return;
    next_try = uptime_ms() + 3600 * 1000;
    ESP_LOGI(TAG, "%s -> %s", firmware_version(), version);
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t ota;
    if (!slot || esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) return;
    char url[sizeof settings.url + 16], bearer[sizeof settings.token + 8];
    snprintf(url, sizeof url, "%s/firmware", settings.url);
    snprintf(bearer, sizeof bearer, "Bearer %s", settings.token);
    const esp_http_client_config_t cfg = {.url = url, .timeout_ms = 15000};
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    esp_http_client_set_header(http, "Authorization", bearer);
    bool ok = fetch(http, ota);
    esp_http_client_cleanup(http);
    if (!ok) esp_ota_abort(ota);
    else ok = esp_ota_end(ota) == ESP_OK;  // checks the image's own SHA-256
    esp_app_desc_t d;
    ok = ok && esp_ota_get_partition_description(slot, &d) == ESP_OK &&
         !strcmp(d.project_name, esp_app_get_description()->project_name) && esp_ota_set_boot_partition(slot) == ESP_OK;
    if (!ok) {
        ESP_LOGE(TAG, "update failed; trying again in an hour");
        return;
    }
    ESP_LOGI(TAG, "restarting into %s", version);
    esp_restart();
}
