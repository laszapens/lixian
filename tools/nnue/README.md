# Neural research / 神经评估研究

The shipped search remains independent of Stockfish. Existing data was labelled by an external Stockfish process; Stockfish is neither linked nor redistributed. / 引擎运行时不依赖 Stockfish，旧数据由外部 Stockfish 进程标注。

## Architectures / 架构

- Standard: 768 binary piece-square inputs per perspective, 256 or 64 accumulator units, concatenated in side-to-move order, a 32- or 16-unit hidden layer, and one scalar output. / 普通网络：双视角子格特征、增量累加器和单输出。
- Residual: the compact 64/16 architecture predicts `teacher_cp - HCE_140_cp`, clipped to ±400 cp during data preparation. Inference adds the bounded prediction to the current HCE rather than replacing material/initiative terms. / 残差网络只学习手写评估的有界修正，保留子力、王攻和主动权项。
- Integer inference: int16 feature weights/accumulators, per-row int16 hidden weights with int32 AVX2 products, then float output. Scales are derived from conservative bounds at load time. Weights on disk remain float32. / 整数推理使用 int16 累加器与权重、int32 内积、浮点输出；磁盘仍保存浮点权重。

There is no claim that this matches modern Stockfish's architecture or strength. / 这不是现代 Stockfish 架构或棋力的复刻声明。

## Reproduce a compact residual build / 复现紧凑残差构建

```bash
make -j2 BUILD_DIR=build-neural ENGINE=lixian-neural \
  CPPFLAGS='-DLIXIAN_L1=64 -DLIXIAN_L2=16 -DLIXIAN_RESIDUAL -DLIXIAN_QUANTIZED' all check
```

Build directories and compiler-flag stamps prevent accidental mixing of architectures. / 独立构建目录和编译参数戳防止混用不同架构的旧目标文件。

Training uses the same `LIXIAN_L1`, `LIXIAN_L2` and `LIXIAN_RESIDUAL` definitions, but does not need `LIXIAN_QUANTIZED`:

```bash
make BUILD_DIR=build-training \
  CPPFLAGS='-DLIXIAN_L1=64 -DLIXIAN_L2=16 -DLIXIAN_RESIDUAL' trainer
mkdir -p weights
./build-training/trainer --data /path/to/residual-shards \
  --out weights/residual.bin --threads 16 --epochs 16 --batch 1024 \
  --max-samples 2000000 --validation-samples 50000 --lr 0.001 --seed 20261113
```

`prepare_residual.cpp` must generate residual shards first; do not pass original absolute-score shards to a residual trainer. The cloud job `tools/cluster/residual_job.sh` documents the full preprocessing/build sequence. / 必须先由 `prepare_residual.cpp` 生成修正量标签，不能把原始绝对分数当作残差训练；完整顺序见云端作业脚本。

## Load explicitly / 显式加载

```bash
LIXIAN_NNUE=/absolute/path/residual.bin LIXIAN_NNUE_WEIGHT=100 ./lixian-neural
```

For this build, `NNUEWeight=100` means 100% of the bounded correction **in addition to** HCE. It does not mean replacing HCE with a pure network. Standard non-residual builds instead interpret the weight as a blend percentage. / 残差模式的 100 表示完整添加修正量，仍保留全部手写评估；普通模式才是按百分比混合。

`isready` reports whether a network loaded and the configured weight. `eval` reports the active evaluator. Weight survives changes to Hash and Threads. Ordinary `LXNN2` and residual `LXRN2` files are not interchangeable. / `isready` 回报加载与权重，`eval` 回报实际使用的评估；两种文件格式不互通。

## Evidence and limitations / 证据与限制

See `tests/trainer_gradient.cpp`, `tests/trainer_inference.cpp`, `tests/research_regressions.cpp`, `tests/nnue_probe.cpp`, and `tools/research_benchmark.md`. Re-run the error gate on each new checkpoint before using integer inference. / 每个新检查点都需重新验证量化误差。

The old 120-byte records omit castling, en-passant, halfmove clock and game IDs. Board/mirror-group validation removes exact duplicates but is not a game-level split. Quiet filtering cannot restore omitted state. The residual model was trained around Aggression 140; other aggression settings retain explicit style terms but require new match validation. No general Elo rating follows from the development matches.

旧数据缺少完整局面状态与游戏 ID；局面分组不等于按棋局分组，过滤静态局面也无法恢复缺失信息。残差模型围绕进攻参数 140 训练，其他参数仍保留风格项，但需要重新对战验证。开发期对照不能直接推出绝对 Elo。
