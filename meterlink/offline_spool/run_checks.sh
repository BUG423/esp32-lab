#!/usr/bin/env bash
set -euo pipefail
TASK_ROOT=$(cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$TASK_ROOT"
TASK_TMP=$(mktemp -d /tmp/meterlink-offline-tests.XXXXXX)
trap 'rm -rf -- "$TASK_TMP"' EXIT
cc -O2 -std=c11 -Wall -Wextra -Werror -I meterlink/meter_cellular_standalone/main meterlink/meter_cellular_standalone/main/spool_core.c meterlink/offline_spool/tests/test_spool.c -o "$TASK_TMP/spool"
stdbuf -oL "$TASK_TMP/spool"
meterlink/.venv/bin/python -m unittest discover -s meterlink/offline_spool/tests -p 'test_*.py' -v
meterlink/.venv/bin/python -m unittest discover -s meterlink/cloud_collector/tests -v
meterlink/.venv/bin/python -m unittest discover -s meterlink/dashboard/tests -v
