#include <string.h>

#include "aes/esp_aes.h"  // the chip's AES unit
#include "frame.h"

void aes_cbc(bool encrypt, const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t len) {
    esp_aes_context ctx;
    uint8_t iv[16];
    memcpy(iv, key, sizeof iv);
    esp_aes_init(&ctx);
    esp_aes_setkey(&ctx, key, 128);
    esp_aes_crypt_cbc(&ctx, encrypt ? ESP_AES_ENCRYPT : ESP_AES_DECRYPT, len, iv, in, out);
    esp_aes_free(&ctx);
}
