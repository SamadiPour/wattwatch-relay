// The parts of the relay and how they meet.
//
//   reader task (main.c) ── inverter_read ──► inverter_ble.c (NimBLE)
//        │ queue_add                              frame.c
//        ▼
//   queue.c + store.c (flash) ──► uplink task (uplink.c) ── HTTP POST ──► wattwatch
//                                      │ plan, clock, confirmation, firmware version
//                                      ▼
//                                 plan.c, update.c
//
//   ask.c ── an open request to wattwatch ──► reader_ask: a reading now, when someone wants one
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plan.h"
#include "store.h"

// ----- settings.c: NVS -----
typedef struct {
    char ssid[33], password[65];
    char url[128];      // wattwatch's relay endpoint, e.g. http://inverter.lan/api/v1/relay
    char token[96];
    char inverter[24];  // its Bluetooth name, which is its serial number; empty: the first one found
} settings_t;
extern settings_t settings;
extern uint32_t boot_number;
extern char relay_id[24];           // MAC, and a tag drawn anew whenever NVS was erased (the numbering restarts then)
bool settings_load(void);           // false: not provisioned
void settings_start_boot(uint32_t last_seen);
bool plan_load(plan_t *plan);       // the last plan wattwatch handed out
void plan_save(const plan_t *plan);

// ----- inverter_ble.c (or inverter_sim.c) -----
// refused: the inverter answered with a Modbus exception. garbled: an answer that does not fit the question
typedef enum { READ_OK, READ_NO_LINK, READ_TIMEOUT, READ_REFUSED, READ_GARBLED } read_result_t;
typedef struct {
    bool linked;
    int8_t rssi;
    char name[24];
    uint32_t links;  // connections made since the start
} inverter_status_t;
void inverter_start(void);
bool inverter_wait_link(uint32_t ms);
// Reads `count` registers from `start`; the words arrive in `out` as the inverter sent them (big-endian).
read_result_t inverter_read(uint16_t start, uint16_t count, uint8_t *out);
void inverter_drop_link(const char *why);
inverter_status_t inverter_status(void);

// ----- queue.c: store.c on the flash partition, with a lock -----
bool queue_init(void);
bool queue_add(const uint8_t *payload, size_t len, int64_t uptime_ms);
// Writes waiting readings as a JSON list's items; returns the length, and how many in `n`.
size_t queue_json(char *out, size_t max, unsigned *n);
void queue_confirm(uint64_t seq);
uint32_t queue_lost(void);  // overwritten because the ring was full, or without a time (see age_of)

// ----- net.c: Wi-Fi -----
void net_start(void);
bool net_wait(uint32_t ms);
int net_rssi(void);

// ----- uplink.c -----
void uplink_start(void);
void uplink_wake(void);
bool current_plan(plan_t *out);  // false until wattwatch has handed one out
bool clock_set(void);
int64_t uptime_ms(void);
int64_t clock_ms(void);

// ----- main.c -----
void reader_ask(uint16_t every);  // a reading now, with the blocks the plan reads at least every n-th time

// ----- ask.c -----
void ask_start(void);

// ----- update.c: firmware from wattwatch -----
void update_confirm_running(void);                 // this version works: keep it
void update_check_deadline(void);                  // a new version that cannot reach wattwatch goes back
void update_to(const char *version);               // restarts on success
const char *firmware_version(void);

// ----- led.c -----
void led_start(void);

// ----- counters, for the status -----
extern atomic_uint reads_missed, last_cycle_ms;
extern atomic_bool uplink_ok;  // the last post was answered
