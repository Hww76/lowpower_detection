#!/usr/bin/env bash
# lpd_client 启动脚本
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CLIENT_BIN="${ROOT_DIR}/build/lpd_client"

usage() {
    cat <<'EOF'
usage: ./scripts/run.sh [host] [port] [output_dir]

Start lpd_client to receive MP4 files from lowpower_detection.

Defaults:
  host       127.0.0.1
  port       19100
  output_dir ./received

Examples:
  ./scripts/run.sh
  ./scripts/run.sh 192.168.10.10
  ./scripts/run.sh 192.168.1.100 19101 ./clips
EOF
}

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
    usage
    exit 0
fi

if [[ ! -x "${CLIENT_BIN}" ]]; then
    echo "missing client binary: ${CLIENT_BIN}" >&2
    echo "build first with: cmake -S . -B build && cmake --build build -j" >&2
    exit 2
fi

HOST="${1:-127.0.0.1}"
PORT="${2:-19100}"
OUTPUT="${3:-./received}"

exec "${CLIENT_BIN}" \
    --host "${HOST}" \
    --port "${PORT}" \
    --output-dir "${OUTPUT}"
