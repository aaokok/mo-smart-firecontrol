# 23. 原版引擎与 Ares 的计算公式证据库

本次只做反汇编、复算和无头验证。与第二阶段检查点 `bb79d05431` 相比，求解器、离线战场、评分权重和全部火控参数保持原样。修改只涉及诊断采集、复核工具和记录。针对 MO 3.3.6 沙箱的 YR 1.001 修改版与 Ares 3.0。所有实测都加载 Ares，原版特有行为只依据静态分支。

**最先应处理的是武器识别。** 本地原规则的 URAGAN 就能触发载荷漏算。另有几项取整偏差可以精确复现。不同问题影响的量级和发生条件差别很大，这些机制实验不能直接换算成胜率。

## 怎么查证

| 计算链 | 指令范围 | 无头验证 | 已确认的差异 |
| --- | ---: | --- | --- |
| [发射、爆距、护甲、受击](evidence/engine-damage.md) | [83 条](evidence/engine-damage.csv) | [命中与 HP](bench/formula_hits.csv) | 查表开方、空爆高度门槛、相对伤害、x87 插值 |
| [分裂弹与普通空爆](evidence/ares-splits.md) | [57 条](evidence/ares-splits.csv) | [分裂目标及子弹伤害](bench/formula_split.csv) | 25 点母弹也会分裂，锁定绕开抽签池，命中时仍受阵营限制 |
| [时空初值、合束与解除](evidence/temporal.md) | [55 条](evidence/temporal.csv) | [首束及连续扣减](bench/formula_warp.csv) · [高并发上限](bench/formula_limit.csv) | 实测首帧少 1 的来源，Ares 最多计入 51 束 |
| [连发、射速和装填](evidence/cadence.md) | [26 条](evidence/cadence.csv) | [逐帧计时](bench/formula_cadence.csv) | 先递增后计时再取模，整轮随机值，武器消耗与空弹装填 |

[版本及地址索引](evidence/index.json)给出 SHA-256、首选基址、关键常量、39 个关联挂点以及 221 条指令范围的模块、RVA、长度、指令数和哈希。部分范围共享相同指令，多处引用同一个函数。CSV 的首选 VA 左闭右开，运行时地址为实际装载基址加 RVA。原版文件、DLL 和原始机器码均不入库。索引能验证取证版本、地址和字节一致性，公式的语义还需结合控制流、字段来源和实测反例判断。

## 30 局验证

[逐局清单](bench/formula_runs.csv)记录地图哈希、种子、采样间隔、Auto 和诊断 DLL、原始日志指纹。30 局全部从第 1 帧走到第 1501 帧并正常退出。默认 Ground、血量系数图及原版神盾图的开启组沿用第二阶段 Auto。其余诊断关闭火控。特殊规则只追加到隔离副本中的测试图，未改安装目录或插件配置。

三局 Ground、同种子神盾开关两局、旧 CLEG 图共六局，与各自的历史归档核对，单位、战场和逐发伤害日志 18 份全部逐字节相同。另用两个新 Ground 种子，928371 在公式形成后补跑。旧 CLEG 图的 MAMM 仍有多阶段武器槽，确有四次发射，已更正[前次记录](22-volley-forecast.md)。旧报告的短局退出问题不在这次 1500 帧验证范围内。

### 伤害与距离

[诊断采集器](../src/bench/bench_hit_audit.h)沿用原有六处观察点，增加只读 x87 控制字、实际引爆坐标与受击坐标的差、实际衰减参数、构造时连发下标及弹药。校验行的 x87 控制字均为 0x0E7F。普通发射校验仅含可唯一匹配基础伤害的两个武器槽，65,537 条观测与现有发射函数一致。

[独立复算](../tools/audit_formulas.py)从弹体实际引爆伤害、实际坐标差、护甲倍率、弹头参数和 Verses 出发。用有理数逐步模拟 53 位向零舍入，按指令位置落为单精度和整数。重算的护甲值、爆距、截血前请求量和最终 HP 写回在 75,466 条可配对正伤害上均吻合，其中 21,129 条距离非零。这个分母只含已进入扣血路径、弹头和来源可匹配的事件。无法由此判断未来爆点、是否会命中、是否会被免疫或每枚弹体的候选是否正确。

| 验证点 | 观测 | 对当前实现的含义 |
| --- | --- | --- |
| 距离查表 | 16,384 个尾数逐项验证。若改为精确开方后取整，78 条距离会不同，其中 18 条会改变伤害。5 局默认 Ground 单独计为 26 和 8 条 | 该项单独用坐标差验证。现有命中函数的对照输入为引擎已算好的距离，故不能把这 18 条与下列差异相加 |
| 默认神盾，种子 1337 | 关闭火控发射 356 枚，开启 144 枚。两组 MedusaWH 都有 132 条正伤害，均扣除 4,455 HP | 同一地图和种子，复现历史轨迹。当前 41 点正中预测仍成立 |
| 空爆高度 | 关闭火控，只把 DamageAirThreshold 设为 9999，273 枚神盾导弹引爆，MedusaWH 正伤害为 0 | 空中伤害先过高度门槛。当前预测器缺此条件。零伤害不在正伤害分母内 |
| 衰减舍入 | 神盾图设 CellSpread=0.265625、PercentAtMax=0.22。128 次中心命中实测均为 41，现有函数均为 40 | x87 存储边缘值后在寄存器内插值，逐次 float 取整可差 1 |
| 相对伤害 | 仅对测试图 MedusaWH 设置步兵 −50 和 +50。分别 88 条按当前 HP、99 条按最大 HP 计算，187 条均与普通公式不同 | 在护甲后替换基值，随后仍衰减并乘 Verses。原规则中 JudgementWH 与 HalfLifeWH 有此开关，本次未单独测这两个真实弹头 |

现有 `hit::Loss` 使用实测距离的 315 条差异，全部来自上述后两种人为构造的规则。表中 `native_miss` 用普通护甲后的值再次调用引擎 GetTotalDamage，187 条相对伤害差异发生在这个函数的上游，不能据此判定 GetTotalDamage 本身有错。

### 选点和持续火力

- **URAGAN** 只换参战单位，沿用原武器。4 枚 25 点母弹各生成两枚 65 点子弹。母弹无正伤害记录，8 枚子弹共 19 次扣血，直接目标 726 HP、旁伤 679 HP。现有实机载荷选择、在途母弹识别和离线解析都有 15 点上限。这个样本证明分裂前会漏掉载荷，不能把 1,405 HP 直接当作分配误差，生成后的子弹另有计账。
- **SEITAAD** 五档共 321 组保留原目标的分裂。允许对敌时，锁定率 0、0.5、1 的原目标瞄准次数为 25/528、396/708、792/792。禁止子弹头对敌时，锁定率 0 为 0/900，锁定率 1 为 924/924，两者对敌实际扣血都为 0。选中和扣血是两个不同的判断。
- **时空** 五局默认 Ground 和三局系数对照共 52 段初值全匹配，普通代数插值有 21 段差 1。184 次相邻帧扣减全部符合。独立高并发图中，连续两端都观察到至少 52 束的 705 个间隔全部扣 408，按 52 束应为 416。旧 CLEG 图含后续建筑共 2,012 个间隔，11 个不符。另两张高并发图有 200 个间隔与上一帧计数不符。帧内连接、解除顺序仍不能由两端快照完整推回。
- **连发** 四组 ABRM 共 2,774 发，下一帧的下标、弹药、冷却范围和装填计时全部符合。108 次可完整追踪的空弹回满也相符。ROF 的随机项只验证取值范围，不推进游戏随机数。

## 后续修复顺序

后续进展见[第 24 节](24-p0-ares-damage.md)。下列顺序和本文中的差异均保留取证时的原始口径。

1. 先按实际扩展识别分裂，独立保留母弹和子弹的弹头、选点与伤害，覆盖 URAGAN。按版本核验读取扩展的有效性。补齐 AffectsOwner、AffectsEnemies 和空爆高度门槛，分别测可选中与可受伤。
2. 按命中链顺序接入相对伤害、距离查表、衰减插值和时空初值，离线光束上限对齐 Ares。保留现有 315 条差异及 705 个饱和间隔作为回归样本。
3. 另行测多格建筑、桥面、部署、等级免疫、射手重抽与装填特例。核对多阶段武器、切目标和帧内脱离时序，再单独比较战绩。以上均未写入本轮求解器。

## 复核方式

在仓库根目录使用 Python 3.12。静态复核本次使用 pefile 2024.8.26、Capstone 5.0.7。第一条命令只读本地二进制，第二条示范按证据编号查看实际反汇编。第三条要求已有本次无头日志和六份历史对照目录，输出写入 build 下，逐表核对归档。

```powershell
python -B tools/verify_formula_evidence.py D:/MO336_HeadlessSandbox
python -B tools/verify_formula_evidence.py D:/MO336_HeadlessSandbox --show dmg-total-interpolate
python -B tools/audit_formulas.py --sandbox D:/MO336_HeadlessSandbox --compare-archive --verify-recorded
```

[布局检查](../tools/check_formula_layout.cpp)用 MSVC x86 编译 55 个字段偏移断言，检查生成汇编中的 8 个虚调用槽。以下在 x86 Native Tools 命令行完成。诊断采集器不进入发行包。

```bat
cmake -S . -B build/formula/bench -G Ninja -DCMAKE_BUILD_TYPE=Release -DSFC_BUILD_BENCH=ON -DSFC_BENCH_DAMAGE=ON -DSFC_BENCH_HIT_AUDIT=ON
cmake --build build/formula/bench --target SfcBenchHarness
cl /nologo /std:c++20 /c /DNOMINMAX /DSYR_VER=2 /D_CRT_SECURE_NO_WARNINGS /D_WIN32_WINNT=0x0601 /Ithird_party\YRpp /utf-8 /permissive- /Zc:strictStrings- /Zp8 /O2 /FA /Fabuild\formula\layout.asm /Fobuild\formula\layout.obj tools\check_formula_layout.cpp
```

复跑使用[已登记的隔离副本](10-headless-engine-bench.md)和[地图生成及运行脚本](../tools/bench_formulas.py)。运行目录需要空闲且使用新前缀。全套串行启动，使用当前 build/release/auto 的 Auto。原始基准为 [第二阶段发行哈希](bench/volley_hashes.json)中的 after。重建 DLL 或换用其他 Auto 时不应要求文件指纹与本次完全相同。

```powershell
python -B tools/bench_formulas.py --sandbox D:/MO336_HeadlessSandbox --prefix repeat01
python -B tools/audit_formulas.py --sandbox D:/MO336_HeadlessSandbox --prefix repeat01 --out build/formula/repeat01
```
