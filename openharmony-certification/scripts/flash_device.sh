#!/usr/bin/env bash
set -euo pipefail
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_dir="$(cd "${script_dir}/../.." && pwd)"
if [[ $# -ne 1 ]]; then
  echo "Usage: $0 PORT (build and flash the current adapter workbench)" >&2
  exit 2
fi
exec "${repo_dir}/build_all.sh" openharmony-certification --flash "$1"
