#!/usr/bin/env python3
"""Stream-convert Lichess chess-position-evaluations parquet files into Lixian V2 (.v2) shards.

Output format: packed 32-byte little-endian LixianV2Record matching trainer_v3.cpp bit-for-bit:
  uint64_t occ;      // 8B, occupied squares bitboard (a1=0 .. h8=63)
  uint8_t  pcs[16];  // 16B, 4-bit nibbles in ascending sq order (low nibble even idx, high odd)
                     //      0..5 = W P,N,B,R,Q,K; 6..11 = B P,N,B,R,Q,K
  int16_t  cp;       // 2B, side-to-move (STM) POV centipawns
  uint8_t  stm;      // 1B, 0 = White to move, 1 = Black to move
  uint8_t  wdl;      // 1B, 255 = unknown (eval-only)
  uint8_t  flags;    // 1B, bit0 = sharp/tactical, bit1 = sacrifice/compensation
  uint8_t  depth;    // 1B, search depth (clamped 0..255)
  uint16_t game_id;  // 2B, 0

IMPORTANT POV NOTE:
  Lichess chess-position-evaluations stores `cp` and `mate` from WHITE's perspective.
  By default (`--cp-pov white`), this converter flips the sign when Black is to move
  so `LixianV2Record.cp` is ALWAYS strictly Side-To-Move (STM) POV.

Example usage:
  python3 convert_lichess_parquet.py \\
      --input /path/to/lichess_evals/ \\
      --out-dir /path/to/v2_shards \\
      --min-depth 18 --skip-check --workers 16
"""

from __future__ import annotations

import argparse
from concurrent.futures import ProcessPoolExecutor, wait, FIRST_COMPLETED
import glob
import os
import struct
import sys
import time
from typing import Iterable, List, Optional, Sequence, Tuple

RECORD_STRUCT = struct.Struct("<Q16shBBBBH")
assert RECORD_STRUCT.size == 32, "LixianV2Record must be exactly 32 bytes"

PIECE_MAP = {
    "P": 0, "N": 1, "B": 2, "R": 3, "Q": 4, "K": 5,
    "p": 6, "n": 7, "b": 8, "r": 9, "q": 10, "k": 11,
}
DIGIT_MAP = {"1": 1, "2": 2, "3": 3, "4": 4, "5": 5, "6": 6, "7": 7, "8": 8}
MAT_CP = (100, 300, 300, 500, 900, 0, -100, -300, -300, -500, -900, 0)
ZERO16 = bytes(16)
MASK64 = 0xFFFFFFFFFFFFFFFF


# =============================================================================
# Precomputed Bitboard Attack Tables for Fast Pure-Python In-Check Filtering
# =============================================================================
def _build_attack_tables():
    pawn_atk_w = [0] * 64  # Squares from which a Black pawn attacks a White king on sq
    pawn_atk_b = [0] * 64  # Squares from which a White pawn attacks a Black king on sq
    knight_atk = [0] * 64
    king_atk = [0] * 64
    ortho_mask = [0] * 64
    diag_mask = [0] * 64
    ortho_rays: List[Tuple[Tuple[int, ...], ...]] = []
    diag_rays: List[Tuple[Tuple[int, ...], ...]] = []

    kn_deltas = ((-2, -1), (-2, 1), (-1, -2), (-1, 2), (1, -2), (1, 2), (2, -1), (2, 1))
    ki_deltas = ((-1, -1), (-1, 0), (-1, 1), (0, -1), (0, 1), (1, -1), (1, 0), (1, 1))
    ortho_dirs = ((1, 0), (-1, 0), (0, 1), (0, -1))
    diag_dirs = ((1, 1), (1, -1), (-1, 1), (-1, -1))

    for sq in range(64):
        r, f = sq >> 3, sq & 7
        if r < 7:
            if f > 0:
                pawn_atk_w[sq] |= 1 << (sq + 7)
            if f < 7:
                pawn_atk_w[sq] |= 1 << (sq + 9)
        if r > 0:
            if f > 0:
                pawn_atk_b[sq] |= 1 << (sq - 9)
            if f < 7:
                pawn_atk_b[sq] |= 1 << (sq - 7)

        for dr, df in kn_deltas:
            nr, nf = r + dr, f + df
            if 0 <= nr < 8 and 0 <= nf < 8:
                knight_atk[sq] |= 1 << (nr * 8 + nf)

        for dr, df in ki_deltas:
            nr, nf = r + dr, f + df
            if 0 <= nr < 8 and 0 <= nf < 8:
                king_atk[sq] |= 1 << (nr * 8 + nf)

        o_rays = []
        o_m = 0
        for dr, df in ortho_dirs:
            ray = []
            nr, nf = r + dr, f + df
            while 0 <= nr < 8 and 0 <= nf < 8:
                bit = 1 << (nr * 8 + nf)
                ray.append(bit)
                o_m |= bit
                nr += dr
                nf += df
            if ray:
                o_rays.append(tuple(ray))
        ortho_rays.append(tuple(o_rays))
        ortho_mask[sq] = o_m

        d_rays = []
        d_m = 0
        for dr, df in diag_dirs:
            ray = []
            nr, nf = r + dr, f + df
            while 0 <= nr < 8 and 0 <= nf < 8:
                bit = 1 << (nr * 8 + nf)
                ray.append(bit)
                d_m |= bit
                nr += dr
                nf += df
            if ray:
                d_rays.append(tuple(ray))
        diag_rays.append(tuple(d_rays))
        diag_mask[sq] = d_m

    return (
        tuple(pawn_atk_w),
        tuple(pawn_atk_b),
        tuple(knight_atk),
        tuple(king_atk),
        tuple(ortho_mask),
        tuple(diag_mask),
        tuple(ortho_rays),
        tuple(diag_rays),
    )


(
    PAWN_ATK_W,
    PAWN_ATK_B,
    KNIGHT_ATK,
    KING_ATK,
    ORTHO_MASK,
    DIAG_MASK,
    ORTHO_RAYS,
    DIAG_RAYS,
) = _build_attack_tables()


def is_in_check(ksq: int, stm: int, occ: int, bb: List[int]) -> bool:
    """Return True if side `stm` (0=W, 1=B) king at `ksq` is attacked by opponent."""
    eo = 6 if stm == 0 else 0
    if stm == 0:
        if PAWN_ATK_W[ksq] & bb[6]:
            return True
    else:
        if PAWN_ATK_B[ksq] & bb[0]:
            return True

    if KNIGHT_ATK[ksq] & bb[eo + 1]:
        return True
    if KING_ATK[ksq] & bb[eo + 5]:
        return True

    rq = bb[eo + 3] | bb[eo + 4]
    if ORTHO_MASK[ksq] & rq:
        for ray in ORTHO_RAYS[ksq]:
            for rbit in ray:
                if occ & rbit:
                    if rq & rbit:
                        return True
                    break

    bq = bb[eo + 2] | bb[eo + 4]
    if DIAG_MASK[ksq] & bq:
        for ray in DIAG_RAYS[ksq]:
            for rbit in ray:
                if occ & rbit:
                    if bq & rbit:
                        return True
                    break

    return False


# =============================================================================
# Core Batch Worker (Pure Fast Python, Zero python-chess Overhead)
# =============================================================================
def process_batch(
    args_tuple: Tuple[
        List[Optional[str]],
        Optional[List[Optional[int]]],
        Optional[List[Optional[int]]],
        Optional[List[Optional[int]]],
        Optional[List[Optional[int]]],
        int,    # min_depth
        int,    # min_knodes
        int,    # max_cp
        int,    # max_mate
        bool,   # white_pov
        bool,   # skip_check
        bool,   # want_keys
    ]
) -> Tuple[bytes, Optional[List[int]], Tuple[int, int, int, int, int, int, int, int]]:
    """Parse, filter, tag, and pack a batch of parquet rows into raw 32B v2 records."""
    (
        fens,
        cps,
        mates,
        depths,
        knodes_col,
        lines_col,
        min_depth,
        min_knodes,
        max_cp,
        max_mate,
        white_pov,
        skip_check,
        want_keys,
    ) = args_tuple

    n = len(fens)
    out = bytearray(n * 32)
    out_off = 0
    keys: Optional[List[int]] = [] if want_keys else None

    piece_map = PIECE_MAP
    digit_map = DIGIT_MAP
    mat_cp = MAT_CP
    pack_into = RECORD_STRUCT.pack_into
    zero16 = ZERO16
    pcs = bytearray(16)

    kept = 0
    sharp_cnt = 0
    sac_cnt = 0
    skip_depth = 0
    skip_eval = 0
    skip_invalid = 0
    skip_check_cnt = 0
    prev_fen = None

    for i in range(n):
        fen = fens[i]
        if not fen:
            skip_invalid += 1
            continue
        # Lichess parquet stores MultiPV lines consecutively per FEN (PV1 first).
        # Skip PV2..PV5 so we ONLY train on true best-move (PV1) position evaluations!
        if fen == prev_fen:
            skip_eval += 1
            continue
        prev_fen = fen

        # 1. Cheap scalar pre-filters before touching FEN string
        if depths is not None:
            d = depths[i]
            if d is None or d < min_depth:
                skip_depth += 1
                continue
            depth_u8 = 255 if d > 255 else (0 if d < 0 else int(d))
        else:
            depth_u8 = 0

        if knodes_col is not None and min_knodes > 0:
            kn = knodes_col[i]
            if kn is None or kn < min_knodes:
                skip_depth += 1
                continue

        cp_raw = cps[i] if cps is not None else None
        mate_raw = mates[i] if mates is not None else None

        if cp_raw is not None:
            if cp_raw > max_cp or cp_raw < -max_cp:
                skip_eval += 1
                continue
            eval_is_mate = False
            eval_raw = int(cp_raw)
        elif mate_raw is not None:
            m = int(mate_raw)
            if m == 0 or max_mate <= 0 or m > max_mate or m < -max_mate:
                skip_eval += 1
                continue
            eval_is_mate = True
            eval_raw = m
        else:
            skip_eval += 1
            continue

        # 2. Split FEN into board and side-to-move (ignore castling/ep/clocks for speed)
        sp1 = fen.find(" ")
        if sp1 <= 0 or sp1 + 1 >= len(fen):
            skip_invalid += 1
            continue
        stm_ch = fen[sp1 + 1]
        if stm_ch == "w":
            stm = 0
        elif stm_ch == "b":
            stm = 1
        else:
            skip_invalid += 1
            continue

        board_str = fen[:sp1]
        ranks = board_str.split("/")
        if len(ranks) != 8:
            skip_invalid += 1
            continue

        # 3. Scan ranks from rank 0 (ranks[7]) to rank 7 (ranks[0]) so sq increases 0..63!
        occ = 0
        pcs[:] = zero16
        pc_count = 0
        w_kings = 0
        b_kings = 0
        wk_sq = -1
        bk_sq = -1
        mat_white = 0
        lo_nibble = 0
        bad = False
        bb = [0] * 12 if skip_check else None

        sq_base = 0
        for r_idx in range(7, -1, -1):
            file_idx = 0
            for ch in ranks[r_idx]:
                skip_n = digit_map.get(ch)
                if skip_n is not None:
                    file_idx += skip_n
                    continue
                pc = piece_map.get(ch)
                if pc is None or file_idx >= 8 or pc_count >= 32:
                    bad = True
                    break
                sq = sq_base + file_idx
                bit = 1 << sq
                occ |= bit
                if bb is not None:
                    bb[pc] |= bit
                mat_white += mat_cp[pc]
                if pc == 5:
                    w_kings += 1
                    wk_sq = sq
                elif pc == 11:
                    b_kings += 1
                    bk_sq = sq

                if pc_count & 1:
                    pcs[pc_count >> 1] = lo_nibble | (pc << 4)
                else:
                    lo_nibble = pc
                pc_count += 1
                file_idx += 1

            if bad or file_idx != 8:
                bad = True
                break
            sq_base += 8

        if bad or w_kings != 1 or b_kings != 1 or pc_count < 2 or pc_count > 32:
            skip_invalid += 1
            continue

        if pc_count & 1:
            pcs[pc_count >> 1] = lo_nibble

        if skip_check and bb is not None:
            ksq = wk_sq if stm == 0 else bk_sq
            if is_in_check(ksq, stm, occ, bb):
                skip_check_cnt += 1
                continue

        # Quiet best-move filter using Lichess PV1 `line` column:
        # Skip if PV1 best move is a capture, promotion, or en-passant capture.
        if lines_col is not None:
            ln = lines_col[i]
            if ln:
                sp = ln.find(" ")
                mv = ln if sp < 0 else ln[:sp]
                if len(mv) >= 5:
                    skip_check_cnt += 1
                    continue
                if len(mv) == 4:
                    f_from = ord(mv[0]) - 97
                    r_from = ord(mv[1]) - 49
                    f_to = ord(mv[2]) - 97
                    r_to = ord(mv[3]) - 49
                    if 0 <= f_to <= 7 and 0 <= r_to <= 7:
                        to_bit = 1 << (r_to * 8 + f_to)
                        if occ & to_bit:
                            skip_check_cnt += 1
                            continue
                        # Also skip en-passant captures (diagonal pawn move to empty square)
                        if f_from != f_to and bb is not None and 0 <= f_from <= 7 and 0 <= r_from <= 7:
                            from_bit = 1 << (r_from * 8 + f_from)
                            if (bb[0] | bb[6]) & from_bit:
                                skip_check_cnt += 1
                                continue

        # 4. Convert eval to STM POV
        if eval_is_mate:
            mate_stm = (-eval_raw) if (white_pov and stm == 1) else eval_raw
            cp_stm = max_cp if mate_stm > 0 else -max_cp
        else:
            cp_stm = (-eval_raw) if (white_pov and stm == 1) else eval_raw

        # 5. Tag sharp & sacrifice/compensation flags
        mat_stm = (-mat_white) if stm == 1 else mat_white
        imbalance = abs(mat_stm - cp_stm)
        abs_cp = abs(cp_stm)
        # Allow mates to count as dynamic/sacrifice ONLY when the mating side is down material
        # (e.g. queen/piece sacrifice leading to mate), not routine conversions of a material lead.
        non_trivial_imbalance = (not eval_is_mate) or (mat_stm * cp_stm < 0)

        is_sharp = (
            (pc_count >= 18 and 100 <= abs_cp <= 750)
            or (pc_count >= 16 and imbalance >= 150 and non_trivial_imbalance)
        )
        is_sac = (pc_count >= 16 and imbalance >= 180 and non_trivial_imbalance)

        flags = 0
        if is_sharp:
            flags |= 1
            sharp_cnt += 1
        if is_sac:
            flags |= 2
            sac_cnt += 1

        pcs_bytes = bytes(pcs)
        pack_into(out, out_off, occ, pcs_bytes, cp_stm, stm, 255, flags, depth_u8, 0)
        out_off += 32
        kept += 1

        if keys is not None:
            # Fast 64-bit FNV-like board+stm hash for optional deduplication
            h = (occ ^ 0xCBF29CE484222325) & MASK64
            h = ((h * 0x100000001B3) ^ int.from_bytes(pcs_bytes[:8], "little")) & MASK64
            h = ((h * 0x100000001B3) ^ int.from_bytes(pcs_bytes[8:], "little")) & MASK64
            h = ((h * 0x100000001B3) ^ stm) & MASK64
            h ^= h >> 33
            h = (h * 0xFF51AFD7ED558CCD) & MASK64
            h ^= h >> 33
            keys.append(h)

    return (
        bytes(out[:out_off]),
        keys,
        (n, kept, sharp_cnt, sac_cnt, skip_depth, skip_eval, skip_invalid, skip_check_cnt),
    )


# =============================================================================
# Sharded Writer & Input Discovery
# =============================================================================
class ShardedV2Writer:
    def __init__(self, out_dir: str, prefix: str, shard_size: int) -> None:
        self.out_dir = out_dir
        self.prefix = prefix
        self.shard_size = max(1, shard_size)
        self.shard_idx = 0
        self.in_shard = 0
        self.total_written = 0
        self.fh = None
        os.makedirs(out_dir, exist_ok=True)

    def _open_next(self) -> None:
        if self.fh is not None:
            self.fh.close()
        path = os.path.join(self.out_dir, f"{self.prefix}_{self.shard_idx:04d}.v2")
        self.fh = open(path, "wb", buffering=4 * 1024 * 1024)
        self.shard_idx += 1
        self.in_shard = 0

    def write_records(self, raw: bytes) -> None:
        if not raw:
            return
        mv = memoryview(raw)
        n_recs = len(raw) // 32
        pos = 0
        while pos < n_recs:
            if self.fh is None or self.in_shard >= self.shard_size:
                self._open_next()
            room = self.shard_size - self.in_shard
            take = min(room, n_recs - pos)
            self.fh.write(mv[pos * 32 : (pos + take) * 32])
            self.in_shard += take
            self.total_written += take
            pos += take

    def close(self) -> None:
        if self.fh is not None:
            self.fh.close()
            self.fh = None


def discover_parquet_files(specs: Sequence[str]) -> List[str]:
    files: List[str] = []
    for raw_spec in specs:
        for token in raw_spec.split(","):
            token = token.strip()
            if not token:
                continue
            if os.path.isdir(token):
                found = sorted(
                    os.path.join(token, f)
                    for f in os.listdir(token)
                    if f.endswith(".parquet") or f.endswith(".pq")
                )
                files.extend(found)
            elif any(ch in token for ch in "*?["):
                files.extend(sorted(glob.glob(token)))
            elif os.path.isfile(token):
                files.append(token)
            else:
                raise FileNotFoundError(f"Input path not found: {token}")
    return files


def iter_parquet_tasks(
    files: Sequence[str],
    batch_size: int,
    min_depth: int,
    min_knodes: int,
    max_cp: int,
    max_mate: int,
    white_pov: bool,
    skip_check: bool,
    want_keys: bool,
) -> Iterable[Tuple]:
    import pyarrow.parquet as pq

    for fpath in files:
        pf = pq.ParquetFile(fpath)
        schema_names = set(pf.schema_arrow.names)

        # Dynamically inspect available columns
        fen_col = "fen" if "fen" in schema_names else None
        if fen_col is None:
            raise ValueError(f"Parquet file missing required 'fen' column: {fpath} (cols={sorted(schema_names)})")

        cp_col = "cp" if "cp" in schema_names else None
        mate_col = "mate" if "mate" in schema_names else None
        depth_col = "depth" if "depth" in schema_names else None
        knodes_col = "knodes" if ("knodes" in schema_names and min_knodes > 0) else None
        line_col = "line" if "line" in schema_names else None

        if cp_col is None and mate_col is None:
            raise ValueError(f"Parquet file has neither 'cp' nor 'mate' column: {fpath}")

        cols = [c for c in (fen_col, cp_col, mate_col, depth_col, knodes_col, line_col) if c is not None]
        print(
            f"[file] {fpath} | rows={pf.metadata.num_rows:,} | cols_read={cols} | all_cols={pf.schema_arrow.names}",
            flush=True,
        )

        for batch in pf.iter_batches(batch_size=batch_size, columns=cols):
            fens = batch.column(fen_col).to_pylist()
            cps = batch.column(cp_col).to_pylist() if cp_col else None
            mates = batch.column(mate_col).to_pylist() if mate_col else None
            depths = batch.column(depth_col).to_pylist() if depth_col else None
            knodes = batch.column(knodes_col).to_pylist() if knodes_col else None
            lines = batch.column(line_col).to_pylist() if line_col else None
            yield (
                fens,
                cps,
                mates,
                depths,
                knodes,
                lines,
                min_depth,
                min_knodes,
                max_cp,
                max_mate,
                white_pov,
                skip_check,
                want_keys,
            )


# =============================================================================
# Built-in Self-Test (no pyarrow required!)
# =============================================================================
def run_self_test() -> int:
    print("=== convert_lichess_parquet.py --self-test ===")
    test_fens = [
        # 0: Starting position (WTM, 32 pieces, +20 cp)
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        # 1: Black to move, White up +350 cp in White POV -> STM cp MUST be -350!
        #    White sacrificed a Knight? No, White is down a knight (mat_white=-300), cp_white=+350
        #    -> mat_stm=+300, cp_stm=-350 -> imbalance=650 >= 180, pieceCount >= 16 -> sharp & sac!
        "rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKB1R b KQkq - 0 2",
        # 2: White king in check from Black rook on e4 -> skipped when skip_check=True!
        "4k3/8/8/8/4r3/8/8/4K3 w - - 0 1",
        # 3: Mate in +3 (White POV) with Black to move -> mate_stm = -3 -> cp_stm = -3000!
        "6k1/5ppp/8/8/8/8/5PPP/4R1K1 b - - 0 1",
        # 4: Low depth (should be filtered out)
        "4k3/8/8/8/8/8/8/4K3 w - - 0 1",
    ]
    test_cps = [20, 350, -500, None, 10]
    test_mates = [None, None, None, 3, None]
    test_depths = [22, 24, 20, 30, 12]

    raw, keys, stats = process_batch(
        (test_fens, test_cps, test_mates, test_depths, None, None, 18, 0, 3000, 10, True, True, True)
    )
    total, kept, sharp, sac, s_dep, s_ev, s_inv, s_chk = stats
    assert total == 5, f"expected total=5, got {total}"
    assert kept == 3, f"expected kept=3, got {kept} (stats={stats})"
    assert s_dep == 1, f"expected skip_depth=1, got {s_dep}"
    assert s_chk == 1, f"expected skip_check=1, got {s_chk}"
    assert sharp == 1 and sac == 1, f"expected sharp=1 sac=1, got sharp={sharp} sac={sac}"
    assert len(raw) == 3 * 32 and keys is not None and len(keys) == 3

    # Verify record 0: starting position exact bitboard & nibble packing
    occ0, pcs0, cp0, stm0, wdl0, fl0, dep0, gid0 = RECORD_STRUCT.unpack_from(raw, 0)
    assert occ0 == 0xFFFF00000000FFFF, f"bad start occ: {occ0:#x}"
    assert cp0 == 20 and stm0 == 0 and wdl0 == 255 and fl0 == 0 and dep0 == 22 and gid0 == 0
    # First 8 pieces on rank 1 (a1..h1): R(3), N(1), B(2), Q(4), K(5), B(2), N(1), R(3)
    unpacked0 = [(pcs0[k >> 1] >> 4) if (k & 1) else (pcs0[k >> 1] & 0xF) for k in range(32)]
    assert unpacked0[:8] == [3, 1, 2, 4, 5, 2, 1, 3], f"bad rank1 pieces: {unpacked0[:8]}"
    assert unpacked0[8:16] == [0] * 8, f"bad rank2 pawns: {unpacked0[8:16]}"
    assert unpacked0[16:24] == [6] * 8, f"bad rank7 pawns: {unpacked0[16:24]}"
    assert unpacked0[24:32] == [9, 7, 8, 10, 11, 8, 7, 9], f"bad rank8 pieces: {unpacked0[24:32]}"

    # Verify record 1: Black to move -> White +350 cp flipped to STM -350 cp, sharp+sac flags = 3
    occ1, pcs1, cp1, stm1, wdl1, fl1, dep1, gid1 = RECORD_STRUCT.unpack_from(raw, 32)
    assert cp1 == -350 and stm1 == 1 and fl1 == 3 and dep1 == 24, f"bad rec1: cp={cp1} stm={stm1} fl={fl1}"

    # Verify record 2 (mate=+3 White POV, Black to move -> cp_stm = -3000)
    occ2, pcs2, cp2, stm2, wdl2, fl2, dep2, gid2 = RECORD_STRUCT.unpack_from(raw, 64)
    assert cp2 == -3000 and stm2 == 1 and dep2 == 30, f"bad rec2: cp={cp2} stm={stm2}"

    print("ALL SELF-TESTS PASSED! (32-byte packing, White->STM POV flip, check filter, sharp/sac flags)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Convert Lichess chess-position-evaluations parquet files into Lixian V2 (.v2) shards."
    )
    ap.add_argument("--input", "-i", action="append", default=[],
                    help="Input parquet file(s), directory, or glob (repeatable or comma-separated)")
    ap.add_argument("--out-dir", "-o", default="data_v2", help="Output directory for .v2 shards")
    ap.add_argument("--prefix", default="lichess", help="Output shard filename prefix (default: lichess)")
    ap.add_argument("--shard-size", type=int, default=5_000_000,
                    help="Records per .v2 shard (default: 5000000 = 160 MB/shard)")
    ap.add_argument("--batch-size", type=int, default=65536,
                    help="Parquet streaming batch size (default: 65536)")
    ap.add_argument("--min-depth", type=int, default=18, help="Minimum search depth (default: 18)")
    ap.add_argument("--min-knodes", type=int, default=0, help="Optional minimum knodes filter (default: 0)")
    ap.add_argument("--max-cp", type=int, default=3000, help="Max |cp| to keep (default: 3000)")
    ap.add_argument("--max-mate", type=int, default=10,
                    help="Convert |mate| <= N to +-max_cp; 0 skips all mates (default: 10)")
    ap.add_argument("--cp-pov", choices=("white", "stm"), default="white",
                    help="Input parquet eval POV (Lichess parquet is 'white', converted to STM)")
    ap.add_argument("--skip-check", action="store_true", help="Skip positions where side-to-move is in check")
    ap.add_argument("--dedup", action="store_true",
                    help="Deduplicate positions by 64-bit board+stm hash across all inputs")
    ap.add_argument("--max-records", type=int, default=0,
                    help="Optional cap on total output records (0 = unlimited)")
    ap.add_argument("--workers", type=int, default=min(16, os.cpu_count() or 1),
                    help="Parallel worker processes (default: min(16, cpu_count))")
    ap.add_argument("--self-test", action="store_true", help="Run built-in unit tests and exit")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.input:
        ap.error("missing --input (or run --self-test)")

    try:
        import pyarrow.parquet  # noqa: F401
    except ImportError:
        print("ERROR: pyarrow is required (pip install pyarrow)", file=sys.stderr)
        return 1

    files = discover_parquet_files(args.input)
    if not files:
        print("ERROR: no parquet files found matching --input", file=sys.stderr)
        return 1

    white_pov = args.cp_pov == "white"
    workers = max(1, args.workers)
    print(
        f"convert_lichess_parquet | files={len(files)} out={args.out_dir}/{args.prefix}_*.v2 "
        f"workers={workers} min_depth={args.min_depth} max_cp={args.max_cp} max_mate={args.max_mate} "
        f"cp_pov={args.cp_pov}->stm skip_check={args.skip_check} dedup={args.dedup}",
        flush=True,
    )

    writer = ShardedV2Writer(args.out_dir, args.prefix, args.shard_size)
    seen_hashes = set() if args.dedup else None

    tot_rows = 0
    tot_kept = 0
    tot_sharp = 0
    tot_sac = 0
    tot_s_dep = 0
    tot_s_ev = 0
    tot_s_inv = 0
    tot_s_chk = 0
    tot_s_dup = 0
    t0 = time.monotonic()
    last_log = t0

    def consume_result(res) -> bool:
        nonlocal tot_rows, tot_kept, tot_sharp, tot_sac
        nonlocal tot_s_dep, tot_s_ev, tot_s_inv, tot_s_chk, tot_s_dup, last_log
        raw, keys, (rn, rk, rsh, rsa, rsd, rse, rsi, rsc) = res
        tot_rows += rn
        tot_s_dep += rsd
        tot_s_ev += rse
        tot_s_inv += rsi
        tot_s_chk += rsc

        if seen_hashes is not None and keys is not None and rk > 0:
            filtered = bytearray()
            mv = memoryview(raw)
            kept_here = 0
            for idx, h in enumerate(keys):
                if h in seen_hashes:
                    tot_s_dup += 1
                    continue
                seen_hashes.add(h)
                filtered.extend(mv[idx * 32 : (idx + 1) * 32])
                kept_here += 1
            raw_to_write = bytes(filtered)
            # Re-count flags only if dedup dropped some rows
            if kept_here < rk:
                rsh = 0
                rsa = 0
                for off in range(0, len(raw_to_write), 32):
                    fl = raw_to_write[off + 28]
                    if fl & 1:
                        rsh += 1
                    if fl & 2:
                        rsa += 1
                rk = kept_here
        else:
            raw_to_write = raw

        if args.max_records > 0 and tot_kept + rk > args.max_records:
            take = max(0, args.max_records - tot_kept)
            raw_to_write = raw_to_write[: take * 32]
            rsh = sum(1 for off in range(0, len(raw_to_write), 32) if raw_to_write[off + 28] & 1)
            rsa = sum(1 for off in range(0, len(raw_to_write), 32) if raw_to_write[off + 28] & 2)
            rk = take

        if raw_to_write:
            writer.write_records(raw_to_write)
            tot_kept += rk
            tot_sharp += rsh
            tot_sac += rsa

        now = time.monotonic()
        if now - last_log >= 10.0:
            el = max(1e-6, now - t0)
            print(
                f"  [{el:6.1f}s] rows={tot_rows:,} kept={tot_kept:,} "
                f"({tot_rows/el:,.0f} rows/s, {tot_kept/el:,.0f} kept/s) | "
                f"sharp={tot_sharp:,} ({100.0*tot_sharp/max(1,tot_kept):.1f}%) "
                f"sac={tot_sac:,} ({100.0*tot_sac/max(1,tot_kept):.1f}%)",
                flush=True,
            )
            last_log = now

        return args.max_records > 0 and tot_kept >= args.max_records

    task_iter = iter_parquet_tasks(
        files=files,
        batch_size=args.batch_size,
        min_depth=args.min_depth,
        min_knodes=args.min_knodes,
        max_cp=args.max_cp,
        max_mate=args.max_mate,
        white_pov=white_pov,
        skip_check=args.skip_check,
        want_keys=args.dedup,
    )

    try:
        if workers == 1:
            for task in task_iter:
                if consume_result(process_batch(task)):
                    break
        else:
            max_inflight = workers * 2
            pending = set()
            stop_submitting = False
            with ProcessPoolExecutor(max_workers=workers) as pool:
                for task in task_iter:
                    if stop_submitting:
                        break
                    pending.add(pool.submit(process_batch, task))
                    if len(pending) >= max_inflight:
                        done, pending = wait(pending, return_when=FIRST_COMPLETED)
                        for fut in done:
                            if consume_result(fut.result()):
                                stop_submitting = True
                                break
                while pending:
                    done, pending = wait(pending, return_when=FIRST_COMPLETED)
                    for fut in done:
                        if not stop_submitting and consume_result(fut.result()):
                            stop_submitting = True
    finally:
        writer.close()

    el = max(1e-6, time.monotonic() - t0)
    print(
        f"\nDONE in {el:.1f}s | rows={tot_rows:,} kept={tot_kept:,} "
        f"({tot_rows/el:,.0f} rows/s, {tot_kept/el:,.0f} kept/s)\n"
        f"  shards={writer.shard_idx} ({tot_kept * 32 / (1024**3):.2f} GB) | "
        f"sharp={tot_sharp:,} ({100.0*tot_sharp/max(1,tot_kept):.2f}%) | "
        f"sac={tot_sac:,} ({100.0*tot_sac/max(1,tot_kept):.2f}%)\n"
        f"  skipped: depth={tot_s_dep:,} eval/mate={tot_s_ev:,} invalid={tot_s_inv:,} "
        f"check={tot_s_chk:,} dup={tot_s_dup:,}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
