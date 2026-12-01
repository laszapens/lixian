#!/usr/bin/env python3
"""Lixian Strong: an explicitly attributed Stockfish core with bounded style choice.

SPDX-License-Identifier: GPL-3.0-or-later
"""
import os
from pathlib import Path
import sys
import threading

import chess
import chess.engine

ROOT=Path(__file__).resolve().parents[1]
DEFAULT_CORE=ROOT/'artifacts/stockfish19/stockfish/stockfish-linux-x86-64-universal'
VALUES={chess.PAWN:100,chess.KNIGHT:320,chess.BISHOP:330,chess.ROOK:500,chess.QUEEN:900,chess.KING:0}


def attack_preference(board,move):
    mover=board.turn
    before=sum(len(board.pieces(p,mover))*v-len(board.pieces(p,not mover))*v for p,v in VALUES.items())
    next_board=board.copy(stack=False)
    next_board.push(move)
    king=next_board.king(not mover)
    if king is None:return -1e9
    ring=chess.SquareSet(chess.BB_KING_ATTACKS[king])|chess.SquareSet.from_square(king)
    pressure=sum(len(next_board.attackers(mover,square)) for square in ring)
    after=sum(len(next_board.pieces(p,mover))*v-len(next_board.pieces(p,not mover))*v for p,v in VALUES.items())
    score=pressure*8+(18 if next_board.is_check() else 0)
    score+=max(-40,min(40,(before-after)/12))
    score+=4 if board.is_capture(move) else 0
    return score


def choose_line(board,infos,aggression,tolerance):
    lines=[x for x in infos if x.get('pv') and x['pv'][0] in board.legal_moves and x.get('score') is not None]
    if not lines:return None
    # Only compare complete lines at a common depth; a partial MultiPV iteration
    # must not promote a shallower alternative over the main line.
    main=next((x for x in lines if x.get('multipv',1)==1),lines[0])
    depth=main.get('depth',0)
    same=[x for x in lines if x.get('depth',0)==depth and not x.get('upperbound') and not x.get('lowerbound')]
    if not same:return main
    main_score=main['score'].pov(board.turn)
    if main_score.is_mate() or aggression<=100:return main
    best_cp=max(x['score'].pov(board.turn).score(mate_score=100000) for x in same)
    if any(x['score'].pov(board.turn).is_mate() for x in same):
        return max(same,key=lambda x:x['score'].pov(board.turn).score(mate_score=100000))
    allowance=max(0,min(40,tolerance))*min(1.0,max(0,aggression-100)/40)
    eligible=[x for x in same if best_cp-x['score'].pov(board.turn).score()<=allowance]
    # Evaluation distance is a bound on reported scores, not a tactical guarantee.
    return max(eligible,key=lambda x:(attack_preference(board,x['pv'][0]),x['score'].pov(board.turn).score()))


class Adapter:
    def __init__(self):
        self.board=chess.Board()
        self.options={'Threads':1,'Hash':256,'Aggression':140,'StyleTolerance':20,'Contempt':0,'Book':False,'NNUEWeight':100}
        self.core=None
        self.worker=None
        self.active=None
        self.lock=threading.Lock()
        self.output_lock=threading.Lock()
        self.stop_event=threading.Event()
        self.game_id=object()

    def emit(self,text):
        with self.output_lock:print(text,flush=True)

    def ensure_core(self):
        if self.core is None:
            path=Path(os.environ.get('LIXIAN_STRONG_CORE',str(DEFAULT_CORE)))
            self.core=chess.engine.SimpleEngine.popen_uci(str(path),timeout=15)
            self.core.configure({'Threads':self.options['Threads'],'Hash':self.options['Hash'],
                                 'UCI_LimitStrength':False,'Skill Level':20})
            self.emit('info string core '+self.core.id.get('name','unknown')+'; attribution Stockfish developers')
            tb=os.environ.get('LIXIAN_SYZYGY')
            if tb and 'SyzygyPath' in self.core.options:self.core.configure({'SyzygyPath':tb})

    def stop(self):
        self.stop_event.set()
        with self.lock:
            if self.active is not None:self.active.stop()
        if self.worker is not None:
            self.worker.join(timeout=15)
            if self.worker.is_alive():raise RuntimeError('core did not stop')
            self.worker=None

    def limits(self,tokens):
        values={};i=0
        while i<len(tokens):
            token=tokens[i]
            if token in ('movetime','wtime','btime','winc','binc','movestogo','depth','nodes') and i+1<len(tokens):
                values[token]=max(0,int(tokens[i+1]));i+=2
            else:i+=1
        limit=chess.engine.Limit()
        if 'movetime' in values:limit.time=max(.001,values['movetime']*.00095)
        for key,field in [('wtime','white_clock'),('btime','black_clock'),('winc','white_inc'),('binc','black_inc')]:
            if key in values:setattr(limit,field,values[key]/1000)
        for key,field in [('movestogo','remaining_moves'),('depth','depth'),('nodes','nodes')]:
            if key in values:setattr(limit,field,values[key])
        if not values and 'infinite' not in tokens and 'ponder' not in tokens:limit.time=1
        return limit

    def search(self,tokens):
        self.stop();self.ensure_core();self.stop_event.clear()
        board=self.board.copy(stack=True);limit=self.limits(tokens)
        aggression=self.options['Aggression'];tolerance=self.options['StyleTolerance']
        def work():
            best=None
            try:
                multipv=1 if aggression<=100 or tolerance<=0 else 3
                with self.core.analysis(board,limit,multipv=multipv,game=self.game_id,info=chess.engine.INFO_ALL) as analysis:
                    with self.lock:
                        self.active=analysis
                        if self.stop_event.is_set():analysis.stop()
                    for _ in analysis:
                        if self.stop_event.is_set():analysis.stop()
                    best=choose_line(board,analysis.multipv,aggression,tolerance)
                if best:
                    score=best['score'].pov(board.turn)
                    score_text='mate '+str(score.mate()) if score.is_mate() else 'cp '+str(score.score())
                    pv=' '.join(m.uci() for m in best['pv'])
                    self.emit('info depth {} score {} nodes {} time {} pv {}'.format(best.get('depth',0),score_text,best.get('nodes',0),int(best.get('time',0)*1000),pv))
                    self.emit('bestmove '+best['pv'][0].uci())
                else:
                    legal=next(iter(board.legal_moves),None)
                    self.emit('bestmove '+(legal.uci() if legal else '0000'))
            except Exception as exc:
                self.emit('info string ERROR '+str(exc).replace('\n',' '))
                # An engine failure is visible; do not silently advertise a random
                # fallback as the result of a completed strong search.
                self.emit('bestmove 0000')
            finally:
                with self.lock:self.active=None
        self.worker=threading.Thread(target=work,name='lixian-strong-search')
        self.worker.start()

    def command(self,line):
        words=line.split()
        if not words:return True
        cmd=words[0]
        if cmd=='uci':
            self.emit('id name Lixian Strong / Stockfish core (离弦强核)')
            self.emit('id author Lixian strategy; Stockfish developers (core)')
            for name,default,lo,hi in [('Threads',1,1,64),('Hash',256,16,4096),('Aggression',140,50,250),('StyleTolerance',20,0,40)]:
                self.emit(f'option name {name} type spin default {default} min {lo} max {hi}')
            self.emit('uciok')
        elif cmd=='isready':
            self.ensure_core();self.core.ping();self.emit('readyok')
        elif cmd=='setoption':
            self.stop()
            if 'value' in words:
                i=words.index('value');name=' '.join(words[2:i]);value=' '.join(words[i+1:])
                bounds={'Threads':(1,64),'Hash':(16,4096),'Aggression':(50,250),'StyleTolerance':(0,40)}
                if name in bounds:
                    lo,hi=bounds[name];self.options[name]=max(lo,min(hi,int(value)))
                    if self.core and name in ('Threads','Hash'):self.core.configure({name:self.options[name]})
        elif cmd=='position':
            self.stop()
            if words[1]=='startpos':board=chess.Board();i=2
            elif words[1]=='fen':board=chess.Board(' '.join(words[2:8]));i=8
            else:raise ValueError('unsupported position')
            if i<len(words) and words[i]=='moves':
                for move in words[i+1:]:board.push_uci(move)
            self.board=board
        elif cmd=='ucinewgame':
            self.stop();self.board=chess.Board();self.game_id=object()
        elif cmd=='go':self.search(words[1:])
        elif cmd=='stop':self.stop()
        elif cmd=='quit':return False
        return True

    def run(self):
        try:
            for line in sys.stdin:
                try:
                    if not self.command(line.strip()):break
                except Exception as exc:self.emit('info string ERROR '+str(exc).replace('\n',' '))
        finally:
            self.stop()
            if self.core:self.core.quit()

if __name__=='__main__':Adapter().run()
