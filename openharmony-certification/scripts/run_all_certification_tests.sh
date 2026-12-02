#!/usr/bin/env bash
# Historic command name retained; runs local models, not official ACTS.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}/.."
exec "${PYTHON_BIN:-python3}" -m xts_suite.runner.xts_runner "$@"
