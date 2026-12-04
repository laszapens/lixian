#!/usr/bin/env python3
"""Compute per-engine aggressiveness & tactical style metrics from PGN files.

Designed for fastchess / cutechess PGN outputs. Uses python-chess (chess.pgn) to compute:
  - Games, W/D/L, Score%, Win%, Decisive Game % ((W+L)/Games)
  - Short Win % (wins in <= 35 moves) & Average Winning Length (moves)
  - Checkmate Win % (wins ending in actual checkmate on the board)
  - Material Sacrifice Rate:
      * Sac>=150cp%: % of games where engine was down >= 150 cp of material for
        >= 2 consecutive plies and still won or drew
      * Sac>=250cp%: % of games where engine was down >= 250 cp (exchange+pawn / full piece)
        for >= 2 consecutive plies and still won or drew
  - Queen Retention in Middlegame (move 20 both-queens-on-board % & own-queen %)
  - Checks Delivered / Game

Outputs both a Markdown summary table and clean JSON.

Example usage:
  python3 style_metrics.py match1.pgn match2.pgn --json-out style_report.json
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import glob
import json
import os
import sys
from typing import Dict, List, Optional, Sequence

import chess
import chess.pgn

if hasattr(int, "bit_count"):
    def _popcount(x: int) -> int:
        return x.bit_count()
else:
    def _popcount(x: int) -> int:
        return bin(x).count("1")


def material_diff_white_cp(board: chess.Board) -> int:
    """Return (White material - Black material) in centipawns (P=100, N=300, B=300, R=500, Q=900)."""
    w = board.occupied_co[chess.WHITE]
    b = board.occupied_co[chess.BLACK]
    return (
        100 * (_popcount(board.pawns & w) - _popcount(board.pawns & b))
        + 300 * (_popcount(board.knights & w) - _popcount(board.knights & b))
        + 300 * (_popcount(board.bishops & w) - _popcount(board.bishops & b))
        + 500 * (_popcount(board.rooks & w) - _popcount(board.rooks & b))
        + 900 * (_popcount(board.queens & w) - _popcount(board.queens & b))
    )


@dataclass
class EngineStats:
    name: str
    games: int = 0
    wins: int = 0
    draws: int = 0
    losses: int = 0
    short_wins: int = 0
    win_moves_sum: int = 0
    checkmate_wins: int = 0
    sac_150_hold_or_win: int = 0
    sac_150_wins: int = 0
    sac_250_hold_or_win: int = 0
    sac_250_wins: int = 0
    games_reaching_mg: int = 0
    both_queens_mg: int = 0
    own_queen_mg: int = 0
    checks_delivered: int = 0

    def to_dict(self, short_win_moves: int, sac_minor_cp: int, sac_major_cp: int, mg_move: int) -> dict:
        g = max(1, self.games)
        w = max(1, self.wins)
        mg = max(1, self.games_reaching_mg)
        return {
            "engine": self.name,
            "games": self.games,
            "wins": self.wins,
            "draws": self.draws,
            "losses": self.losses,
            "score_pct": round(100.0 * (self.wins + 0.5 * self.draws) / g, 2),
            "win_pct": round(100.0 * self.wins / g, 2),
            "decisive_pct": round(100.0 * (self.wins + self.losses) / g, 2),
            "short_win_moves_threshold": short_win_moves,
            "short_wins": self.short_wins,
            "short_win_pct": round(100.0 * self.short_wins / w, 2) if self.wins else 0.0,
            "avg_win_length_moves": round(self.win_moves_sum / w, 2) if self.wins else 0.0,
            "checkmate_wins": self.checkmate_wins,
            "checkmate_win_pct": round(100.0 * self.checkmate_wins / w, 2) if self.wins else 0.0,
            f"sac_{sac_minor_cp}cp_games": self.sac_150_hold_or_win,
            f"sac_{sac_minor_cp}cp_wins": self.sac_150_wins,
            f"sac_{sac_minor_cp}cp_rate_pct": round(100.0 * self.sac_150_hold_or_win / g, 2),
            f"sac_{sac_major_cp}cp_games": self.sac_250_hold_or_win,
            f"sac_{sac_major_cp}cp_wins": self.sac_250_wins,
            f"sac_{sac_major_cp}cp_rate_pct": round(100.0 * self.sac_250_hold_or_win / g, 2),
            f"games_reaching_m{mg_move}": self.games_reaching_mg,
            f"queen_retention_both_m{mg_move}_pct": (
                round(100.0 * self.both_queens_mg / mg, 2) if self.games_reaching_mg else 0.0
            ),
            f"queen_retention_own_m{mg_move}_pct": (
                round(100.0 * self.own_queen_mg / mg, 2) if self.games_reaching_mg else 0.0
            ),
            "checks_delivered": self.checks_delivered,
            "checks_per_game": round(self.checks_delivered / g, 2),
        }


def analyze_game(
    game: chess.pgn.Game,
    stats: Dict[str, EngineStats],
    short_win_moves: int,
    sac_minor_cp: int,
    sac_major_cp: int,
    sac_min_plies: int,
    min_sac_ply: int,
    mg_move: int,
) -> bool:
    result = game.headers.get("Result", "*").strip()
    if result not in ("1-0", "0-1", "1/2-1/2"):
        return False

    white_name = game.headers.get("White", "Unknown-White").strip() or "Unknown-White"
    black_name = game.headers.get("Black", "Unknown-Black").strip() or "Unknown-Black"

    if white_name not in stats:
        stats[white_name] = EngineStats(white_name)
    if black_name not in stats:
        stats[black_name] = EngineStats(black_name)

    ws = stats[white_name]
    bs = stats[black_name]

    board = game.board()
    checks = [0, 0]  # [BLACK=0/False, WHITE=1/True] indexed by int(chess.Color)

    # Track consecutive plies down >= threshold for White (idx 1) and Black (idx 0)
    streak_minor = [0, 0]
    streak_major = [0, 0]
    had_sac_minor = [False, False]
    had_sac_major = [False, False]

    recorded_mg = False
    mg_both_q = False
    mg_white_q = False
    mg_black_q = False

    ply = 0
    last_move_num = board.fullmove_number

    for move in game.mainline_moves():
        mover = board.turn
        last_move_num = board.fullmove_number
        board.push(move)
        ply += 1

        if board.is_check():
            checks[int(mover)] += 1

        # Record middlegame queen retention right after Black completes move `mg_move`
        if not recorded_mg and board.fullmove_number > mg_move:
            recorded_mg = True
            mg_white_q = bool(board.queens & board.occupied_co[chess.WHITE])
            mg_black_q = bool(board.queens & board.occupied_co[chess.BLACK])
            mg_both_q = mg_white_q and mg_black_q

        if ply >= min_sac_ply:
            mat_w = material_diff_white_cp(board)
            # White deficit = -mat_w; Black deficit = +mat_w
            w_def = -mat_w
            b_def = mat_w

            # White streaks (index 1 = int(chess.WHITE))
            if w_def >= sac_minor_cp:
                streak_minor[1] += 1
                if streak_minor[1] >= sac_min_plies:
                    had_sac_minor[1] = True
            else:
                streak_minor[1] = 0

            if w_def >= sac_major_cp:
                streak_major[1] += 1
                if streak_major[1] >= sac_min_plies:
                    had_sac_major[1] = True
            else:
                streak_major[1] = 0

            # Black streaks (index 0 = int(chess.BLACK))
            if b_def >= sac_minor_cp:
                streak_minor[0] += 1
                if streak_minor[0] >= sac_min_plies:
                    had_sac_minor[0] = True
            else:
                streak_minor[0] = 0

            if b_def >= sac_major_cp:
                streak_major[0] += 1
                if streak_major[0] >= sac_min_plies:
                    had_sac_major[0] = True
            else:
                streak_major[0] = 0

    ended_in_mate = board.is_checkmate()

    # Update White & Black stats
    ws.games += 1
    bs.games += 1
    ws.checks_delivered += checks[int(chess.WHITE)]
    bs.checks_delivered += checks[int(chess.BLACK)]

    if recorded_mg:
        ws.games_reaching_mg += 1
        bs.games_reaching_mg += 1
        if mg_both_q:
            ws.both_queens_mg += 1
            bs.both_queens_mg += 1
        if mg_white_q:
            ws.own_queen_mg += 1
        if mg_black_q:
            bs.own_queen_mg += 1

    if result == "1-0":
        ws.wins += 1
        bs.losses += 1
        ws.win_moves_sum += last_move_num
        if last_move_num <= short_win_moves:
            ws.short_wins += 1
        if ended_in_mate:
            ws.checkmate_wins += 1
        if had_sac_minor[1]:
            ws.sac_150_hold_or_win += 1
            ws.sac_150_wins += 1
        if had_sac_major[1]:
            ws.sac_250_hold_or_win += 1
            ws.sac_250_wins += 1
    elif result == "0-1":
        bs.wins += 1
        ws.losses += 1
        bs.win_moves_sum += last_move_num
        if last_move_num <= short_win_moves:
            bs.short_wins += 1
        if ended_in_mate:
            bs.checkmate_wins += 1
        if had_sac_minor[0]:
            bs.sac_150_hold_or_win += 1
            bs.sac_150_wins += 1
        if had_sac_major[0]:
            bs.sac_250_hold_or_win += 1
            bs.sac_250_wins += 1
    else:  # 1/2-1/2
        ws.draws += 1
        bs.draws += 1
        if had_sac_minor[1]:
            ws.sac_150_hold_or_win += 1
        if had_sac_major[1]:
            ws.sac_250_hold_or_win += 1
        if had_sac_minor[0]:
            bs.sac_150_hold_or_win += 1
        if had_sac_major[0]:
            bs.sac_250_hold_or_win += 1

    return True


def discover_pgn_files(inputs: Sequence[str]) -> List[str]:
    files: List[str] = []
    for raw in inputs:
        for tok in raw.split(","):
            tok = tok.strip()
            if not tok:
                continue
            if os.path.isdir(tok):
                files.extend(
                    sorted(os.path.join(tok, f) for f in os.listdir(tok) if f.lower().endswith(".pgn"))
                )
            elif any(ch in tok for ch in "*?["):
                files.extend(sorted(glob.glob(tok)))
            elif os.path.isfile(tok):
                files.append(tok)
            else:
                raise FileNotFoundError(f"PGN path not found: {tok}")
    return files


def format_markdown_table(
    rows: List[dict],
    short_win_moves: int,
    sac_minor_cp: int,
    sac_major_cp: int,
    mg_move: int,
) -> str:
    k_sac1 = f"sac_{sac_minor_cp}cp_rate_pct"
    k_sac2 = f"sac_{sac_major_cp}cp_rate_pct"
    k_qb = f"queen_retention_both_m{mg_move}_pct"

    headers = [
        "Engine",
        "Games",
        "W-D-L",
        "Score%",
        "Win%",
        "Decisive%",
        f"ShortWin%(<={short_win_moves})",
        "AvgWinLen",
        "MateWin%",
        f"Sac>={sac_minor_cp}%",
        f"Sac>={sac_major_cp}%",
        f"Q@M{mg_move}%",
        "Checks/G",
    ]
    lines = [
        "| " + " | ".join(headers) + " |",
        "| " + " | ".join(["---"] + ["---:"] * (len(headers) - 1)) + " |",
    ]
    for r in rows:
        wdl = f"{r['wins']}-{r['draws']}-{r['losses']}"
        cols = [
            r["engine"],
            str(r["games"]),
            wdl,
            f"{r['score_pct']:.1f}%",
            f"{r['win_pct']:.1f}%",
            f"{r['decisive_pct']:.1f}%",
            f"{r['short_win_pct']:.1f}%",
            f"{r['avg_win_length_moves']:.1f}",
            f"{r['checkmate_win_pct']:.1f}%",
            f"{r[k_sac1]:.1f}%",
            f"{r[k_sac2]:.1f}%",
            f"{r[k_qb]:.1f}%",
            f"{r['checks_per_game']:.2f}",
        ]
        lines.append("| " + " | ".join(cols) + " |")
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Compute aggressiveness & tactical style metrics per engine from PGN files."
    )
    ap.add_argument("pgns", nargs="*", help="One or more PGN files, directories, or globs")
    ap.add_argument("--pgn", action="append", default=[], help="Additional PGN file(s)/dir/glob")
    ap.add_argument("--engine", action="append", default=[],
                    help="Optional filter: only report these engine name(s) (repeatable)")
    ap.add_argument("--short-win-moves", type=int, default=35,
                    help="Max move count for a 'short win' (default: 35)")
    ap.add_argument("--sac-minor-cp", type=int, default=150,
                    help="Material deficit threshold 1 in cp (default: 150)")
    ap.add_argument("--sac-major-cp", type=int, default=250,
                    help="Material deficit threshold 2 in cp (default: 250)")
    ap.add_argument("--sac-min-plies", type=int, default=2,
                    help="Minimum consecutive plies down material to count as a sacrifice (default: 2)")
    ap.add_argument("--min-sac-ply", type=int, default=1,
                    help="Earliest ply to start counting material sacrifices (default: 1)")
    ap.add_argument("--mg-move", type=int, default=20,
                    help="Middlegame move number for queen retention check (default: 20)")
    ap.add_argument("--max-games", type=int, default=0,
                    help="Optional cap on total PGN games read (0 = unlimited)")
    ap.add_argument("--format", choices=("both", "markdown", "json"), default="both",
                    help="Stdout output format (default: both)")
    ap.add_argument("--json-out", default="", help="Optional path to write JSON report")
    ap.add_argument("--md-out", default="", help="Optional path to write Markdown table")
    args = ap.parse_args()

    all_specs = list(args.pgns) + list(args.pgn)
    if not all_specs:
        ap.error("Provide at least one PGN file/directory (positional or --pgn)")

    files = discover_pgn_files(all_specs)
    if not files:
        print("ERROR: no PGN files found", file=sys.stderr)
        return 1

    stats: Dict[str, EngineStats] = {}
    parsed_games = 0
    skipped_games = 0

    for fpath in files:
        with open(fpath, "r", encoding="utf-8", errors="replace") as fh:
            while True:
                if args.max_games > 0 and parsed_games >= args.max_games:
                    break
                game = chess.pgn.read_game(fh)
                if game is None:
                    break
                ok = analyze_game(
                    game=game,
                    stats=stats,
                    short_win_moves=args.short_win_moves,
                    sac_minor_cp=args.sac_minor_cp,
                    sac_major_cp=args.sac_major_cp,
                    sac_min_plies=args.sac_min_plies,
                    min_sac_ply=args.min_sac_ply,
                    mg_move=args.mg_move,
                )
                if ok:
                    parsed_games += 1
                else:
                    skipped_games += 1
        if args.max_games > 0 and parsed_games >= args.max_games:
            break

    engines = list(stats.values())
    if args.engine:
        wanted = set(args.engine)
        engines = [e for e in engines if e.name in wanted]

    # Sort by score_pct desc, then win_pct desc, then name
    rows = [
        e.to_dict(args.short_win_moves, args.sac_minor_cp, args.sac_major_cp, args.mg_move)
        for e in engines
    ]
    rows.sort(key=lambda r: (-r["score_pct"], -r["win_pct"], r["engine"]))

    report = {
        "files": files,
        "games_analyzed": parsed_games,
        "games_skipped": skipped_games,
        "config": {
            "short_win_moves": args.short_win_moves,
            "sac_minor_cp": args.sac_minor_cp,
            "sac_major_cp": args.sac_major_cp,
            "sac_min_plies": args.sac_min_plies,
            "min_sac_ply": args.min_sac_ply,
            "mg_move": args.mg_move,
        },
        "engines": rows,
    }

    md = format_markdown_table(
        rows, args.short_win_moves, args.sac_minor_cp, args.sac_major_cp, args.mg_move
    )
    js = json.dumps(report, indent=2)

    if args.json_out:
        out_dir = os.path.dirname(args.json_out)
        if out_dir:
            os.makedirs(out_dir, exist_ok=True)
        with open(args.json_out, "w", encoding="utf-8") as fh:
            fh.write(js + "\n")

    if args.md_out:
        out_dir = os.path.dirname(args.md_out)
        if out_dir:
            os.makedirs(out_dir, exist_ok=True)
        with open(args.md_out, "w", encoding="utf-8") as fh:
            fh.write(md + "\n")

    if args.format == "markdown":
        print(md)
    elif args.format == "json":
        print(js)
    else:
        print(f"Analyzed {parsed_games} games ({skipped_games} skipped) across {len(files)} PGN file(s)\n")
        print(md)
        print("\n```json")
        print(js)
        print("```")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
