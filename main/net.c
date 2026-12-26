#include <string.h>

#include "esp_coexist.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "relay.h"

static const char *TAG = "net";
static EventGroupHandle_t events;
static esp_timer_handle_t retry;
static unsigned failures;
enum { ONLINE = 1 };

static void reconnect(void *arg) { (void)arg; esp_wifi_connect(); }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(events, ONLINE);
        if (failures++ % 20 == 0) ESP_LOGW(TAG, "Wi-Fi down (reason %d)", d->reason);
        esp_timer_stop(retry);
        esp_timer_start_once(retry, (failures < 5 ? 1 : 10) * 1000000ll);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        failures = 0;
        ESP_LOGI(TAG, "online as " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(events, ONLINE);
        uplink_wake();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        xEventGroupClearBits(events, ONLINE);
    }
}

void net_start(void) {
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    esp_log_level_set("esp_netif_handlers", ESP_LOG_WARN);
    events = xEventGroupCreate();
    const esp_timer_create_args_t t = {.callback = reconnect, .name = "wifi-retry"};
    ESP_ERROR_CHECK(esp_timer_create(&t, &retry));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    wifi_config_t cfg = {.sta = {
        .scan_method = WIFI_ALL_CHANNEL_SCAN,       // the strongest access point, not the first one found
        .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
        .threshold.authmode = settings.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN,
        .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
        .pmf_cfg.capable = true,
    }};
    memcpy(cfg.sta.ssid, settings.ssid, strnlen(settings.ssid, sizeof cfg.sta.ssid));
    memcpy(cfg.sta.password, settings.password, strnlen(settings.password, sizeof cfg.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));  // Bluetooth needs the radio in between
    ESP_ERROR_CHECK(esp_coex_preference_set(ESP_COEX_PREFER_BALANCE));
    ESP_ERROR_CHECK(esp_wifi_start());
}

bool net_wait(uint32_t ms) {
    return xEventGroupWaitBits(events, ONLINE, pdFALSE, pdTRUE, pdMS_TO_TICKS(ms)) & ONLINE;
}

int net_rssi(void) {
    int rssi = 0;
    return esp_wifi_sta_get_rssi(&rssi) == ESP_OK ? rssi : 0;
}
