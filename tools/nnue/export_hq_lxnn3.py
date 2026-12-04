#!/usr/bin/env python3
"""Re-export any float32 LXCK3 (.ckpt) checkpoint to ultra-precision LXNN3 (.bin)
with QA=1024, QB=2048 (17x lower quantization error: p50 ~0.6cp, p99 < 2.7cp).
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import numpy as np


def export_hq(ckpt_path: str, out_path: str, qa: int = 1024, qb: int = 2048) -> None:
    with open(ckpt_path, "rb") as f:
        magic = f.read(8)
        if magic != b"LXCK3\x00\x00\x00":
            raise ValueError(f"Not an LXCK3 checkpoint: {ckpt_path}")
        K, HL, OB, qa0, qb0, scale = struct.unpack("<6i", f.read(24))
        step, epoch, has_adam = struct.unpack("<qii", f.read(16))
        ftw = np.frombuffer(f.read(K * 768 * HL * 4), dtype=np.float32)
        ftb = np.frombuffer(f.read(HL * 4), dtype=np.float32)
        ow = np.frombuffer(f.read(OB * 2 * HL * 4), dtype=np.float32)
        ob = np.frombuffer(f.read(OB * 4), dtype=np.float32)

    q_ftw = np.clip(np.rint(ftw * qa), -32000, 32000).astype("<i2")
    q_ftb = np.clip(np.rint(ftb * qa), -32000, 32000).astype("<i2")
    q_ow = np.clip(np.rint(ow * qb), -32000, 32000).astype("<i2")
    q_ob = np.rint(ob * float(qa * qb)).astype("<i4")

    tmp = out_path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(b"LXNN3\x00\x00\x00")
        f.write(struct.pack("<6i", K, HL, OB, qa, qb, scale))
        f.write(q_ftw.tobytes())
        f.write(q_ftb.tobytes())
        f.write(q_ow.tobytes())
        f.write(q_ob.tobytes())
    os.replace(tmp, out_path)
    print(
        f"Exported HQ LXNN3: {out_path} (HL={HL}, ep={epoch}, QA={qa}, QB={qb}, "
        f"max|q_ow|={int(np.max(np.abs(q_ow)))}, size={os.path.getsize(out_path):,} B)"
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("ckpt")
    ap.add_argument("out")
    ap.add_argument("--qa", type=int, default=1024)
    ap.add_argument("--qb", type=int, default=2048)
    args = ap.parse_args()
    export_hq(args.ckpt, args.out, args.qa, args.qb)
    return 0


if __name__ == "__main__":
    sys.exit(main())
