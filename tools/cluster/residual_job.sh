#!/bin/bash
#SBATCH --job-name=lx-residual
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=00:40:00
#SBATCH --output=residual-%j.log
#SBATCH --error=residual-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
mkdir -p artifacts/tmp artifacts/residual-data
export TMPDIR="$PWD/artifacts/tmp"
module load compiler/gcc/12.2.0
module load anaconda3/2023.09
export PYTHONPATH="$PWD/artifacts/python${PYTHONPATH:+:$PYTHONPATH}"
export OMP_NUM_THREADS=16
export OMP_PROC_BIND=close
flags='-std=c++20 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG -DLIXIAN_L1=64 -DLIXIAN_L2=16 -DLIXIAN_RESIDUAL'
make -C residual -j4 CXXFLAGS="$flags" CFLAGS='-std=c11 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' LDFLAGS='-pthread'
g++ $flags -fopenmp residual/tests/trainer_gradient.cpp -o artifacts/gradient-residual
./artifacts/gradient-residual
core='residual/build/bitboard.o residual/build/position.o residual/build/movegen.o residual/build/eval.o'
g++ $flags -fopenmp residual/tests/trainer_inference.cpp $core residual/build/nnue.o -o artifacts/inference-residual
./artifacts/inference-residual artifacts/inference-test.bin
rm artifacts/inference-test.bin
g++ $flags residual/tools/nnue/prepare_residual.cpp $core -o artifacts/prepare-residual
./artifacts/prepare-residual "$HOME/lixian-cloud/data" artifacts/residual-data > artifacts/prepare-residual.log
g++ $flags -fopenmp residual/tools/nnue/trainer.cpp -o artifacts/trainer-residual
./artifacts/trainer-residual --data artifacts/residual-data --out artifacts/nnue-residual.bin --threads 16 --epochs 16 --batch 1024 --max-samples 2000000 --validation-samples 50000 --lr 0.001 --seed 20261113 > artifacts/train-residual.log
python3 tools/research_match.py --candidate residual/lixian --candidate-net artifacts/nnue-residual.bin --candidate-weight 50 --baseline search-candidate/lixian --pairs 32 --ms 300 --workers 8 --out artifacts/results/residual50
python3 tools/research_match.py --candidate residual/lixian --candidate-net artifacts/nnue-residual.bin --candidate-weight 100 --baseline search-candidate/lixian --pairs 32 --ms 300 --workers 8 --out artifacts/results/residual100
printf 'finished='; date -Is
