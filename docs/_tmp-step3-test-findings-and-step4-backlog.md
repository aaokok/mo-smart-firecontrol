# 临时工作备忘：Step 3 实机压测记录与 Step 4 调整待办清单

> **说明**：本文件为跨 `/compact` 的临时工作记录，汇总 Step 3 V1 在对称宽正面 `Mission::Hunt` 竞技场上的各兵种压测数据、暴露出的机制与算法调整点，以及后续特种机制测试的待追加槽位。待全部机制摸底完成并合入 Step 4 正式设计与实现后可清理本临时文档。

---

## 一、已完成压测汇总（Step 3 V1，零手动操作）

基准地图：[test.map](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/tools/Game%20Map/test.map)（50×50 中心对称 12 路径点宽正面、`Script Action 11, 15 (Mission::Hunt)`，双方完全等量 `60 E2 + 30 主战单位 + 4 PROME = 94 作战单位`）。

| 压测兵种 | 归档日志 | 原版对照（`Managed=0`） | 智能火控（`Mode=2 ALL`） | 核心表现与耗时 |
| :--- | :--- | :--- | :--- | :--- |
| **艾布拉姆斯 (`ABRM`)**<br>（护甲克制 + `OpportunityFire=yes`） | [222918.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_222918.log)<br>[224717.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_224717.log)（3轮复测） | F=2225 惨胜：仅剩 `2` 残血 `PROME`（`\$4,800`，**8.2%**） | **4/4 完胜**：F=903 残存 `20 ABRM + 4 近满血 PROME`（`\$39,600`，**68.0%**）；3 轮复测均留存 `\$42,780~\$50,220` | 残存资产 **8.25×**；稳态 `20~92 μs`，缓存 `99.9%` |
| **磁能巡航坦克 (`TTNK`)**<br>（步坦均甲 + 隐藏空爆 EMP） | [225405.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_225405.log) | F=1472 劣势：30 `TTNK` 全灭，仅剩 `4` 残血 `PROME`（`3,429` vs `4,975 HP`） | **F=1035 全歼完胜**：残存 **`20 TTNK + 4 满血 PROME (5800/5800)`**（`\$39,600`，**68.0%**）vs 敌 `\$0` | 中盘打出 **0 : 14** 坦克战损；稳态 `12.5~72.4 μs`，缓存 `99.9%` |
| **女娲加农炮 (`EMPR`)**<br>（大范围 AOE + 辐射 + 无炮塔慢转 + `OpportunityFire=no`） | [230144.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_230144.log) | 惨败：我方全灭，敌方残存 **`14 EMPR + 4 满血 PROME`**（`\$37,600`） | 惜败：我方全灭，敌方残存 **`3 残血 EMPR + 4 残血 PROME`**（`\$15,600`） | 虽仍比原版多歼灭 **11 辆 `EMPR`（`\$22,000`）**，但暴露出 AOE 与无炮塔转向短板；稳态 `10~38 μs` |
| **圣骑士坦克 (`PANTHER`) + 心灵支配者 (`MIND`)**<br>（极端反甲 15%/110% + 2段加特林 + 多重心控） | [231542.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_231542.log)（1原版+2全权） | F=1525 惨烈互换：剩 `5` 残血 `PANTHER`（`\$6,500`）vs 敌 `3` 残血 `PANTHER`（`\$3,900`），双方 `MIND` 全灭 | **2/2 全歼完胜**：<br>• 场2 F=1051 剩 **`15 E2 + 29/30 PANTHER + 1 满血 MIND`**（`\$42,500`，**73.0%**）vs `\$0`<br>• 场3 F=1070 剩 **`6 E2 + 23/30 PANTHER + 2 满血 MIND`**（`\$34,700`，**59.6%**）vs `\$0` | `PANTHER` 战损比达 **1:30** / **7:30**；敌方 `MIND` 一开控即被集火瞬秒；稳态 `17~143 μs`，缓存 `99.9%` |
| **反转士 (`SUPR`) + 圣骑士 (`PANTHER`) + 暴风雪 (`BLZZ`)**<br>（`-0.5x` 负火力回血 + 反步兵冰云 + 反装甲互补） | [233055.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_233055.log)（2原版+2全权） | **0/2 全败**：<br>• 场1 F=1325 惨败：剩 `\$5,800` vs 敌 `24 PANTHER + 4 BLZZ + 9 SUPR`（`\$45,150`）<br>• 场2 F=1677 全灭 `\$0` vs 敌 `5 PANTHER + 3 SUPR`（`\$9,350`） | **2/2 碾压完胜**：<br>• 场3 F=1309 剩 **`1 SUPR + 24/30 PANTHER + 3/8 BLZZ`**（`\$36,050`，**50.8%**）vs 敌 2 孤立 `SUPR`<br>• 场4 F=1083 剩 **`1 SUPR + 25/30 PANTHER + 8/8 BLZZ`（暴风雪零阵亡）**（`\$43,850`，**61.8%**）vs 敌 1 `SUPR` | `CeaseFire` 静默熔断触发 **719 / 644 次**；我方负火力停火率 `76%~87%` vs 敌方 `98.5%` 顶负火力送奶；稳态 `14~170 μs` |
| **未来坦克二模式 (`AHVYBOT2B`) + 沃尔科夫 (`VOLKOV`)**<br>（`CellSpread=2.0` 友伤重炮 + `ROF=180` 超长装填 + 4跳连锁 EMP 英雄） | [235113.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_235113.log)（2原版+2全权） | **1胜1败（极高方差）**：<br>• 场1 F=985 惨败：剩 `1 FT` vs 敌 `19 FT + 3 VK`（`\$45,100`）<br>• 场2 F=1150 大胜：剩 `14 FT + 2 VK`（`\$34,000`）vs 敌 `1 FT + 1 VK` | **0/2 全败（高价值翻车）**：<br>• 场3 F=1408 败：全灭 vs 敌 `6 FT + 2 VK`（`\$17,600`）<br>• 场4 F=1229 败：中盘曾领先 `30 FT vs 25 FT`（`+\$10,000`），后被敌 4 `VK` 无限 EMP 翻盘，剩 `2 FT` vs `8 FT + 2 VK`（`\$21,800`） | 挖出 **P0-3（长装填冷却占坑 + `fallbackMode` 倒挂）** 与 **P0-4（AOE/EMP 威胁失真 + 友伤自爆前排）**；稳态 `10~66 μs` |

---

## 二、已暴露出的具体调整清单（Step 4 实施项）

### P0-1：Two-Stage Top-3 AOE 溅射评估 + 友军误伤惩罚（来自 `EMPR` & `AHVYBOT2B` 双重实锤）
- **问题根因**：
  - `EMPR`（`UraniumCannon`, `CellSpread=2.0, RadLevel=100`）和 `AHVYBOT2B`（`FTankCannon`, `CellSpread=2.0, PercentAtMax=0.25`, **有友伤**）在 V1 纯单体打分下，既错失炮群中心 1 炮炸 4~6 台的 **3×~4× 等效溅射收益**，又在混战前期把 `CellSpread=2.0` 的重炮砸向贴脸的敌方炮灰 `E2`，把自家前排 `E2` 与后排 `VOLKOV` 严重溅伤。
  - *实测铁证（[235113.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_235113.log)）*：场3 `F=387` 我方 `E2` 只剩 `15` vs 敌 `30`，且我方 4 个 `VOLKOV` 尚未被敌主力摸到就已掉血至 `537/506/501`（敌方全员 `600/600`）；场4 `F=451` 我方 `E2` 仅剩 `4` vs 敌 `26`，导致我方 `VOLKOV` 提前裸露并在 `F=451~543` 暴毙 2~3 人。
- **调整方案**：
  - 对 `CellSpread >= 0.5` 的弹头，对单体 `BaseScore` 排名前 `3` 的候选目标展开同量纲溅射精算（借助现有 `SpatialGrid` 扫描半径 `<= CellSpread` 的周边单位）：
    - 周边敌军 $j$：`+ EffDPS_splash(u -> j) * TargetValue[j] / max(AllocHP[j], ShotDmg_splash)`，选中后同步按衰减系数扣减周边敌军 `AllocHP[j]`；
    - 周边我方友军 $f$（且弹头可伤友军，即 `AffectsAllies != false`）：`- FriendlyFirePenaltyScale * EffDPS_splash(u -> f) * TargetValue[f] / max(RealRawHP[f], ShotDmg_splash)`（默认 `2.0`，若波及己方高价英雄/重坦直接重罚至负分，宁换靶不炸队友）；
    - 对带 `RadLevel > 0` 的武器给予适度密集集群加成。

### P0-2：无炮塔慢转身单位（`Turret=no && ROT <= 4`）强化转向成本与临开火防抖（来自 `EMPR` 压测）
- **问题根因**：`EMPR` 为 `Turret=no`、`ROT=3`、`ROF=120`（4 秒一炮）。车体转 90° 需耗时 1~2 秒，当前 `TurnFactor`（`0.75~1.0`）惩罚偏轻，切靶导致大量 `EMPR` 卡在 `FE=2 (FACING)` 空转车体、错失齐射窗口。
- **调整方案**：
  - 在 `UnitProfileCache` 中记录 `HasTurret` 与 `ROT`（或直接从 `TechnoTypeClass` 缓存 `SlowTurnFactor`）；
  - 对 `Turret=no` 且 `ROT <= 4` 的单位，按夹角加大 `TurnFactor` 折减幅度（如 90°~180° 降至 `0.35~0.50`），并在 `RearmTimer <= 15`（即将开火）且当前目标仍存活、非 `AlreadyLethal`、未出射程时显著提高换靶迟滞门槛，宁可先打完这一炮再转车体。

### P0-3（新发现）：长装填单位“冷却占坑”Bug + `fallbackMode` 分数倒挂（来自 `AHVYBOT2B` 压测，同时波及 `EMPR`）
- **问题根因**：
  1. **冷却占坑（[fire_control_solver.cpp](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L917-L924) & [L1092-L1094](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1092-L1094)）**：`AHVYBOT2B` 装填高达 `ROF=180`（12 秒），任意时刻有 `65%~85%` 的友军处于漫长冷却（场4 `F=540`：`cool:26` vs `rdy<=15:4`）。V1 仅按 `PeakShotDmg` 排序（同型单位完全相等），且无论 `RearmLeft` 是 `0` 还是 `177`，一律从 `AllocHp` 中全额扣减一炮 `315` 伤！结果排在前面的“哑巴冷却坦克”把射程内所有敌坦提前标成 `AlreadyLethal`，逼得真正 **`RearmLeft=0` 立刻能开火的队友** 找不到残血敌坦可补刀（场4 `F=788` 敌方 18 台未来坦克中竟有 **12 台残血 <50%** 却全员存活反杀！），甚至被迫跌进 `fallbackMode` 打 `E2`；而占坑的冷却坦克在 12 秒内又可能被 EMP 瘫痪，根本开不出那一炮。
  2. **`fallbackMode` 除数倒挂（[fire_control_solver.cpp](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L448-L449)）**：`score = (effDps * TargetValue) / (realHp + 50.0)` 在残血小兵面前严重失真——场4 `F=621` 对面仅剩 1 个 **`HP=6`（且 `Est=-17` 已有在途子弹必死）的 `E2`**，其 `fallback` 得分 `4.03` 竟是满血 `AHVYBOT2B`（`1.18`）的 **3.4 倍**，导致我方 **7 台 `AHVYBOT2B`（含 2 台 `Rearm<=15` 即将开火）集体锁定这 1 个 6 血 `E2`**！
- **调整方案**：
  - **两梯队排序**：`HardLocked` > **`ReadyNow (RearmLeft <= 15)`** > `Cooling (RearmLeft > 15)`，同梯队内按 `PeakShotDmg` 降序；
  - **冷却不抢坑**：仅 `ReadyNow`（例如 `RearmLeft <= 15` 或 `<= min(24, ROF * 0.25)`）的单位才消耗 `AllocHp` 并触发 `AlreadyLethal`；漫长冷却中的单位仅做“炮塔预瞄（Pre-Aim）”，**绝不扣减 `AllocHp`**，确保每一发立即可射的炮弹都能精准补刀最致命的残血高价目标；
  - **修复 `fallbackMode` 公式**：改用 `max(realHp, shotDmg)` 作为分母并保留 overkill 惩罚（或优先按 `effDps * TargetValue / max(realHp, shotDmg * 2.0)` 瞄准高价值肉靶），严禁高伤重炮在 fallback 时去轰已经 `Est <= 0` 的残血炮灰步兵。

### P0-4（新发现）：`StaticThreatDPS` 严重失真（低估 AOE 与连锁 EMP、高估廉价机枪兵）（来自 `AHVYBOT2B + VOLKOV` 压测）
- **问题根因**：
  1. **廉价步兵虚高 vs AOE 重坦虚低（[unit_profile_cache.cpp](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/src/solver/unit_profile_cache.cpp#L173)）**：`E2`（`\$100`）按纯基础 `Dmg*30/ROF` 算得 `StaticThreatDPS = 24`（忽略 `SA` 对坦克仅 `20%` 护甲系数），`TargetValue = 9.4`；而 `AHVYBOT2B`（`\$2,000, CellSpread=2.0`）只算单体基础 `180*30/180 = 30`，`TargetValue = 30.5`。代入正常模式打分，**`AHVYBOT2B` 打满血 `E2` 得分 `1.534` 竟然高于打满血 `AHVYBOT2B` 的 `1.100`**！导致开局前 200 帧大量 `AHVYBOT2B` 把 12 秒重炮和友伤溅射全倾泻在 `E2` 身上。
  2. **连锁 EMP 英雄威胁盲区**：`VOLKOV` 的 `VolkovBolt` 带 `EMP.Duration=30` 且经 `ShrapnelWeapon` 连续弹跳 3 次（1 发电 4 台），是本局真正决定胜负的战术核心（原版场1/场2 谁先死 `VOLKOV` 谁立刻惨败）。但 `UnitProfileCache` 未扫描 `EMP.Duration` 及 `ShrapnelWeapon` 弹跳链，仅给 `VOLKOV` 算 `60 DPS`，导致我方火力在对方 4 个 `VOLKOV` 完好无损疯狂瘫痪我方 1/3~3/4 坦克时完全不优先斩首。
- **调整方案**：
  - 在 `UnitProfileCache::BuildProfile` 中修正 `StaticThreatDPS`：
    - **AOE 范围系数**：对 `CellSpread >= 0.5` 的武器乘以群伤倍率 `1.0 + min(CellSpread, 2.5) * 0.8`（如 `CellSpread=2.0` 乘 `2.6×`），真实体现大范围重炮的威胁度；
    - **廉价反步兵权重修正**：对低造价单位（或纯反步兵轻武器）控制 `LiveThreat` 占比，杜绝 `\$100` 动员兵 `TargetValue` 逼近 `\$2,000` 重坦的 1/3；
    - **递归扫描 `EMP` / `AttachEffect`（含 `AirburstWeapon` & `ShrapnelWeapon`，最多 4 跳）**：为具备强控制/连锁 EMP 能力的单位（如 `VOLKOV`、`TTNK`、`CRYO`、`SUPR`）显著抬高 `StaticThreatDPS` 威胁基数，驱动我方反步/全能火力优先斩首敌方控制核心。

### P1-1：蓄能加特林（`PROME` 等）Stage 0 `Dmg=0` 阶段的目标评分修正（来自 `ABRM` / `TTNK` 日志）
- **问题根因**：日志实测显示，在 `F=354~498` 期间我方 `PROME` 处于 `stg=0/3`（`W[0]=PrometheusCharge, Dmg=0, WH=ChargeWH, V=0.029`）时持续锁定 `E2` 充能，而非直接对高血重甲（`ABRM` / `TTNK`）预充能。需复核 `FireControlSolver` 中 `PayloadWeaponIdx` 在 Stage 0 时是否完整接管了弹头/伤害/射程评分（排查是否仍用 `W[0]` 的 `ChargeWH` 或 `SelectWeapon` 覆盖了 `PayloadWeapon`）。
- **调整方案**：确保 `IsChargeGattling && curWeapon->Damage == 0` 时，目标打分统一使用 `PayloadWeapon`（`W[2]=PrometheusBlast` 等）的 `Damage / Warhead / Verses` 进行评估，同时保留 `GattlingValue > 0` 的锁靶保护。

### P1-2：隐藏副武器 EMP 检测（`Projectile->AirburstWeapon`）与 EMP 轮控分摊（来自 `TTNK` 压测）
- **机制纠偏**：
  - MO 中 `TTNK` 的 EMP **不在主武器弹头**，而是藏在 `Weapon->Projectile (NotbounceEMP) -> AirburstWeapon (TankEMP) -> Warhead (ElectricTankEMP: EMP.Duration=10, EMP.Cap=10)`；
  - Ares `EMP.Threshold=no` 表示**无阈值（命中即瘫痪）**而非免疫 EMP。
- **调整方案**：
  - `UnitProfileCache` 识别 EMP/控制属性时，除主/副武器弹头外，顺查 `Projectile->AirburstWeapon` 与 `ShrapnelWeapon` 的弹头；
  - 在 Channel C 引入 `PendingControlMask`：当射程内存在多个高威胁机械单位（如 4 台敌方 `PROME`）时，允许极少数 EMP 单位点名轮控未被瘫痪的高威胁单位，打断其输出/蓄能，同时其余主力照常集火点杀。

### P1-3：每帧极速静默停火守卫（防 3 帧求解间隙负火力“偷奶”，来自 `SUPR + BLZZ` 压测）
- **问题根因**：[233055.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_233055.log) 中我方触发 `CeaseFire` 静默停火高达 `719 / 644` 次、拦截了绝大多数负火力，但仍有 `13.4%~24.3%` 的 `NegFP` 单位在 F9 快照瞬间仍挂着 `Tgt=`（均为 `Mis=15 Hunt`）。原因是 Solver 每 `3` 帧运行一次，在非求解帧（`3k+1`, `3k+2`）原版 `Hunt` 状态机自动重新索敌，导致高射速单位（如 `ROF=10` 的 `BLZZ`、`ROF=20` 的 `E2`）可能在 1~2 帧空档偷射 1 发回血炮。
- **调整方案**：
  - 将“负火力（`FirepowerMultiplier <= 0`）与目标不可伤壳（铁幕 / `ArmorMultiplier >= 5.0`）”的 `CeaseFireSilent` 熔断提取为**每帧（1-frame）极速前置守卫**（仅扫当前受管列表，不做完整打分，开销 `< 2 μs`），在原版 `Hunt` 刚重抓目标的同帧/次帧即刻掐灭，将间隙漏射降至接近 `0%`。

### P1-4：Step 4 其余既定模块
1. **Channel C（纯 0 伤/微伤控制、破甲、负火力压制、EMP 通道）**：覆盖 `CRYO`（冰冻破甲+定身+EMP）、`COYO`（对空破甲叠层）、`SUPR`（反转士，`Projectile->AirburstWeapon=SuppressorPart` 施加 `-0.5x` 负火力）、`SYNC` 等，搭配 `PendingControlMask` 防多人重复控同一目标。
   - *实测佐证（[233055.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_233055.log)）*：无 Channel C 时，`SUPR`（主武器 `Dmg=1, V=3%`，真正 Debuff 藏在空爆副武器 `SuppressorPart`）按纯伤害逻辑把 **88%~92% 的压制弹浪费在最便宜的 `E2` 动员兵上**（场3/4 共打 `E2` 89 次，仅打 `PANTHER` 7 次、`BLZZ` 2 次）。接入 Channel C 并按目标 DPS 威胁度排序后，我方 `SUPR` 将精准瘫痪敌方主力坦克/高输出单位。
2. **Channel M（心灵控制通道）**：`MIND` / `YURI`，校验 `CaptureManager::CanCapture` 与 `ImmuneToPsionics`，反转血量偏好（优先控满血高造价单位）。
   - *实测佐证（[231542.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_231542.log)）*：在无 Channel M 时，我方 `MIND` 沿用普通伤害打分逻辑，实测出现了两个典型浪费：① 频频把宝贵心控名额花在前排 `E2` 动员兵上（场2/3 共抓 `E2` 12 次、仅抓 `PANTHER` 2 次）；② 倾向瞄准残血目标（如场3 F=609 抓回 `HP=112/520` 残血 `PANTHER`、且另一台 `MIND` 继续瞄 `HP=122/520` 残血 `PANTHER`，全场 `MIND` 目标平均血量仅 `66%`）。补齐 Channel M 后心控效率还有显著上限。
   - *同时实测验证了 V1 已有心控反制*：敌方 `MIND` 一旦施法心控我方单位，我方 `PANTHER` 立刻响应 Tier 0 + `1.5×` 赏金集火斩首（场2 F=479 瞬间 10 台 `PANTHER` 齐射 `MIND`，F=696 前敌方 4 台 `MIND` 全灭，零我方 `PANTHER` 被敌偷走）。
3. **Channel T（超时空抹除通道）**：`CHRTNK` / `CLEG`，校验 `TemporalClass::CanWarpTarget`，按 `TargetValue / RemainingWarpTime` 鼓励集火叠加加速抹除。
4. **`AircraftClass` 空军支持**：处理 `Ammo`、`ManualReload` 与返航补弹逻辑，需要切换 `Mission` 时走轨 2 `EventClass::OutList`。
5. **外部配置 `smart_fire_overrides.ini`**：支持 `[Global]` 超参数与特定单位覆盖权重/豁免。

---

## 三、测试方法论备忘（防后续误判）

- **`OpportunityFire=no` 慢速大体积单位的 `Mission::Hunt` 人类 vs AI 差异**：
  - 在 `EMPR` 测试中观测到原版 `TeamClass` 下 AI 会直接切 `Mission::Attack (1)` 停稳开火，而人类方大量 `EMPR` 卡在 `Mission::Move (2)` 挪位不索敌（原版 `F=559` 我方仅 `2/28` 有目标 vs 敌方 `24/28`）。
  - 后续测试 `OpportunityFire=no` 的重型慢速单位时，**务必对比“智能火控 vs 原版对照”的相对战损差**（而非只看绝对胜负），或在测试图中拉宽初始间距减少寻路拥堵。

---

## 四、后续待测特种机制队列（压缩上下文后继续追加）

- [x] **心控对抗测试**（`PANTHER + MIND` 对称 1 原版 + 2 全权已完成，[231542.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_231542.log)：V1 施法者斩首与反甲聚焦大胜，同时完整复现了 Step 4 Channel M 需解决的“抓 `E2` / 抓残血”问题）
- [x] **负火力压制（`SUPR`）+ 反步冰云（`BLZZ`）测试**（2 原版 + 2 全权已完成，[233055.log](file:///c:/Users/29840/Documents/Gemini/项目/mo-smart-firecontrol/build/logs/SmartFireControl_20261125_233055.log)：`CeaseFire` 静默熔断大放异彩，从原版 0-2 全败反转为 2-0 碾压完胜；并挖出“每帧极速停火守卫”与“`SUPR` 空爆 `AttachEffect` 接入 Channel C”两项高价值优化）
- [ ] **极端护甲壳 & 铁幕测试**（`SIEG` `99x` 冻结壳 / 铁幕跳过）
- [ ] **0 伤控制/破甲混编测试**（`CRYO` / `COYO` 配合主力输出，作为 Step 4 Channel C 前置基线）
- [ ] **自爆 / 最小射程盲区测试**（`AERO2` / 自爆单位冲阵，验证 Tier 0 绝杀与 `MinRange` 门禁）
- [ ] **空军 / 防空混编测试**（`SENT` / `ZEP` / 战机，作为 Step 4 空军模块前置基线）
