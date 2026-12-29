# 25. P1 爆距、衰减和时空抹除

基线为 [P0](24-p0-ares-damage.md) 检查点 `2663ea9b8e`。本次沿用 [引擎指纹和反汇编证据](23-engine-formulas.md)，修改共享求解器和真实规则离线模拟，不改权重、集火阈值、预留折扣和随机参数。适用版本为取证的 YR 与 Ares 3.0。

## 实现

- [爆距与衰减](evidence/engine-damage.md)对应[共享算术](../src/solver/engine_math.h)。G 4CAC40 用指数奇偶和 13 位尾数查表。对正整数平方和，先保留最高 14 个有效位再开方取整，与取表后再转整数等价。例 `(255,32,0)` 得 256，不能先用精确距离 257 排除。先判半径，再对飞行中的 Aircraft 折半。分裂弹五格选点仍用它自己的严格距离判定。
- G 4891C6–489227 先分别将原伤害及其与 PercentAtMax 的乘积落为 float。两个边界值不同且半径非零时，差、乘、除、加按 x87 53 位向零舍入，然后转整数。在线和离线调用同一段 x86 算术，临时切换时恢复原控制字，不修改 SSE 舍入模式。
- [时空链](evidence/temporal.md)中，A 10053C84–10053CB3 先除当前 HP 和最大 HP，再取补数、乘系数、再取补数、乘原始进度，每步向零舍入到 53 位，最终至少 1。首束读 Ares 3.0 弹头扩展 +0x38 的实际系数，已有主束直接沿用实机剩余进度。`116/540` 在系数 0、0.25、0.5、1 时分别为 5400、4339、3279、1159。
- [离线光束](../sim/arena/arena_combat.cpp)按 G 71AF8A 和 71B0D1–71B0E4 把新辅助束接到主束之后。按 A 1004F3B0 逐次读取武器槽并合计前 51 束，包含主束。主束退出时下一束继承剩余进度，全部断开后重置。观测器保留第 52 束以识别饱和。开顶载具和帧内特殊中断的全部时序仍未还原。
- 决策快照升级至 v6。重放 v1–v5 时保留旧数学路径，避免历史记录因本轮修正产生人为差异。

## 验证方法

[逐局结果](bench/p1_math.csv)使用 [Python 整理日志](../tools/audit_p1.py)和[直接调用正式 C++ 头文件的校验程序](../tools/check_p1.cpp)。取实测弹体伤害、坐标差、护甲、Verses 等，重新求爆距并代入单次扣血公式，与引擎写回前的请求值比较。首束取连续观测段的起点。饱和只计 `beam_foot` 中前后两帧都观察到至少 52 束的连续区间。`same_logs` 是与原公式归档逐字节相同的单位、战场、逐发伤害日志数量，最大为 3。

从 x86 MSVC 开发者命令行运行。复用已有 `formula28_*` 和 `p1math_*` 日志时仅运行校验步骤。重跑无头局请用新前缀，以及按[第 23 节](23-engine-formulas.md#复核方式)构建的当前诊断 DLL。

```powershell
cmd /c scripts\build_x86.bat
build/x86-release/sfc_sim.exe --strict --tests-only
python -B tools/checks/check_sim_regressions.py
python -B tools/verify_formula_evidence.py D:/MO336_HeadlessSandbox
New-Item -ItemType Directory -Force build/p1
cl /nologo /std:c++20 /EHsc /O2 /arch:SSE2 /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /Isrc /Fobuild\p1\check.obj /Febuild\p1\check_p1.exe tools\check_p1.cpp
python -B tools/bench_formulas.py --sandbox D:/MO336_HeadlessSandbox --prefix repeatp1 --only ground_529691503 ground_632961443 ground_668780043 ground_730239 ground_928371 warp_0 warp_025 warp_05 aegis air_round beam_foot
python -B tools/audit_p1.py --sandbox D:/MO336_HeadlessSandbox --prefix repeatp1
```
## 本轮结果

| 数据 | 命中记录 | 爆距差异 | 单击扣血请求差异 | 首束初值匹配 | 饱和扣减匹配 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 30 局旧档 | 75,466 | 0 | 0 | 52/52 | 705/705 |
| 11 局新实测 | 39,720 | 1 | 0 | 50/50 | 705/705 |

两组包含相同场景，尤其是 705 个饱和区间，不合并为独立样本。旧档中精确开方会算错的 78 条爆距和 21 段代数初值均已对齐。`air_round` 原先 128 次算成 40 的中心命中，本次实测与共享函数均为 41。27 项基础、11 项真实规则和 49 项命令行检查通过。新 v6 快照有 440 个可重放决策，全部一致。旧档 v4 的 3,553 个决策亦保持一致。

五局 Ground 和神盾开启 Auto，六局共 18 份日志与基线逐字节一致。三局地图覆盖 Temporal.HealthFactor 的轨迹变化。按系数 0、0.25、0.5 顺序，末帧己方总 HP 分别从 65,217、64,991、60,557 变为 66,689、62,906、60,150。每档只测一个种子，不能据此推断胜率。另两局 `air_round` 和 `beam_foot` 关闭 Auto 观察引擎机制。

**建筑占格待核对**　`p1math_warp_025` 第 1499 帧，弹体 `1060903` 的 `ElectricTank` 在 (13256, 5290, 0) 引爆。受击记录 `6031` 中 `GAPILE` 的中心差值为 (184, −170, 0)，对应中心 (13440, 5120, 0)。查表距离 250，超过半径 76，引擎记为 0。当地 `artmo.ini` 的 `[GAPILE]` 使用 `Foundation=3x2`。按每格 256 和建筑中心推算，建筑覆盖 X=51–53、Y=19–20。爆点格 (51, 20) 在覆盖范围内，符合 [G 48976B 的建筑按格处理](evidence/engine-damage.md)。日志没有记录实际枚举格和首格高度判断，无法确认具体分支。

本次 `PercentAtMax=1`，代入两种距离都扣 11 HP。单击复算只检查实际进入受击路径的记录。中心距离筛选仍可能漏掉建筑旁伤，见[待办 M-6](03-active-backlog.md)。
