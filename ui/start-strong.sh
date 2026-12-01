#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd -- "$(dirname -- "$0")/.." && pwd)
export LIXIAN_ENGINE="$ROOT/run-strong.sh"
cd "$ROOT"
exec node ui/server.mjs
