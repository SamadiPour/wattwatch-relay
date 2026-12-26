#include "store.h"

#include <string.h>

// A sector: header, then records back to back; a record never crosses into the next sector. Flash bits only go
// from 1 to 0 without an erase, which is all that marking a record as sent needs.
typedef struct {
    uint32_t magic, generation, check;  // check = ~generation
} sector_t;

typedef struct {
    uint16_t magic, len;
    uint32_t crc;  // of everything after this field but `sent`, and of the payload
    store_meta_t meta;
    uint32_t sent, reserved;  // sent: all ones until confirmed, then 0
} record_t;

enum { SECTOR_MAGIC = 0x51525757, RECORD_MAGIC = 0x5AA5 };
#define ALIGN4(n) (((n) + 3u) & ~3u)

static store_flash_t flash;
static struct { uint32_t sector, offset, generation; } head;  // where the next record goes
static store_cursor_t tail;                                   // at or before the oldest unconfirmed record
static uint32_t pending, lost, last_boot;

static uint32_t crc32(uint32_t crc, const void *data, size_t len) {
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return ~crc;
}

static uint32_t record_crc(const record_t *r, const void *payload) {
    return crc32(crc32(r->len, &r->meta, sizeof r->meta), payload, r->len);
}

static bool sector_generation(uint32_t sector, uint32_t *generation) {
    sector_t s;
    if (!flash.read(sector * STORE_SECTOR, &s, sizeof s) || s.magic != SECTOR_MAGIC || s.check != ~s.generation)
        return false;
    *generation = s.generation;
    return true;
}

static uint8_t scratch[STORE_MAX_PAYLOAD];

// The record at an offset, checked; its payload goes to `scratch`.
static bool record_at(uint32_t sector, uint32_t offset, record_t *r) {
    uint32_t at = sector * STORE_SECTOR + offset;
    if (offset + sizeof *r > STORE_SECTOR || !flash.read(at, r, sizeof *r) || r->magic != RECORD_MAGIC ||
        r->len == 0 || r->len > STORE_MAX_PAYLOAD || offset + sizeof *r + r->len > STORE_SECTOR)
        return false;
    return flash.read(at + sizeof *r, scratch, r->len) && r->crc == record_crc(r, scratch);
}

static uint32_t next_offset(uint32_t offset, const record_t *r) { return offset + sizeof *r + ALIGN4(r->len); }

static bool blank(uint32_t sector, uint32_t offset) {
    uint8_t b[64];
    for (; offset < STORE_SECTOR; offset += sizeof b) {
        size_t n = STORE_SECTOR - offset < sizeof b ? STORE_SECTOR - offset : sizeof b;
        if (!flash.read(sector * STORE_SECTOR + offset, b, n)) return false;
        for (size_t i = 0; i < n; i++)
            if (b[i] != 0xFF) return false;
    }
    return true;
}

static uint32_t unsent_in(uint32_t sector, uint32_t *end) {
    uint32_t n = 0, offset = sizeof(sector_t);
    record_t r;
    for (; record_at(sector, offset, &r); offset = next_offset(offset, &r)) {
        n += r.sent != 0;
        if (r.meta.boot > last_boot) last_boot = r.meta.boot;
    }
    if (end) *end = offset;
    return n;
}

static bool open_sector(uint32_t sector, uint32_t generation) {
    sector_t s = {SECTOR_MAGIC, generation, ~generation};
    head.sector = sector;
    head.generation = generation;
    head.offset = STORE_SECTOR;  // full, unless the next two steps work
    if (!flash.erase(sector) || !flash.write(sector * STORE_SECTOR, &s, sizeof s)) return false;
    head.offset = sizeof s;
    return true;
}

bool store_init(const store_flash_t *f) {
    flash = *f;
    pending = lost = last_boot = 0;
    bool any = false;
    uint32_t newest = 0, generation = 0;
    for (uint32_t s = 0; s < flash.sectors; s++) {
        uint32_t g;
        if (sector_generation(s, &g) && (!any || g > generation)) {
            any = true;
            newest = s;
            generation = g;
        }
    }
    if (!any) {
        bool ok = open_sector(0, 1);
        tail = (store_cursor_t){0, sizeof(sector_t), 1};
        return ok;
    }
    // Oldest first: the sectors after the newest one, round to it. Only those of this lap are in order.
    bool found = false;
    uint32_t end = 0;
    for (uint32_t i = 1; i <= flash.sectors; i++) {
        uint32_t s = (newest + i) % flash.sectors, g;
        if (!sector_generation(s, &g) || g > generation || generation - g != flash.sectors - i) continue;
        uint32_t n = unsent_in(s, &end);
        pending += n;
        if (n && !found) {
            found = true;
            tail = (store_cursor_t){s, sizeof(sector_t), g};
        }
    }
    head.sector = newest;
    head.generation = generation;
    head.offset = blank(newest, end) ? end : STORE_SECTOR;  // a torn write leaves the rest of its sector unusable
    if (!found) tail = (store_cursor_t){head.sector, head.offset, head.generation};
    return true;
}

bool store_append(const store_meta_t *meta, const void *payload, size_t len) {
    static union { record_t r; uint8_t bytes[sizeof(record_t) + STORE_MAX_PAYLOAD]; } out;
    if (len == 0 || len > STORE_MAX_PAYLOAD) return false;
    size_t size = sizeof(record_t) + ALIGN4(len);
    if (head.offset + size > STORE_SECTOR) {
        uint32_t next = (head.sector + 1) % flash.sectors, g;
        if (sector_generation(next, &g) && g + flash.sectors == head.generation + 1) {
            uint32_t n = unsent_in(next, NULL);
            lost += n;
            pending -= n;
        }
        if (tail.sector == next && tail.generation != head.generation + 1) {  // the oldest are about to go
            uint32_t after = (next + 1) % flash.sectors;
            tail = (store_cursor_t){after, sizeof(sector_t), tail.generation + 1};
        }
        if (!open_sector(next, head.generation + 1)) return false;
        if (!pending) tail = (store_cursor_t){head.sector, head.offset, head.generation};
    }
    memset(&out, 0xFF, sizeof out);
    out.r.magic = RECORD_MAGIC;
    out.r.len = len;
    out.r.meta = *meta;
    out.r.crc = record_crc(&out.r, payload);
    memcpy(out.bytes + sizeof(record_t), payload, len);
    uint32_t at = head.sector * STORE_SECTOR + head.offset;
    if (!flash.write(at, &out, size)) {
        head.offset = STORE_SECTOR;
        return false;
    }
    head.offset += size;
    pending++;
    return true;
}

store_cursor_t store_begin(void) { return tail; }

// Steps to the next unconfirmed record at or after the cursor, over sector ends; leaves the cursor on it.
static bool find(store_cursor_t *c, record_t *r) {
    for (;;) {
        uint32_t g;
        if (c->generation > head.generation) return false;
        if (sector_generation(c->sector, &g) && g == c->generation)
            for (; record_at(c->sector, c->offset, r); c->offset = next_offset(c->offset, r))
                if (r->sent != 0) return true;
        if (c->generation == head.generation) return false;
        *c = (store_cursor_t){(c->sector + 1) % flash.sectors, sizeof(sector_t), c->generation + 1};
    }
}

size_t store_next(store_cursor_t *c, store_meta_t *meta, uint8_t *payload, size_t max) {
    record_t r;
    if (!find(c, &r) || r.len > max) return 0;
    *meta = r.meta;
    memcpy(payload, scratch, r.len);
    c->offset = next_offset(c->offset, &r);
    return r.len;
}

void store_confirm(uint64_t seq) {
    record_t r;
    const uint32_t sent = 0;
    while (find(&tail, &r) && r.meta.seq <= seq) {
        flash.write(tail.sector * STORE_SECTOR + tail.offset + offsetof(record_t, sent), &sent, sizeof sent);
        tail.offset = next_offset(tail.offset, &r);
        pending--;
    }
}

uint32_t store_pending(void) { return pending; }
uint32_t store_lost(void) { return lost; }
uint32_t store_last_boot(void) { return last_boot; }
