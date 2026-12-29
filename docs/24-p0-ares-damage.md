# 24. Ares 分裂载荷、阵营、空爆和相对伤害

对照点为 `3c6e91f06c` 的[公式证据库](23-engine-formulas.md)。正式火控与离线程序共用命中函数和分配逻辑。此次只修正输入、公式和计账，没有改评分、集火阈值、预留折扣或随机参数。新增扩展偏移只在本机取证的 Ares 3.0 时间戳 `0x5FC37EF6` 启用。无头校验还核对了三个引擎文件的 SHA-256。

## 结论

[28 局正式记录](bench/p0_runs.csv)包括 10 局关闭 Auto 的诊断、5 对开启 Auto 的交战快照、2 局阵营覆盖和 6 局默认规则回归。所有局都达到各自的严格帧数并正常退出。正式记录只采用最终 Auto 和对应旧版，调试试跑另存。安装目录未经修改。

| 验证 | 原计算 | 本次 | 引擎对照 |
| --- | --- | --- | --- |
| URAGAN，第 221 帧 | 按 Uragan1WH 预留 95 | 按 Uragan2WH 的两个 65 点子弹预留 386.9 | 两版此时均只有一枚 25 点母弹在飞。另跑完整诊断，4 枚母弹分出 8 枚子弹，母弹实际扣血 0，子弹共扣 1,405 HP |
| 神盾，第 171 帧，阈值 9999 | 预留 959.4 | 预留 0 | 高度 500。关闭 Auto 的完整诊断中，273 次引爆，0 次 MedusaWH 扣血 |
| 神盾，同帧，默认阈值 0 | 预留 959.4 | 预留 959.4 | 默认图开启 Auto 的完整对照均发射 144 枚，132 次正伤害，共扣 4,455 HP |
| 测试图步兵 −50% / +50% | 88 / 99 条错误 | 两组都为 0 条错误 | 逐击按引擎实际命中前 HP、实际距离、Verses 和伤害上限复算 |
| AffectsOwner 覆盖相反的 AffectsAllies | 原先只有盟友开关 | 显式开启 / 关闭分别读到 1 / 0 | 同一所属方扣血 1,916 / 0 次。两局敌方均有扣血 |

表中的预留量是所有敌人 `IncomingRawDmg` 之和，单位为 HP × 有效护甲，含旁伤。它是该帧的火力预测，不等于最终扣血，也不要求引擎停止原生开火。正负百分比两局的交战轨迹可能随分配变化，准确性采用同轨迹单击复核。

- [10 局命中复核](bench/p0_hits.csv)的单位、战场和伤害日志逐份匹配旧档。23,470 条进入正伤害路径且可配对的记录中，求解器偏差由 315 条降至 128 条。剩余均为 `air_round` 的 x87 插值边界，实测 41、预测 40。高度拦截和阵营拦截没有正伤害行，另用零事件对照验证。该分母也不衡量弹道和命中率。
- [交战快照](bench/p0_ledgers.csv)包含 10 份交战中快照，外加[阵营实验](bench/p0_owners.csv)的两份快照，均严格重放通过。预留值来自实机导出的输入，重放核对给定输入后的决策。另有 44 份历史快照的 3,553 个决策全部一致。
- [默认回归](bench/p0_control.csv)的五个 Ground 种子与一局神盾均跑满 1,500 帧，18 份原始日志逐字节相同。没有观察到战绩变化，不能据此推断 URAGAN 等专项场景的胜率。

## 公式与适用范围

1. [分裂路径 SPL01–41](evidence/ares-splits.md)对应[在线读取](../src/solver/live_payload.h)、[选点期望](../src/solver/impact_forecast.h)和[在途计账](../src/solver/battlefield_snapshot.cpp)。对本版原规则的 AroundTarget 分裂，识别依据为实际扩展，取消母弹 15 点上限。保留母弹射程和节奏，子弹按自己的武器伤害创建，不再吃一次母弹火力倍率。分裂后只登记实际子弹。
2. 锁定原目标可越过候选过滤，伤害仍走阵营判断。无锁抽取在三维距离严格小于 1,280 的候选中按 AA、RetargetSelf、所属方和盟友过滤，补格至 Cluster 后不放回。射手入池时对单次重抽求期望，不推进引擎随机数。SEITAAD 禁止子弹对敌、锁定率为 1 时，完整分组 924 次都瞄准原目标，实际扣血 0。锁定率为 0 时，900 次中没有一次瞄准原目标。
3. [空爆与相对伤害](evidence/engine-damage.md)对应[现场输入](../src/solver/live_damage.h)和[共享命中函数](../src/solver/hit_damage.h)。按爆点 Z 减所在格中心地面高，有桥、启用桥面修正且差值至少 416 时减 416。只在修正后高度严格大于 DamageAirThreshold 时计入空中对象。相对伤害在护甲之后替换基值，负数取当前 HP、正数取最大 HP、零取零，乘积按低 32 位有符号值除以 100 向零截断，随后衰减、乘 Verses、限幅。当前 HP 比例连发逐发更新剩余血量。车辆优先检查 ConsideredAircraft，再检查 Organic。
4. [离线规则解析](../sim/rules_loader.cpp)分开保存母弹和子弹。[离线实战](../sim/arena/arena_combat.cpp)及启用 Split 的波次模型在估计释放点先处理母弹，再创建子弹。对照用的简化波次模式保留原有开关。决策快照写入 v5，旧版 v1 至 v4 继续可读。

**边界**　在线预测用当前可见目标和当前高度估计未来爆点，无法预知完整引擎候选池或随机落格。母弹在释放点的额外伤害不预付给远处目标。离线采用规则飞行高度和估计轨迹，未重建桥梁地形。非 AroundTarget、自定义超大 Cluster、普通 Airburst 铺格、跨弹体的先后扣血仍有近似。新扩展偏移未用于 3.0p1。后续 [P1](25-p1-engine-math.md) 已更新距离查表、x87 插值和时空计算。装填特例仍待验证。

## 复核

先使用 [上一阶段的构建方式](23-engine-formulas.md#复核方式)生成当前诊断 DLL，同时保留旧 Auto。复核已有归档时无需重跑游戏。需要 `formula28_*`、`p0*` 原始日志和本版模拟器。

```powershell
cmd /c scripts\build_x86.bat
build/x86-release/sfc_sim.exe --strict --tests-only
python -B tools/checks/check_sim_regressions.py
python -B tools/verify_formula_evidence.py D:/MO336_HeadlessSandbox
python -B tools/audit_p0.py --sandbox D:/MO336_HeadlessSandbox --verify-recorded
```

全套重跑使用新前缀。旧 Auto 的 SHA-256 必须与 [formula_runs.csv](bench/formula_runs.csv) 相符。重新编译会改变 DLL 指纹，重跑输出另存。

```powershell
$sb = 'D:/MO336_HeadlessSandbox'
$old = 'build/p0/baseline/SmartFireControl.dll'
python -B tools/bench_formulas.py --sandbox $sb --prefix r1probe --only air_base air_high relative_current relative_maximum uragan air_round split_zero split_half split_block split_lock
python -B tools/bench_formulas.py --sandbox $sb --prefix r1before --focus --auto $old
python -B tools/bench_formulas.py --sandbox $sb --prefix r1after --focus
python -B tools/bench_formulas.py --sandbox $sb --prefix r1live --owners
python -B tools/bench_formulas.py --sandbox $sb --prefix r1live --only ground_529691503 ground_632961443 ground_668780043 ground_730239 ground_928371 aegis
python -B tools/audit_p0.py --sandbox $sb --prefix r1 --out build/p0/r1
```
