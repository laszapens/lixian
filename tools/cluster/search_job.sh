#!/bin/bash
#SBATCH --job-name=lx-search
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=00:30:00
#SBATCH --output=search-%j.log
#SBATCH --error=search-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
mkdir -p artifacts/tmp
export TMPDIR="$PWD/artifacts/tmp"
module load compiler/gcc/12.2.0
module load anaconda3/2023.09
export PYTHONPATH="$PWD/artifacts/python${PYTHONPATH:+:$PYTHONPATH}"
make -C search-candidate -j4 CXXFLAGS='-std=c++20 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' CFLAGS='-std=c11 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' LDFLAGS='-pthread'
python3 tools/research_match.py --candidate search-candidate/lixian --baseline ./lixian --pairs 32 --ms 200 --workers 8 --out artifacts/results/search-ordering
python3 tools/research_match.py --candidate search-candidate/lixian --baseline baseline/lixian --pairs 32 --ms 300 --workers 8 --out artifacts/results/search-vs-original
printf 'finished='; date -Is
