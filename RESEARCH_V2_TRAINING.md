# 离弦 Lixian 2.0 架构演进与 NNUE v3 (`LXNN3`) 训练研究报告

本文完整记录 **离弦 Lixian 2.0**（自研 C++20 引擎 + 自研 `LXNN3` 视角神经网络）从零迭代、数据构建、大规模训练、高精度量化发现到配对实测验证的全过程，供开源社区完整复现与审计。

- **开源许可与独立性**：自研引擎代码、训练器、数据管线与随仓库发布的 `LXNN3` 权重 [tools/nnue/weights/nnue-v3.bin](tools/nnue/weights/nnue-v3.bin) 均采用 **MIT 许可**（公开训练语料源自 CC0-1.0 的 `Lichess/chess-position-evaluations` 及本引擎自博弈）。Stockfish 仅在开发期用作外部测试对手与开局库防错检验，**不参与运行时，亦不链接或分发**。
- **科学评测边界**：遵循 [tools/research_benchmark.md](tools/research_benchmark.md)，所有对局均使用 `fastchess 1.8.3` 在相同开局上交换黑白成对复赛、完整历史、零超时/非法着，明确标注对手引擎版本与 `UCI_Elo` 配置，不外推未校准的 FIDE / CCRL 绝对等级分。

---

## 1. 引擎核心演进（`V0 -> V2.0 -> V2.1 -> V2.2`）

| 阶段 | 主要改动 | 实战验证结论（`10+0.1`，1T，64MB，`Book=false`） |
| :--- | :--- | :--- |
| **V0 基线** | 原始版本 (`V0-Orig`) 与 2026-11 紧凑残差版 (`V0-Neural`) | `V0-Neural` vs `SF15-2100`: `51.67% (+11.6 ± 61.2 Elo)`；vs `SF15-2300`: `17.08% (-274.4 ± 70.9 Elo)`；`WAC-300 (200ms)`: `227/300 (75.67%)` |
| **V2.0 HCE** | 4-way 共享无锁 TT、True Lazy SMP、Singular Extensions + Multi-Cut、ProbCut、IIR、Log-table LMR、Correction History、SEE 剪枝、`LXNN3` + Finny Table 骨架 | 纯手工评估（未开 NNUE）对 `V0-Orig` **`104W/15D/1L (+447.1 ± 86.5 Elo)`**；对 `V0-Neural` **`77W/17D/26L (+157.7 ± 63.7 Elo)`** |
| **V2.1** | 4-ply `ContinuationHistory`、`ContinuationCorrection`、TT 保存原始 `staticEval`、`ss-4` improving 回退、O(1) 位棋盘 `fastKingPressure`、节点占比时间管理 | 20/20 单元测试全过（ASan+UBSan） |
| **V2.2（最终搜索）** | `PawnHistory[512][PIECE_NB][64]`、孤王杀棋辅助（≤6 子）、50 步衰减与 TT 保护、NNUE 标定 RFP、`ttPV` 感知 LMP/Futility、O(1) 扩展 `isKingAttackMove`、修正 NMP 验证防递归 (`nmpMinPly`)、Patricia 标定 `Eval::applyStyle`、多线程最终 PV 同步与 `EvalFile` 自动激活 `NNUEWeight=100` | 对 V2.1 `+4.34 Elo`（淘汰过剪的实验分支 V2.3 `-2.17 Elo`）；新版 `applyStyle` 较旧版 **`+17.4 Elo` (`LOS 82.2%`)**；True Lazy SMP **`4T vs 1T = 53W/24D/3L (+254.7 ± 72.8 Elo, LOS 100%)`** |

---

## 2. `LXNN3` 神经网络与 5,811 万训练数据集

### 2.1 网络拓扑与推理设计 (`src/nnue.{h,cpp}`)
- **拓扑**：`(8 × 768 → HL) × 2 → 8` 双视角累加器（默认冠军 `HL=512`）。
  - **8 王桶（King Buckets）+ 水平镜像**：底线细分为 4 桶以精细刻画易位与王城结构；王在 `e–h` 线时水平镜像压缩特征空间。
  - **8 输出桶（Output Buckets）**：按棋盘剩余子力 `(pieces - 2) / 4` 自动切分阶段权重。
  - **激活函数**：`SCReLU(x) = clamp(x, 0, QA)^2`。
  - **增量更新**：每线程 **Finny Table**（`[2][2][8]`），跨王桶换桶仅做位棋盘异或差分；常规走法使用融合单遍 AVX2 `sub1Add1` / `sub2Add1` / `sub2Add2`。

### 2.2 训练数据集（总计 `58,117,013` 条有效 32 字节 `.v2` 记录，0 条损坏）
1. **公开 CC0-1.0 数据（`46,965,313` 条）**：
   - 来源：HuggingFace `Lichess/chess-position-evaluations`（`data_0000..0004.parquet`）。
   - 清洗管线：[tools/nnue/convert_lichess_parquet.py](tools/nnue/convert_lichess_parquet.py)（仅保留 PV1 主变、`depth >= 18`、静态最佳着、过滤正在将军与杀棋、`|cp| <= 3000`、打包 32 字节 `.v2` 格式并打上 `sharp` / `sacrifice` 标签）。
2. **离弦自博弈真实 WDL 数据（`11,151,700` 条，来自 `125,306` 盘自对弈）**：
   - 生成工具：[tools/nnue/datagen_v2.cpp](tools/nnue/datagen_v2.cpp)（进程内直连 Lixian V2 搜索核心，无 UCI 管道开销）。
   - 种子配置：`Gen2-512` 引擎、`nodes = 5000..8000`、`Aggression = 100`，开局混合 `openings_3k.epd` 与 **4× 过采样**的 228 条激进弃兵谱 [data/gambits.txt](data/gambits.txt)，写入真实胜负 `wdl` 与 `game_id`（含 `2.79M` 尖锐局面、`1.25M` 弃子局面）。

### 2.3 训练超参数与梯度验证 (`tools/nnue/trainer_v3.cpp`)
- **梯度验证**：`--check-grad` 双视角解析梯度 vs 有限差分最大相对误差 **`7.01e-06`（PASS）**。
- **Stage-1（主训练，14 epochs）**：
  - 优化器：AdamW，`batch = 16384`，余弦学习率 `0.0025 → 2e-5`，权重衰减 `wd = 0.001`（仅对权重衰减、不对偏置衰减）。
  - 损失函数：WDL-CP 混合 `|pred - target|^2.5`，其中 `target = 0.70 * sigmoid(cp/400) + 0.30 * wdl/2`（有真实胜负标签时）。
- **Stage-2（Patricia Fire 消融实验，4 epochs）**：
  - 从 Stage-1 `.ckpt` 恢复并重置 AdamW，`lr = 0.00035 → 1e-5`，`lambda = 0.65`，`sharp_boost = 2.0`，`sac_boost = 3.0`。
  - 实测结论：`512-Fire` 在几乎持平 Elo（`-8.7 ± 34.1 Elo`）的同时将重度弃子率 (`Sac>=250%`) 提高至 **2.42×**（`15.0%` vs `6.2%`），但在 `768` / `1024` 上分别掉 `50.3` / `21.7 Elo`；最终选择纯棋力与战术稳定性最佳的 **`Gen3-512-HQ` Stage-1** 作为默认发布权重。

---

## 3. 两大核心实验发现

### 发现一：`QA=1024, QB=2048` 高精度量化（免费净赚约 `+95 Elo`）
运行 4,096 局确定性量化门禁 [tools/nnue/verify_quant_gate.cpp](tools/nnue/verify_quant_gate.cpp) 时发现，旧版 `QA=255, QB=64` 在真实训练网络上会引入高达 **`p99 = 44.5–47.4 cp`、`max = 51.9–64.2 cp`** 的输出层量化噪声（未通过 `p99 <= 3.0 cp, max <= 10.0 cp` 门槛）。

我们在 [src/nnue.cpp](src/nnue.cpp) 与 [tools/nnue/export_hq_lxnn3.py](tools/nnue/export_hq_lxnn3.py) 中升级为：
- 特征累加器保持 `int16_t` + `QA=1024`（在 1,000 个真实 Lichess 局面上验证有 `3.1×–3.3×` 溢出余量，0 次溢出）；
- 输出权重按 `QB=2048` 量化存储，加载时一次性预缩放为 `float32`，推理走 AVX2 FMA 向量点积。

**结果（0 重训，仅重新导出 `.ckpt -> .bin`）**：量化误差暴降 **20 倍**，全部 6 个 Gen3 网络一次性通过 4,096 局量化门禁：

| 网络（`QA=1024, QB=2048`） | `p50` 误差 | `p95` 误差 | `p99` 误差 | `max` 误差 | 门禁结果 |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`Gen3-512-HQ`（冠军发布）** | **`0.458 cp`** | **`1.417 cp`** | **`1.887 cp`** | **`2.965 cp`** | **PASS** |
| `Gen3-512-Fire-HQ` | `0.481 cp` | `1.494 cp` | `2.058 cp` | `3.165 cp` | PASS |
| `Gen3-768-HQ` | `0.493 cp` | `1.436 cp` | `2.018 cp` | `2.711 cp` | PASS |
| `Gen3-768-Fire-HQ` | `0.490 cp` | `1.533 cp` | `2.057 cp` | `3.156 cp` | PASS |
| `Gen3-1024-HQ` | `0.463 cp` | `1.386 cp` | `1.886 cp` | `2.773 cp` | PASS |
| `Gen3-1024-Fire-HQ` | `0.486 cp` | `1.564 cp` | `2.114 cp` | `3.208 cp` | PASS |

### 发现二：绝不唯验证集 Loss 论英雄（`HL=512 >> HL=768 >> HL=1024`）
尽管 `HL=1024` 在离线验证集上取得了最低 loss（`0.002301`），但在全高精度公平实测中，**`HL=512` 全面击败 `768` 和 `1024`**：

| 架构 | Train / Val Loss (gap) | 同节点 `bench 14` | vs `SF19-3000` (10+0.1) | vs `SF19-3100` (10+0.1) | vs `SF15-2850` (10+0.1) | 两两直接交锋 |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`Gen3-512-HQ` 👑** | `0.001781 / 0.002479` (`0.00070`) | **`810k nps`** (`2.25M` nodes) | **`56.75% (+47.2 ± 41.5)`** | **`44.75% (-36.6 ± 39.5)`** | **`40.00% (-70.4 ± 40.3)`** | 胜 `768-HQ` **`+63.7 ± 41.6 Elo` (`LOS 99.90%`)** |
| `Gen3-768-HQ` | `0.001561 / 0.002373` (`0.00081`) | `695k nps` (`2.37M` nodes) | `55.00% (+34.9 ± 45.5)` | `49.06% (-6.5 ± 47.5)` | `31.87% (-132.0)` | 胜 `1024-HQ` **`+54.8 Elo`** |
| `Gen3-1024-HQ` | `0.001376 / 0.002301` (`0.00093`) | `588k nps` (`2.51M` nodes) | `51.50% (+10.4 ± 38.7)` | `36.25% (-98.1 ± 44.9)` | `27.50% (-168.4 ± 45.8)` | 负于 `768-HQ` (`42.19%`) |

**固定节点剥离实验（`nodes=25000`, 120 局, `Agg=100`）**：即使剥离速度优势，`Gen3-512-HQ` 仍以 **`49W/35D/36L (+37.8 ± 56.2 Elo, LOS 90.98%)`** 战胜 `Gen3-768-HQ`；叠加 L1 缓存友好带来的 `+16.5% NPS`（约 `+25.9 Elo`），正好精准闭合定时赛的 **`+63.7 Elo`** 差距（`37.8 + 25.9 = 63.7`）。在 5,800 万数据规模下，`HL=512` 过拟合更小、搜索树截断更干净、节点速度更快。

---

## 4. 完整验证榜单与风格统计

### 4.1 关键基准赛（冠军 `Gen3-512-HQ`，`Book=false`）

| 对阵 | 时限 / 线程 / 哈希 / 风格 | 局数 | W - D - L | 得分率 | Elo 差 (95% CI) | LOS |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `Gen3-512-HQ` vs `Gen2-512` | `10+0.1` / 1T / 64MB / `Agg=140` | 160 | `90 - 55 - 15` | `73.44%` | **`+176.7 ± 42.9`** | 100.0% |
| `Gen3-512-HQ` vs `LixianV0-Neural` | `10+0.1` / 1T / 64MB / `Agg=140` | 160 | `146 - 7 - 7` | **`93.44%`** | **`+461.4 ± 111.6`** | 100.0% |
| `Gen3-512-HQ` vs `SF19-3000` (1T) | `10+0.1` / 1T / 64MB / `Agg=140` | 200 | `89 - 49 - 62` | `56.75%` | **`+47.2 ± 41.5`** | 98.83% |
| `Gen3-512-HQ` vs `SF19-3000` (1T) | **`20+0.2` / 1T / 128MB / `Agg=140`** | 120 | **`63 - 30 - 27`** | **`65.00%`** | **`+107.5 ± 51.3`** | **100.0%** |
| `Gen3-512-HQ` vs `SF19-3100` (1T) | `10+0.1` / 1T / 64MB / `Agg=120` | 160 | `57 - 48 - 55` | **`50.62%`** | **`+4.3 ± 46.1`** | 57.37% |
| `Gen3-512-HQ (Agg=120)` vs `Agg=140` | `10+0.1` / 1T / 64MB | 160 | `39 - 90 - 31` | `52.50%` | `+17.4 ± 35.1` | 83.54% |
| `Gen3-512-HQ (Agg=120)` vs `Pure-100` | `10+0.1` / 1T / 64MB | 160 | `18 - 90 - 52` | `39.38%` | `-75.0 ± 30.2` | 0.00% |
| **True Lazy SMP `4T` vs `1T`** | `10+0.1` / 4T vs 1T / 128MB / `Agg=140` | 80 | **`53 - 24 - 3`** | **`81.25%`** | **`+254.7 ± 72.8`** | **100.0%** |

- **`WAC-300` 战术题库**：`253/300 (84.33%)`（200ms），`261/300 (87.00%)`（500ms）；原版 V0 为 `227/300 (75.67%)`。
- **风格指标（600 局对阵 SF19-3000/3100 & SF15-2850，[tools/style_metrics.py](tools/style_metrics.py)）**：
  - `ShortWin%(<=35 moves)`：**`9.2%`**（SF19-3100 `0.0%`，SF19-3000 `1.6%`）
  - `AvgWinLen`：**`66.8`** 回合（SF19-3000 `91.4`，SF19-3100 `85.7`）
  - `Checks/G`：**`11.39`**（SF19 `7.00–7.71`）
  - `Sac>=250%`：**`13.5%`**（高于 SF19-3000 `9.5%`、SF19-3100 `13.0%`、SF15-2850 `12.0%`）

### 4.2 实战名局摘录（`Gen3-512-HQ` 对阵 Stockfish 19）

**名局 1：执黑弃双轻子 + 弃后升变绝杀 `SF19-3100`（34 回合，最大少子 `-14.20`）**
```pgn
[Event "Fastchess Tournament"]
[White "SF19-3100"]
[Black "LixianV2.2-512HQ"]
[Result "0-1"]
[FEN "rnbqkb1r/pppp2pp/4pn2/5p2/3P4/6PN/PPP1PPBP/RNBQK2R b KQkq - 0 1"]

1... d5 2. c4 Bd6 3. O-O O-O 4. Nc3 c6 5. Qc2 a5 6. Rd1 Ra7 7. a3 b6 8. Nf4 Qe7
9. b3 Nbd7 10. Na4 b5 11. Nb2 g5 12. Nfd3 f4 13. gxf4 gxf4 14. cxb5 Nh5 15. b6 Nxb6
16. Kh1 Qh4 17. Qxc6 f3 18. Qxd6 fxg2+ 19. Kg1 Raf7 20. f3 Rd7 21. Qxb6 Rg7 22. Nf2 e5
23. dxe5 Rg6 24. Qd4 Qe7 25. Qxd5+ Be6 26. Qd6 Qe8 27. Qd3 Qf7 28. Nc4 Kh8 29. Qe4 Ng7
30. Nd6 Qe7 31. Qe3 Nh5 32. Rb1 Qh4 33. Rd4 Qxh2+ 34. Kxh2 g1=Q# 0-1
```

**名局 2：执白 15 回合连将 9 步追杀 `SF19-3000` 国王至 `h4`（最大少子 `-6.30`）**
```pgn
[Event "Fastchess Tournament"]
[White "LixianV2.2-512HQ"]
[Black "SF19-3000"]
[Result "1-0"]
[FEN "rnbqkb1r/p1ppp1pp/1p3n2/6B1/3Pp3/2N5/PPP2PPP/R2QKBNR w KQkq - 0 1"]

1. f3 Nc6 2. fxe4 e5 3. Nf3 Nxd4 4. Nxd4 exd4 5. e5 dxc3 6. exf6 cxb2
7. f7+ Kxf7 8. Bc4+ Kg6 9. Bd3+ Kxg5 10. Qd2+ Kh4 11. Qf4+ Kh5 12. g4+ Kh4
13. Qg3+ Kg5 14. Qe5+ Kh4 15. Qh5# 1-0
```

---

## 5. 复现训练管线与产物校验

完整端到端复现脚本见 [tools/cluster/train_lxnn3_pipeline.sh](tools/cluster/train_lxnn3_pipeline.sh)，核心构建与校验命令如下：

```bash
# 1. 编译引擎、训练器、自博弈生成器、量化门禁与单元测试
make -j$(nproc) all trainer-v3 datagen-v2 verify-quant check

# 2. 梯度自检（解析梯度 vs 有限差分）
./build/trainer-v3 --check-grad

# 3. 完整复现管线（转换 Lichess Parquet -> 自博弈 -> 训练 -> HQ 导出 -> 4096 量化门禁）
bash tools/cluster/train_lxnn3_pipeline.sh
```

- **冠军权重 (`tools/nnue/weights/nnue-v3.bin`, 6,308,928 B)** SHA-256：
  `1647abe388d98043d0899dc985dc1a33e4708b804f00aab8c6a268da42aaaea1`
- **本地 Windows 原生实测（Ryzen 5 5600X, Clang 20, `-DLIXIAN_USE_PEXT`）**：
  - `Perft(6)`：`119,060,324` 节点精确一致（`45.4 Mnps`）
  - `tests/v2_tests.cpp`：20/20 全通过（Linux ASan+UBSan 与 Windows 原生双平台验证）
  - `bench 14`（1T, `nnue=1`）：`1.57 Mnps`（`Agg=140`）/ `1.83 Mnps`（`Agg=100`）
