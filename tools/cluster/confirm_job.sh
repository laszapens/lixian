#!/bin/bash
#SBATCH --job-name=lx-confirm
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=00:25:00
#SBATCH --output=confirm-%j.log
#SBATCH --error=confirm-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
module load compiler/gcc/12.2.0
module load anaconda3/2023.09
export PYTHONPATH="$PWD/artifacts/python${PYTHONPATH:+:$PYTHONPATH}"
python3 tools/validate_uci.py --engine integer/lixian --network artifacts/nnue-residual.bin --out artifacts/uci-regressions.json
python3 tools/research_confirm.py --candidate integer/lixian --candidate-net artifacts/nnue-residual.bin --candidate-weight 100 --baseline baseline/lixian --pairs 32 --ms 500 --workers 8 --max-plies 600 --holdout-seed 871934 --out artifacts/results/holdout-vs-original
python3 tools/research_confirm.py --candidate integer/lixian --candidate-net artifacts/nnue-residual.bin --candidate-weight 100 --baseline "$HOME/lixian-cloud/stockfish_local" --stockfish-elo 2100 --pairs 16 --ms 500 --workers 8 --max-plies 600 --holdout-seed 419227 --out artifacts/results/sf15-2100
printf 'finished='; date -Is
