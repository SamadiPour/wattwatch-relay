// Lets wattwatch ask for a reading: a request it keeps open and answers when someone wants one now, or after a while
// without. The board opens the connection, as for everything else, so it takes no commands from the network.
#include <stdio.h>
#include <string.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "relay.h"

static const char *TAG = "ask";
enum {
    HELD_MS = 70000,        // wattwatch answers after 50 s at the latest
    PAUSE_MS = 1000,        // between two requests
    RETRY_MS = 10000,       // wattwatch does not answer
    OLD_SERVER_MS = 60000,  // a wattwatch without this
};

static char answer[128];
static size_t answer_len;

static esp_err_t on_http(esp_http_client_event_t *e) {
    if (e->event_id == HTTP_EVENT_ON_DATA && answer_len + e->data_len < sizeof answer) {
        memcpy(answer + answer_len, e->data, e->data_len);
        answer_len += e->data_len;
    }
    return ESP_OK;
}

static void run(void *arg) {
    (void)arg;
    char url[sizeof settings.url + 8], bearer[sizeof settings.token + 8];
    snprintf(url, sizeof url, "%s/wait", settings.url);
    snprintf(bearer, sizeof bearer, "Bearer %s", settings.token);
    const esp_http_client_config_t cfg = {.url = url, .timeout_ms = HELD_MS, .event_handler = on_http};
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    if (!http) {
        vTaskDelete(NULL);
        return;
    }
    esp_http_client_set_header(http, "Authorization", bearer);
    for (;;) {
        if (!net_wait(5000)) continue;
        answer_len = 0;
        int code = esp_http_client_perform(http) == ESP_OK ? esp_http_client_get_status_code(http) : 0;
        esp_http_client_close(http);
        answer[answer_len] = 0;
        uint16_t every = code == 200 ? asked_parse(answer) : 0;
        if (every) {
            ESP_LOGI(TAG, "wattwatch wants a reading (%u)", every);
            reader_ask(every);
        }
        vTaskDelay(pdMS_TO_TICKS(code == 200 ? PAUSE_MS : code == 404 ? OLD_SERVER_MS : RETRY_MS));
    }
}

void ask_start(void) { xTaskCreatePinnedToCore(run, "ask", 5120, NULL, 3, NULL, 0); }
