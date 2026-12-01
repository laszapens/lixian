# Lixian (离弦)

**English** · [中文](README.md)

An aggressively styled chess engine written from scratch in C++20. The name means *"the arrow has left the string"* — once a position enters a tactical trajectory, Lixian would rather sacrifice material, rip open lines and drag the enemy king into a firestorm than trade down into a draw.

- **Language / protocol**: C++20, UCI, single static binary
- **Runs on**: any x86-64 CPU with AVX2/BMI2, multi-threaded, no GPU
- **Bundled dependency**: Fathom (Syzygy tablebase probing, MIT)
- **Strength**: absolute Elo is unverified. The previous 2700–2750 estimate has been withdrawn; see section 3.
- **No external engine at runtime**: search, evaluation and training are all original. Stockfish is used only as an offline sparring partner and labelling oracle.

> This research worktree also offers [Lixian Strong](strongcore/README.md), an explicitly attributed Stockfish 19 external core with bounded attacking move selection. It is separate from the MIT self-developed engine described below. The adapter is GPL-3.0-or-later; its strength must not be attributed to Lixian's own training.

---

## 1. What makes it different

Most engines optimise for safety: draw when equal, simplify when ahead. Lixian does the opposite.

Its evaluation carries an explicit **aggression weight** (`Aggression`, default 140) that applies the same king-danger model to both colors. This avoids confusing a hard-coded White bias with an attacking style. When it is down material but the enemy king is under fire, the eval adds an **initiative compensation** term so the search keeps calculating the sacrifice instead of writing it off immediately.

Combined with an opening book of 50 gambit and sharp lines (King's Gambit, Evans, Danish, Smith-Morra, Yugoslav Dragon, Najdorf, Marshall, Benko, Budapest, Albin), it routinely sets the board alight inside ten moves.

**It sacrifices when it has calculated the line, not at random.** That difference is what makes it playable.

---


### Neural research build

See [neural research notes](tools/nnue/README.md) for the compact residual architecture, integer inference, formats and training. The released residual checkpoint is included at `tools/nnue/weights/nnue-residual.bin`; run `./run-neural.sh` for UCI or `./run-neural.sh play white 1000` for a terminal game. In residual mode `NNUEWeight=100` adds the complete correction while retaining hand-written material/style terms.

## 2. Quick start

```bash
git clone <repo> && cd lixian
make -j$(nproc)

# Terminal game: you are White, 1 second per move
./lixian play

# You are Black, 1.5 seconds per move
./lixian play black 1500

# UCI mode (for Arena / Cute Chess / Nibbler and friends)
./lixian
```

In the terminal game: `moves` lists legal moves, `eval` prints the static evaluation, `hint` asks for a suggestion, `undo` takes back one move, `d` prints the board, `quit` exits.

### Web board

Node.js 18 or newer is required; there are no npm dependencies:

```bash
./ui/start.sh          # self-developed engine
./ui/start-neural.sh   # residual neural build using the released checkpoint
./ui/start-strong.sh   # Stockfish 19 adapter (install Stockfish separately)
```

The server binds to `127.0.0.1:18987` by default. Start the training monitor with `./ui/start-monitor.sh`; it listens at `http://127.0.0.1:18988` by default.

### UCI options

| Option | Default | Meaning |
|---|---:|---|
| `Hash` | 512 | Transposition table in MB, split across threads |
| `Threads` | 4 | Search threads; use 1 for fair strength testing |
| `Aggression` | 140 | 100 = neutral. Higher prizes king attacks and sacrifice compensation |
| `Contempt` | 0 | Draw score. Raising it refuses draws more often, and measurably loses Elo |
| `Book` | true | Use the built-in gambit book |
| `BookFile` | `data/gambits.txt` | Path to the book |
| `NNUEWeight` | 0 | Network blend percentage, or correction percentage in residual builds |

**Research baseline**: `Threads 1`, `Hash 64`, `Aggression 140`, `Contempt 0`, `Book false`. Gains from more threads or longer time controls require separate measurements.
**Wildest setting**: `Aggression 200`, accepting some strength loss for spectacle.

---

## 3. Measured strength

The previous 2700–2750 estimate and ±60–80 Elo uncertainty claim are withdrawn. The audit found inconsistent thread/hash settings, missing move history, unfinished games and errors being counted as draws, and NNUE weights resetting when the thread pool was rebuilt.

`tools/research_match.py` now pairs openings with colors reversed, uses identical resources, preserves history, checks legal moves, records complete PGNs and binary hashes, and reports unfinished games/errors separately. Uncertainty is computed over opening pairs. These are relative version tests, not FIDE, CCRL, or website-bot ratings.

Initial November 13, 2026 results: the search candidate scored 27 wins, 24 draws and 13 losses against the original (64 games, 60.94%), and 27 wins, 23 draws and 14 losses against the basic repair (64 games, 60.16%). This is preliminary improvement evidence, not proof of world-class strength. See `RESEARCH_2026-11-13.md` for receipts and limitations.

### Correctness

- Full standard Perft suite passes; start position at depth 6 = 119,060,324 nodes at ~52 Mnps.
- WAC tactical subset, 60 positions at 0.3 s/move: 54/60 = 90%.
- Every search change during development was gated on a small-sample match to confirm no regression.

### Time control vs. depth (measured in the middlegame)

| Time per move | Depth | Note |
|---|---|---|
| 100 ms | 13 | Blitz, clearly weaker |
| 300 ms | 14 | Around the default |
| 1000 ms | 17 | Noticeably stronger |
| 3000 ms | 19 | Historical observation |

These are historical depth observations. Selective search depth cannot be converted directly to Elo and does not establish an architectural ceiling.

---

## 4. Syzygy tablebases

Lixian probes 3-4-5 piece Syzygy tablebases (up to 7 pieces in code). This fixes the classic failure mode of **turning a won endgame into a draw**.

The tables are too large to ship in the repository, so fetch them yourself:

```bash
mkdir -p syzygy && cd syzygy
# Complete 3-4-5 set, ~940 MB. Get the file list from https://syzygy-tables.info/
```

**Verify the file sizes after downloading.** Some mirrors answer part of the requests with a ~324-byte HTML error page instead of the table; those must be deleted or every probe will fail.

At startup the engine looks in `$LIXIAN_SYZYGY`, then `./syzygy`, then `../syzygy`. If none of them contain usable tables, probing is silently disabled.

Conversion results, with Stockfish defending and Lixian playing White:

| Endgame | Result |
|---|---|
| KQ vs K | mate in 11 |
| KR vs K | mate in 21 |
| KRP vs K | mate in 35 |
| KQ vs KR | mate in 15 |

The implementation works at two levels: `TB_probe_root` at the root returns the provably optimal move directly, and `TB_probe_wdl` at interior nodes supplies exact win/draw/loss scores so the search stops floundering inside won positions.

---

## 5. Architecture

### Search

```
PVS + iterative deepening + aspiration windows
├─ transposition table: 2-way buckets, generational replacement, mate score correction
├─ pruning: null move, RFP, razoring, futility, LMP, LMR, SEE pruning
├─ extensions: check extension, IIR
├─ quiescence: captures/promotions + SEE + delta pruning + TT
└─ ordering: TT move → good/bad captures (SEE) → killers → counter-move → history
```

Time management handles `movetime`, `wtime`/`btime` with increment, and `movestogo`. Threads run independent search trees with private transposition tables, share a stop flag, and the deepest completed result is preferred, with score as the tie-break.

### Evaluation

Hand-written, tapered middlegame/endgame:

- material plus staged piece-square tables (Michniewski style)
- mobility; pawn structure (isolated, doubled, passed, candidate, backward); rooks on open files; bishop pair; knight outposts; bad bishops
- king pawn shelter and pawn storms
- threats: undefended attacked pieces, pawn attacks on pieces
- endgame mop-up: drive the king to the edge, bring your own king closer
- **initiative**: king-zone pressure weighting and sacrifice compensation, both scaled by `Aggression`

### NNUE (implemented, disabled by default)

The repository contains a complete NNUE pipeline: 768 → 256×2 → 32, dual-perspective accumulators, AVX2 inference.

It is **disabled by default** for the reason in the next section. To try it:

```bash
LIXIAN_NNUE_WEIGHT=100 ./lixian   # pure NNUE
LIXIAN_NNUE_WEIGHT=30  ./lixian   # 30% neural, 70% hand-written
```

---

## 6. NNUE research: correctness before strength claims

The previous claim that neural evaluation was demonstrably better and only limited by speed is withdrawn. Black-to-move gradients used the wrong absolute perspective; null-move children did not inherit accumulators; changing Hash or Threads reset the neural weight. Earlier results do not establish the limits of NNUE.

The research branch adds finite-difference gradient tests for both colors, trainer/inference cross-checks, deduplicated board/mirror-group validation, shuffled epochs, best-validation checkpoints and a compact `768 → 64×2 → 16` network. Material-adjudicated game outcomes are no longer used as true game-result targets.

A residual experiment learns corrections to the hand-written evaluation on quiet positions. It excludes checks and non-losing captures/promotions, retains explicit material and attacking terms at runtime, and caps the correction at ±400 centipawns. Standard networks use `LXNN2`; residual networks use `LXRN2`. Incompatible dimensions or modes are rejected.

`NNUEWeight` is an explicit UCI option and survives Hash/Threads changes. It remains zero by default until independently validated. The old data has no game identifiers: board-group separation prevents exact/mirrored-position leakage but cannot isolate every adjacent position from the same game. Independent match validation remains mandatory.

---

## 7. Training tools

```bash
# Self-play with Stockfish labelling
g++ -std=c++17 -O3 -march=native -pthread -o build/datagen tools/nnue/datagen.cpp
./build/datagen --sf /path/to/stockfish --openings tools/nnue/openings.txt \
                --out data --workers 30 --minutes 60

# Train
make trainer
./build/trainer --data data --epochs 20 --batch 512 --lr 0.0025 \
                --out weights/nnue.bin --threads 8
```

`tools/` also holds a few development-only Python scripts (they need `python-chess`): `match.py` (UCI matches with Elo estimation), `tactics.py` (EPD tactical suites), `blunders.py` (centipawn-loss analysis of PGNs). None of them are needed at runtime.

---

## 8. Known limitations

- **NNUE is off by default**. Both quality and speed require game validation; see section 6.
- `Threads` runs independent searches, not a strict shared-table Lazy SMP; its scaling benefit is not reliably quantified.
- The opening book covers 50 lines only. Once the opponent leaves it, the engine is on its own.
- Without Syzygy tables, very simple endgames (3–5 pieces) can still be finished imprecisely.
- No GPU. Neither ROCm nor CUDA is used: search is a pure CPU workload and a GPU of this class does not help at this scale.
- The strength numbers are small-sample match estimates, not an official CCRL rating.

---

## 9. Repository layout

```
src/                    engine sources
  types.h               move encoding, constants
  bitboard.{h,cpp}      bitboards, PEXT/magic slider attacks
  position.{h,cpp}      position state, Zobrist, make/unmake, SEE
  movegen.{h,cpp}       move generation
  eval.{h,cpp}          hand-written evaluation
  nnue.{h,cpp}          NNUE inference
  search.{h,cpp}        PVS search and transposition table
  book.{h,cpp}          opening book
  tbprobe_glue.{h,cpp}  Syzygy bridge
  uci.cpp               UCI protocol and terminal game
  third_party/fathom/   Fathom (MIT), tablebase probing
data/gambits.txt        50 gambit opening lines
strongcore/             Stockfish 19 adapter (GPL-3.0-or-later)
ui/                     local web board and training monitor
tests/perft.cpp         Perft verification
tools/nnue/             C++ data generator, trainer and released weights
tools/*.py              development helper scripts
```

Build targets: `make` (engine), `make perft` (verification), `make trainer` (trainer), `make debug` (ASan/UBSan).

Requirements: x86-64 with AVX2 and BMI2 (built with `-march=native`). Without BMI2 the slider attacks fall back to magics and run somewhat slower.

---

## 10. Licence

MIT. See [LICENSE](LICENSE).

The vendored Fathom library is MIT (Ronald de Man, basil00, Jon Dart). Full attribution and licence texts are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

The self-developed C++ engine has no Stockfish runtime dependency. The optional `strongcore/` mode explicitly runs an external Stockfish core and has separate GPL licensing and provenance; see its documentation.

---

## 11. One line

Lixian is a **style-first engine that can actually play**: it lights fires on the kingside, sacrifices for the attack, and drags opponents into calculation with gambit openings. It reports reproducible relative version results rather than an uncalibrated Elo claim.
