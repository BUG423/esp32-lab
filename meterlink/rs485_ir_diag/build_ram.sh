#!/bin/bash
set -euo pipefail
export IDF_PATH=/home/zss/.cache/esp-idf-v5.5.1
export IDF_PYTHON_ENV_PATH=/home/zss/.espressif/python_env/idf5.5_py3.12_env
export ESP_ROM_ELF_DIR=/home/zss/.espressif/tools/esp-rom-elfs/20241011
export PATH="$IDF_PYTHON_ENV_PATH/bin:/home/zss/.espressif/tools/xtensa-esp-elf/esp-14.2.0_20241119/xtensa-esp-elf/bin:/home/zss/.espressif/tools/esp32ulp-elf/2.38_20240113/esp32ulp-elf/bin:$PATH"
TASK_PROJECT=$(cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$TASK_PROJECT/build_ram"
python "$IDF_PATH/tools/idf.py" -C "$TASK_PROJECT" -B "$TASK_PROJECT/build_ram" -D SDKCONFIG="$TASK_PROJECT/build_ram/sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ram.defaults" build
