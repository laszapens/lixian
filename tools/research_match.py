#!/usr/bin/env python3
"""Paired, equal-budget matches with legal-move validation and complete PGNs."""
import argparse
import concurrent.futures
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import time

import chess
import chess.engine
import chess.pgn

OPENINGS = [
    'e2e4 e7e5 g1f3 b8c6 f1b5 a7a6',
    'e2e4 c7c5 g1f3 d7d6 d2d4 c5d4 f3d4 g8f6',
    'd2d4 d7d5 c2c4 e7e6 b1c3 g8f6',
    'd2d4 g8f6 c2c4 g7g6 b1c3 f8g7',
    'e2e4 e7e6 d2d4 d7d5 b1c3 g8f6',
    'e2e4 c7c6 d2d4 d7d5 b1c3 d5e4 c3e4',
    'c2c4 e7e5 b1c3 g8f6 g1f3 b8c6',
    'g1f3 d7d5 g2g3 g8f6 f1g2 e7e6',
    'e2e4 e7e5 g1f3 b8c6 f1c4 f8c5 d2d3',
    'd2d4 d7d5 c2c4 c7c6 g1f3 g8f6 b1c3',
    'e2e4 c7c5 b1c3 b8c6 g2g3 g7g6',
    'e2e4 g7g6 d2d4 f8g7 b1c3 d7d6',
    'd2d4 g8f6 c2c4 e7e6 g1f3 b7b6',
    'd2d4 g8f6 c2c4 e7e6 b1c3 f8b4',
    'e2e4 e7e5 g1f3 g8f6 f3e5 d7d6 e5f3',
    'e2e4 d7d5 e4d5 d8d5 b1c3 d5a5',
    'd2d4 d7d5 g1f3 g8f6 c1f4 e7e6',
    'e2e4 c7c5 g1f3 b8c6 f1b5 g7g6',
    'c2c4 c7c5 g1f3 g8f6 b1c3 b8c6',
    'g1f3 g8f6 c2c4 e7e6 b1c3 d7d5',
    'e2e4 e7e5 g1f3 b8c6 d2d4 e5d4 f3d4',
    'd2d4 d7d5 c2c4 d5c4 g1f3 g8f6 e2e3',
    'e2e4 c7c5 c2c3 d7d5 e4d5 d8d5',
    'd2d4 g8f6 c2c4 c7c5 d4d5 e7e6',
    'e2e4 e7e6 d2d4 d7d5 e4e5 c7c5',
    'e2e4 c7c6 d2d4 d7d5 e4e5 c8f5',
    'c2c4 g8f6 b1c3 e7e5 g1f3 b8c6',
    'g1f3 d7d5 d2d4 g8f6 c2c4 e7e6',
    'e2e4 e7e5 b1c3 g8f6 f1c4 b8c6',
    'd2d4 f7f5 c2c4 g8f6 g2g3 g7g6',
    'e2e4 d7d6 d2d4 g8f6 b1c3 g7g6',
    'd2d4 d7d5 g1f3 g8f6 e2e3 e7e6 f1d3',
]

def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def game(args, pair, candidate_white):
    board = chess.Board()
    for text in OPENINGS[pair % len(OPENINGS)].split():
        board.push_uci(text)
    if args.holdout_seed:
        import random
        randomizer = random.Random(args.holdout_seed + pair)
        for _ in range(4):
            legal = sorted(board.legal_moves, key=lambda m: m.uci())
            if not legal:
                break
            board.push(legal[randomizer.randrange(len(legal))])
    engines = []
    depths = [[], []]
    nodes = [0, 0]
    result = '*'
    error = None
    termination = 'unfinished-ply-limit'
    pgn = chess.pgn.Game.from_board(board)
    pgn.headers.update({'Event': 'Lixian paired repair validation', 'Round': str(pair+1),
                        'White': 'candidate' if candidate_white else 'baseline',
                        'Black': 'baseline' if candidate_white else 'candidate',
                        'TimeControl': '{} ms/move'.format(args.ms)})
    node = pgn.end()
    began = time.monotonic()
    try:
        for index, (binary, weight, net) in enumerate([
            (args.candidate, args.candidate_weight, args.candidate_net),
            (args.baseline, args.baseline_weight, args.baseline_net)]):
            env = dict(os.environ, LIXIAN_NNUE_WEIGHT=str(weight))
            if net:
                env['LIXIAN_NNUE'] = str(Path(net).resolve())
            else:
                env.pop('LIXIAN_NNUE', None)
            eng = chess.engine.SimpleEngine.popen_uci(str(Path(binary).resolve()), env=env, timeout=10)
            engines.append(eng)
            options = {'Threads': 1, 'Hash': 64, 'Book': False, 'Aggression': args.aggression, 'Contempt': 0}
            if 'NNUEWeight' in eng.options:
                options['NNUEWeight'] = weight
            elif weight:
                raise ValueError('weighted engine lacks explicit NNUEWeight option')
            if index == 1 and args.stockfish_elo:
                options = {'Threads': 1, 'Hash': 64, 'UCI_LimitStrength': True, 'UCI_Elo': args.stockfish_elo}
            eng.configure({k:v for k,v in options.items() if k in eng.options})
            eng.ping()
        while len(board.move_stack) < args.max_plies:
            outcome = board.outcome(claim_draw=True)
            if outcome:
                result = outcome.result()
                termination = outcome.termination.name
                break
            index = 0 if board.turn == candidate_white else 1
            played = engines[index].play(board, chess.engine.Limit(time=args.ms/1000), info=chess.engine.INFO_ALL)
            if played.move is None or played.move not in board.legal_moves:
                raise ValueError('illegal or missing move from engine {}'.format(index))
            depths[index].append(played.info.get('depth', 0))
            nodes[index] += played.info.get('nodes', 0)
            board.push(played.move)
            node = node.add_variation(played.move)
            score = played.info.get('score')
            if score:
                node.set_eval(score, played.info.get('depth'))
    except Exception as exc:
        error = '{}: {}'.format(type(exc).__name__, exc)
        termination = 'ERROR'
    finally:
        for eng in engines:
            try:
                eng.quit()
            except Exception:
                eng.close()
    pgn.headers['Result'] = result
    pgn.headers['Termination'] = termination
    score = None if result == '*' else (0.5 if result == '1/2-1/2' else float((result == '1-0') == candidate_white))
    record = {'pair':pair, 'candidate_white':candidate_white, 'result':result, 'score':score,
              'termination':termination, 'error':error, 'plies':len(board.move_stack),
              'depth_mean':[statistics.mean(x) if x else 0 for x in depths], 'nodes':nodes,
              'seconds':time.monotonic()-began}
    return record, str(pgn)

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--candidate', required=True); ap.add_argument('--baseline', required=True)
    ap.add_argument('--candidate-net'); ap.add_argument('--baseline-net')
    ap.add_argument('--candidate-weight', type=int, default=0); ap.add_argument('--baseline-weight',type=int,default=0)
    ap.add_argument('--stockfish-elo',type=int,default=0)
    ap.add_argument('--aggression',type=int,default=140)
    ap.add_argument('--holdout-seed',type=int,default=0)
    ap.add_argument('--pairs',type=int,default=16); ap.add_argument('--ms',type=int,default=100)
    ap.add_argument('--workers',type=int,default=8); ap.add_argument('--max-plies',type=int,default=360)
    ap.add_argument('--out',required=True)
    args=ap.parse_args()
    records=[]
    Path(args.out).parent.mkdir(parents=True,exist_ok=True)
    started=time.time()
    with open(args.out+'.pgn','w') as pg, open(args.out+'.jsonl','w') as jl:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as pool:
            futures=[pool.submit(game,args,pair,color) for pair in range(args.pairs) for color in (True,False)]
            for future in concurrent.futures.as_completed(futures):
                row,pgn=future.result(); records.append(row)
                pg.write(pgn+'\n\n'); pg.flush()
                jl.write(json.dumps(row)+'\n'); jl.flush()
                print(json.dumps(row),flush=True)
    pairs=[]
    for pair in range(args.pairs):
        rows=[r for r in records if r['pair']==pair]
        if len(rows)==2 and all(r['score'] is not None for r in rows):
            pairs.append(sum(r['score'] for r in rows)/2)
    mean=statistics.mean(pairs) if pairs else None
    se=statistics.stdev(pairs)/math.sqrt(len(pairs)) if len(pairs)>1 else None
    ci=[max(0,mean-2.1*se),min(1,mean+2.1*se)] if se is not None else None
    summary={'config':vars(args),'candidate_sha256':sha(args.candidate),'baseline_sha256':sha(args.baseline),
             'candidate_net_sha256':sha(args.candidate_net) if args.candidate_net else None,
             'complete_pairs':len(pairs),'games':len(records),'wins':sum(r['score']==1 for r in records),
             'draws':sum(r['score']==0.5 for r in records),'losses':sum(r['score']==0 for r in records),
             'unfinished':sum(r['score'] is None for r in records),'errors':sum(r['error'] is not None for r in records),
             'paired_score':mean,'approx_95pct_pair_ci':ci,'seconds':time.time()-started,
             'rating_note':'Relative paired smoke test, not a calibrated absolute Elo rating.'}
    Path(args.out+'.summary.json').write_text(json.dumps(summary,indent=2))
    print('SUMMARY '+json.dumps(summary),flush=True)
    return 1 if summary['errors'] else 0

if __name__=='__main__':
    raise SystemExit(main())
