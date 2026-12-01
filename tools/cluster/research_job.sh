#!/bin/bash
#SBATCH --job-name=lx-repair
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=01:00:00
#SBATCH --output=research-%j.log
#SBATCH --error=research-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
mkdir -p artifacts/tmp
export TMPDIR="$PWD/artifacts/tmp"
export OMP_NUM_THREADS=16
export OMP_PROC_BIND=close
printf 'job=%s host=%s cpus=%s started=' "$SLURM_JOB_ID" "$(hostname)" "$SLURM_CPUS_PER_TASK"
date -Is
g++ -std=c++14 -O2 -fopenmp tests/trainer_gradient.cpp -o artifacts/trainer-gradient
./artifacts/trainer-gradient
g++ -std=c++14 -O3 -march=native -fopenmp tools/nnue/trainer.cpp -o artifacts/trainer
sha256sum tools/nnue/trainer.cpp artifacts/trainer
./artifacts/trainer --data "$HOME/lixian-cloud/data" --out artifacts/nnue-corrected.bin --threads 16 --epochs 8 --batch 1024 --max-samples 500000 --validation-samples 50000 --lr 0.001 --seed 20261113
sha256sum artifacts/nnue-corrected.bin
printf 'training_finished='; date -Is
