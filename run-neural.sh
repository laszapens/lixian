#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
NET=${LIXIAN_NNUE:-"$ROOT/tools/nnue/weights/nnue-residual.bin"}
if [ ! -r "$NET" ] || [ ! -x "$ROOT/lixian-neural" ]; then
    printf '%s\n' 'Missing neural engine or residual checkpoint; see tools/nnue/README.md.' >&2
    exit 1
fi
export LIXIAN_NNUE="$NET"
export LIXIAN_NNUE_WEIGHT=${LIXIAN_NNUE_WEIGHT:-100}
if [ -z "${LIXIAN_SYZYGY:-}" ] && [ -d "$ROOT/../lixian/syzygy" ]; then
    export LIXIAN_SYZYGY="$ROOT/../lixian/syzygy"
fi
cd "$ROOT"
exec "$ROOT/lixian-neural" "$@"
