# 离弦 Lixian 2.0

[English](README.en.md) · **中文**

一个从零写起的极端进攻型国际象棋引擎。名字取自「箭已离弦」——**难知如阴，侵略如火**：局面一旦进入战术轨道，它更愿意弃子、开线、把王拖进火网，而不是把局面简化成和棋。

- **语言 / 接口**：C++20，UCI 协议，单文件可执行（AVX2 / FMA / BMI2-PEXT）
- **神经网络**：自研 `LXNN3` 视角 NNUE `(8×768 → 512)×2 → 8`（SCReLU + Finny Table + `QA=1024 / QB=2048` 高精度 AVX2 FMA 输出层），权重随仓库内置于 [tools/nnue/weights/nnue-v3.bin](tools/nnue/weights/nnue-v3.bin)，启动自动加载
- **多线程**：共享置换表 True Lazy SMP（4 线程相对单线程实测 **`+254.7 ± 72.8 Elo`**，`LOS 100%`）
- **开局库**：228 条经 Stockfish 19 深度检验的尖锐弃兵与王攻开局线路（[data/gambits.txt](data/gambits.txt)）
- **依赖**：Fathom（Syzygy 残局库探测，MIT，已内置）；无 GPU 依赖，**运行时 100% 独立于 Stockfish**（Stockfish 仅在开发期作外部陪练对手与开局防错检验，不参与运行时，亦不链接或分发）

> 本研究工作区另保留独立的 [离弦强核](strongcore/README.md)（GPL-3.0-or-later，明确使用外部 Stockfish 19 核心）。本文档与自研 MIT 引擎 `Lixian 2.0` 的全部基准数据均来自纯自研 C++ 引擎，不混用强核。

---

## 1. 快速开玩（图形化棋盘 · 氛围模式）

### Windows 一键开玩（推荐）

需安装 Node.js 18+（无需任何 `npm install`，100% 离线运行）：

1. **双击 [play.bat](play.bat)**（或运行 `powershell -ExecutionPolicy Bypass -File ui/start.ps1`）
2. 浏览器自动打开本地棋盘，直接与最终版 **离弦 2.0 (`lixian.exe` + `nnue-v3.bin`)** 对弈！
   - 支持 **翻转棋盘（快捷键 `F`）**、执白 / 执黑 / 随机、调节思考时间 / 线程数 / 进攻欲望（`Aggression`）与弃子开局库开关
   - 内置 **氛围模式（Atmosphere Mode）**：根据实时局面评估、将军、弃子主动权与杀王压迫感，动态切换背景水墨/火烬粒子、暗角呼吸灯、视觉冲击与可选合成音效，让你直观体验离弦「难知如阴，侵略如火」的压迫感。

### 重新编译

**Windows (Clang 20 / LLVM)**：
```powershell
powershell -ExecutionPolicy Bypass -File build_win.ps1
```
（自动编译 `lixian.exe`，默认 `HL=512`，启用 `-O3 -march=native -DLIXIAN_USE_PEXT`；在 Ryzen 5 5600X 上单核 NNUE `bench 14` 实测 `1.57 Mnps`。）

**Linux / macOS (GCC 12+ / Clang)**：
```bash
make -j$(nproc)

# 终端对弈：你执白，每步 1 秒
./lixian play

# 网页棋盘
./ui/start.sh

# UCI 模式（Arena / Cute Chess / Nibbler 等 GUI）
./lixian
```

---

## 2. UCI 选项

| 选项 | 默认 | 说明 |
|---|---:|---|
| `Hash` | 64 | 共享置换表大小（MB） |
| `Threads` | 1 | True Lazy SMP 搜索线程数（对弈推荐 2–4；研究基准固定 1） |
| `Aggression` | 140 | `100` = 纯粹最强，`120` = 均衡锋利，`140` = 侵略如火（默认），`160+` = 疯魔弃子 |
| `Contempt` | 0 | 额外和棋分值 |
| `Book` | true | 使用内置 228 条激进弃兵开局库 |
| `BookFile` | `data/gambits.txt` | 开局库路径 |
| `EvalFile` | `tools/nnue/weights/nnue-v3.bin` | `LXNN3` 权重路径（自动发现并启用 `NNUEWeight=100`） |
| `NNUEWeight` | 100 | 0–100，默认 100（全 NNUE + Patricia 标定风格项） |
| `SyzygyPath` | `<empty>` | Syzygy 残局库目录（自动探测 `$LIXIAN_SYZYGY`、`./syzygy`） |

---

## 3. 核心架构升级（Lixian 2.0）

### 搜索 (`src/search.{h,cpp}`)
- **PVS + 迭代加深 + Aspiration Window + True Lazy SMP**（共享无锁 4-way 置换表 + 辅助线程深度偏移多样性）
- **精细化评估修正与历史表**：1/2/4 步 `ContinuationHistory`、`PawnHistory`、`CaptureHistory`、`Pawn / Minor / Major / Continuation Correction History`
- **现代剪枝与扩展**：NNUE 标定 RFP、IIR、Razoring、带验证且防无限递归 (`nmpMinPly`) 的 NMP、Singular Extensions + Multi-Cut、ProbCut、Log-table LMR（含 `ttPV`/改善标志/历史/王攻保护）、LMP、Futility & SEE 剪枝、50 步规则衰减与残局杀王辅助
- **进攻保护机制**：O(1) 位棋盘王区威胁与王攻着法识别（`Eval::isKingAttackMove`），在保持高搜索精度的同时保护有威胁的弃子与王攻线路不被过度剪枝

### 评估与神经网络 (`src/nnue.{h,cpp}`, `src/eval.{h,cpp}`)
- **网络拓扑**：`LXNN3` `(8×768 → 512)×2 → 8`（8 王桶 + 水平对称镜像 + 8 子力阶段输出桶 + SCReLU）
- **Finny Table 增量更新**：每线程缓存 `[color][mirror][bucket]` 累加器，换王桶仅计算位棋盘差分；普通/吃子/易位走法采用单遍融合 AVX2 `int16` 向量更新
- **高精度量化 (`QA=1024, QB=2048`)**：保留 `int16` 累加器（实测 3× 以上溢出余量），输出层预缩放为 `float32` AVX2 FMA 内积，把 4,096 局浮点/量化误差从旧版的 `p99=47 cp / max=64 cp` 压缩至 **`p50=0.458 cp / p99=1.887 cp / max=2.965 cp`（PASS）**
- **训练数据（5,811 万高质量局面）**：4,697 万公开 CC0-1.0 Lichess 评估局面（PV1 静态、深度 ≥18）+ 1,115 万离弦自博弈真实 WDL 局面（125,306 局，含 4× 过采样弃兵开局）
- **Patricia 风格层 (`Eval::applyStyle`)**：在 NNUE 基础分上叠加对称王区攻击势能与弃子主动权补偿

---

## 4. 实测验证结果与训练复现

完整的数据构建、5,811 万局面训练过程、消融实验、名局棋谱与端到端复现脚本请见 **[RESEARCH_V2_TRAINING.md](RESEARCH_V2_TRAINING.md)**、[tools/nnue/README.md](tools/nnue/README.md) 与 [tools/cluster/train_lxnn3_pipeline.sh](tools/cluster/train_lxnn3_pipeline.sh)。

以下全部对局均由 `fastchess 1.8.3` 执行：相同开局库（`openings_3k.epd`，随机 16 半步开局）交换黑白成对复赛、完整历史、零超时/非法着。对手明确标注引擎版本与 `UCI_Elo` 设定，**不外推为未校准的 FIDE / CCRL 绝对等级分**。

### 4.1 代际跃升与冠军选型（`10+0.1`，单核 1T，64MB，`Book=false`，`Aggression=140`）

| 对阵 | 局数 | W - D - L | 得分率 | Elo 差 (95% CI) | LOS |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `V2.0 HCE` vs `V0-Orig`（原版） | 120 | `104 - 15 - 1` | `92.92%` | **`+447.1 ± 86.5`** | 100.0% |
| `V2.0 HCE` vs `V0-Neural`（旧残差） | 120 | `77 - 17 - 26` | `71.25%` | **`+157.7 ± 63.7`** | 100.0% |
| `Gen3-512-HQ` vs `Gen2-512` | 160 | `90 - 55 - 15` | `73.44%` | **`+176.7 ± 42.9`** | 100.0% |
| **`Gen3-512-HQ` vs `Gen3-768-HQ`** | 160 | **`63 - 63 - 34`** | **`59.06%`** | **`+63.7 ± 41.6`** | **99.90%** |
| **`Gen3-512-HQ` vs `Gen3-768-HQ`（固定 25k 节点）** | 120 | **`49 - 35 - 36`** | **`55.42%`** | **`+37.8 ± 56.2`** | **90.98%** |
| **`Gen3-512-HQ` vs `LixianV0-Neural`** | 160 | **`146 - 7 - 7`** | **`93.44%`** | **`+461.4 ± 111.6`** | **100.0%** |
| **True Lazy SMP `4T` vs `1T`**（128MB） | 80 | **`53 - 24 - 3`** | **`81.25%`** | **`+254.7 ± 72.8`** | **100.0%** |

### 4.2 外部陪练阶梯与风格指标（冠军 `Gen3-512-HQ`，`Book=false`，`Aggression=140`）

| 对手（精确配置） | 时限 / 线程 / 哈希 / 风格 | 局数 | W - D - L | 得分率 | Elo 差 (95% CI) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `SF19 UCI_Elo=3000` (1T) | `10+0.1` / 1T / 64MB / `Agg=140` | 200 | `89 - 49 - 62` | **`56.75%`** | **`+47.2 ± 41.5`** |
| `SF19 UCI_Elo=3000` (1T) | **`20+0.2` / 1T / 128MB / `Agg=140`** | 120 | **`63 - 30 - 27`** | **`65.00%`** | **`+107.5 ± 51.3`** |
| `SF19 UCI_Elo=3100` (1T) | `10+0.1` / 1T / 64MB / `Agg=140` | 200 | `60 - 59 - 81` | `44.75%` | `-36.6 ± 39.5` |
| `SF19 UCI_Elo=3100` (1T) | `10+0.1` / 1T / 64MB / `Agg=120` | 160 | **`57 - 48 - 55`** | **`50.62%`** | **`+4.3 ± 46.1`** |
| `SF15 UCI_Elo=2850` (1T) | `10+0.1` / 1T / 64MB / `Agg=140` | 200 | `58 - 44 - 98` | `40.00%` | `-70.4 ± 40.3` |

> 注：Stockfish 15 与 Stockfish 19 的 `UCI_Elo` 标尺不同（SF15 上限 2850 实际明显强于 SF19 的 3000 档），因此双标尺并列报告。

- **风格统计（600 局对阵 SF19-3000/3100 & SF15-2850 汇总）**：
  - **35 回合内速杀率 (`ShortWin<=35`)**：离弦 **`9.2%`**（SF19-3100 `0.0%`，SF19-3000 `1.6%`）
  - **平均胜局回合数 (`AvgWinLen`)**：离弦 **`66.8`**（SF19-3000 `91.4`，SF19-3100 `85.7`，快 19–25 回合）
  - **场均将军次数 (`Checks/G`)**：离弦 **`11.39`**（SF19 `7.00–7.71`）
  - **重度弃子胜局比例 (`Sac>=250%`)**：离弦 **`13.5%`**（高于 SF19-3000 `9.5%`、SF19-3100 `13.0%`、SF15-2850 `12.0%`）
- **正确性与战术验证**：
  - `Perft(6)`：`119,060,324` 节点精确通过（本地 Ryzen 5600X `45.4 Mnps`）
  - `v2_tests` 20/20 单元测试全过（含 Linux GCC ASan+UBSan 与 Windows Clang 20 原生验证）
  - `WAC-300` 战术题库：`253/300 (84.33%)`（200ms），`261/300 (87.00%)`（500ms），大幅领先原版 V0 的 `227/300 (75.67%)`
  - 冠军权重 SHA-256（`tools/nnue/weights/nnue-v3.bin`）：`1647abe388d98043d0899dc985dc1a33e4708b804f00aab8c6a268da42aaaea1`

---

## 5. 目录结构与许可

```text
src/                    C++20 引擎核心（bitboard, position, movegen, eval, nnue, search, book, uci）
data/gambits.txt        228 条经 SF19 检验的激进弃兵开局谱
tools/nnue/             LXNN3 数据管线、训练器、高精度导出与量化门禁工具
tools/nnue/weights/     内置冠军权重 nnue-v3.bin（Gen3-512-HQ）
ui/                     本地 Web 棋盘（支持翻转棋盘与局势动态氛围模式）
play.bat / ui/start.ps1 Windows 一键启动图形对弈入口
build_win.ps1           Windows 原生 Clang 20 一键构建脚本
tests/v2_tests.cpp      20 项核心正确性回归测试
strongcore/             独立 Stockfish 19 强核适配器（GPL-3.0-or-later）
```

自研引擎与 `LXNN3` 权重采用 **MIT 许可**（见 [LICENSE](LICENSE)）；内置 Fathom 为 MIT（见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）。
