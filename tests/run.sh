#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d "${TMPDIR:-/tmp}/iperf-server.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
cjson=${CJSON_DIR:-../../managed_components/espressif__cjson/cJSON}
gcc -std=gnu11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-omit-frame-pointer -Iinclude -Isrc -I"$cjson" tests/server_host.c \
    src/otool_iperf3_server.c "$cjson/cJSON.c" -lm -o "$tmp/server"
UBSAN_OPTIONS=halt_on_error=1 python3 tests/server_test.py "$tmp/server"
