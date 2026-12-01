#!/usr/bin/env python3
"""Exercise the isolated UI's history and archive without touching the old port."""
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import urllib.request

root=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='lixian-ui-test-') as temporary:
    directory=Path(temporary)
    log=directory/'commands.log'
    engine=directory/'mock-engine.py'
    engine.write_text('''#!/usr/bin/env python3
import sys, os
for line in sys.stdin:
    line=line.strip()
    with open(os.environ['LIXIAN_TEST_COMMANDS'],'a') as f:f.write(line+'\\n')
    if line=='uci':print('uciok',flush=True)
    elif line=='isready':print('readyok',flush=True)
    elif line.startswith('go '):print('bestmove e7e5',flush=True)
    elif line=='quit':break
''')
    engine.chmod(0o700)
    with socket.socket() as s:
        s.bind(('127.0.0.1',0));port=s.getsockname()[1]
    proc=subprocess.Popen(['node',str(root/'ui/server.mjs')],cwd=root,
                          env=dict(os.environ,PORT=str(port),LIXIAN_ENGINE=str(engine),LIXIAN_TEST_COMMANDS=str(log)),
                          stdout=subprocess.DEVNULL,stderr=subprocess.PIPE,text=True)
    base='http://127.0.0.1:'+str(port)
    def post(path,payload):
        request=urllib.request.Request(base+path,data=json.dumps(payload).encode(),headers={'Content-Type':'application/json'})
        with urllib.request.urlopen(request,timeout=4) as response:return json.load(response)
    try:
        for _ in range(50):
            try:
                with urllib.request.urlopen(base+'/api/health',timeout=.3) as response:json.load(response)
                break
            except Exception:time.sleep(.05)
        game=post('/api/new',{'humanColor':'white','movetime':100})
        state=post('/api/move',{'id':game['id'],'move':'e2e4'})
        assert [m['uci'] for m in state['history']]==['e2e4','e7e5']
        assert 'position startpos moves e2e4' in log.read_text().splitlines()
        saved=root/'ui/games'/(game['id']+'.json')
        assert json.loads(saved.read_text())['moves']==['e2e4','e7e5']
        assert (saved.with_suffix('.pgn')).is_file()
        post('/api/close',{'id':game['id']})
        assert saved.exists()
        saved.unlink();saved.with_suffix('.pgn').unlink()
        print('PASS full UCI move history and persistent JSON/PGN archive')
    finally:
        proc.terminate();proc.wait(timeout=5)
