// The inverter Wi-Fi module's Bluetooth frames (sans I/O). Source: github.com/dimagord/wattseek-ble, PROTOCOL.md.
//
// Read only, on purpose: the one request this file can build is a Modbus read (function 0x03). The only other
// frame is the fixed session unlock that the vendor's app sends after connecting.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FRAME_MAX 512        // the longest reply, 125 registers, is 282 bytes
#define FRAME_REQUEST_MAX 80
#define FRAME_MAX_COUNT 125  // registers in one Modbus read
#define FRAME_ID_LEN 9       // the module's id, e.g. SXDIC1234

#define FRAME_FN_READ 0x17
#define FRAME_FN_SET 0x18

// AES-128-CBC, no padding, key and IV as given; `len` is a multiple of 16. Provided by aes_port.c (or a test).
void aes_cbc(bool encrypt, const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t len);

uint16_t frame_crc16(const uint8_t *data, size_t len);

// Both return the frame's length. `out` holds FRAME_REQUEST_MAX bytes.
size_t frame_unlock(uint8_t *out);
size_t frame_read_request(uint8_t *out, uint16_t start, uint16_t count);

typedef struct {
    uint8_t function;
    char id[FRAME_ID_LEN + 1];
    const uint8_t *body;  // after the 14-byte inner header; for a read: byte count, then the words, big-endian
    size_t body_len;
} frame_t;

// Notifications carry pieces of frames: feed them in, then take the complete frames out.
typedef struct {
    uint8_t buf[FRAME_MAX * 2];
    size_t len;
    uint8_t plain[FRAME_MAX];
} frame_rx_t;

void frame_rx_reset(frame_rx_t *rx);
void frame_rx_feed(frame_rx_t *rx, const uint8_t *data, size_t len);
// The Modbus exception code in the answer to a read (the module leaves only the code and the CRC), 0 if it is none.
uint8_t frame_exception(const frame_t *f);

bool frame_rx_next(frame_rx_t *rx, frame_t *out);  // skips damaged frames; `out` is valid until the next call
