#!/usr/bin/env bash
set -euo pipefail
eh_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
eh_temp="$(mktemp -d /tmp/meterlink-eh-hal-test.XXXXXX)"
trap 'rm -rf -- "$eh_temp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
    -I"$eh_root/tests/stubs" -I"$eh_root/components/ml_iot_hal/include" \
    -I"$eh_root/vendor/sources-20261104/openharmony-reference/iothardware_peripheral/interfaces/inner_api" \
    "$eh_root/components/ml_iot_hal/ml_iot_hal.c" "$eh_root/tests/test_iot_hal.c" \
    -o "$eh_temp/iot_hal_tests"
"$eh_temp/iot_hal_tests"
