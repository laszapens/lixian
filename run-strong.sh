#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -z "${LIXIAN_SYZYGY:-}" ] && [ -d "$ROOT/../lixian/syzygy" ]; then
    export LIXIAN_SYZYGY="$ROOT/../lixian/syzygy"
fi
cd "$ROOT"
exec python3 "$ROOT/strongcore/lixian_strong.py" "$@"
