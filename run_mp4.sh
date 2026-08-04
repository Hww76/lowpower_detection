#!/usr/bin/env bash
set -euo pipefail

# Compatibility wrapper. Prefer:
#   ./run.sh --mp4

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "${SCRIPT_DIR}/run.sh" --mp4 "$@"
