// The reading queue: a ring of records in flash. A reading is written before it is sent and marked once wattwatch
// has confirmed it, so neither an outage nor a power cut loses one. When the ring is full the oldest go first.
//
// Wear: at 30 s a reading the ring is written round about twice a day, some 100 years of a flash chip's 100,000 erases.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORE_SECTOR 4096
#define STORE_MAX_PAYLOAD 2048

typedef struct {
    uint32_t sectors;
    bool (*read)(uint32_t at, void *out, size_t len);
    bool (*write)(uint32_t at, const void *data, size_t len);
    bool (*erase)(uint32_t sector);
} store_flash_t;

typedef struct {
    uint64_t seq;
    int64_t time_ms;    // Unix time, 0 if the clock was not set
    int64_t uptime_ms;  // since the start of boot number `boot`
    uint32_t boot;
} store_meta_t;

typedef struct {
    uint32_t sector, offset, generation;
} store_cursor_t;

bool store_init(const store_flash_t *flash);
bool store_append(const store_meta_t *meta, const void *payload, size_t len);

// The readings not confirmed yet, oldest first. store_next returns the payload's length, 0 at the end.
store_cursor_t store_begin(void);
size_t store_next(store_cursor_t *cursor, store_meta_t *meta, uint8_t *payload, size_t max);

void store_confirm(uint64_t seq);  // every reading up to `seq` has been delivered

uint32_t store_pending(void);
uint32_t store_lost(void);      // unconfirmed readings overwritten since the start
uint32_t store_last_boot(void); // the highest boot number found by store_init
