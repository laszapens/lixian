#!/bin/bash
#SBATCH --job-name=lx-validate
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=00:50:00
#SBATCH --output=validation-%j.log
#SBATCH --error=validation-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
mkdir -p artifacts/tmp artifacts/results baseline compact
export TMPDIR="$PWD/artifacts/tmp"
module load compiler/gcc/12.2.0
module load anaconda3/2023.09
export PYTHONPATH="$PWD/artifacts/python${PYTHONPATH:+:$PYTHONPATH}"
export OMP_NUM_THREADS=16
export OMP_PROC_BIND=close
printf 'job=%s host=%s cpus=%s started=' "$SLURM_JOB_ID" "$(hostname)" "$SLURM_CPUS_PER_TASK"
date -Is
if ! grep -qw avx2 /proc/cpuinfo || ! grep -qw fma /proc/cpuinfo; then
    printf 'Required AVX2/FMA features are unavailable\n' >&2
    exit 1
fi
make -j4 CXXFLAGS='-std=c++20 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' CFLAGS='-std=c11 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' LDFLAGS='-pthread' lixian perft
./perft > artifacts/perft.log
core='build/bitboard.o build/position.o build/movegen.o build/eval.o build/nnue.o build/search.o build/tbprobe_glue.o build/third_party/fathom/tb_glue.o build/third_party/fathom/tbprobe.o'
g++ -std=c++20 -O2 -Isrc tests/research_regressions.cpp $core -pthread -o artifacts/research-regressions
./artifacts/research-regressions artifacts/nnue-corrected.bin > artifacts/regressions.log
make -C baseline -j4 CXXFLAGS='-std=c++20 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' CFLAGS='-std=c11 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' LDFLAGS='-pthread'
python3 tools/research_match.py --candidate ./lixian --baseline baseline/lixian --pairs 16 --ms 150 --workers 8 --out artifacts/results/hce-repair
python3 tools/research_match.py --candidate ./lixian --candidate-net artifacts/nnue-corrected.bin --candidate-weight 50 --baseline ./lixian --pairs 16 --ms 150 --workers 8 --out artifacts/results/nnue256
make -C compact -j4 CXXFLAGS='-std=c++20 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG -DLIXIAN_L1=64 -DLIXIAN_L2=16' CFLAGS='-std=c11 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' LDFLAGS='-pthread'
g++ -std=c++14 -O3 -march=x86-64 -mavx2 -mfma -fopenmp -DLIXIAN_L1=64 -DLIXIAN_L2=16 tools/nnue/trainer.cpp -o artifacts/trainer-compact
./artifacts/trainer-compact --data "$HOME/lixian-cloud/data" --out artifacts/nnue-compact.bin --threads 16 --epochs 10 --batch 1024 --max-samples 2000000 --validation-samples 50000 --lr 0.001 --seed 20261113 > artifacts/train-compact.log
python3 tools/research_match.py --candidate compact/lixian --candidate-net artifacts/nnue-compact.bin --candidate-weight 50 --baseline ./lixian --pairs 16 --ms 150 --workers 8 --out artifacts/results/nnue64
sha256sum lixian baseline/lixian compact/lixian artifacts/nnue-corrected.bin artifacts/nnue-compact.bin
printf 'finished='; date -Is
