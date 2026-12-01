# 离弦 Lixian

[English](README.en.md) · **中文**

一个从零写起的极端进攻型国际象棋引擎。名字取自「箭已离弦」——局面一旦进入战术轨道，它更愿意弃子、开线、把王拖进火网，而不是把局面简化成和棋。

- **语言 / 接口**：C++20，UCI 协议，单文件可执行
- **运行环境**：x86-64 CPU，多线程，无 GPU 依赖
- **依赖**：Fathom（Syzygy 残局库探测，MIT，已内置）
- **强度**：绝对 Elo 尚未确认。此前的 2700–2750 估计已撤回；见第 3 节与研究记录。
- **无外部引擎依赖**：搜索、评估、训练全部自研；Stockfish 只作为开发期的测试对手与标注工具，不参与运行时

> 本研究工作区还提供 [离弦强核](strongcore/README.md)：明确以 Stockfish 19 为外部计算核心，离弦负责有界进攻候选选择。它与本文的 MIT 自研引擎是两条独立路线，不能混淆棋力来源；强核适配器采用 GPL-3.0-or-later。

---

## 1. 它有什么特别的

大多数引擎追求「稳」：均势就和、优势就简化。离弦反过来。

它的评估里有一个显式的**进攻权重**（`Aggression`，默认 140），对双方使用相同的王区压力模型，避免把执白优势误当作进攻风格。当它少子但对方王区被打穿时，评估还会给一个**主动权补偿**，让搜索愿意继续深算弃子线路而不是立刻判亏。

配合 50 条弃兵/尖锐开局线路的内置开局库（王翼弃兵、伊文思、丹麦、史密斯-莫拉、龙式南斯拉夫、纳道尔夫、马歇尔、Benko、Budapest、阿尔宾），它经常在开局十步内就点火。

**它会在算得清的情况下弃子，而不是随机送子。** 这两者的区别，就是能不能打。

---


### 研究版神经引擎

紧凑残差网络与整数推理的构建、格式和训练方法见 [神经研究说明](tools/nnue/README.md)。随仓库发布的残差权重位于 `tools/nnue/weights/nnue-residual.bin`，可运行 `./run-neural.sh`（UCI）或 `./run-neural.sh play white 1000`（终端）。残差模式下 `NNUEWeight=100` 表示完整添加网络修正，仍保留手写子力与风格项。

## 2. 快速开始

```bash
git clone <repo> && cd lixian
make -j$(nproc)

# 终端对弈：你执白，每步 1 秒
./lixian play

# 你执黑，每步 1.5 秒
./lixian play black 1500

# UCI 模式（给 Arena / Cute Chess / Nibbler 等 GUI）
./lixian
```

终端对弈支持 `moves`（列合法着）、`eval`（看静态评估）、`hint`（要建议）、`undo`（悔一步）、`d`（打印棋盘）、`quit`。

### 网页棋盘

需要 Node.js 18 或更新版本，无需额外 npm 依赖：

```bash
./ui/start.sh          # 自研引擎
./ui/start-neural.sh   # 残差神经版（使用随仓库发布的权重）
./ui/start-strong.sh   # Stockfish 19 强核适配器（需另行安装 Stockfish）
```

默认只监听 `127.0.0.1:18987`。训练监控面板可用 `./ui/start-monitor.sh` 启动，默认地址为 `http://127.0.0.1:18988`。

### UCI 选项

| 选项 | 默认 | 说明 |
|---|---:|---|
| `Hash` | 512 | 置换表大小（MB），按线程均分 |
| `Threads` | 4 | 搜索线程数；测强度建议设 1 |
| `Aggression` | 140 | 100 = 中性，越高越重视王攻与弃子补偿 |
| `Contempt` | 0 | 和棋分值；调高更拒绝和棋，但实测掉 Elo |
| `Book` | true | 使用内置弃兵开局库 |
| `BookFile` | `data/gambits.txt` | 开局库路径 |
| `NNUEWeight` | 0 | 普通模式为网络混合百分比；残差模式为修正量百分比 |

**研究基准配置**：`Threads 1`、`Hash 64`、`Aggression 140`、`Contempt 0`、`Book false`；多线程和更长用时的收益需要另行测量。
**想要最疯**：`Aggression 200`，接受一定的强度损失换观赏性。

---

## 3. 实测强度

此前的“2700–2750 Elo”“小样本误差 ±60–80 Elo”及相关结论不再作为有效强度声明。复核发现旧脚本未始终统一线程与哈希、部分测试丢弃走棋历史、把异常或未结束对局计作和棋，且 NNUE 配置会在重建线程池后失效。

当前使用 `tools/research_match.py`：相同开局交换颜色、双方相同线程/哈希/用时、保留完整历史、验证每步合法性、保存 PGN 和二进制哈希；错误和达到步数上限的未完局单独报告。置信区间按开局对统计，仅用于相对版本比较，不换算为 FIDE/CCRL 或网站机器人等级。

2026-11-13 的初轮结果：新搜索对原始版本 64 局，27 胜、24 和、13 负（60.94%）；对基础修复版 64 局，27 胜、23 和、14 负（60.16%）。它们是初步改善证据，不是“怪物级”或绝对评级证明。完整实验记录见 `RESEARCH_2026-11-13.md`。

### 正确性

- 标准 Perft 全套通过；起始局面深度 6 = 119,060,324 节点，约 52 Mnps。
- WAC 战术抽样 60 题（0.3 s/步）：54/60 = 90%。
- 迭代开发中跑过大量自对弈回归；每次改搜索参数都用小样本对抗确认没有掉分。

### 思考时间与深度（中局实测）

| 每步时间 | 深度 | 说明 |
|---|---|---|
| 100 ms | 13 | 快棋，明显变弱 |
| 300 ms | 14 | 默认附近 |
| 1000 ms | 17 | 明显更强 |
| 3000 ms | 19 | 历史运行记录 |

以上深度是历史运行记录；选择性搜索深度不能直接换算为 Elo，也不构成架构上限。

---

## 4. Syzygy 残局库

引擎支持 3-4-5 子（代码上最多 7 子）Syzygy 残局库。这一项解决的是**「优势残局走成和棋」**这个经典毛病。

残局库不随仓库分发（太大），需要自己下载：

```bash
mkdir -p syzygy && cd syzygy
# 3-4-5 子完整集，约 940 MB，从 lichess 镜像下载（推荐）
curl -s "https://tablebase.lichess.ovh/tables/standard/3-4-5/" >/dev/null 2>&1 || true
# 文件清单与校验值见 https://syzygy-tables.info/
```

完整文件列表可从 [syzygy-tables.info](https://syzygy-tables.info/) 获取，或用任意镜像脚本批量下载。**下载后请校验文件大小**：某些镜像会对部分请求返回 HTML 错误页（约 324 字节），那种文件必须删掉，否则探测会失败。

引擎启动时按顺序查找：`$LIXIAN_SYZYGY`、`./syzygy`、`../syzygy`。找不到就静默禁用。

实测转化能力（对手是 Stockfish 防守，离弦执白）：

| 残局 | 结果 |
|---|---|
| KQ vs K | 11 步将死 |
| KR vs K | 21 步将死 |
| KRP vs K | 35 步将死 |
| KQ vs KR | 15 步将死 |

实现上分两层：根节点用 `TB_probe_root` 直接取理论最优着法；内部节点用 `TB_probe_wdl` 给精确胜负分，避免搜索在必胜局面里瞎逛。

---

## 5. 架构

### 搜索

```
PVS + 迭代加深 + aspiration window
├─ 置换表：2-way bucket，代际替换，mate score 校正
├─ 剪裁：null move、RFP、razoring、futility、LMP、LMR、SEE pruning
├─ 扩展：check extension、IIR
├─ 静态搜索：吃子/升变 + SEE + delta pruning + TT
└─ 排序：TT move → 好/坏吃子（SEE）→ killer → counter-move → history
```

时间管理支持 `movetime`、`wtime/btime + inc`、`movestogo`。多线程是独立搜索树 + 各自 TT，共享停止信号，优先取完成深度较高的结果，再以分数打破平局。

### 评估

手写评估，tapered mg/eg：

- 子力 + 分段 PST（Michniewski 风格）
- 机动性、兵结构（孤/叠/通路/候选/落后）、车开放线、象对、骑士前哨、坏象
- 王翼兵盾与兵风暴
- 威胁项：被攻击且无兵保护的子力、兵威胁子力
- 残局 mop-up：逼王到边、拉近己王
- **进攻主动权**：`Aggression` 控制的王区压力加权与弃子补偿

### NNUE（已实现，默认关闭）

仓库里有一整套可用的 NNUE 管线：768→256×2→32，双视角累加器，AVX2 推理。

**但默认关闭**，原因见下一节。想试：

```bash
LIXIAN_NNUE_WEIGHT=100 ./lixian   # 纯 NNUE
LIXIAN_NNUE_WEIGHT=30  ./lixian   # 30% 神经 + 70% 手工
```

---

## 6. NNUE 研究：先保证正确，再比较棋力

旧结论“NNUE 评估质量已证明更好，只是速度不够”已撤回。复核找到了黑方反向传播视角错位、空步累加器未继承、以及修改 Hash/Threads 后权重恢复为零等缺陷。旧网络成绩不能用于证明这条路线的上限。

现有研究包括：

- 修正梯度，并用双颜色有限差分检查；训练器与引擎输出交叉核对。
- 以局面及黑白镜像的规范化指纹分组，去重后划分训练/验证；每轮打乱样本，只保存最佳验证检查点。
- 不再将“按剩余子力猜的结果”当作真实比赛胜负标签。
- 紧凑网络 `768 → 64×2 → 16`，降低每节点推理和累加器复制成本。
- 残差网络：过滤正在将军或有非亏损吃子/升变的局面，学习手写评估的修正量；运行时保留原有子力和进攻项，修正量限制在 ±400 厘兵。

普通网络使用 `LXNN2` 文件标识，残差网络使用 `LXRN2`；维度与模式不兼容时拒绝加载。`NNUEWeight` 为显式 UCI 参数，Hash/Threads 改动后保持。默认仍为 0，未经独立实战验证的网络不自动启用。

训练数据没有游戏 ID，当前验证只保证相同/镜像局面不跨分组，不能保证同一盘棋的相邻局面完全隔离；独立成对实战仍是必要门槛。后续需重建带局面状态与游戏标识的数据格式。

---

## 7. 训练工具

```bash
# 自对弈 + Stockfish 标注
g++ -std=c++17 -O3 -march=native -pthread -o build/datagen tools/nnue/datagen.cpp
./build/datagen --sf /path/to/stockfish --openings tools/nnue/openings.txt \
                --out data --workers 30 --minutes 60

# 训练
make trainer
./build/trainer --data data --epochs 20 --batch 512 --lr 0.0025 \
                --out weights/nnue.bin --threads 8
```

`tools/` 下另有几个开发期脚本（需要 `python-chess`）：`match.py`（UCI 对抗 + Elo 估算）、`tactics.py`（EPD 战术套件）、`blunders.py`（PGN 失误分析）。这些只用于开发，运行时不需要。

---

## 8. 已知限制

- **NNUE 默认关闭**：质量和速度都需要实战验证，见第 6 节。
- `Threads` 是独立搜索线程，不是共享置换表的严格 Lazy SMP；多线程收益尚未可靠量化。
- 开局库只覆盖 50 条线路；对手偏离后立即进入搜索。
- 没有 Syzygy 时，极简残局（3-5 子）仍可能出现收尾不精确。
- 不依赖 GPU。ROCm/CUDA 都没有用到——搜索是纯 CPU 工作负载，GPU 在这个规模上帮不上忙。
- 强度数据是小样本对抗估算，不是 CCRL 正式评级。

---

## 9. 目录结构

```
src/                    引擎源码
  types.h               Move 编码、常量
  bitboard.{h,cpp}      位棋盘、PEXT/魔术滑块
  position.{h,cpp}      局面、Zobrist、make/unmake、SEE
  movegen.{h,cpp}       着法生成
  eval.{h,cpp}          手写评估
  nnue.{h,cpp}          NNUE 推理
  search.{h,cpp}        PVS 搜索、置换表
  book.{h,cpp}          开局库
  tbprobe_glue.{h,cpp}  Syzygy 桥接
  uci.cpp               UCI 协议 + 终端对弈
  third_party/fathom/   Fathom（MIT，残局库探测）
data/gambits.txt        50 条弃兵开局线路
strongcore/             Stockfish 19 强核适配器（GPL-3.0-or-later）
ui/                     本地网页棋盘与训练监控面板
tests/perft.cpp         Perft 验证
tools/nnue/             数据生成器、训练器与发布权重
tools/*.py              开发期辅助脚本
```

构建目标：`make`（引擎）、`make perft`（验证）、`make trainer`（训练器）、`make debug`（ASan/UBSan）。

要求：支持 AVX2/BMI2 的 x86-64 CPU（构建用 `-march=native`；没有 BMI2 时滑块走魔术回退，会慢一些）。

---

## 10. 许可

MIT，见 [LICENSE](LICENSE)。

内置的 Fathom 是 MIT（Ronald de Man / basil00 / Jon Dart）。第三方归属与许可全文见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

自研 C++ 引擎不依赖 Stockfish；可选 `strongcore/` 模式明确使用其外部核心，适用独立的 GPL 许可与来源说明，见该目录文档。

---

## 11. 一句话

离弦是一个**风格优先、但确实能打**的引擎：它会在王翼点火、为攻势弃子、用弃兵把对手拖进计算。目前只报告可核对的相对版本成绩，不以未校准的 Elo 宣传强度。
