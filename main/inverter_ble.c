// The Bluetooth link to the inverter's Wi-Fi module: find it, connect, unlock the session, then one read at a time.
// The link stays open between readings: connecting anew every time would cost more than it saves, and a week of a
// permanent link did the module no harm.
#include <string.h>

#include "esp_bt.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "frame.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "relay.h"

static const char *TAG = "inverter";
static const ble_uuid16_t SERVICE = BLE_UUID16_INIT(0x00FF), CHARACTERISTIC = BLE_UUID16_INIT(0xFF01),
                          CCCD = BLE_UUID16_INIT(0x2902);

enum { LINKED = 1 };                 // event bit: notifications are on, reads may start
enum {
    ANSWER_MS = 5000,                // the longest a read may take (usually well under a second)
    LATE_MS = 2500,                  // after a missed answer: replies carry no address, so let a late one pass by
    SETUP_MS = 20000,                // from connecting to LINKED
};

static EventGroupHandle_t events;
static uint8_t own_addr_type;
static uint16_t conn = BLE_HS_CONN_HANDLE_NONE, value_handle, service_end;
static int64_t connected_at;
static bool unlocked;
static inverter_status_t status;
static int8_t seen_rssi;

// The read in progress. Written by the reader task before the request goes out, completed by the NimBLE task.
static struct {
    SemaphoreHandle_t done;
    atomic_bool active;
    uint8_t function;
    uint16_t bytes;
    uint8_t *out;
    read_result_t result;
} request;
static int64_t quiet_until;
static frame_rx_t rx;

static void scan(void);

static void finish(read_result_t result) {
    if (!atomic_exchange(&request.active, false)) return;
    request.result = result;
    xSemaphoreGive(request.done);
}

static void on_frame(const frame_t *f) {
    if (!atomic_load(&request.active) || f->function != request.function) return;  // beacon, or a late answer
    if (f->function == FRAME_FN_SET) {
        finish(READ_OK);
        return;
    }
    uint8_t exception = frame_exception(f);
    if (exception) {
        ESP_LOGW(TAG, "Modbus exception %u", exception);
        finish(READ_REFUSED);
        return;
    }
    if (f->body_len > request.bytes && f->body[0] == request.bytes) {
        memcpy(request.out, f->body + 1, request.bytes);
        finish(READ_OK);
        return;
    }
    ESP_LOGW(TAG, "expected %u bytes, got a body of %u:", request.bytes, (unsigned)f->body_len);
    ESP_LOG_BUFFER_HEX_LEVEL(TAG, f->body, f->body_len < 16 ? f->body_len : 16, ESP_LOG_WARN);
    finish(READ_GARBLED);
}

static void unlink_(const char *why) {
    if (conn != BLE_HS_CONN_HANDLE_NONE) {
        ESP_LOGW(TAG, "closing the link: %s", why);
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}
void inverter_drop_link(const char *why) { unlink_(why); }

// ----- setting up a connection: each step starts the next -----

static int on_subscribed(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg) {
    (void)a; (void)arg;
    if (e->status) {
        unlink_("could not subscribe");
        return 0;
    }
    ESP_LOGI(TAG, "linked to %s (MTU %d)", status.name, ble_att_mtu(c));
    unlocked = false;
    status.linked = true;
    status.links++;
    xEventGroupSetBits(events, LINKED);
    return 0;
}

static int on_descriptor(uint16_t c, const struct ble_gatt_error *e, uint16_t chr, const struct ble_gatt_dsc *d,
                         void *arg) {
    (void)chr; (void)arg;
    static uint16_t cccd;
    if (e->status == 0) {
        if (!ble_uuid_cmp(&d->uuid.u, &CCCD.u) && !cccd) cccd = d->handle;
        return 0;
    }
    const uint8_t on[2] = {1, 0};
    uint16_t handle = cccd;
    cccd = 0;
    if (e->status != BLE_HS_EDONE || !handle || ble_gattc_write_flat(c, handle, on, 2, on_subscribed, NULL))
        unlink_("no notifications");
    return 0;
}

static int on_characteristic(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_chr *chr, void *arg) {
    (void)arg;
    if (e->status == 0) {
        value_handle = chr->val_handle;
        return 0;
    }
    if (e->status != BLE_HS_EDONE || !value_handle ||
        ble_gattc_disc_all_dscs(c, value_handle, service_end, on_descriptor, NULL))
        unlink_("characteristic missing");
    return 0;
}

static int on_service(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_svc *svc, void *arg) {
    (void)arg;
    static uint16_t start;
    if (e->status == 0) {
        start = svc->start_handle;
        service_end = svc->end_handle;
        return 0;
    }
    uint16_t from = start;
    start = 0;
    if (e->status != BLE_HS_EDONE || !from ||
        ble_gattc_disc_chrs_by_uuid(c, from, service_end, &CHARACTERISTIC.u, on_characteristic, NULL))
        unlink_("service missing");
    return 0;
}

static int on_mtu(uint16_t c, const struct ble_gatt_error *e, uint16_t mtu, void *arg) {
    (void)e; (void)mtu; (void)arg;  // without a larger MTU the frames just come in more pieces
    if (ble_gattc_disc_svc_by_uuid(c, &SERVICE.u, on_service, NULL)) unlink_("discovery failed");
    return 0;
}

// ----- finding it -----

// While searching, a line every 30 s about what is in reach: tells a deaf radio from an inverter that is too far
// away or already connected to something else.
static struct {
    int64_t since;
    unsigned reports;
    int8_t strongest;
} heard;

static void hear(const struct ble_gap_disc_desc *d) {
    if (!heard.reports++) heard.strongest = d->rssi;
    if (d->rssi > heard.strongest) heard.strongest = d->rssi;
    if (uptime_ms() - heard.since < 30000) return;
    ESP_LOGI(TAG, "still looking: %u advertisements in 30 s, the strongest at %d dBm, none from it", heard.reports,
             heard.strongest);
    heard.since = uptime_ms();
    heard.reports = 0;
}

static bool is_ours(const struct ble_gap_disc_desc *d, char name[24]) {
    struct ble_hs_adv_fields f;
    name[0] = 0;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data)) return false;
    if (f.name_len) {
        size_t n = f.name_len < 23 ? f.name_len : 23;
        memcpy(name, f.name, n);
        name[n] = 0;
    }
    if (settings.inverter[0]) return !strncmp(name, settings.inverter, strlen(settings.inverter));
    for (int i = 0; i < f.num_uuids16; i++)
        if (!ble_uuid_cmp(&f.uuids16[i].u, &SERVICE.u)) return true;
    return false;
}

static int on_gap(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC: {
        char name[24];
        if (!is_ours(&ev->disc, name)) {
            hear(&ev->disc);
            return 0;
        }
        ESP_LOGI(TAG, "found %s at %d dBm", name[0] ? name : "an inverter", ev->disc.rssi);
        strcpy(status.name, name);
        seen_rssi = ev->disc.rssi;
        const struct ble_gap_conn_params p = {
            .scan_itvl = 0x60, .scan_window = 0x30, .itvl_min = 24, .itvl_max = 40,  // 30-50 ms
            .supervision_timeout = 600,                                              // 6 s
        };
        ble_gap_disc_cancel();
        if (ble_gap_connect(own_addr_type, &ev->disc.addr, 10000, &p, on_gap, NULL)) scan();
        return 0;
    }
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status) {
            ESP_LOGW(TAG, "connecting failed (%d)", ev->connect.status);
            scan();
            return 0;
        }
        conn = ev->connect.conn_handle;
        connected_at = uptime_ms();
        value_handle = 0;
        frame_rx_reset(&rx);
        if (ble_gattc_exchange_mtu(conn, on_mtu, NULL)) unlink_("MTU exchange failed");
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGW(TAG, "link closed (%d)", ev->disconnect.reason);
        conn = BLE_HS_CONN_HANDLE_NONE;
        status.linked = false;
        xEventGroupClearBits(events, LINKED);
        finish(READ_NO_LINK);
        uplink_wake();
        scan();
        return 0;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint8_t piece[512];
        uint16_t len = 0;
        if (ev->notify_rx.attr_handle != value_handle ||
            ble_hs_mbuf_to_flat(ev->notify_rx.om, piece, sizeof piece, &len))
            return 0;
        frame_t f;
        frame_rx_feed(&rx, piece, len);
        while (frame_rx_next(&rx, &f)) on_frame(&f);
        return 0;
    }
    default:
        return 0;
    }
}

static void scan(void) {
    // Active, for the name; half of the time, so Wi-Fi keeps its share of the radio.
    const struct ble_gap_disc_params p = {.itvl = 0xA0, .window = 0x50, .passive = 0, .filter_duplicates = 0};
    heard.since = uptime_ms();
    heard.reports = 0;
    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &p, on_gap, NULL);
    if (rc && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "scan did not start (%d)", rc);
}

static void on_sync(void) {
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &own_addr_type);
    ESP_LOGI(TAG, "looking for %s", settings.inverter[0] ? settings.inverter : "an inverter");
    scan();
}

static void on_reset(int reason) { ESP_LOGE(TAG, "Bluetooth restarted (%d)", reason); }

static void host_task(void *arg) {
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void inverter_start(void) {
    events = xEventGroupCreate();
    request.done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));
    ESP_ERROR_CHECK(nimble_port_init());
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P9);  // the most the chip gives: +9 dBm
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
}

bool inverter_wait_link(uint32_t ms) {
    if (xEventGroupWaitBits(events, LINKED, pdFALSE, pdTRUE, pdMS_TO_TICKS(ms)) & LINKED) return true;
    if (conn != BLE_HS_CONN_HANDLE_NONE && uptime_ms() - connected_at > SETUP_MS) unlink_("setup takes too long");
    return false;
}

// ----- requests -----

static int on_written(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg) {
    (void)c; (void)a; (void)arg;
    if (e->status) finish(READ_TIMEOUT);
    return 0;
}

static read_result_t ask(const uint8_t *frame, size_t len, uint8_t function, uint32_t ms) {
    int64_t wait = quiet_until - uptime_ms();
    if (wait > 0) vTaskDelay(pdMS_TO_TICKS(wait));
    if (!status.linked) return READ_NO_LINK;
    xSemaphoreTake(request.done, 0);
    request.function = function;
    atomic_store(&request.active, true);
    int rc;
    if (len + 3 <= ble_att_mtu(conn)) {
        rc = ble_gattc_write_flat(conn, value_handle, frame, len, on_written, NULL);
    } else {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(frame, len);
        rc = om ? ble_gattc_write_long(conn, value_handle, 0, om, on_written, NULL) : BLE_HS_ENOMEM;
    }
    if (rc) finish(READ_TIMEOUT);
    if (!xSemaphoreTake(request.done, pdMS_TO_TICKS(ms))) {
        finish(READ_TIMEOUT);
        xSemaphoreTake(request.done, 0);
    }
    return request.result;
}

read_result_t inverter_read(uint16_t start, uint16_t count, uint8_t *out) {
    uint8_t frame[FRAME_REQUEST_MAX];
    if (!unlocked) {
        // The module ignores reads until the app's fixed session key was sent; it does not always confirm it.
        if (ask(frame, frame_unlock(frame), FRAME_FN_SET, 1500) == READ_NO_LINK) return READ_NO_LINK;
        unlocked = true;
    }
    request.bytes = count * 2;
    request.out = out;
    read_result_t r = ask(frame, frame_read_request(frame, start, count), FRAME_FN_READ, ANSWER_MS);
    if (r == READ_TIMEOUT || r == READ_GARBLED) quiet_until = uptime_ms() + LATE_MS;
    return r;
}

inverter_status_t inverter_status(void) {
    inverter_status_t s = status;
    s.rssi = seen_rssi;
    if (s.linked) ble_gap_conn_rssi(conn, &s.rssi);
    return s;
}
