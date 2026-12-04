# 离弦 Lixian 2.0

**English** · [中文](README.md)

An aggressive, from-scratch C++20 UCI chess engine named after *"an arrow loosed from the bowstring"* (**难知如阴，侵略如火** — *unfathomable as shadow, fierce as fire*). Built to embrace sharp gambits, open files, and relentless king-side sacrifices rather than sterile drawish simplifications.

- **Engine**: C++20, UCI protocol, standalone CPU binary (AVX2 / FMA / BMI2-PEXT), **100% independent of Stockfish at runtime** (MIT license)
- **Neural Network (`LXNN3`)**: Perspective SCReLU NNUE `(8×768 → 512)×2 → 8` with per-thread Finny Tables and high-precision `QA=1024 / QB=2048` AVX2 FMA output layer, shipped at [tools/nnue/weights/nnue-v3.bin](tools/nnue/weights/nnue-v3.bin) and auto-loaded on startup
- **Multi-threading**: Shared-TT True Lazy SMP (`+254.7 ± 72.8 Elo` for 4T vs 1T, `LOS 100%`)
- **Opening Book**: 228 Stockfish-19-vetted sharp gambit & attacking lines ([data/gambits.txt](data/gambits.txt))
- **Local Web Board**: Zero-dependency offline Web UI with **Board Flip (`F`)** and dynamic **Atmosphere Mode** (live canvas ink/ember particles, crimson pressure aura, tactical effects & procedural Web Audio sounds)

> An optional Stockfish 19 strong-core adapter also lives in [strongcore/](strongcore/README.md) (GPL-3.0-or-later). All benchmark results in this README and [RESEARCH_V2_TRAINING.md](RESEARCH_V2_TRAINING.md) are exclusively for the standalone MIT C++20 engine.

---

## 1. Quick Start

### Windows (1-Click Graphical Board)
Requires Node.js 18+ (no `npm install` needed):
1. Build (if `lixian.exe` is not built yet):
   ```powershell
   powershell -ExecutionPolicy Bypass -File build_win.ps1
   ```
2. Double-click **[play.bat](play.bat)** (or run `powershell -ExecutionPolicy Bypass -File ui/start.ps1`) to launch the local board at `http://127.0.0.1:8787`.

### Linux / macOS
```bash
make -j$(nproc)
./lixian play          # Terminal game
./ui/start.sh          # Local web board
./lixian               # UCI mode (Cute Chess, Arena, Nibbler, ...)
```

---

## 2. Highlights & Reproducible Training

Full methodology, datasets, ablations, and match tables are documented in **[RESEARCH_V2_TRAINING.md](RESEARCH_V2_TRAINING.md)** and **[tools/nnue/README.md](tools/nnue/README.md)**.

- **58.12M-position `Gen3` Training Set**: 46.97M public CC0-1.0 `Lichess/chess-position-evaluations` (PV1 quiet, `depth >= 18`) + 11.15M in-process Lixian self-play true-WDL positions (125,306 games, 4× oversampled sharp gambits).
- **20× Quantization Error Reduction**: Upgrading `LXNN3` from `QA=255, QB=64` to `QA=1024, QB=2048` + AVX2 FMA reduced 4,096-position quantization error from `p99=47 cp / max=64 cp` down to **`p50=0.458 cp | p99=1.887 cp | max=2.965 cp` (`PASS`)**, unlocking ~`+95 Elo` with zero retraining.
- **Reproducible Open-Source Pipeline**: Run `make trainer-v3 datagen-v2 verify-quant check` and see [tools/cluster/train_lxnn3_pipeline.sh](tools/cluster/train_lxnn3_pipeline.sh).

### Verified Match Summary (`fastchess 1.8.3`, paired `openings_3k.epd`, `Book=false`, 0 errors)

| Matchup | TC / Threads / Hash / Style | Games | W - D - L | Score | Elo (95% CI) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `V2.0 HCE` vs `V0-Orig` | `10+0.1` / 1T / 64MB / `Agg=140` | 120 | `104 - 15 - 1` | `92.92%` | **`+447.1 ± 86.5`** |
| `Gen3-512-HQ` vs `LixianV0-Neural` | `10+0.1` / 1T / 64MB / `Agg=140` | 160 | `146 - 7 - 7` | **`93.44%`** | **`+461.4 ± 111.6`** |
| `Gen3-512-HQ` vs `Gen3-768-HQ` | `10+0.1` / 1T / 64MB / `Agg=140` | 160 | `63 - 63 - 34` | `59.06%` | **`+63.7 ± 41.6`** |
| `Gen3-512-HQ` vs `SF19 UCI_Elo=3000` | `10+0.1` / 1T / 64MB / `Agg=140` | 200 | `89 - 49 - 62` | **`56.75%`** | **`+47.2 ± 41.5`** |
| `Gen3-512-HQ` vs `SF19 UCI_Elo=3000` | `20+0.2` / 1T / 128MB / `Agg=140` | 120 | `63 - 30 - 27` | **`65.00%`** | **`+107.5 ± 51.3`** |
| `Gen3-512-HQ` vs `SF19 UCI_Elo=3100` | `10+0.1` / 1T / 64MB / `Agg=120` | 160 | `57 - 48 - 55` | **`50.62%`** | **`+4.3 ± 46.1`** |
| `Gen3-512-HQ` vs `SF15 UCI_Elo=2850` | `10+0.1` / 1T / 64MB / `Agg=140` | 200 | `58 - 44 - 98` | `40.00%` | `-70.4 ± 40.3` |
| **True Lazy SMP `4T` vs `1T`** | `10+0.1` / 4T vs 1T / 128MB / `Agg=140` | 80 | `53 - 24 - 3` | **`81.25%`** | **`+254.7 ± 72.8`** |

- **Style metrics (600 games vs SF19-3000/3100 & SF15-2850)**: `9.2%` wins in ≤35 moves (SF19: `0–1.6%`), `66.8` avg winning length (SF19: `85.7–91.4`), `11.39` checks/game (SF19: `7.0–7.7`), `13.5%` heavy-sacrifice wins (`>=250 cp`).
- **Tactics (`WAC-300`)**: `253/300 (84.33%)` at 200ms, `261/300 (87.00%)` at 500ms (up from `227/300 = 75.67%` on V0).
- **Correctness**: `Perft(6) = 119,060,324` exact; 20/20 `tests/v2_tests.cpp` pass under Linux ASan+UBSan and Windows Clang 20.
- **Weight SHA-256 (`tools/nnue/weights/nnue-v3.bin`)**: `1647abe388d98043d0899dc985dc1a33e4708b804f00aab8c6a268da42aaaea1`.

---

## 3. License

MIT — see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
