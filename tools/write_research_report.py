#!/usr/bin/env python3
import hashlib
import json
from pathlib import Path

root=Path(__file__).resolve().parents[1]
state=json.loads((root/'artifacts/cloud-research-status.json').read_text())
labels={
'hce-repair.summary.json':'基础正确性修复 vs 原版',
'nnue256.summary.json':'修正后大网络 50% vs 基础修复',
'nnue64.summary.json':'紧凑普通网络 50% vs 基础修复',
'search-ordering.summary.json':'搜索排序/剪枝改进 vs 基础修复',
'search-vs-original.summary.json':'搜索改进 vs 原版',
'residual50.summary.json':'浮点残差 50% vs 搜索改进',
'residual100.summary.json':'浮点残差 100% vs 搜索改进',
'integer50.summary.json':'整数残差 50% vs 搜索改进',
'integer100-long.summary.json':'整数残差 100%（1 秒）vs 搜索改进',
'holdout-vs-original.summary.json':'新开局整数残差 100% vs 原版',
'sf15-2100.summary.json':'新开局整数残差 100% vs SF15 UCI_Elo 2100',
'strongcore-vs-neural.summary.json':'Stockfish 19 强核模式 vs 自研残差版',
'strongcore-vs-2100.summary.json':'Stockfish 19 强核模式 vs SF15 UCI_Elo 2100',
}
rows=[]
for key,label in labels.items():
    if key not in state['results']:continue
    r=state['results'][key];ci=r['approx_95pct_pair_ci']
    interval=f'{ci[0]*100:.1f}–{ci[1]*100:.1f}%' if ci else '未计算'
    score=f"{r['paired_score']*100:.2f}%" if r['paired_score'] is not None else '未计算'
    rows.append(f"| {label} | {r['config']['ms']} | {r['games']} | {r['wins']}/{r['draws']}/{r['losses']} | {r['unfinished']} | {score} | {interval} |")
net=root/'artifacts/nnue-residual.bin'
exe=root/'lixian-neural'
text='''# 离弦神经强化研究记录 — 2026-11-13

## 结论边界

原先“2700–2750 Elo”的结论撤回。本轮提供可核对的相对版本改善，不宣称达到人类、网站机器人或 CCRL 的某个绝对等级。用户提到的最新对局未能读取：现有浏览器接口看不到 Firefox 页签，原服务没有持久化棋谱，不能用代码问题代替该盘棋的逐步复盘。

所有引擎开发在独立工作区 `lixian-research-20261113`，原工作区源码和二进制未覆盖。开始时记录原引擎 SHA-256：`3a1c5f4957536690af87b51ca8e54a43ef8c473288b2224495738d95af4e5aa4`。用户后来明确不再下棋，本地对弈服务才被终止，并确认 18987 端口不再监听。此前原服务棋局数已经为 0；其自身有 15 分钟空闲清理逻辑，无法确认该局具体结束原因。

## 找到并修复的实际问题

1. **黑方梯度错位**：前向按行棋方交换视角，反向仍按固定顺序更新。旧有限差分测试 60 项失败，修正后 0。此前网络训练结论失效。
2. **空步累加器未继承**：NNUE 在空步搜索使用错误子节点缓存。增加继承及回归测试。
3. **NNUE 配置丢失与显示误导**：Hash/Threads 重建线程池后权重恢复 0；原 `eval` 和 `+NNUE` 不能证明搜索真的用了网络。新增显式 NNUEWeight、持久配置及实际评估回报。
4. **执色偏置**：王危险对白黑使用不同比例。改为双方一致，四档进攻参数镜像测试通过。
5. **搜索缺陷**：亏损吃子仍排在多数安静着前；安静将军可能被提前剪掉；静态搜索忽略部分和棋及升变价值。调整排序、剪枝保护与升变处理。
6. **残局与规则**：K+N 对 K+B/K+N 被错误当作子力不足；WDL 分数冒充杀棋距离，cursed win/blessed loss 映射不正确；Fathom root probe 非线程安全却可并发调用。已纠正与串行保护。
7. **构建陈旧**：头文件改动不触发重编译。增加依赖文件、独立架构构建目录与编译参数戳。
8. **前端缺历史与存档**：旧版每步只传当前 FEN。研究版传完整走棋历史，自动保存 JSON/PGN；独立模拟引擎集成测试通过。
9. **旧测试口径问题**：部分脚本未统一资源，异常/未完局计和棋，未成对交换同一开局执色。新脚本保存完整棋谱、终局原因、错误和哈希。

## 新神经路线

保留离弦的子力、兵结构、王攻、主动权与弃子补偿；紧凑双视角增量网络 `768 → 64×2 → 16 → 1` 只学习手写评估与教师标签之间的差值。修正量限定 ±400 厘兵。`NNUEWeight=100` 在残差模式下表示完整添加修正量，不是删除手写评估。

- 原始数据 11,771,904 条；过滤将军、不稳定吃子/升变及无效局面后保留 6,890,066 条。
- 其中去掉 1,712,537 条相同/镜像局面；固定种子抽取 2,000,000 训练、50,000 验证。
- 训练 16 轮，最终训练 MSE 0.080864，验证 MSE 0.086174；不加修正的零预测基线 MSE 0.248844。白方验证 0.087086，黑方 0.085288。
- 整数推理：int16 累加器和权重、AVX2 int32 内积、浮点输出，按理论上界控制溢出。
- 4,096 个确定性合法局面：量化最大误差 3 厘兵，p99 为 2，均值约 0.425。首版 p99=4 未过门槛，修改缩放后重测通过，未降低门槛。
- 同节点微基准：网络计算约 243.8 ns → 200.6 ns；累加器 1028 B → 258 B。该微基准不是完整引擎速度或 Elo。

数据仍缺游戏 ID、易位权、吃过路兵状态、半回合计数，无法完全消除同盘相邻局面的相关性。没有把按剩余子力猜出的胜负当真实比赛标签。原始数据生成器仍属旧格式；下一轮需完整状态数据。当前验证是“局面/镜像分组”，不是“棋局分组”。

## 实战结果

双方 1 线程、64 MB Hash、Aggression 140、Contempt 0，关闭 Book 与 Syzygy，每个开局交换颜色。完整棋谱、哈希及参数存于 `artifacts/cloud-receipts/artifacts/results/`。下列得分以完整开局对计算；某对只要有一局未完，就不纳入成对得分，但未完数量单独展示。区间为开局对近似描述区间，多轮选择有偏差，不是正式 SPRT。

| 对照 | 毫秒/步 | 局数 | 胜/和/负 | 未完 | 成对得分 | 近似 95% 区间 |
|---|---:|---:|---:|---:|---:|---|
'''+ '\n'.join(rows)+'''

新开局确认使用预先固定的随机种子，在基础开局后追加四个合法随机半回合，以检验不同局面。它是压力测试而非代表性人类竞赛样本。Stockfish 2100 一项明确指云端源码构建的 Stockfish 15、UCI 限强、500ms/步，不等于任何网站的 2100 机器人，也不据此外推绝对 Elo。

## 正确性与交付

- 标准 Perft 全套通过。
- 双方梯度、训练器/引擎前向、特殊走法与空步累加器、镜像评估、重复局面、升变、子力不足回归通过。
- 10 次立即 go/stop 循环和 Hash/Threads 后权重保持检查通过。
- 截断/错误格式/NaN/尾部垃圾网络全部拒绝，原已加载网络保留。
- 本地原对弈窗口未被刷新或关闭；对弈服务是在用户明确要求后才停止。新测试服务仅使用独立随机端口，测试后关闭。
- 所有批量训练/对战在云端；本机只做单核低优先级构建与短正确性测试。

运行：

```bash
cd /path/to/lixian
./run-neural.sh                       # UCI，默认残差权重 100
./run-neural.sh play white 1000       # 终端对弈
LIXIAN_NNUE_WEIGHT=50 ./run-neural.sh  # 半权重修正
```

构建及训练方法见 `tools/nnue/README.md`，测试口径见 `tools/research_benchmark.md`。通用构建仍默认关闭 NNUE；专用启动器显式加载随仓库发布的残差检查点。

## 哈希与资源记录

'''
for label,p in [('本地神经引擎',exe),('残差网络',net)]:
    if p.exists():text+=f'- {label}：`{hashlib.sha256(p.read_bytes()).hexdigest()}`\n'
text+='\n最后状态读取时间：'+state['fetched_at']+'\n\n'
text+='云端当前队列：\n\n```text\n'+('\n'.join(state['jobs']) or '(empty)')+'\n```\n'
accounting=root/'artifacts/final-accounting-all.txt'
if accounting.exists():text+='\n作业记账回执：\n\n```text\n'+accounting.read_text()+'\n```\n'
(root/'RESEARCH_2026-11-13.md').write_text(text)
print(root/'RESEARCH_2026-11-13.md')
