#!/usr/bin/env bash
set -euo pipefail
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_dir="$(cd "${script_dir}/../.." && pwd)"
output_dir="${1:-${repo_dir}/releases/adapter-workbench-$(date -u +%Y%m%dT%H%M%SZ)}"
"${repo_dir}/build_all.sh" openharmony-certification
python3 "${repo_dir}/tools/package_firmware.py" \
  "${script_dir}/../firmware/build/esp32-default" "${output_dir}"
