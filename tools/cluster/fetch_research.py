#!/usr/bin/env python3
"""Fetch only this research run's receipts; never starts or cancels a job."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import time

ROOT=Path(__file__).resolve().parents[2]
HOST=os.environ.get("LX_SSH_HOST")
KEY=os.environ.get("LX_SSH_KEY")
PORT=os.environ.get("LX_SSH_PORT", "22")
REMOTE=os.environ.get("LX_REMOTE_DIR", "lixian-research-20261113")
if not (HOST and KEY):
    raise SystemExit("Set LX_SSH_HOST and LX_SSH_KEY before running.")

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--artifacts',action='store_true')
    args=parser.parse_args()
    ssh=['ssh','-i',KEY,'-p',PORT,'-o','BatchMode=yes','-o','ConnectTimeout=15',HOST]
    code='''module load anaconda3/2023.09 >/dev/null 2>&1
python3 - <<'PY'
from pathlib import Path
import subprocess,json
root=Path.home()/'lixian-research-20261113'
jobs=subprocess.check_output(['squeue','-u',str(subprocess.check_output(['whoami'],text=True).strip()),'-h','-o','%i|%j|%T|%M|%C|%R'],text=True).strip().splitlines()
results={p.name:json.loads(p.read_text()) for p in (root/'artifacts/results').glob('*.summary.json')}
logs={str(p.relative_to(root)):'\\n'.join(p.read_text(errors='replace').splitlines()[-5:]) for p in (root/'artifacts').glob('*residual.log')}
print(json.dumps({'jobs':jobs,'results':results,'logs':logs}))
PY'''
    run=subprocess.run(ssh+[code],text=True,capture_output=True,timeout=45)
    if run.returncode:
        raise RuntimeError(run.stderr)
    state=json.loads(run.stdout)
    state['fetched_at']=time.strftime('%Y-%m-%dT%H:%M:%S%z')
    out=ROOT/'artifacts'/'cloud-research-status.json'
    out.write_text(json.dumps(state,indent=2,ensure_ascii=False))
    print(json.dumps(state,indent=2,ensure_ascii=False))
    if args.artifacts:
        cmd='cd ~/'+REMOTE+' && tar czf artifacts/receipts.tar.gz artifacts/results artifacts/*residual.log artifacts/train-compact.log artifacts/regressions.log artifacts/perft.log artifacts/integer-check.log artifacts/quantization.json artifacts/uci-regressions.json research-*.log research-*.err validation-*.log validation-*.err search-*.log search-*.err residual-*.log residual-*.err integer-*.log integer-*.err confirm-*.log confirm-*.err strongcore-*.log strongcore-*.err'
        subprocess.run(ssh+[cmd],check=True,timeout=45)
        subprocess.run(['scp','-i',KEY,'-P',PORT,'-o','BatchMode=yes',HOST+':'+REMOTE+'/artifacts/receipts.tar.gz',str(ROOT/'artifacts')],check=True,timeout=45)

if __name__=='__main__':main()
