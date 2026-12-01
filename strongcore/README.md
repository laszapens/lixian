# Lixian Strong / 离弦强核

**This is a separate mode powered by Stockfish 19. It is not the original Lixian engine and is not a claim that Lixian's own training produced Stockfish-level strength.**

**这是明确使用 Stockfish 19 计算核心的独立模式，不是原离弦引擎，也不是“离弦自研训练达到 Stockfish 水平”的声明。**

The original MIT C++ engine and compact residual research remain in the parent project. This directory contains a GPL-3.0-or-later Python UCI adapter. Stockfish remains an external process with its own GPLv3 source and notices; python-chess is also a separately installed GPL dependency. Preserve their licenses and corresponding source if distributing a bundle.

原有 MIT 自研引擎及残差网络继续保留。本目录的 UCI 适配器使用 GPL-3.0-or-later，外部 Stockfish 核心保留其 GPLv3 源码及归属，python-chess 为单独安装的 GPL 依赖。分发整包时必须保留相应许可证和源码，不可只标注原项目的 MIT。

## What the style layer does / 风格层做什么

- `Aggression <= 100` or `StyleTolerance = 0`: search one principal variation and keep the core's move. / 单主变，直接使用核心着法。
- Otherwise, request three principal variations within the same total time budget. Among complete same-depth lines no more than `StyleTolerance` centipawns below the best reported score, prefer king pressure, checks and forcing activity. / 同一总时间预算内计算三条主变，仅在同深度、分差很小的候选中偏向王攻、将军和主动着。
- A reported mate is preserved. Partial/lowerbound/upperbound alternatives do not displace a complete main line. / 保留杀棋，不用浅层或不完整分数替换主变。
- Default tolerance is 20 cp and is capped at 40 cp. This bounds the **reported score difference**, not true objective loss; search evaluations are estimates. / 默认容忍 20 厘兵，最大 40；只约束搜索报告的分差，不保证真实局面损失。
- No fixed gambit is forced, and the mode never intentionally discards a rook simply to look aggressive. Sound sacrifices can emerge from the core's search. / 不强制弃兵线路，也不会为了显得进攻而硬送车；合理弃子由搜索判断。

## Run / 运行

The official Stockfish release is not bundled in this repository. Download the `sf_19` source archive from the [upstream releases page](https://github.com/official-stockfish/Stockfish/releases/tag/sf_19), verify it against `PROVENANCE.json`, and build it with its own Makefile. / 仓库不捆绑 Stockfish 发布包；请从上游发布页下载 `sf_19` 源码，按 `PROVENANCE.json` 校验并用其 Makefile 构建。

```bash
python3 -m pip install python-chess
export LIXIAN_STRONG_CORE=/absolute/path/to/stockfish
python3 strongcore/lixian_strong.py
```

`./run-strong.sh` uses the same external-core configuration. The `id name` and startup information clearly identify the core. Configure `Threads`, `Hash`, `Aggression`, and `StyleTolerance` via UCI. The local web UI can use `./ui/start-strong.sh`; it remains stopped unless explicitly started.

## Sources and limits / 来源与边界

Official upstream: `official-stockfish/Stockfish`, release `sf_19`, published September 5, 2026. The downloaded release archive includes its matching C++ source and GPL text. The matching network name is `nn-1a298aa575a0.nnue`; the full hash is recorded in `PROVENANCE.json`.

The wrapper is not a new neural trainer. Its purpose is to provide a strong playing option while the self-developed engine continues to improve. MultiPV spends time exploring alternatives and may lower strength relative to an unmodified single-PV core. No claim of equal strength to stock Stockfish or of a particular Elo follows without measurement.

它不是新的神经训练器，而是在自研路线继续改进时提供高强度对弈选项。多主变会分散计算资源，因此不宣称与原版单主变 Stockfish 完全同强，也不直接宣称某个 Elo。

启动入口：`./run-strong.sh`（UCI）；`./ui/start-strong.sh`（本地棋盘）。本轮只准备入口，没有重新打开已关闭的棋盘。 / Launchers: `./run-strong.sh` for UCI, `./ui/start-strong.sh` for the local board. The board remains stopped.
