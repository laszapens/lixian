#!/usr/bin/env bash
# End-to-end reproducible training, high-precision export, and validation pipeline
# for Lixian 2.0 (LXNN3, HL=512, QA=1024, QB=2048).
#
# Environment overrides (all optional):
#   WORK_DIR      Working directory for datasets, checkpoints, logs (default: ./artifacts/lxnn3_run)
#   PARQUET_DIR   Directory with Lichess/chess-position-evaluations *.parquet files (CC0-1.0)
#   OPENINGS_EPD  Opening book EPD for self-play seeding
#   THREADS       CPU threads for datagen and training (default: nproc)
#   HL            Hidden layer size (default: 512)
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK_DIR="${WORK_DIR:-$REPO_ROOT/artifacts/lxnn3_run}"
PARQUET_DIR="${PARQUET_DIR:-$WORK_DIR/raw_parquet}"
OPENINGS_EPD="${OPENINGS_EPD:-$REPO_ROOT/data/gambits.txt}"
THREADS="${THREADS:-$(nproc 2>/dev/null || echo 16)}"
HL="${HL:-512}"

mkdir -p "$WORK_DIR"/{lichess_v2,selfplay_v2,weights,logs}

echo "=== [1/6] Build engine, trainer_v3, datagen_v2, verify_quant_gate, v2_tests (HL=$HL) ==="
make -C "$REPO_ROOT" -j"$THREADS" CPPFLAGS="-DLIXIAN_HL=$HL" all trainer-v3 datagen-v2 verify-quant check

echo "=== [2/6] Verify analytic vs finite-difference gradients ==="
"$REPO_ROOT/build/trainer-v3" --check-grad

echo "=== [3/6] Convert public Lichess CC0-1.0 parquet evaluations -> 32B .v2 shards ==="
if compgen -G "$PARQUET_DIR/*.parquet" >/dev/null; then
  python3 "$REPO_ROOT/tools/nnue/convert_lichess_parquet.py" \
    --input "$PARQUET_DIR" \
    --out-dir "$WORK_DIR/lichess_v2" \
    --min-depth 18 \
    --max-cp 3000 \
    --max-mate 0 \
    --skip-check \
    --workers "$THREADS"
else
  echo "INFO: No *.parquet files in $PARQUET_DIR."
  echo "      Download CC0 shards from https://huggingface.co/datasets/Lichess/chess-position-evaluations"
  echo "      into $PARQUET_DIR, then re-run this script."
fi

echo "=== [4/6] Generate in-process self-play true-WDL .v2 shards ==="
SEED_NET="${SEED_NET:-$REPO_ROOT/tools/nnue/weights/nnue-v3.bin}"
if [[ -f "$SEED_NET" ]]; then
  "$REPO_ROOT/build/datagen-v2" \
    --net "$SEED_NET" \
    --books "$OPENINGS_EPD" \
    --out "$WORK_DIR/selfplay_v2" \
    --threads "$THREADS" \
    --positions 2000000 \
    --nodes-min 5000 \
    --nodes-max 8000 \
    --aggression 100 \
    --hash 16 \
    --minutes 60
fi

echo "=== [5/6] Train LXNN3 Stage-1 model (AdamW + cosine LR + WDL/cp power-2.5 loss) ==="
DATA_INPUTS=""
[[ -n "$(ls -A "$WORK_DIR/lichess_v2"/*.v2 2>/dev/null || true)" ]] && DATA_INPUTS="$WORK_DIR/lichess_v2"
if [[ -n "$(ls -A "$WORK_DIR/selfplay_v2"/*.v2 2>/dev/null || true)" ]]; then
  DATA_INPUTS="${DATA_INPUTS:+$DATA_INPUTS,}$WORK_DIR/selfplay_v2"
fi

if [[ -z "$DATA_INPUTS" ]]; then
  echo "No .v2 shards found yet; stopping after build & gradient verification."
  exit 0
fi

"$REPO_ROOT/build/trainer-v3" \
  --data "$DATA_INPUTS" \
  --format v2 \
  --out "$WORK_DIR/weights/nnue-v3-stage1.bin" \
  --ckpt-out "$WORK_DIR/weights/nnue-v3-stage1.ckpt" \
  --epochs 14 \
  --batch 16384 \
  --lr 0.0025 \
  --lr-min 0.00002 \
  --wd 0.001 \
  --lambda 0.70 \
  --loss-power 2.5 \
  --val-samples 200000 \
  --max-ram-samples 65000000 \
  --threads "$THREADS" \
  | tee "$WORK_DIR/logs/train_stage1.log"

echo "=== [6/6] Re-export high-precision QA=1024/QB=2048 weights & run 4,096-pos quantization gate ==="
python3 "$REPO_ROOT/tools/nnue/export_hq_lxnn3.py" \
  "$WORK_DIR/weights/nnue-v3-stage1.ckpt" \
  "$WORK_DIR/weights/nnue-v3-hq.bin" \
  --qa 1024 --qb 2048

"$REPO_ROOT/build/verify-quant" \
  "$WORK_DIR/weights/nnue-v3-stage1.ckpt" \
  "$WORK_DIR/weights/nnue-v3-hq.bin" \
  4096

sha256sum "$WORK_DIR/weights/nnue-v3-hq.bin"
echo "=== DONE: High-precision LXNN3 weight verified at $WORK_DIR/weights/nnue-v3-hq.bin ==="
