# 02. 系统总体架构设计

本插件定位为 **轻量、低侵入、与 Ares 3.0 共存的 x86 C++20 Syringe DLL**。整体设计遵循三大铁律：**最小 Hook 面、只读感知 + 原生发令、玩家操作绝对优先**。

> **运行环境声明**：原版《心灵终结 3.3.6》仅基于 **`YR 1.001 (gamemd.exe) + Ares 3.0 (20.333.289, PE Timestamp 0x5FC37EF6) + cncnet5.dll / cncnet5mo.dll`**，**未使用 Phobos 引擎**。本架构所有设计与实现均严格面向原生 YR 1.001 + Ares 3.0，**Phobos 引擎特性、扩展 API 及运行期机制均不适用**。
>
> *（本文档已同步 [06-source-verification-notes.md](06-source-verification-notes.md) 的源码级与二进制反汇编核验结论。）*

---

## 一、总体分层架构

```mermaid
flowchart TD
    subgraph Game["gamemd.exe (YR 1.001) + Ares 3.0 (1,448 Hooks) + cncnet5/mo"]
        Loop["Main_Loop (0x55DE3A: Logic.AI 后 / Queue_AI 前)"]
        Input["人类手动指令入口 (ClickedMission / ClickedEvent)"]
        Mem["引擎实时内存 (Techno / Bullet / House / Map / Ares Ext 槽)"]
        AresPath["Ares 3.0 Hooked 武器 / 开火判定路径"]
        OutList["原生指令队列 (EventClass::OutList, 上限 128)"]
    end

    subgraph Plugin["SmartFireControl.dll (x86 C++20, 无 Phobos 依赖)"]
        HookLayer["1. 零碰撞 Hook 接入层\n(主帧步进 / 原生 CommandClass 热键 / 双入口指令监听 / 对局复位)"]
        Bridge["2. 引擎桥接与双缓存层\n(Techno+Bullet 快照 / UnitProfileCache / DamageMatrixCache / 原生发令)"]
        Config["3. 轻量规则覆盖层\n(smart_fire_overrides.ini)"]
        Solver["4. 智能交火求解引擎\n(4KB 静态网格 / O(M) 预处理 / 排序贪心分配)"]
        HUD["5. 轻量 HUD 反馈层 (可选)\n(0x4F4583: 模式 / 接管数 / 微秒耗时)"]
    end

    Loop -->|"每 4 帧触发 (本帧 Queue_AI 即刻生效)"| HookLayer
    Input -->|"0% 误报写入手动覆盖冷却"| HookLayer
    HookLayer --> Bridge
    Mem -->|"纯只读采集 (含 BulletClass::Array 在飞账本)"| Bridge
    AresPath -->|"Step 2 预解析纯函数 (严禁调 GetROF)"| Bridge
    Config --> Solver
    Bridge -->|"紧凑 POD 战场快照"| Solver
    Solver -->|"差分目标变更 / 负火力停火列表"| Bridge
    Bridge -->|"容量保护 + 节流封装 EventClass"| OutList
    Solver --> HUD
```

---

## 二、注入与 Ares 3.0 协同策略

本机 `d:\心灵终结\` 除 `Ares.dll`（PE 节 `.syhks00` 实际生效 **1,448 条** Hook，`Ares.dll.inj` 含 1,488 条超集）外，还会同时加载 `cncnet5.dll`（60 条 `.patch`）与 `cncnet5mo.dll`（29 条 `.patch`）。本插件采取**“全模块零碰撞 + `Syringe 0.7.3.0 mo` 指令安全”**策略：

1. **Hook 冲突离线静态校验（构建前必检）**
   - 离线脚本 `tools/check_ares_hooks.py` 直接解析 `Ares.dll` 的 `.syhks00` 节（真值）与 `Ares.dll.inj`（冗余超集），同时纳入 `cncnet5.dll` 与 `cncnet5mo.dll` 的 `.syhks00` / `.patch` 地址区间。
   - **关键硬约束（兼容 MO 原生 `Syringe 0.7.3.0 mo`）**：经核验，MO 自带 `Syringe 0.7.3.0 mo`（PE 时间戳 `0x5FC3B8E4`）支持 `.syhks00` 与 `SyringeHandshake`，但**不支持 Zydis 相对跳转指令重定位**。因此本插件所有 `return 0;` Hook 覆盖的 `hookSize (>= 5)` 字节必须落在完整指令边界，且**严禁包含任何相对 `CALL` / `JMP` / `Jcc`**。
2. **已反汇编核验的零碰撞最小挂载点集合**（详见 [06-source-verification-notes.md](06-source-verification-notes.md) 第五节）：
   - **Hook A（主逻辑步进）**：**`0x0055DE3A`**（`sz=0x6`，`Logic.AI()` 与消息管理完成后、紧邻 `call Queue_AI (0x647260)` 之前；仅在非暂停逻辑帧执行；备选 `0x0055B6B3` `sz=0x5`）。按 `Frame % SolveIntervalFrames == 0`（默认 `4`）降频唤醒求解器；单机/遭遇战下压入 `OutList` 的指令在本帧立即由 `Queue_AI` 执行，零 1 帧延迟。
   - **Hook B（原生热键注册）**：**`0x00533066`**（`sz=0x6`，`CommandClassCallback_Register`，位于 Ares `0x533058` 之后），通过引擎原生 `CommandClass::Array` 注册热键（循环切换 `OFF / SELECTED_ONLY / COMBAT_AUTO` 等）。
   - **Hook C1 / C2（人类手动指令零误报监听）**：
     - **`0x006FFBE0`**（`sz=0x6`，`TechnoClass::Player_Assign_Mission` / `ClickedMission` 入口）：拦截 100% 人类鼠标点击指令（攻击、强攻、移动、强移、攻击移动、区域警戒、占领、进载具等）与 `G` 警戒热键；
     - **`0x006FFE00`**（`sz=0x6`，`TechnoClass::ClickedEvent` 入口）：拦截 100% 人类 `S`（停止）、`X`（散开）、`D`（部署）热键与侧边栏按钮。
     - 因本插件直接写 `EventClass::OutList.Add(...)` 而不经过这两个函数，天然实现 **100% 覆盖人类操作、0% 误触插件指令**。
   - **Hook L1 / L2 / L3（对局生命周期复位）**：**`0x00683E7F`**（`sz=0x7`，开局）、**`0x00685651`**（`sz=0x6`，清场，位于 Ares `0x685659` 前）、**`0x00689669`**（`sz=0x6`，读档尾部），负责彻底清空缓存、跨帧冷却表与对象索引。
   - **Hook D（可选 HUD 绘制）**：**`0x004F4583`**（`sz=0x6`，`GScreenClass_DrawText`），绘制极简状态角标与微秒耗时监控。
   - **Hook E（可选目标闪烁抑制）**：**`0x004C6CB0`**（`sz=0x6`，`EventClass::Execute` 入口），仅在实测需要压制插件切靶引发的目标 7 帧闪烁时启用。
3. **加载器与合规硬保护**
   - 优先在离线单机/遭遇战环境下验证 MO 自带 `Syringe 0.7.3.0 mo` 自动加载 `.syhks00` + `SyringeHandshake`；如需隔离实验，可用开源 `SyringeEx` 配合 `-i=` 参数独立拉起，绝不改动原版 `Syringe.exe` 与游戏目录文件。
   - **会话边界**　`session_policy.h` 统一限制求解、发包和执行。战役和遭遇战允许本机玩家操作；Internet 与未知会话静默；隔离 LAN 默认启用（`ExperimentalLAN=1`、`ExpectedLanParticipants=0` 自动人数），可显式设 `ExperimentalLAN=0` 关闭，自动人数 `0` 与开关解耦且显式非法值静默。核心规则摘要用于识别已知差异，不等于完整规则或地图校验。实验 LAN 的参与者、观战端和录像权限见 [B3 v2 规范](mp-b3-reference/01-b3-protocol-and-architecture.md)。

---

## 三、数据流与引擎交互边界

### 3.1 只读感知与严格确定性（绝不污染同步状态）
- 插件**不绕过引擎寻路、开火冷却或射程检查**；遵循 YR / MO 3.3.6 原版机制，**不对战争迷雾/黑幕加额外门禁**，但严格拦截未进入我方反隐传感器范围的隐形目标（`CloakState::Cloaked && !Sensors_InclHouse(CurrentPlayer)`），确保所有自动集火行为合法合规。
- **同步随机数禁令（防 Desync）**：决策与打分路径严禁调用任何消耗 `ScenarioClass::Instance->Random` 的引擎函数（已确认 **`TechnoClass::GetROF` (`0x6FCFA0`)** 与 AI 阵营下的 `CanAutoTargetObject` 会调用 `Random_Pick`；**`GreatestThreat`** 会改写对象与全局状态），必须保持 100% 纯只读。

### 3.2 双轨安全发令（支持移动开火拉扯 + 零闪烁 + `OutList` 节流保护）
针对原版 `EventClass::Execute`（`MEGAMISSION`）会刹停移动单位、清空 `AttackMove` 终点 / `ArchiveTarget` / `NavQueue` / `PlanningPathIdx` 并触发 7 帧目标闪烁的原生副作用（已由 `ra2-decomp/src/event.cpp:515-609` 证实），本插件采用**双轨安全发令架构**：
1. **轨 1（主力静默直写靶 `SetTarget` + `ShouldLoseTargetNow = true`）**：
   - 复刻引擎原版 `TechnoClass::Target_Something_Nearby` 的零副作用路径。对处于移动拉扯（`Destination != nullptr` 且 **`pType->OpportunityFire == true && !pType->DeployToFire`** 且候选目标在射程内 `GetFireError` 为 `OK/FACING/REARM`）、`AttackMove` 推进/交火中、以及站桩/警戒/`Hunt` 交火中的单位，直接调原生 `SetTarget(pBest)` + `ShouldLoseTargetNow = true`（`OpenTopped` 同步 `SetTargetForPassengers`，`SpawnManager` 同步 `SpawnManager->SetTarget`）。
   - **收益**：**100% 零刹停、不丢路径与 `Shift` 航点、保留 `AttackMove` 终极目的地、零 7 帧目标闪烁、零 `OutList` 延迟**；目标一旦被走位拉出射程即自动松靶，绝不回头追击；同时仍显式跳过规划路径（`PlanningPathIdx != -1`）与采矿中的单位。
2. **轨 2（原生 `EventClass::OutList` 节流通道）**：
   - 保留 `MEGAMISSION` 构造器 `0x004C6860` + `TargetClass` `0x006E6AB0` 的安全封装，写入前强校验 `EventClass::OutList.Count < 110`（原生硬上限 `128`）与单帧限流 `MaxOrdersPerFrame <= 20`，专供 `AircraftClass` 等必须切换 `Mission` 状态的特殊类型使用。
3. **负火力熔断不刹停（`CeaseFireSilent`）**：
   - 对中压制（`FirepowerMultiplier <= 0`）或当前误锁铁幕/99× 冻结壳无敌目标的单位，调用静默 `SetTarget(nullptr)` 清靶停火并暂压 `TargetingTimer`，绝不向正在撤退的单位发 `EventType::STOP` 导致原地刹停挨打。
4. **防边缘追击触发 A* 寻路**：
   - 自动选靶强制收紧有效射程 `RangeMarginLeptons`（默认 `80` Leptons ≈ `0.31` 格），杜绝对边缘将要脱离射程的目标发令，防止拉崩阵型与触发高耗时原生 A* 寻路。

### 3.3 玩家操作绝对优先（防抢手机制）
1. **精细拆分“走位意图”与“集火意图”（双入口手动覆盖表）**：
   - `Hook C1 (0x006FFBE0)` 与 `Hook C2 (0x006FFE00)` 按单位 `UniqueID` 分类记录人工冷却：
     - **手动右键点地板移动（`Mission::Move`）**：表达的是**走位意图**而非指定目标 → **不封禁选靶**，但严格禁止改变移动路线（仅允许 `OpportunityFire=yes` 单位通过轨 1 静默切换炮塔瞄准目标）；
     - **手动右键点杀敌军（`Mission::Attack` 指向敌方）**：表达明确集火意图 → **`60` 帧（2.0 秒）**内不覆盖目标；
     - **`Ctrl+点击` 强攻友军/同盟/中立/地面格**：只要该 `Target` 未取消，**全程让权**；
     - **手动按 `S`（`EventType::IDLE/STOP = 6`）**：**`45` 帧（1.5 秒）**让权；
     - **手动按 `D`（`EventType::DEPLOY = 9`）**：大多为切换形态/架设，仅给 **`10` 帧（~0.33 秒）**极短让权（变身期间由原生 `Mission::Unload` / `GetFireError` 自然保护，变身完毕即刻恢复智能开火）。
2. **三档工作模式（原生 `CommandClass` + `F8` 热键循环）**：
   - `OFF`（关闭）：完全静默，零指令下发。
   - `SELECTED_ONLY`（仅选中单位）：仅接管玩家当前选中的我方单位。
   - `ALL_UNITS`（全军自动）：自动接管所有符合门禁的我方战斗单位（含移动拉扯中的 `OpportunityFire=yes` 单位与站桩/警戒/`AttackMove` 单位）。
3. **状态安全隔离**：对局开局、清场、读档由 `Hook L1/L2/L3` 自动全量清空缓存与跨帧状态表；全程不跨帧缓存裸 `TechnoClass*`。

---

## 四、Ares 3.0 伤害、武器与状态兼容设计（零 RVA 互操作）

经核验 `Antares`（Ares 3.0p1 重构）与本机 `Ares.dll`（PE 时间戳 **`0x5FC37EF6`**，Ares 3.0 `20.333.289`），本插件**完全不需要硬编码任何 `Ares.dll` 内部函数 RVA**，采取**“原生字段直读 + ABI 安全侵入指针 + 纯净原生 Hooked 函数 + 内层零引擎调用”**策略：

### 4.1 单位静态画像缓存（`UnitProfileCache`）
- **键**：`TechnoTypeClass*`（按类型索引直寻，首次遇见时解析并缓存，对局重置时清空）。
- **解析内容**：
  - `IsChargeGattling`（`IsGattling=yes && RateDown >= 100`）与 `PayloadWeaponIdx`（扫描全部阶段武器提取峰值输出载荷，解决 1 阶段 `0` 伤/`1` 伤蓄力武器评分崩溃）；
  - `ChannelMask`（自动归类：直伤 / 控制与破甲 / 心控 / 时空）；
  - `OptOutAuto`（对负伤维修、`Suicide=yes`、纯机制全图 `AreaFire`/`Damage=0` 发射器如 `[FAORCI]`、无武器单位自动豁免）；
  - `MinRangeLeptons` / `MaxRangeLeptons`（原生 `Lepton` 整型）与 `IsSelfRootOnFire`（如走鹃 `[ROADR]` 开火自定身标记）。

### 4.2 零截断伤害倍率与 `PassiveAcquire` 缓存（`DamageMatrixCache`）
- **存储结构**：固定大小**开放寻址静态哈希表**（`16,384` 槽位 × `12 B` ≈ **`192 KB`**，常驻 CPU L2 Cache，零堆分配），键为 `(WarheadTypeIdx, ArmorTypeIdx)`，值存 `EffectiveVerses`、`CanPassiveAcquire`、`CanForceFire`、`IsImmune`。
- **填充策略（修复 `GetTotalDamage(10000)` 被 `MaxDamage` 截断坑）**：
  1. **首选路径（Ares 3.0 时间戳校验通过时）**：启动时校验已加载 `Ares.dll` PE 时间戳为 `0x5FC37EF6`（或 `0x61DAA114`）。缓存 Miss 时经侵入式填充槽 **`WarheadTypeClass + 0x1CC` → `AresWarheadTypeExt*` → `+0x24`** 读取 `VersesData`（使用 **POD 三指针结构体** `{ const VersesData* first, last, end; }` 而非 `std::vector`，彻底杜绝 Debug/Release `_ITERATOR_DEBUG_LEVEL` ABI 错位），经指针非空与下标边界检查后一次同时取得高精度 `double Verses` 及 `ForceFire` / `Retaliate` / `PassiveAcquire` 三布尔位（耗时 ~5 ns，零截断、兼容负伤治疗弹头）。
  2. **兜底路径（时间戳不匹配或指针异常时）**：调用纯只读的 Ares Hooked `MapClass::GetTotalDamage(probeDmg, pWH, armor, 0)`（其中 `probeDmg = min(100, RulesClass::Instance->MaxDamage / 4)` 且恒为正数，避开 `MaxDamage` 截断与负伤害短路），并结合 `CanAutoTargetObject`（仅限人类阵营安全调用）推断 `CanPassiveAcquire`。

### 4.3 原生武器与开火可行性解析（100% 纯函数收口）
- 统一在 **Step 2** 对每个活跃射手预解析一次当前生效武器：复用 100% 纯只读的 Ares Hooked **`TechnoClass::SelectWeapon` (`0x6F3330`)**（自动覆盖 `NoAmmoWeapon`、`Gunner` 多功能车、`OpenTopped`、自定义护甲 `Verses`、老兵武器）与 **`TechnoClass::GetFireError` (`0x6FC0B0`)**（自动覆盖 `DisableWeapons`、弹药消耗、`ForceFire`、`PsionicsImmune`、`CaptureManager::CanCapture`）。
- **铁幕/力场显式补防**：因原版与 Ares 的 `CanFire` / `CanAutoTargetObject` **仅对 AI 阵营 (`!House->IsHuman`) 拒绝 `IsIronCurtained()`**，本插件必须在 Step 1/3 **显式过滤 `pTarget->IsIronCurtained()`**，防止人类单位浪费火力攻击无敌目标。
- **性能铁律**：严格禁止在 Step 3 内层循环（$O(N \cdot K)$）调用 `SelectWeapon` / `GetFireError`，稳态下内层仅访问 L1/L2 静态缓存。

### 4.4 动态状态读取器与在飞弹丸账本（`LiveStateReader`）
- **单趟实体扫描 + 轻量弹丸扫描**：
  1. 扫描 `TechnoClass::Array` 提取紧凑 POD 快照（`FriendSnap` / `EnemySnap`）：
     - **原生字段（已源码证实由 Ares `RecalculateStats` 直接写回）**：`Health (+0x6C)`、`FirepowerMultiplier (+0x160)`、`ArmorMultiplier (+0x158)`、`Cloakable (+0x3D2)`、`FootClass::SpeedMultiplier (+0x580)`，以及 `Veterancy (+0x150)`、`RearmTimer (+0x2EC)`、`Ammo (+0x2FC)`、`GattlingValue (+0x144)`、`EMPLockRemaining (+0x504)`、`Deactivated (+0x1C8)`、`IronCurtainTimer (+0x18C)`、`ForceShielded (+0x1C4)`、`BeingWarpedOut (+0x270)`、`MindControlledBy (+0x2C0)`、`SpawnOwner`、`CaptureManager (+0x2BC)`、`FootClass::Destination (+0x5A4)`、`MegaMission (+0x5C4)`、`PlanningPathIdx (+0x520)`；
     - **Ares 3.0 专属扩展字段（经 `TechnoClass + 0x154` 侵入指针只读，时间戳门控）**：`DisableWeaponTimer (+0x50)`、`AttachEffects_ROFMultiplier (+0x78)`、`DriverKilled (+0x9C)`；
     - **纯只读射速估算（严禁调 `GetROF`）**：用 `Weapon->ROF * House->ROFBias * VeteranROF * AttachEffects_ROFMultiplier` 纯数学估算有效射速，彻底杜绝同步随机数漂移。
  2. **真实在飞伤害账本（替代失效的 `EstimatedHealth +0x70`）**：
     - 源码核验已证实 `BulletClass` 与 `ReceiveDamage` 从不维护 `ObjectClass::EstimatedHealth (+0x70)`。改为在 Step 0 顺手线性遍历 **`BulletClass::Array (0xA8ED40)`**，对目标命中敌军快照的活跃弹丸，直接读取 `Bullet->Target (+0x10C)`、`Bullet->Health (+0x6C)`（已含射手火力倍率与老兵加成）与 `Bullet->WH (+0x128)`，查 `DamageMatrixCache` 累加为敌方 `IncomingRawDmg[e]`（百团规模通常仅 50~250 发弹丸，耗时 `< 10 μs`）。

---

## 五、性能与稳定性硬性指标

| 指标 | 目标上限 / 预算 | 保障措施 |
| :--- | :--- | :--- |
| 单次求解耗时（`100v100` 高压团战） | 稳态预计 **`0.11 ~ 0.19 ms`**<br>（目标 `< 0.3 ms`，硬红线 `0.5 ms`） | `4 KB` L1 静态链表网格 + `192 KB` L2 静态哈希表 + `O(B)` 轻量弹丸累加（`< 10 μs`）+ Step 3 零引擎函数调用 + AOE Top-3 精算 |
| 常驻内存占用 | **`~256 KB`**（战斗帧**零 `malloc/new`**） | 全部快照、网格与缓存采用编译期静态预分配数组 |
| 运行频率 | 每 `4` 逻辑帧（30 FPS 下 `7.5 Hz`） | 降频调度；极限 `> 150` 己方单位自动分 2 片轮转，单次仍 `< 0.25 ms` |
| 指令队列与寻路保护 | 轨 1 零延迟静默写靶；轨 2 `<= 20` 条/帧 且 `OutList.Count < 110` | 差分发送 + `RangeMarginLeptons` 防边缘追击 + 移动开火 (`OpportunityFire && !DeployToFire`) 零刹停 + 保护 Planning Mode 与 `Ctrl+点击` 强攻 |
| 确定性与稳定性兜底 | 零 RNG 污染、零残留、可一键卸载 | 严禁调 `GetROF` / `GreatestThreat`；不跨帧保留裸 `TechnoClass*`；`Hook L1/L2/L3` 自动全量 Reset；`GameMode::Internet` 硬静默 |
