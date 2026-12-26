#include "frame.h"

#include <string.h>

// Outer frame: length of the rest (2), protocol id 6 (2), plain length (2), device address 1, function,
// ciphertext, CRC16 of everything before it (big-endian). Fixed keys, the same in every unit and app.
static const uint8_t KEY[] = "sxd_aiot_key_001";
static const char UNLOCK_KEY[] = "shuoxd_aiot_local_wireless_key01";
enum { HEADER = 8, INNER = 14, PROTOCOL_ID = 6, PARAM_BLUETOOTH_KEY = 54 };

static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v & 0xFF; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

uint16_t frame_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFF;
    while (len--) {
        crc ^= *data++;
        for (int i = 0; i < 8; i++) crc = crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

static size_t build(uint8_t *out, uint8_t function, uint8_t type, const uint8_t *body, size_t len) {
    uint8_t plain[FRAME_REQUEST_MAX] = "000000000";  // the client's id
    const uint8_t inner[5] = {0x69, 0x55, type, 0x6C, 0x6C};
    memcpy(plain + FRAME_ID_LEN, inner, sizeof inner);
    memcpy(plain + INNER, body, len);
    size_t used = INNER + len, padded = (used + 15) & ~(size_t)15;
    put16(out, HEADER - 2 + padded + 2);
    put16(out + 2, PROTOCOL_ID);
    put16(out + 4, used);
    out[6] = 0x01;
    out[7] = function;
    aes_cbc(true, KEY, plain, out + HEADER, padded);
    put16(out + HEADER + padded, frame_crc16(out, HEADER + padded));
    return HEADER + padded + 2;
}

size_t frame_unlock(uint8_t *out) {
    uint8_t body[4 + 32];
    put16(body, PARAM_BLUETOOTH_KEY);
    put16(body + 2, 32);
    memcpy(body + 4, UNLOCK_KEY, 32);
    return build(out, FRAME_FN_SET, 0x4A, body, sizeof body);
}

size_t frame_read_request(uint8_t *out, uint16_t start, uint16_t count) {
    // The module puts slave 1 and function 0x03 in front again, so the CRC covers them but they are not sent.
    uint8_t rtu[6] = {0x01, 0x03}, body[6];
    put16(rtu + 2, start);
    put16(rtu + 4, count);
    uint16_t crc = frame_crc16(rtu, sizeof rtu);
    memcpy(body, rtu + 2, 4);
    body[4] = crc & 0xFF;
    body[5] = crc >> 8;
    return build(out, FRAME_FN_READ, 0x43, body, sizeof body);
}

void frame_rx_reset(frame_rx_t *rx) { rx->len = 0; }

void frame_rx_feed(frame_rx_t *rx, const uint8_t *data, size_t len) {
    if (len > sizeof rx->buf - rx->len) rx->len = 0;  // lost track of the stream: start over
    if (len > sizeof rx->buf) return;
    memcpy(rx->buf + rx->len, data, len);
    rx->len += len;
}

static void drop(frame_rx_t *rx, size_t n) {
    rx->len -= n;
    memmove(rx->buf, rx->buf + n, rx->len);
}

bool frame_rx_next(frame_rx_t *rx, frame_t *out) {
    while (rx->len >= 4) {
        size_t total = get16(rx->buf) + 2u;
        if (get16(rx->buf + 2) != PROTOCOL_ID || total > FRAME_MAX || total < HEADER + 16 + 2) {
            rx->len = 0;
            return false;
        }
        if (rx->len < total) return false;
        const uint8_t *f = rx->buf;
        size_t cipher = total - HEADER - 2, used = get16(f + 4);
        bool ok = cipher % 16 == 0 && used >= INNER && get16(f + total - 2) == frame_crc16(f, total - 2);
        // The module counts two bytes too many, which for 7, 15, 23, ... registers is more than it sent.
        if (used > cipher) used = cipher;
        if (ok) {
            aes_cbc(false, KEY, f + HEADER, rx->plain, cipher);
            out->function = f[7];
            memcpy(out->id, rx->plain, FRAME_ID_LEN);
            out->id[FRAME_ID_LEN] = 0;
            out->body = rx->plain + INNER;
            out->body_len = used - INNER;
        }
        drop(rx, total);
        if (ok) return true;
    }
    return false;
}

uint8_t frame_exception(const frame_t *f) {
    if (f->function != FRAME_FN_READ || f->body_len < 3) return 0;
    const uint8_t rtu[3] = {0x01, 0x83, f->body[0]};
    uint16_t crc = frame_crc16(rtu, sizeof rtu);
    return f->body[1] == (crc & 0xFF) && f->body[2] == crc >> 8 ? f->body[0] : 0;
}
