#!/usr/bin/env bash
set -euo pipefail

component_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
micropython_dir="${MICROPYTHON_DIR:?Set MICROPYTHON_DIR to a MicroPython v1.27.0 checkout}"
output_dir="${OUTPUT_DIR:-${component_dir}/../binaries/generated/expansion-board-$(date -u +%Y%m%dT%H%M%SZ)}"

if [[ ! -f "${micropython_dir}/py/mpconfig.h" ]]; then
  echo "MICROPYTHON_DIR is not a MicroPython source checkout" >&2
  exit 1
fi

python3 - "${micropython_dir}/py/mpconfig.h" <<'CHECK'
import re, sys
source = open(sys.argv[1]).read()
for field, expected in [("MAJOR", "1"), ("MINOR", "27"), ("MICRO", "0")]:
    match = re.search(r"^#define\s+MICROPY_VERSION_" + field + r"\s+(\d+)\s*$", source, re.M)
    if not match or match[1] != expected:
        sys.exit("Expected MicroPython v1.27.0")
CHECK

if ! command -v idf.py >/dev/null 2>&1; then
  echo "idf.py is not available. Install and export ESP-IDF v5.5.1 before building." >&2
  exit 1
fi

make -C "${micropython_dir}/mpy-cross"
make -C "${micropython_dir}/ports/esp32" \
  BOARD=ESP32_GENERIC \
  FROZEN_MANIFEST="${component_dir}/manifest.py" \
  submodules
make -C "${micropython_dir}/ports/esp32" \
  BOARD=ESP32_GENERIC \
  FROZEN_MANIFEST="${component_dir}/manifest.py"

build_dir="${micropython_dir}/ports/esp32/build-ESP32_GENERIC"
python3 "${component_dir}/../tools/package_firmware.py" "${build_dir}" "${output_dir}"
echo "Firmware written to ${output_dir}"
