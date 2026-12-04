#!/usr/bin/env python3
"""Parallel EPD tactical test suite runner (e.g., WAC-300) for UCI chess engines."""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import time
from typing import Dict, List, Optional, Tuple

import chess


def parse_epd_line(line: str) -> Optional[Tuple[str, str, List[str], str]]:
    """Return (epd_id, fen, bm_uci_list, op_type) where op_type is 'bm' or 'am'."""
    line = line.strip()
    if not line or line.startswith("#"):
        return None
    parts = line.split()
    if len(parts) < 5:
        return None
    fen_base = " ".join(parts[:4]) + " 0 1"
    rest = " ".join(parts[4:])

    m_id = re.search(r'\bid\s+"([^"]+)"', rest)
    epd_id = m_id.group(1) if m_id else "pos"

    op_type = "bm"
    m_op = re.search(r'\bbm\s+([^;]+);', rest)
    if not m_op:
        op_type = "am"
        m_op = re.search(r'\bam\s+([^;]+);', rest)
    if not m_op:
        return None

    board = chess.Board(fen_base)
    targets: List[str] = []
    for tok in m_op.group(1).strip().split():
        clean = tok.rstrip("+#!?")
        try:
            mv = board.parse_san(clean)
            targets.append(mv.uci())
        except Exception:
            try:
                mv = chess.Move.from_uci(clean.lower())
                if mv in board.legal_moves:
                    targets.append(mv.uci())
            except Exception:
                pass
    if not targets:
        return None
    return epd_id, fen_base, targets, op_type


def worker_run(
    chunk: List[Tuple[int, str, str, List[str], str]],
    engine_cmd: str,
    options: List[Tuple[str, str]],
    movetime_ms: int,
    depth: int,
) -> List[Tuple[int, str, bool, str, List[str]]]:
    proc = subprocess.Popen(
        [engine_cmd],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
        bufsize=1,
    )
    assert proc.stdin is not None and proc.stdout is not None

    def send(cmd: str) -> None:
        proc.stdin.write(cmd + "\n")
        proc.stdin.flush()

    def wait_for(prefix: str) -> str:
        while True:
            ln = proc.stdout.readline()
            if not ln:
                return ""
            ln = ln.strip()
            if ln.startswith(prefix):
                return ln

    send("uci")
    wait_for("uciok")
    for k, v in options:
        send(f"setoption name {k} value {v}")
    send("isready")
    wait_for("readyok")

    results: List[Tuple[int, str, bool, str, List[str]]] = []
    for idx, epd_id, fen, targets, op_type in chunk:
        send("ucinewgame")
        send("isready")
        wait_for("readyok")
        send(f"position fen {fen}")
        if depth > 0:
            send(f"go depth {depth}")
        else:
            send(f"go movetime {movetime_ms}")
        bm_line = wait_for("bestmove ")
        got = bm_line.split()[1] if len(bm_line.split()) >= 2 else "(none)"
        solved = (got in targets) if op_type == "bm" else (got not in targets)
        results.append((idx, epd_id, solved, got, targets))

    try:
        send("quit")
        proc.wait(timeout=3)
    except Exception:
        proc.kill()
    return results


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", required=True)
    ap.add_argument("--epd", required=True)
    ap.add_argument("--movetime", type=int, default=200)
    ap.add_argument("--depth", type=int, default=0)
    ap.add_argument("--workers", type=int, default=16)
    ap.add_argument("--option", action="append", default=[], help="Key=Value UCI option")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    options: List[Tuple[str, str]] = []
    for item in args.option:
        if "=" in item:
            k, v = item.split("=", 1)
            options.append((k.strip(), v.strip()))

    tasks: List[Tuple[int, str, str, List[str], str]] = []
    with open(args.epd, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            parsed = parse_epd_line(line)
            if parsed:
                tasks.append((len(tasks), *parsed))
                if args.limit and len(tasks) >= args.limit:
                    break

    t0 = time.time()
    n_workers = max(1, min(args.workers, len(tasks)))
    chunks: List[List[Tuple[int, str, str, List[str], str]]] = [[] for _ in range(n_workers)]
    for i, task in enumerate(tasks):
        chunks[i % n_workers].append(task)

    all_res: List[Tuple[int, str, bool, str, List[str]]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=n_workers) as ex:
        futs = [
            ex.submit(worker_run, ch, args.engine, options, args.movetime, args.depth)
            for ch in chunks
            if ch
        ]
        for fut in futs:
            all_res.extend(fut.result())

    all_res.sort(key=lambda x: x[0])
    solved = sum(1 for r in all_res if r[2])
    elapsed = time.time() - t0
    mode = f"depth={args.depth}" if args.depth > 0 else f"movetime={args.movetime}ms"
    print(
        f"WAC Result | engine={os.path.basename(args.engine)} ({mode}) | "
        f"solved={solved}/{len(all_res)} ({100.0 * solved / max(1, len(all_res)):.2f}%) | "
        f"elapsed={elapsed:.1f}s"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
