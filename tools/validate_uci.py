#!/usr/bin/env python3
import argparse
import json
import os
from pathlib import Path
import queue
import subprocess
import threading
import time

ap=argparse.ArgumentParser()
ap.add_argument('--engine',required=True)
ap.add_argument('--network',required=True)
ap.add_argument('--out',required=True)
args=ap.parse_args()
env=dict(os.environ,LIXIAN_NNUE=str(Path(args.network).resolve()),LIXIAN_NNUE_WEIGHT='50')
proc=subprocess.Popen([args.engine],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,bufsize=1,env=env)
lines=queue.Queue()
def read():
    for line in proc.stdout: lines.put(line.strip())
threading.Thread(target=read,daemon=True).start()
def send(text): proc.stdin.write(text+'\n');proc.stdin.flush()
def until(prefix,seconds=10):
    out=[];end=time.monotonic()+seconds
    while True:
        line=lines.get(timeout=max(.001,end-time.monotonic()));out.append(line)
        if line.startswith(prefix): return out
checks={}
try:
    send('uci');checks['uci']=until('uciok')
    send('setoption name Threads value 2')
    send('setoption name Hash value 32')
    send('setoption name Book value false')
    send('isready');ready=until('readyok')
    assert any('nnue_loaded 1 nnue_weight 50' in l for l in ready),ready
    checks['weight_survives_reconfigure']=ready
    send('setoption name NNUEWeight value 25')
    send('setoption name Hash value 64')
    send('isready');ready=until('readyok')
    assert any('nnue_loaded 1 nnue_weight 25' in l for l in ready),ready
    checks['uci_weight_survives_hash']=ready
    send('position startpos moves g1f3 g8f6 f3g1 f6g8')
    send('go depth 5');checks['legal_history_search']=until('bestmove')[-2:]
    for i in range(10):
        send('position startpos');send('go infinite');send('stop')
        until('bestmove',seconds=3)
    checks['immediate_stop_cycles']=10
    print(json.dumps(checks,indent=2))
    Path(args.out).write_text(json.dumps(checks,indent=2))
finally:
    try:
        send('quit');proc.wait(timeout=3)
    except Exception:
        proc.kill();proc.wait()
