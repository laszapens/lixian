# Research validation protocol / 研究验证口径

The primary acceptance criterion is game strength at equal wall-clock budgets, not training loss or reported depth. / 以相同时间预算的实战为主要验收标准，训练损失和深度均不是棋力。

- Paired openings: both colors from the same position; one engine thread and 64 MB hash per side. / 每个开局交换执色，双方 1 线程、64 MB 哈希。
- Both engines receive full move history via python-chess. / 双方均接收完整走棋历史。
- Legal moves and terminal outcomes are adjudicated by python-chess. / 使用 python-chess 验证合法性与终局。
- Book and tablebases are disabled in core comparisons; strength claims apply only to those settings. / 基础对照不使用开局库与残局库。
- Errors and unfinished games are not draws. A pair is included in the paired score only if both games finished; incomplete counts remain visible. / 错误和未完局不计和棋；开局对必须两局完成才计入成对得分。
- The approximate interval is computed over pair scores with a 2.1 multiplier. It is descriptive, not an SPRT decision or a calibrated absolute rating. Repeated model selection can bias this interval. / 区间按开局对近似计算，不是 SPRT 或绝对评级；多轮挑选存在选择偏差。
- Independent confirmation uses a frozen new opening perturbation seed before the results are observed and a longer time control. It remains a limited stress test, not broad tournament validation. / 独立确认使用预先固定的新开局扰动种子和更长用时，仍不是广泛竞赛验证。
- Record executable and network SHA-256, configuration, PGN, errors, mean depth and nodes. / 保存二进制和网络哈希、配置、PGN、错误、深度及节点数。

## Neural correctness / 神经计算正确性

1. Finite differences for white-to-move and black-to-move gradients. / 双方梯度数值差分。
2. Trainer forward pass versus exported engine inference. / 训练前向与引擎推理交叉检查。
3. Full refresh versus incremental accumulators, including castling, promotion, en passant and null moves. / 全量与增量累加器对比，覆盖特殊走法及空步。
4. Integer versus float error on 4,096 deterministic legal-game positions; accept only if p99 ≤ 3 cp and max ≤ 10 cp. / 4096 个确定性合法局面上的量化误差门槛。
5. Explicit NNUEWeight survives Hash and Threads reconfiguration. / 参数重建不丢失网络权重。
6. No model is promoted solely because a validation MSE is lower. / 不依据 MSE 单独提升默认版本。

## Data limitations / 数据限制

Legacy records contain pieces, side to move and a search label but no game ID, castling rights, en-passant square or halfmove clock. They also contain material-adjudicated outcomes rather than reliable game results. The revised trainer ignores those outcomes and groups identical/mirrored boards before splitting. Residual preparation filters tactical positions and learns bounded corrections at Aggression 140. This does not restore missing metadata or eliminate all same-game correlation. Future data generation needs complete state, game provenance, label-depth metadata, independent test games and better coverage of sacrifices and endgames.

旧数据缺失游戏 ID、易位权、吃过路兵格和半回合计数，且结果标签只是按剩余子力猜测。修正版忽略该结果标签，对相同/镜像局面分组，再划分验证集。残差预处理过滤战术不稳定局面，学习进攻参数 140 下的有界修正。这无法恢复缺失状态，也无法消除相邻局面相关性；后续需要完整状态、来源、标注深度及独立测试数据。
