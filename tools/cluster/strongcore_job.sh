#!/bin/bash
#SBATCH --job-name=lx-strongcore
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=00:30:00
#SBATCH --output=strongcore-%j.log
#SBATCH --error=strongcore-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
mkdir -p artifacts/tmp
export TMPDIR="$PWD/artifacts/tmp"
module load compiler/gcc/12.2.0
module load anaconda3/2023.09
unset CPATH CPLUS_INCLUDE_PATH C_INCLUDE_PATH INCLUDE_PATH
export PYTHONPATH="$PWD/artifacts/python${PYTHONPATH:+:$PYTHONPATH}"
make -C stockfish19/src -j4 build ARCH=x86-64-avx2 COMP=gcc
export LIXIAN_STRONG_CORE="$PWD/stockfish19/src/stockfish"
chmod +x strongcore/lixian_strong.py
python3 tests/strongcore_policy.py
python3 tools/strongcore_match.py --candidate strongcore/lixian_strong.py --baseline integer/lixian --baseline-net artifacts/nnue-residual.bin --baseline-weight 100 --pairs 16 --ms 300 --workers 8 --max-plies 600 --holdout-seed 109991 --out artifacts/results/strongcore-vs-neural
python3 tools/strongcore_match.py --candidate strongcore/lixian_strong.py --baseline "$HOME/lixian-cloud/stockfish_local" --stockfish-elo 2100 --pairs 16 --ms 500 --workers 8 --max-plies 600 --holdout-seed 419227 --out artifacts/results/strongcore-vs-2100
sha256sum stockfish19/src/stockfish stockfish19/src/nn-1a298aa575a0.nnue strongcore/lixian_strong.py
printf 'finished=';date -Is
