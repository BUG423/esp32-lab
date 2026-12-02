#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
eh_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
eh_temp="$(mktemp -d /tmp/meterlink-eh-nvs-test.XXXXXX)"
trap 'rm -rf -- "$eh_temp"' EXIT
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic \
    -fsanitize=address,undefined -fno-omit-frame-pointer -g \
    -I"$eh_root/tests/nvs_stubs" -I"$eh_root/components/ml_port/include" \
    "$eh_root/components/ml_port/ml_port_nvs_idf.c" "$eh_root/tests/test_nvs_recovery.c" \
    -o "$eh_temp/nvs_tests"
"$eh_temp/nvs_tests" "$@"
