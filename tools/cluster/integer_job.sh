#!/bin/bash
#SBATCH --job-name=lx-integer
#SBATCH --partition=xahctest
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=16
#SBATCH --time=00:30:00
#SBATCH --output=integer-%j.log
#SBATCH --error=integer-%j.err
set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
mkdir -p artifacts/tmp
export TMPDIR="$PWD/artifacts/tmp"
module load compiler/gcc/12.2.0
module load anaconda3/2023.09
export PYTHONPATH="$PWD/artifacts/python${PYTHONPATH:+:$PYTHONPATH}"
flags='-std=c++20 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG -DLIXIAN_L1=64 -DLIXIAN_L2=16 -DLIXIAN_RESIDUAL'
make -C integer -j4 CXXFLAGS="$flags -DLIXIAN_QUANTIZED" CFLAGS='-std=c11 -O3 -march=x86-64 -mavx2 -mfma -DNDEBUG' LDFLAGS='-pthread' check all > artifacts/integer-check.log
for mode in residual integer; do
    extra=''; if test "$mode" = integer; then extra=-DLIXIAN_QUANTIZED; fi
    g++ $flags $extra -I"$mode/src" integer/tests/nnue_probe.cpp "$mode"/build/{bitboard,position,movegen,eval,nnue}.o -o artifacts/probe-$mode
    ./artifacts/probe-$mode artifacts/nnue-residual.bin > artifacts/probe-$mode.scores 2> artifacts/probe-$mode.bench
done
python3 - <<'PY'
from pathlib import Path
import json,statistics
root=Path('artifacts')
a=list(map(int,(root/'probe-residual.scores').read_text().split()))
b=list(map(int,(root/'probe-integer.scores').read_text().split()))
assert len(a)==len(b)==4096
d=sorted(abs(x-y) for x,y in zip(a,b))
report={'positions':len(a),'max_cp_error':max(d),'mean_cp_error':statistics.mean(d),'p99_cp_error':d[int(len(d)*.99)],'float':(root/'probe-residual.bench').read_text(),'integer':(root/'probe-integer.bench').read_text()}
(root/'quantization.json').write_text(json.dumps(report,indent=2));print(json.dumps(report),flush=True)
assert report['p99_cp_error']<=3 and report['max_cp_error']<=10
PY
python3 tools/research_match.py --candidate integer/lixian --candidate-net artifacts/nnue-residual.bin --candidate-weight 50 --baseline search-candidate/lixian --pairs 32 --ms 300 --workers 8 --out artifacts/results/integer50
python3 tools/research_match.py --candidate integer/lixian --candidate-net artifacts/nnue-residual.bin --candidate-weight 100 --baseline search-candidate/lixian --pairs 16 --ms 1000 --workers 8 --out artifacts/results/integer100-long
printf 'finished='; date -Is
