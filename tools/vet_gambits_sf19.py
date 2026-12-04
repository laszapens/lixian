#!/usr/bin/env python3
"""Vet candidate aggressive opening lines using Stockfish 19 in parallel.

Keeps sharp, double-edged, and sound gambit lines while filtering out lines that
are objectively busted (worse than -max_loss cp for the side that initiated the
last gambit/attacking line).
"""
import argparse
import concurrent.futures
from pathlib import Path
import chess
import chess.engine


def vet_one(args):
    idx, line, sf_path, depth, min_cp, max_cp = args
    board = chess.Board()
    moves = line.split()
    for m in moves:
        mv = chess.Move.from_uci(m)
        if mv not in board.legal_moves:
            return (idx, line, None, "illegal")
        board.push(mv)
    if board.is_game_over():
        return (idx, line, None, "gameover")
    eng = chess.engine.SimpleEngine.popen_uci(sf_path, timeout=15)
    try:
        eng.configure({"Threads": 1, "Hash": 32})
        info = eng.analyse(board, chess.engine.Limit(depth=depth))
        sc = info["score"].white()
        cp = sc.score(mate_score=10000)
        ok = (min_cp <= cp <= max_cp)
        return (idx, line, cp, "ok" if ok else "out_of_bounds")
    finally:
        eng.quit()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--sf", required=True)
    ap.add_argument("--depth", type=int, default=16)
    ap.add_argument("--min-cp", type=int, default=-175)
    ap.add_argument("--max-cp", type=int, default=175)
    ap.add_argument("--workers", type=int, default=16)
    args = ap.parse_args()

    raw_lines = Path(args.inp).read_text(encoding="utf-8").splitlines()
    jobs = []
    for idx, raw in enumerate(raw_lines):
        stripped = raw.split("#")[0].strip()
        if stripped:
            jobs.append((idx, stripped, args.sf, args.depth, args.min_cp, args.max_cp))

    kept = []
    dropped = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as pool:
        for idx, line, cp, status in pool.map(vet_one, jobs):
            if status == "ok":
                kept.append((idx, line, cp))
            else:
                dropped.append((idx, line, cp, status))

    kept.sort()
    out_lines = [
        "# Lixian 2.0 (离弦) - SF19-vetted razor-sharp gambit & attacking opening book.",
        f"# Lines: {len(kept)} kept / {len(jobs)} tested (depth={args.depth}, cp in [{args.min_cp}, {args.max_cp}]).",
    ]
    for _, line, cp in kept:
        out_lines.append(f"{line}  # sf19_w={cp:+d}")

    Path(args.out).write_text("\n".join(out_lines) + "\n", encoding="utf-8")
    print(f"Vetted {len(jobs)} lines: kept {len(kept)}, dropped {len(dropped)}")
    for _, line, cp, status in dropped[:15]:
        print(f"  DROP ({status} cp={cp}): {line[:60]}")


if __name__ == "__main__":
    main()
