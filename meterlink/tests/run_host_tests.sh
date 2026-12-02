#!/usr/bin/env bash
set -euo pipefail
base=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
test_dir=$(mktemp -d /tmp/meterlink-tests.XXXXXX)
trap 'rm -rf "$test_dir"' EXIT
cc_flags=(-std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -fno-omit-frame-pointer -g)
proto="$base/firmware/components/meter_protocol"
core="$base/firmware/components/meter_core"
modem="$base/usb485_host_test/main"
"${CC:-cc}" "${cc_flags[@]}" -I "$proto/include" "$proto/meter_protocol.c" "$base/tests/test_protocol.c" -o "$test_dir/protocol"
"${CC:-cc}" "${cc_flags[@]}" -I "$proto/include" -I "$core/include" "$proto/meter_protocol.c" "$core/meter_read.c" "$core/meter_queue.c" "$base/tests/test_core.c" -o "$test_dir/core"
"${CC:-cc}" "${cc_flags[@]}" -I "$modem" "$modem/modem_parse.c" "$base/tests/test_modem_parse.c" -o "$test_dir/modem"
"$test_dir/protocol"
"$test_dir/core"
"$test_dir/modem"
