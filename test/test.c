// Host tests of the parts without hardware: framing, the flash queue (with power cuts), plan and JSON.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame.h"
#include "mbedtls/aes.h"
#include "plan.h"
#include "store.h"
#include "vectors.h"

void aes_cbc(bool encrypt, const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t len) {
    mbedtls_aes_context c;
    uint8_t iv[16];
    memcpy(iv, key, 16);
    mbedtls_aes_init(&c);
    encrypt ? mbedtls_aes_setkey_enc(&c, key, 128) : mbedtls_aes_setkey_dec(&c, key, 128);
    mbedtls_aes_crypt_cbc(&c, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, len, iv, in, out);
    mbedtls_aes_free(&c);
}

// ---------------------------------------------------------------- framing

static void test_requests(void) {
    uint8_t out[FRAME_REQUEST_MAX];
    assert(frame_unlock(out) == sizeof V_UNLOCK && !memcmp(out, V_UNLOCK, sizeof V_UNLOCK));
    assert(frame_read_request(out, 0x42, 0x5C) == sizeof V_READ && !memcmp(out, V_READ, sizeof V_READ));
}

static void test_replies(void) {
    static frame_rx_t rx;
    frame_t f;
    uint8_t stream[2 * sizeof V_BEACON + 2 * sizeof V_REPLY], *p = stream;
    memcpy(p, V_BEACON, sizeof V_BEACON); p += sizeof V_BEACON;
    memcpy(p, V_REPLY, sizeof V_REPLY);
    p[12] ^= 1;  // damaged: skipped
    p += sizeof V_REPLY;
    memcpy(p, V_REPLY, sizeof V_REPLY); p += sizeof V_REPLY;
    memcpy(p, V_BEACON, sizeof V_BEACON);
    for (size_t piece = 1; piece <= sizeof stream; piece++) {  // however the notifications cut the stream
        int beacons = 0, replies = 0;
        frame_rx_reset(&rx);
        for (size_t i = 0; i < sizeof stream; i += piece) {
            frame_rx_feed(&rx, stream + i, piece < sizeof stream - i ? piece : sizeof stream - i);
            while (frame_rx_next(&rx, &f)) {
                assert(!strcmp(f.id, "SXDICTEST"));
                if (f.function == FRAME_FN_SET) { beacons++; continue; }
                assert(f.function == FRAME_FN_READ && f.body_len == 17 && f.body[0] == 16 && f.body[2] == 0 &&
                       f.body[15] == 0x10 && f.body[16] == 7);
                replies++;
            }
        }
        assert(beacons == 2 && replies == 1);
    }
    srand(1);
    for (int i = 0; i < 200000; i++) {  // noise never crashes it, and a good frame gets through afterwards
        uint8_t noise[64];
        size_t n = 1 + rand() % sizeof noise;
        for (size_t k = 0; k < n; k++) noise[k] = rand() % 4 ? rand() : (uint8_t[]){0, 6}[rand() % 2];
        frame_rx_feed(&rx, noise, n);
        while (frame_rx_next(&rx, &f)) {}
    }
    frame_rx_reset(&rx);
    frame_rx_feed(&rx, V_REPLY, sizeof V_REPLY);
    assert(frame_rx_next(&rx, &f) && frame_exception(&f) == 0);
    frame_rx_feed(&rx, V_REPLY_7, sizeof V_REPLY_7);
    assert(frame_rx_next(&rx, &f) && f.body[0] == 14 && f.body_len > 14 && f.body[1] == 0x20 && f.body[14] == 6);
    const uint8_t refused[] = {0x04, 0x40, 0xF3, 0x00, 0x00};  // as a MARSRIVA answered 0x0000+28 (2026-12-26)
    f.body = refused;
    f.body_len = sizeof refused;
    assert(frame_exception(&f) == 4);
}

// ---------------------------------------------------------------- queue

#define MAX_SECTORS 8
static uint8_t chip[MAX_SECTORS * STORE_SECTOR];
static long budget = -1;  // bytes until the power goes; -1: never
static bool dead;

static bool chip_read(uint32_t at, void *out, size_t len) { memcpy(out, chip + at, len); return true; }
static bool chip_write(uint32_t at, const void *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (dead) return false;
        if (budget >= 0 && budget-- == 0) {
            chip[at + i] &= ((const uint8_t *)data)[i] | rand();  // the byte being written is anything in between
            dead = true;
            return false;
        }
        chip[at + i] &= ((const uint8_t *)data)[i];  // NOR flash: a write only clears bits
    }
    return true;
}
static bool chip_erase(uint32_t s) {
    if (dead) return false;
    if (budget >= 0 && (budget -= 600) < 0) {
        for (int i = 0; i < STORE_SECTOR; i++) if (rand() % 2) chip[s * STORE_SECTOR + i] |= rand();
        dead = true;
        return false;
    }
    memset(chip + s * STORE_SECTOR, 0xFF, STORE_SECTOR);
    return true;
}
static store_flash_t nor(uint32_t sectors) { return (store_flash_t){sectors, chip_read, chip_write, chip_erase}; }

static size_t payload_for(uint64_t seq, uint8_t *p) {
    size_t n = 4 + seq * 7919 % 1300;
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(seq * 31 + i);
    return n;
}

static bool add(uint64_t seq, uint32_t boot) {
    uint8_t p[STORE_MAX_PAYLOAD];
    store_meta_t m = {seq, 1000 + seq, 7 * seq, boot};
    return store_append(&m, p, payload_for(seq, p));
}

// Everything still queued, checked byte by byte; returns how many, and the first and last number.
static uint32_t oldest_boot;
static int walk(uint64_t *first, uint64_t *last) {
    uint8_t got[STORE_MAX_PAYLOAD], want[STORE_MAX_PAYLOAD];
    store_cursor_t c = store_begin();
    store_meta_t m;
    int n = 0;
    uint64_t prev = 0;
    for (size_t len; (len = store_next(&c, &m, got, sizeof got)); n++, prev = m.seq) {
        assert(m.seq > prev && len == payload_for(m.seq, want) && !memcmp(got, want, len));
        assert(m.time_ms == (int64_t)(1000 + m.seq));
        if (!n) oldest_boot = m.boot;
        if (!n && first) *first = m.seq;
        if (last) *last = m.seq;
    }
    assert(n == (int)store_pending());
    return n;
}

static void test_queue_basics(void) {
    store_flash_t f = nor(4);
    memset(chip, 0xFF, sizeof chip);
    assert(store_init(&f) && store_pending() == 0 && walk(NULL, NULL) == 0);
    for (uint64_t s = 1; s <= 5; s++) assert(add(s, 3));
    uint64_t a, b;
    assert(walk(&a, &b) == 5 && a == 1 && b == 5);
    store_confirm(3);
    assert(walk(&a, &b) == 2 && a == 4);
    assert(store_init(&f) && walk(&a, &b) == 2 && a == 4 && b == 5 && store_last_boot() == 3);
    store_confirm(99);
    assert(walk(NULL, NULL) == 0);
    for (uint64_t s = 6; s <= 200; s++) assert(add(s, 4));  // several laps: the oldest go, and are counted
    int n = walk(&a, &b);
    assert(b == 200 && n == (int)(200 - a + 1) && store_lost() == a - 6 && n > 10);
    assert(store_init(&f) && walk(&a, &b) == n);
    memset(chip, 0x5A, sizeof chip);  // a partition with something else in it
    assert(store_init(&f) && store_pending() == 0 && add(1, 1) && walk(NULL, NULL) == 1);
}

// Random use with the power going at any byte. What is queued afterwards is always one unbroken run of readings up to
// the newest one stored; its start is the first unconfirmed reading, unless the ring was really full.
static void test_queue_power_cuts(void) {
    long cuts = 0, full = 0, torn = 0;
    for (int round = 0; round < 400; round++) {
        srand(round);
        uint32_t sectors = 3 + rand() % 6;
        store_flash_t f = nor(sectors);
        for (size_t i = 0; i < sizeof chip; i++) chip[i] = round % 2 ? 0xFF : rand();
        uint64_t next = 1, confirmed = 0;
        int last_add = 0;  // the life of the newest reading
        for (int life = 0; life < 25; life++, cuts++) {
            dead = false;
            budget = -1;
            assert(store_init(&f));
            uint64_t a = 0, b = 0, bytes = 0;
            uint64_t n = walk(&a, &b);
            if (n) {
                assert(n == b - a + 1);
                assert(b == next - 1 || b == next);
                if (b == next) next++, torn++;  // the last add was cut short, but after its last byte that matters
                if (a > confirmed + 1) {  // readings were overwritten: was there really no room left?
                    full++;
                    for (uint64_t s = a; s <= b; s++) bytes += 40 + 4 + s * 7919 % 1300;
                    int wasted = 2 + life - (int)oldest_boot;  // each power cut can leave a sector part empty
                    assert((int64_t)bytes >= ((int)sectors - wasted) * (STORE_SECTOR - 12 - 1344));
                }
            } else {
                assert(confirmed == next - 1 || (int)sectors <= 2 + life - last_add);
            }
            budget = rand() % 3 ? rand() % 60000 : rand() % 1500;
            while (!dead) {
                if (rand() % 4) {
                    if (add(next, life)) next++, last_add = life;
                } else if (next > confirmed + 1) {
                    confirmed += rand() % (next - confirmed);
                    store_confirm(confirmed);
                }
            }
        }
    }
    printf("queue: %ld power cuts, ring full after %ld, %ld interrupted writes kept\n", cuts, full, torn);
}

// ---------------------------------------------------------------- plan and JSON

static void test_plan(void) {
    answer_t a;
    assert(answer_parse("{\"seq\":16777217,\"time\":1798282949.512,\"plan\":\"ab12\",\"interval\":30,"
                        "\"reads\":[[66,92,1],[16640,68,10]],\"firmware\":\"1.2.0\"}", &a));
    assert(a.seq == 16777217 && a.time > 1798282949.5 && a.has_plan && !strcmp(a.firmware, "1.2.0"));
    assert(!strcmp(a.plan.id, "ab12") && a.plan.interval_ms == 30000 && a.plan.reads == 2);
    assert(a.plan.read[1].start == 0x4100 && a.plan.read[1].count == 68 && a.plan.read[1].every == 10);
    assert(!a.plan_refused);
    assert(answer_parse("{\"seq\":0}", &a) && !a.has_plan && !a.plan_refused && a.time == 0);
    const char *unsafe[] = {
        "{\"seq\":1,\"plan\":\"x\",\"interval\":5,\"reads\":[[66,92,1]]}",       // too fast
        "{\"seq\":1,\"plan\":\"x\",\"interval\":30,\"reads\":[]}",
        "{\"seq\":1,\"plan\":\"x\",\"interval\":30,\"reads\":[[66,126,1]]}",
        "{\"seq\":1,\"plan\":\"x\",\"interval\":30,\"reads\":[[65535,2,1]]}",
        "{\"seq\":1,\"plan\":\"x\",\"interval\":30,\"reads\":[[66,92,0]]}",
        "{\"seq\":1,\"plan\":\"x\",\"interval\":2.9,\"reads\":[[1,1,1],[1,1,1],[1,1,1]]}",
        "{\"seq\":1,\"plan\":\"far too long a name\",\"interval\":30,\"reads\":[[66,92,1]]}"};
    for (size_t i = 0; i < sizeof unsafe / sizeof *unsafe; i++) assert(answer_parse(unsafe[i], &a) && !a.has_plan && a.plan_refused);
    const char *many = "{\"seq\":1,\"plan\":\"x\",\"interval\":10,\"reads\":[[1,1,1],[1,1,1],[1,1,1],[1,1,1],[1,1,1],[1,1,1],"
                       "[1,1,1],[1,1,1],[1,1,1],[1,1,1],[1,1,1]]}";  // 11 reads in 10 s
    assert(answer_parse(many, &a) && !a.has_plan);
    const char *junk[] = {"", "{}", "[]", "<html>", "{\"seq\":\"1\"}", "{\"seq\":-1}", "{\"seq\":1e300}"};
    for (size_t i = 0; i < sizeof junk / sizeof *junk; i++) assert(!answer_parse(junk[i], &a));
}

static void test_json(void) {
    const uint8_t p[] = {0x00, 0x50, 0x00, 0x02, 0x09, 0x01, 0xFD, 0x80, 0x41, 0x4B, 0x00, 0x01, 0x00, 0x14};
    char out[256];
    size_t n = reading_json(out, sizeof out, 16777217, 1503, p, sizeof p);
    assert(n == strlen(out));
    assert(!strcmp(out, "{\"seq\":16777217,\"age\":1.503,\"blocks\":[[80,\"0901FD80\"],[16715,\"0014\"]]}"));
    assert(reading_json(out, 60, 1, 0, p, sizeof p) == 0);
    static uint8_t big[STORE_MAX_PAYLOAD];  // the most blocks a payload can hold still fit the bound
    static char wide[2 * sizeof big + 13 * (sizeof big / 6) + 80];
    for (size_t i = 0; i + 6 <= sizeof big; i += 6) memcpy(big + i, "\xFF\xFF\x00\x01\x12\x34", 6);
    n = reading_json(wide, sizeof wide, 1ull << 53, 90ll * 86400 * 1000, big, sizeof big / 6 * 6);
    assert(n && n < sizeof wide);
}

// ---------------------------------------------------------------- when readings start

static void test_asked(void) {
    assert(asked_parse("{\"read\":1}") == 1 && asked_parse("{\"read\":120}") == 120);
    const char *nothing[] = {"{\"read\":0}", "{}", "", "{\"read\":true}", "{\"read\":-1}", "{\"read\":70000}", "[1]", "{\"read\":"};
    for (size_t i = 0; i < sizeof nothing / sizeof *nothing; i++) assert(asked_parse(nothing[i]) == 0);
}

static void test_schedule(void) {
    schedule_t s = {0};
    assert(schedule_wait(&s, false, 5000) == 0 && schedule_start(&s, 30000, 5000));  // the first one at once
    schedule_done(&s, 5000, 14);
    assert(s.next == 30000 && s.free_at == 19000);
    assert(schedule_wait(&s, false, 6000) == 24000);
    assert(schedule_wait(&s, true, 6000) == 13000);  // asked: once the one before is long enough ago
    assert(schedule_wait(&s, true, 20000) == 0 && !schedule_start(&s, 30000, 20000));
    schedule_done(&s, 20000, 10);
    assert(s.next == 30000 && schedule_wait(&s, false, 26000) == 4000);  // the grid stays
    assert(schedule_wait(&s, false, 30000) == 0 && schedule_start(&s, 30000, 30000) && s.next == 60000);
    schedule_done(&s, 30000, 10);
    assert(!schedule_start(&s, 30000, 55000));
    schedule_done(&s, 55000, 10);
    assert(schedule_wait(&s, false, 60000) == 5000);  // too close to one that was asked for: a little later
    assert(schedule_start(&s, 30000, 65000) && s.next == 90000);
    assert(schedule_start(&s, 30000, 500000) && s.next == 530000);  // after a long break: a new grid

    // Someone who asks all the time: never more than a read a second, and the grid's readings still get their turn.
    memset(&s, 0, sizeof s);
    int64_t last = -100000, last_reads = 0;
    unsigned grid = 0, total = 0;
    for (int64_t now = 0; now < 3600 * 1000; now += 100) {
        if (schedule_wait(&s, true, now)) continue;
        assert(now - last >= PLAN_MIN_INTERVAL_S * 1000 && now - last >= last_reads * 1000);
        last_reads = schedule_start(&s, 30000, now) ? (grid++, 14) : 10;
        schedule_done(&s, now, last_reads);
        last = now;
        total += last_reads;
    }
    assert(total <= 3600 + 14 && grid >= 115);
}

int main(void) {
    test_requests();
    test_replies();
    test_queue_basics();
    test_queue_power_cuts();
    test_plan();
    test_asked();
    test_schedule();
    test_json();
    puts("all tests passed");
    return 0;
}
