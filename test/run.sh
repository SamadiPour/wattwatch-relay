#!/bin/bash
# Host tests (any C compiler; AES and cJSON come from ESP-IDF's sources). Usage: IDF_PATH=... test/run.sh
set -euo pipefail
cd "$(dirname "$0")"
: "${IDF_PATH:?source ESP-IDF first: . ~/esp/esp-idf-v5.5.7/export.sh}"
tls=$IDF_PATH/components/mbedtls/mbedtls
cfg=$(mktemp -t relaycfg.XXXXXX)
trap 'rm -f "$cfg"' EXIT
printf '#define MBEDTLS_AES_C\n#define MBEDTLS_CIPHER_MODE_CBC\n' > "$cfg"
flags=(-std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all "-DMBEDTLS_CONFIG_FILE=\"$cfg\""
  -I../main -isystem "$IDF_PATH/components/json/cJSON" -isystem "$tls/include" -isystem "$tls/library")
out=$(mktemp -d -t relaytest.XXXXXX)
trap 'rm -rf "$cfg" "$out"' EXIT
for f in "$IDF_PATH/components/json/cJSON/cJSON.c" "$tls"/library/{aes,platform_util,constant_time}.c; do
  ${CC:-cc} "${flags[@]}" -w -c "$f" -o "$out/$(basename "$f").o" &
done
wait
${CC:-cc} "${flags[@]}" -Wall -Wextra -Werror test.c ../main/{frame,store,plan}.c "$out"/*.o -o run -lm
./run
