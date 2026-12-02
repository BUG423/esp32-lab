#!/usr/bin/env bash
# Backward-compatible entry point; project/target policy lives in projects.json.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# Read-only commands work without ESP-IDF.
for arg in "$@"; do
    case "$arg" in --help|-h|--list|--check|--dry-run) exec python3 "${SCRIPT_DIR}/tools/lab.py" "$@";; esac
done
if ! command -v idf.py >/dev/null 2>&1; then
    candidates=("${IDF_PATH:-}/export.sh" "${HOME}/esp/esp-idf/export.sh" "${HOME}/esp-idf/export.sh" "${SCRIPT_DIR}/../../archive_esp32/esp/esp-idf/export.sh")
    for candidate in "${candidates[@]}"; do
        if [[ -f "${candidate}" ]]; then
            source "${candidate}" >/dev/null 2>&1
            break
        fi
    done
fi
exec python3 "${SCRIPT_DIR}/tools/lab.py" "$@"
