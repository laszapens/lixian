#!/usr/bin/env python3
"""Wait for this run's existing jobs; never submits work or changes resources."""
import json
import os
from pathlib import Path
import subprocess
import time

ROOT=Path(__file__).resolve().parents[2]
ids=os.environ.get("LX_JOB_IDS", "")
host=os.environ.get("LX_SSH_HOST")
port=os.environ.get("LX_SSH_PORT", "22")
key=os.environ.get("LX_SSH_KEY")
if not (ids and host and key):
    raise SystemExit("Set LX_JOB_IDS, LX_SSH_HOST and LX_SSH_KEY before running.")
ssh=['ssh','-i',key,'-p',port,'-o','BatchMode=yes','-o','ConnectTimeout=15',host]
last=None
for attempt in range(70):
    result=subprocess.run(ssh+["squeue -h -j "+ids+" -o '%i|%T|%M|%C|%R'"],text=True,capture_output=True,timeout=25)
    if result.returncode:
        print('Temporary status connection failure',flush=True)
    else:
        state=result.stdout.strip()
        if state != last:
            print(state or 'NO_ACTIVE_RESEARCH_JOBS',flush=True)
            last=state
        if not state:
            receipt=subprocess.run(ssh+["sacct -j "+ids+" --format=JobID,JobName,State,ExitCode,Elapsed,AllocCPUS,CPUTimeRAW -P"],text=True,capture_output=True,timeout=25)
            (ROOT/'artifacts'/'final-accounting.txt').write_text(receipt.stdout)
            print(receipt.stdout,flush=True)
            break
    time.sleep(25)
else:
    raise SystemExit('Wait reached its limit; inspect existing jobs explicitly.')
