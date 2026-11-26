# 06. 源码级底层核验记录（基于 Antares / ra2-decomp / YRpp / SyringeEx / yrpp-spawner 与本机二进制）

> **调研基线与引擎适用边界**：本记录完全基于静态源码阅读与本机只读二进制/反汇编核验完成，**未修改游戏目录、未执行实机注入**。
> - **Phobos 引擎不适用声明**：原版《心灵终结 3.3.6》**未使用 Phobos 引擎**（仅运行 `YR 1.001 + Ares 3.0 + cncnet5.dll / cncnet5mo.dll`）。所有 Phobos 运行期机制（如 Phobos 护盾、Phobos AttachEffect、OutList 扩容等）均**标记为不适用**；原临时拉取的 `references/Phobos/` 已清理移除，下文 §2.2 仅保留此前从中提炼并固化下来的闭源 `Ares.dll` 3.0 侵入槽偏移结论，工程构建模板已切换为无 Phobos 依赖的 `references/yrpp-spawner/`。
> - 源码仓库：[references/README.md](../references/README.md)（`YRpp`、`Antares`、`ra2-decomp`、`SyringeEx`、`yrpp-spawner`）
> - 本机二进制基线（`d:\心灵终结\`）：
>   - `gamemd.exe`：`4,813,072 B` (`0x497110`)，PE Timestamp `0x3BDF544E`，SHA256 前 16 位 `7b8a068535d6af06`
>   - `Ares.dll`：`875,520 B` (`0xD5C00`)，PE Timestamp **`0x5FC37EF6`**（精确匹配 **Ares 3.0 `20.333.289`**），`.syhks00` 实际有效 Hook **`1,448`** 条（`Ares.dll.inj` 共 `1,488` 条，其中多出的 `40` 条为已注释/未导出条目）
>   - `cncnet5.dll`（`26,624 B`，60 条 `.patch`）与 `cncnet5mo.dll`（`14,336 B`，29 条 `.patch`，将 `rulesmd/expandmd` 等字符串重定向至 `rulesmo/expandmo`）
>   - `Syringe.exe`：`326,144 B` (`0x4FA00`)，PE Timestamp `0x5FC3B8E4`，版本字符串 **`Syringe 0.7.3.0 mo`**

---

## 一、核心纠偏清单（对前期设计文档 01~05 的 7 项重大静态发现）

以下 7 条结论在源码与机器码层面被直接证实，直接修正了 [02-architecture-design.md](02-architecture-design.md) 与 [03-algorithm-design.md](03-algorithm-design.md) 中的前期假设，避免了后续工程落地时踩入隐蔽崩溃或逻辑失真雷区：

| # | 原前期假设 | 源码/二进制核验真相 | 修正方案 |
| :---: | :--- | :--- | :--- |
| **1** | 调用 `MapClass::GetTotalDamage(10000, pWH, armor, 0) / 10000.0f` 探针测 `Verses` | `MapClass::GetTotalDamage` (`0x489180`) 返回前**强制截断至 `RulesClass::Instance->MaxDamage`**（默认 `1000`），传 `10000` 会把所有 `>=10%` 的倍率统统压成 `1000`；且 `damage < 0`（治疗武器）会在乘 `Verses` 前短路返回原值。 | **首选**：校验 `Ares.dll` PE 时间戳 (`0x5FC37EF6` / `0x61DAA114`) 后，经侵入式指针 `WarheadTypeClass + 0x1CC -> +0x24`（ABI 安全三指针结构体）**直接读取 `VersesData`**（同时拿到高精度 `double Verses` 及 `ForceFire/Retaliate/PassiveAcquire` 三个布尔位，单次 ~5 ns，零截断）；**兜底**：`GetTotalDamage(min(100, MaxDamage/4), pWH, armor, 0)`（始终传正伤害）。 |
| **2** | Step 2 调用 Ares Hooked `TechnoClass::GetROF` (`0x6FCFA0`) 获取实时射速 | 原版 `GetROF` (`ra2-decomp/src/techno.cpp:3263,3266`) 内部调用 **`Random_Pick(3, 5)`** 与 **`Random_Pick(0, 2)`**，会推进全局同步随机数 `ScenarioClass::Instance->Random`！在决策循环调用会导致**录像/局域网必发 Desync**。 | **严禁在求解器中调用 `GetROF`！** 改为纯只读公式计算期望射速：`Weapon->ROF * House->ROFBias * (Elite/VetROF) * AttachEffects_ROFMultiplier`（后项可经 `TechnoClass + 0x154 -> +0x78` 读取，失败回退 `1.0`）。 |
| **3** | 信赖原版 `ObjectClass::EstimatedHealth (+0x70)` 作为在飞弹丸预估血量，放弃扫描 `BulletClass::Array` | `ra2-decomp` 证实：**`BulletClass` 与 `ReceiveDamage` 从不改写 `EstimatedHealth`**！它仅在单位被动索敌 `Target_Something_Nearby` (`0x709820`) 瞬间扣减一次，随后在 `TechnoClass::AI` 中按 `+0.5 HP/帧` 盲目回弹；且原版 `Estimate_Damage` (`0x6FDB80`) 存在 Westwood 经典 Bug——误用**射手的** `ArmorBias` 代替目标的 `ArmorBias` 做除法！ | 放弃信赖 `EstimatedHealth (+0x70)`。改为以真实 **`Health (+0x6C)`** 为基线，每求解周期线性扫一次 `BulletClass::Array` (`0xA8ED40`)，按 `Bullet->Target` / `Bullet->Health (+0x6C)` / `Bullet->WH (+0x128)` 累加真实在飞伤害（百团规模通常 50~250 发弹丸，扫描耗时 `< 10 μs`）。 |
| **4** | `EventClass(MEGAMISSION, MISSION_ATTACK)` 无副作用，等同于轻量改靶 | `EventClass::Execute` (`ra2-decomp/src/event.cpp:515-609`) 对 `MEGAMISSION` 有 4 项原生副作用：① 对 `AttackMove` 单位发 `MISSION_ATTACK` 会触发 `ClearMegaMissionData()` **清空攻击移动路径**；② `Destination=NULL` 会清掉 `ArchiveTarget` 与 `NavQueue`（**直接刹停移动中单位**并清空 `AreaGuard` 锚点）；③ 对目标调用 `Clicked_As_Target()` 导致**目标红白闪烁 7 帧**；④ 清空 Planning Mode 路径队列。 | 仅对驻守/已就位交战单位下发 `MISSION_ATTACK`，**默认跳过正在移动 (`Destination != nullptr`)、处于 `AttackMove` 赶路中或持有 Planning 队列的单位**（或在 `AttackMove` 停火切靶时另行保留 `MegaDestination`）；目标闪烁可通过节流/迟滞缓释，必要时在 `EventClass::Execute` 精准抑制本插件发出的事件闪烁。 |
| **5** | 复用原生 `CanFire` / `CanAutoTargetObject` 可自动避开铁幕/力场无敌单位 | `ra2-decomp/src/techno.cpp:2911-2913` 证实：`CanFire` 仅对 **`!House->IsHuman`**（AI 阵营）拒绝 `IsIronCurtained()` 目标！人类玩家的单位对铁幕/力场敌人仍会通过 `CanFire` 与 `CanAutoTargetObject` 并白白浪费火力。 | 在快照采集 Step 0/1 中**显式检查 `pTarget->IsIronCurtained()`**（或 `IronCurtainTimer.InProgress()`），无论游戏原生怎么判，自动火控一律硬跳过无敌目标（除非玩家手动强制点射）。 |
| **6** | 仅解析 `Ares.dll.inj` (1,488 条) 即可代表 `Ares.dll` 的 Hook | `SyringeDebugger::FindDLLs` 优先读取 PE 节 `.syhks00`，存在时**完全忽略 `.inj`**。实测本机 `Ares.dll` 的 `.syhks00` 有 **1,448 条**活跃 Hook（是 `.inj` 的真子集，`.inj` 多出的 40 条含已被注释的死钩如 `0x6F3330`）。 | 离线冲突检测脚本应**直接解析 `Ares.dll` 的 `.syhks00` 节作为真值**，同时把 `.inj` 作为超集冗余校验。 |
| **7** | 可直接照搬 Phobos 的任意 Hook 挂载点（如 `0x55DE40`）跑在 MO 自带 `Syringe` 上 | 本机 `Syringe 0.7.3.0 mo`（2020 年构建）**不支持 `SyringeEx` 的 Zydis 相对指令重定位 (`ReladdrInstructionFixup`)**。例如 Phobos 的 `0x55DE40` 首指令为 `E8 1B 94 0E 00`（相对 `CALL`），在 `Syringe 0.7.3.0 mo` 上 `return 0;` 会把相对偏移原样拷进堆跳板导致**瞬间崩溃**！ | 凡准备兼容 MO 原生 `Syringe 0.7.3.0 mo` 且 `return 0;` 的 Hook 点，必须用反汇编确认**被覆盖的 `hookSize (>=5)` 字节落在完整指令边界，且不包含任何相对 `CALL/JMP/Jcc`**（见第五节已逐条反汇编核验的安全清单）。 |

---

## 二、Ares 3.0 (`0x5FC37EF6`) 机制与内存布局核验

### 2.1 `AttachEffect` 与减益状态：写回机制核实

经核验 `Antares/src/Ext/Techno/Body.cpp:748-779` (`TechnoExt::ExtData::RecalculateStats`)，Ares 采用**混合写回架构**——每次 `AttachEffect` 挂载、到期、捡箱子、进载具或部署转换时，直接将叠加乘数写回原生 `TechnoClass` / `FootClass` 字段，仅将原生缺失的 `ROFMultiplier` 留在 `TechnoExt::ExtData`：

| 机制 / 字段 | 实际存储位置与偏移 | 是否写回原生字段 | 说明与验证来源 |
| :--- | :--- | :---: | :--- |
| `FirepowerMultiplier` | **`TechnoClass + 0x160`** (`double`) | **是（直接写回）** | `RecalculateStats()` 乘算箱子 + 所有 `AttachedEffects` 后直写 `pThis->FirepowerMultiplier`（含压制兵/折跃节点 `-0.5x`、浣熊 `0x`）。 |
| `ArmorMultiplier` | **`TechnoClass + 0x158`** (`double`) | **是（直接写回）** | 同上，直写 `pThis->ArmorMultiplier`（含冰冻 `0.05x`、氧化者 `0.75x`、西格弗里德 `99x`）。`TechnoClass::ReceiveDamage` (`0x701900`) 除以 `HouseArmor * pThis->ArmorMultiplier`。 |
| `SpeedMultiplier` | **`FootClass + 0x580`** (`double`) | **是（直接写回）** | 仅对 `FootClass` 写回。 |
| `Cloakable` | **`TechnoClass + 0x3D2`** (`bool`) | **是（直接写回）** | 综合默认隐形、箱子与 `AttachEffect::Cloakable`。 |
| `ForceDecloak` | 非持久状态 | — | 挂载瞬间一次性调用 `pTarget->Uncloak(true)`（`AttachEffect.cpp:158-165`）。持久反隐为独立字段 `Sonar.Duration` -> `TechnoExt + 0x044` (`CloakSkipTimer`)。 |
| `AttachEffects_ROFMultiplier` | **`AresTechnoExt + 0x078`** (`double`) | **否（仅在 Ares 扩展）** | 原生无每单位 ROF 倍率字段，仅由 Ares Hook `0x6FD0BF` 在 `GetROF` 中乘入 FPU。 |
| `DisableWeapons.Duration` | **`AresTechnoExt + 0x050`** (`CDTimerClass`) | **否（独立于 `AttachEffect`）** | 属于弹头属性 `DisableWeapons.Duration`；Ares Hook `0x6FC0D3` 在 `CanFire` 中拦截并返回 `FireError::REARM`。 |
| `DriverKilled`（毒针/狙杀驾驶员） | **`AresTechnoExt + 0x09C`** (`bool`) | **否（仅在 Ares 扩展）** | 同时已被 Ares Hook `0x7091D6` 接入 `TechnoClass::CanPassiveAcquireTargets()` 与 `0x471C96` `CanCapture`。 |
| `EMPulse` | **`TechnoClass + 0x504`** (`DWORD EMPLockRemaining`) + **`+0x1C8`** (`bool Deactivated`) | **是（原生字段）** | `EMPulse::enableEMPEffect` 同步设置 `Deactivated=true` 并释放 `CaptureManager`。 |

### 2.2 闭源 `Ares.dll` 3.0 侵入槽布局与“零 RVA”互操作结论

基于社区对闭源 `Ares.dll` 3.0 / 3.0p1 的逆向偏移记录（先前自 Phobos `AresHelper.cpp` / `AresAddressInit.cpp` / `GeneralUtils.cpp:74-92` 提炼固化，现本地 `Phobos/` 已清理）并与 `Antares` 源码及本机 `Ares.dll` 交叉验证：
1. **版本识别机制**：查找 `OriginalFilename == "Ares.dll"` 且含 `.syhks00` 节的已加载模块，校验 PE COFF `TimeDateStamp`：
   - **`0x5FC37EF6`** → Ares 3.0 (`20.333.289`) —— **与本机 `d:\心灵终结\Ares.dll` 完全一致！**
   - **`0x61DAA114`** → Ares 3.0p1 (`21.352.1218`)
2. **闭源 Ares 3.0 / 3.0p1 的侵入式扩展指针（无需任何 `Ares.dll` 函数 RVA）**：
   闭源 Ares 3.0 与 3.0p1 均将 `ExtData*` 直接存放在原生对象的对齐填充槽（padding DWORD）中，且关键偏移在 3.0 与 3.0p1 之间完全一致：
   - `TechnoClass + 0x154` (`align_154`) → `AresTechnoExt*`（`+0x50` `DisableWeaponTimer`，`+0x78` `AttachEffects_ROFMultiplier`，`+0x9C` `DriverKilled`）
   - `WarheadTypeClass + 0x1CC` (`unused_1CC`) → `AresWarheadTypeExt*`（`+0x24` `Verses` 向量，元素为 16 字节 `struct VersesData { double Verses; bool ForceFire; bool Retaliate; bool PassiveAcquire; }`）
   - `TechnoTypeClass + 0x2FC` (`align_2FC`) → `AresTechnoTypeExt*`（`+0x46D` `CanPassiveAcquire_Guard`，`+0x46E` `CanPassiveAcquire_Cloak`）
3. **关键 ABI 警示（Debug vs Release `std::vector` 布局陷阱）**：
   - `Ares.dll` 为 MSVC Release `/MT` 编译（`_ITERATOR_DEBUG_LEVEL == 0`），其内部 `std::vector<VersesData>` 严格为 **12 字节三指针** `{ VersesData* first; VersesData* last; VersesData* end; }`。
   - **严禁**在插件结构体里直接写 `std::vector<VersesData>` 去强转 Ares 指针（一旦插件以 Debug 模式编译，`_ITERATOR_DEBUG_LEVEL == 2` 会多出 4 字节 `_Container_proxy*` 导致越界崩溃）。
   - **正确做法**：定义 POD 结构体 `struct AresRawVector { const VersesData* first; const VersesData* last; const VersesData* end; };`，在确认 PE 时间戳匹配且指针非空、下标 `< (last - first)` 后安全只读访问，其余场景优雅回退至原生 Hooked API。
4. **总体互操作结论**：本插件**完全不需要硬编码任何 `Ares.dll` 内部函数 RVA**。95% 的逻辑直接走原生字段 + 纯净原生 Hooked 函数，仅 `VersesData` 与 `AttachEffects_ROFMultiplier` / `DisableWeaponTimer` 在校验时间戳后通过上述 ABI 安全侵入指针只读获取。

---

## 三、原版引擎核心函数副作用审计与类偏移速查表

### 3.1 决策循环可调用性 / 副作用审计（决定多人/录像确定性）

| 函数（YRpp / `ra2-decomp`） | 地址 | 能否在决策循环调用 | 源码核验结论（含 Ares 3.0 Hook） |
| :--- | :---: | :---: | :--- |
| `MapClass::GetTotalDamage` (`Combat::Modify_Damage`) | `0x489180` | **安全（100% 纯）** | `__fastcall`，无副作用；Ares `0x489235` 透明支持 238+ 自定义护甲。注意：`MaxDamage` 截断、负伤害不乘 `Verses`、距离单位为 `Lepton`（256/格）、无护甲下标越界检查。 |
| `TechnoClass::SelectWeapon` (`What_Weapon_Should_I_Use`) | `0x6F3330` (虚函数) | **安全（100% 纯）** | 原版及派生覆盖（`Infantry` `0x5218E0`、`Unit` `0x746CD0`）+ Ares `0x6F3410` (`NoAmmoWeapon`) + `0x6F36E3` (`Verses`) 均无写操作、无 RNG。注意：`IsGattling` 会直接返回 `CurrentGattlingStage*2 (+1)` 跳过 Verses 切换。 |
| `TechnoClass::GetFireError` (`Can_Fire`) / `GetFireErrorWithoutRange` | `0x6FC0B0` / `0x6FC090` (虚函数) | **安全（100% 纯）** | 纠正旧文档误差：入口是 **`0x6FC0B0`**（非 `0x6FC310`）。原版 + 4 个派生类 + `In_Range` + `TrajectoryHelper` + Ares 全部 7 条 Hook（含 `DisableWeapons`、`Ammo`、`ForceFire/Verses`、`PsionicsImmune`、`CanCapture`）均纯只读。对 JumpJet 目标注意检查 `Locomotion` 非空。 |
| `TechnoClass::GetWeaponRange` (`Weapon_Range`) | `0x7012C0` (虚函数) | **安全（100% 纯）** | 仅读武器 `Range` 及 `OpenTopped` 载员射程，无副作用。 |
| `TechnoClass::CombatDamage` | `0x6F3970` | **安全（100% 纯）** | 仅返回 `Weapon->Damage + AmbientDamage`（**不含** `FirepowerMultiplier`/老兵/阵营倍率）。 |
| `TechnoClass::CanPassiveAcquireTargets` | `0x7091D0` | **安全（100% 纯）** | 检查 `CanPassiveAquire`、`CaptureManager->CannotControlAnyMore()` 与 Ares `DriverKilled` (`0x7091D6`)。 |
| `TechnoClass::CanAutoTargetObject` (`Evaluate_Object`) | `0x6F7CA0` | **有条件安全** | 对**人类阵营**安全（`House->IsControlledByHuman()` 短路），但对 AI 阵营面对闪烁伪装单位时会调 **`Random_Pick(0, 99)`**（`techno.cpp:1885`）！若仅用 `VersesData.PassiveAcquire` 门禁，甚至无需在内层调用它。 |
| `TechnoClass::GetROF` (`Rearm_Delay`) | `0x6FCFA0` | **严禁调用（污染 RNG）** | 调用 `Random_Pick(3, 5)` 与 `Random_Pick(0, 2)`，直接引发同步随机数漂移。 |
| `TechnoClass::GreatestThreat` | `0x6F8DF0` | **严禁调用（修改状态）** | 改写 `TargetScan`、`CurrentTargets`、`AircraftTracker`、`IsScanLimited` 并间接调用 `CanAutoTargetObject`。 |
| `TechnoClass::Estimate_Damage` | `0x6FDB80` | **严禁调用（原版 Bug）** | `techno.cpp:3515` 错把射手自身 `ArmorBias` 当目标护甲除数。 |

### 3.2 关键类核心字段精确偏移（32-bit x86，已核验 `YRpp` `static_assert`）

- **`AbstractClass`** (`sizeof == 0x24`): `+0x10 DWORD UniqueID`，`+0x14 AbstractFlags` (`1=Techno, 2=Object, 4=Foot`)
- **`ObjectClass`** (`sizeof == 0xAC`): **`+0x6C int Health`**（当前真实血量；对 `BulletClass` 即该发弹丸伤害），`+0x70 int EstimatedHealth`（仅作参考，非在飞账本），`+0x74 bool IsOnMap`，`+0x81 bool InLimbo`，`+0x82 bool InOpenToppedTransport`，`+0x83 bool IsSelected`，`+0x8C bool OnBridge`，`+0x90 bool IsAlive`，`+0x9C CoordStruct Location`
- **`MissionClass`** (`sizeof == 0xD4`): `+0xAC Mission CurrentMission`，`+0xB4 Mission QueuedMission`
- **`TechnoClass`** (`sizeof == 0x520`):
  - `+0x11C Transporter`，`+0x120 LastFireBulletFrame`，`+0x124 CurrentTurretNumber`，`+0x138 CurrentWeaponNumber`
  - `+0x140 int CurrentGattlingStage`，`+0x144 int GattlingValue`，`+0x150 VeterancyStruct Veterancy` (`float`, `<1 Rookie, 1..2 Vet, >=2 Elite`)
  - **`+0x154 AresTechnoExt*`**（Ares 3.0 侵入槽），**`+0x158 double ArmorMultiplier`**，**`+0x160 double FirepowerMultiplier`**
  - `+0x18C CDTimerClass IronCurtainTimer`，`+0x1C4 int ForceShielded`（注意是 4B `int`），`+0x1C8 bool Deactivated`
  - `+0x1FC CDTimerClass ReloadTimer`，`+0x218 AbstractClass* ArchiveTarget`，`+0x21C HouseClass* Owner`，`+0x220 CloakState CloakState`
  - `+0x270 bool BeingWarpedOut`，`+0x274 TemporalClass* TemporalImUsing`，`+0x278 TemporalClass* TemporalTargetingMe`
  - `+0x298 bool Berzerk`，**`+0x2B4 AbstractClass* Target`**，`+0x2BC CaptureManagerClass* CaptureManager`，`+0x2C0 TechnoClass* MindControlledBy`，`+0x2C4 bool MindControlledByAUnit`，`+0x2CC HouseClass* MindControlledByHouse`，`+0x2D0 SpawnManagerClass* SpawnManager`，`+0x2EC CDTimerClass RearmTimer`（单发冷却），`+0x2FC int Ammo`，`+0x3D2 bool Cloakable`，**`+0x504 DWORD EMPLockRemaining`**
  - 注：`SpawnOwner`（子机指向母舰）位于 `TechnoClass.h:702`（`MindControlledByHouse` 后、`SpawnManager` 前）。
- **`FootClass`** (`sizeof == 0x6C0`): `+0x520 int PlanningPathIdx`，`+0x580 double SpeedMultiplier`，`+0x5A4 AbstractClass* Destination`，`+0x5C4 Mission MegaMission`（`AttackMove` / `None`），`+0x5C8 AbstractClass* MegaDestination`，`+0x5CC AbstractClass* MegaTarget`，`+0x5D1 bool HaveAttackMoveTarget`
- **`BulletClass`** (`BulletClass::Array` @ **`0xA8ED40`**): `+0x6C int Health`（已含火力倍率与老兵加成的弹丸基础伤害），`+0xAC BulletTypeClass* Type`，`+0xB0 TechnoClass* Owner`，`+0x10C AbstractClass* Target`，`+0x128 WarheadTypeClass* WH`，`+0x130 WeaponTypeClass* WeaponType`
- **类型对象**：`ObjectTypeClass`: `+0x9C Armor` (4B `uint32_t`, 支持 238+ 自定义索引)，`+0xA0 int Strength` (MaxHP)；`TechnoTypeClass`: `+0x394 int VHPScan`，`+0x6B0 bool DistributedFire`；`WeaponTypeClass`: `+0xA4 Damage`，`+0xAC Warhead`，`+0xB0 ROF`，`+0xB4 Range`，`+0xB8 MinimumRange`。
- **隐形可见性校验**：遵循 YR / MO 3.3.6 原版索敌机制，**不对战争迷雾/黑幕做额外门禁**；仅当 `pTarget->CloakState == CloakState::Cloaked` 时，校验目标格 `pCell->Sensors_InclHouse(CurrentPlayer->ArrayIndex)`，未进入我方反隐范围的隐形目标严禁索敌。

---

## 四、原生发令管线与人类指令无误报监听

### 4.1 `EventClass` / `TargetClass` 与帧主循环时序

1. **数据结构**：
   - `TargetClass`（`#pragma pack(1)`，5 字节）：`{ int m_ID; uint8_t m_RTTI; }`。调用 `TargetClass(AbstractClass const*)` (`0x6E6AB0`)：对非 `Cell` 对象自动打包为 `m_RTTI = 52 (Abstract)` + `m_ID = ptr->UniqueID`。
   - `EventClass`（`#pragma pack(1)`，111 字节）：调用 `MEGAMISSION` 构造器 **`0x004C6860`**（`EventClass(houseIdx, whom, Mission, target, dest, follow)`），再调用 `EventClass::OutList.Add(ev)`。
   - **硬容量约束**：`EventClass::OutList` (`0x00A802C8`) 容量上限仅 **`128`** 条（`EventClass::MAX_EVENTS`），`MegaMissionList` (`0x00A83ED0`) 上限 `256` 条。压入前必须断言 `EventClass::OutList.Count < 110`（为人类输入与系统事件留足余量），且单帧下发上限 `MaxOrdersPerFrame <= 20`。
2. **`Main_Loop` (`0x0055D360`) 单帧精确执行顺序**（`ra2-decomp/src/mainloop.cpp:533-621`）：
   ```
   Map.Input() [人类鼠标] -> Keyboard_Process() [人类热键] -> Map.Render()
   -> Logic.AI() [全部单位/弹丸/AttachEffect/建筑/阵营更新]
   -> Planning Flush -> Session.Messages.Manage()
   -> ★ 最佳挂钩点 0x0055DE3A (紧邻 Queue_AI 之前) ★
   -> Queue_AI() (0x00647260) [单机：本帧立刻将 OutList 刷入 DoList 并执行；联机：先算 CRC，再按 FrameSendRate 打包发送 OutList]
   -> Frame++ -> RemoveAllInactive()
   ```
   - 在 **`0x0055DE3A`** 唤醒求解器并调用 `OutList.Add(...)` 具备三重最优性质：
     1. 读到本帧 `Logic.AI()` 更新后的最新状态，且本帧人类点击/热键已先一步被捕获；
     2. 单机/遭遇战下发指令在**同一帧内**立即被 `Queue_AI()` 执行，**零 1 帧延迟**；
     3. 局域网联机下严格符合锁步确定性（决策纯只读，仅向不参与 `CurrentFrameCRC` 的本地 `OutList` 塞入合法玩家事件，随后由引擎统一打上 `Frame + MaxAhead` 广播给所有端）。

### 4.2 人类手动指令的零误报监听（双入口完全覆盖）

`ra2-decomp` 调用链追踪表明，人类玩家的全部单位微操（不含建筑卖掉/设为主要建筑）收敛于两个极简函数，而本插件直接写 `OutList.Add(...)` **不会经过这两个函数**，因此天然实现 **100% 覆盖人类操作、0% 误触插件指令**：

| 拦截入口 | 地址 & 长度 | 覆盖的人类操作 | 入口寄存器/栈参 |
| :--- | :---: | :--- | :--- |
| **`TechnoClass::Player_Assign_Mission`** (`ClickedMission`) | `0x006FFBE0` (`6 B`) | 所有鼠标左/右键指令（攻击、强攻 `Ctrl`、移动、强移 `Alt`、攻击移动 `A`/`Ctrl+Shift`、区域警戒 `Ctrl+Alt`、进载具/占领/采集/巡逻/点选部署）**以及 `G` 警戒热键** | `ECX = TechnoClass*`，`[ESP+4] = Mission`，`[ESP+8] = target`，`[ESP+0xC] = dest` |
| **`TechnoClass::ClickedEvent`** | `0x006FFE00` (`6 B`) | **`S`（停止 `IDLE=6`）、`X`（散开 `SCATTER=7`）、`D`（部署 `DEPLOY=9`）** 键盘热键与侧边栏按钮 | `ECX = TechnoClass*`，`[ESP+4] = EventType` |

---

## 五、零碰撞且兼容 `Syringe 0.7.3.0 mo` 的安全 Hook 挂载点清单

以下全部候选点均已通过**四重静态核验**：① 与 `d:\心灵终结\Ares.dll` `.syhks00`（1,448 条）零重叠；② 与 `Ares.dll.inj`（1,488 条）零重叠；③ 与 `cncnet5.dll`（60 条 `.patch`）及 `cncnet5mo.dll`（29 条 `.patch`）零重叠；④ 经 VS 2026 `dumpbin /DISASM` 核验 `gamemd.exe` 原始机器码，确认指令边界完整且**覆盖字节内不含任何相对 `CALL/JMP/Jcc`**（同时 100% 兼容 MO 原生 `Syringe 0.7.3.0 mo` 与开源 `SyringeEx`）：

| 角色 | 地址 | `hookSize` | `gamemd.exe` 原始指令（已验证无相对跳转） | 冲突检查 | 用途与说明 |
| :--- | :---: | :---: | :--- | :---: | :--- |
| **Hook A（主帧步进）** | **`0x0055DE3A`** | `0x6` | `89 0D 64 B5 A8 00` (`mov [00A8B564h], ecx`) | CLEAN | 紧接 `Logic.AI()` 后、`call Queue_AI (0x647260)` 前，仅在非暂停逻辑帧执行。备选：`0x0055B6B3` (`0x5`, `mov ecx, 87F7E8h`, `Logic.AI` 尾部)。 |
| **Hook B（原生热键注册）** | **`0x00533066`** | `0x6` | `C7 00 9C B8 7E 00` (`mov dword ptr [eax], 7EB89Ch`) | CLEAN | 位于 Ares `0x533058` 之后，通过 `CommandClass::Array` 注册原生可绑定快捷键（同 Phobos 做法）。 |
| **Hook C1（人类鼠标/`G`指令）** | **`0x006FFBE0`** | `0x6` | `81 EC 88 00 00 00` (`sub esp, 88h`) | CLEAN | `TechnoClass::ClickedMission` 入口，写入 `ManualOverrideUntilFrame`。 |
| **Hook C2（人类 `S/X/D` 指令）** | **`0x006FFE00`** | `0x6` | `83 EC 78 / 56 / 57 / 51` (`sub esp,78h; push esi/edi/ecx`) | CLEAN | `TechnoClass::ClickedEvent` 入口，捕获停止/散开/部署手动操作。 |
| **Hook L1（对局开始复位）** | **`0x00683E7F`** | `0x7` | `C6 05 78 E3 A8 00 01` (`mov byte ptr [00A8E378h], 1`) | CLEAN | `ScenarioClass::Start` 初始化/清空缓存与手动冷却表。 |
| **Hook L2（对局清理复位）** | **`0x00685651`** | `0x6` | `8B 15 30 B2 A8 00` (`mov edx, [00A8B230h]`) | CLEAN | 紧邻 Ares `Scenario_ClearClasses` (`0x685659`) 之前，清空全部缓存。 |
| **Hook L3（读档复位）** | **`0x00689669`** | `0x6` | `83 C4 08 / C2 04 00` (`add esp,8; ret 4`) | CLEAN | `ScenarioClass::Load` 尾部，读档后立刻重置动态状态与缓存。 |
| **Hook D（可选 HUD 绘制）** | **`0x004F4583`** | `0x6` | `8B 0D 40 76 88 00` (`mov ecx, [00887640h]`) | CLEAN | `GScreenClass::DrawText`，通过 `DSurface::Composite` 绘制极简状态角标。 |
| **Hook E（可选抑制闪烁）** | `0x004C6CB0` | `0x6` | `81 EC 70 03 00 00` (`sub esp, 370h`) | CLEAN | `EventClass::Execute` 入口（比 Ares `0x4C6CCD` 早 29B），仅在后续需要过滤插件切靶闪烁时启用。 |

---

## 六、加载器与编译构建规范要点

1. **`Syringe 0.7.3.0 mo` 兼容性核实**（已检查本机 `d:\心灵终结\Syringe.exe` 与 `Resources\ClientDefinitions.ini`）：
   - 扫描目录内 `*.dll`，优先解析 PE 节 `.syhks00`（无则回退 `<dll>.inj`），并调用导出的 `SyringeHandshake(SyringeHandshakeInfo*)`（返回 `S_OK` 放行，否则打印 `DLL load was prevented`）。
   - `ClientDefinitions.ini` 的 `ForbiddenFiles` 仅列 `rulesmo.ini,artmo.ini,soundmo.ini,aimo.ini`，无内置 DLL 黑名单。
   - **合规硬保护**：在插件 `Hook A` 入口强校验 `SessionClass::Instance.GameMode`（仅允许 `GameMode::Campaign`、`GameMode::Skirmish` 及显式开启实验开关的 `GameMode::LAN`；一旦检测到 `GameMode::Internet` 或 `HouseClass::IsCurrentPlayerObserver()` 立即完全静默并清零状态）。
2. **MSVC x86 C++20 编译基线（对照无 Phobos 依赖的 `references/yrpp-spawner/Spawner.props`）**：
   - 平台严格 **Win32 (`x86`)**，语言标准 `/std:c++20`，字符集 **NotSet（ANSI/MBCS）**。
   - 必须定义 `SYR_VER=2;HAS_EXCEPTIONS=0;NOMINMAX;_CRT_SECURE_NO_WARNINGS`，并配合 `YRpp/Syringe.h` 的 `DEFINE_HOOK`（内置 `_YR_LINKER_FORCE_INCLUDE`，确保 `/OPT:REF` 不裁掉 `.syhks00` 节）。
   - 静态 CRT **`/MT`**，8 字节结构体对齐 **`/Zp8`**（切勿更改），禁异常 `/EHs-c-`、禁 RTTI `/GR-`、禁安全 Cookie `/GS-`、禁 CFG、启用 `/arch:SSE2` 与 `/Gw`。注：`yrpp-spawner` 在 Release 下启用了 LTCG (`/GL`) 与默认调用约定 `/Gz (StdCall)`；本插件建议显式**关闭 LTCG (`/GL` / WholeProgramOptimization)** 且保持默认 `__cdecl`（由 `YRpp` 宏显式声明 `__thiscall`/`__fastcall`/`__stdcall`），避免 `.syhks00` 节或第三方头冲突。
   - **Debug 联调技巧**：可复用 `references/yrpp-spawner/src/Main.Ext.cpp` 中的 `TryDetachFromDebugger()`（基于 `NtRemoveProcessDebug` 在 Debug 构建下脱离 Syringe 调试器，方便直接挂载 Visual Studio 断点）。
   - 若直接复用 `references/YRpp` 配合本机 VS 2026 (`MSVC 19.51`) 编译，需在 Step 1 优先验证 C++20 头文件编译通过率（必要时固定 `third_party/YRpp` 补丁）。

---

## 七、首轮实机验证清单（Step 1 Checklist，持续追踪）

按以下顺序在 `test.map` 离线遭遇战中逐项跑通**只读探针 DLL（不发令）**：

1. **[已通过] 加载与握手验证**：MO 自带 `Syringe 0.7.3.0 mo` 自动识别 `SmartFireControl.dll` `.syhks00`（与 `Ares.dll`、`cncnet5.dll`、`cncnet5mo.dll` 共 1458 Hook 共存），`SyringeHandshake` 握手成功，退局 `exit code 0`；中文版 HUD（`/utf-8` + `DSurface::DrawText` UTF-16）显示清晰无乱码。
2. **[基本通过]** Ares 侵入指针与 MO 特种机制实机断言：
   - [x] `AresBase` PE 时间戳 `0x5FC37EF6` 校验通过；
   - [x] `WarheadTypeClass + 0x1CC -> +0x24` `AresRawVector` 长度实测 **`249`**（11 原版 + 238 MO 自定义护甲），126 组交叉抽检 **`matched=126 mismatches=0`**，准确检出 32 项 `Verses>0 & PassiveAcquire=no`（如 `RiotGunWH` `0.049`）；
   - [x] 压制兵 `SUPR` 施加 `FirepowerMultiplier = -0.50` 实机命中并抓现行；
   - [x] Wave 2 已实测验证：`CRYO` 6 阶冰冻（`stg=4/6 W[8]=Cryobeam5` 将 `TARCHIA` 打至 `Arm=0.25, Spd=0.00`）、`COYO` 叠层破甲（对空将 `ZEP` 压至 `Arm=0.75 -> 0.56 -> 0.42`）、`MIND` 实控我方 `ABRM`（`MCBy=MIND(Orig=P)` + `Cap(1/3)`）、`CHRTNK` 超时空读条（`TmpUse(rem=4100)` / `TmpMe(rem=4100)` + `InitialAmmo=0`）、`ROADR` 开火自定身（`Spd=0.00`）、`SENT` 对空 `SentinelAA` + `AERO2` 最小射程 `FE=5`、`Ctrl+点击` 强攻友军拦截。
   - [ ] 剩余可选观察项：西格弗里德 `SIEG`（`ArmorMult=99`）与浣熊 `RACC`（`DisWpn>0`），逻辑均与已验证字段相同。
3. **[已通过] 在飞弹丸账本验证**：实测 `BulletClass::Array` 遍历耗时仅 `0.1~0.6 μs`，`Bullet->Health` 含原始弹药伤害，抓到 `Own=<none>` 孤儿弹丸精确预测 `SHADOW` 掉血（`265 -> 35`，零误差），且在 Wave 2 再次拍到 `COYO`（`HP=300 Est=-406`）与 `CHRTNK`（`HP=710 Est=-290`）的原生 `EstimatedHealth` 严重负数失真，彻底坐实废弃 `EstimatedHealth` 的必要性。
4. **[已通过] 双入口手动拦截验证**：纯自动交火阶段 `HumanCmds=0`（零误报）；玩家移动/点射/`S`/`D` 以及 **`Ctrl+点击` 强攻友军**（`F=2269 CHRTNK Mission=1 Tgt=友军CHRTNK`）均由 `0x6FFBE0` 与 `0x6FFE00` 100% 捕获。
5. **[待 Step 2] 最小发令副作用验证**：确认经 `0x0055DE3A` 向 `EventClass::OutList` 注入 `MEGAMISSION(MISSION_ATTACK)` / `STOP` 的实际效果与目标闪烁表现。
6. **[待补测] 切图 / 读档 / 重开稳定性验证**：可在 Step 2 首次联调时顺手验证“遭遇战开局 → 存档/读档 → 退出重开”，确认 `Hook L1/L2/L3` 完整清空缓存。

---

## 八、Step 1 实机运行期新发现与算法修补记录（2026-11-25 Wave 1 & Wave 2 实测）

基于三轮 `test.map` 实测归档日志（`SmartFireControl_20261125_201315.log`、`SmartFireControl_20261125_203244.log`、`SmartFireControl_20261125_204746.log`）汇总 **11 条** 必须同步至 Step 2/3/4 实现的实机规律：

1. **【Wave 2 纠偏！】`NoAmmoWeapon=1` 单位在 `Ammo == 0` 时仍可用副武器开火（`ABRM` / `HTNK`），严禁一刀切空弹过滤！**：
   - Wave 1 曾观测到无限弹药单位运行期 `Ammo` 可为 `-1` 或 `-2`，并初步拟定 `pType->Ammo > 0 && pUnit->Ammo == 0` 跳过；
   - **Wave 2 实测推翻一刀切方案**：`ABRM`（`Ammo=1, NoAmmoWeapon=1`）在主炮冷却 `Ammo=0/1` 期间，原生 `SelectWeapon` 会自动切到无限弹药副武器 `W[1]=AbramsLaser (Ammo=0, Dmg=15×2)` 持续输出；`HTNK`（`Ammo=3, NoAmmoWeapon=1`）在 `Ammo=0/3` 时自动切到 `W[1]=Super120mm (Ammo=0, Dmg=105, TeslaAP)`！
   - 相反，真正无法开火的是 `CHRTNK`（`InitialAmmo=0, Reload=490`，无副武器），其在装填出第一发前 `Ammo=0/1, Rearm=0`，原生 `GetFireError` 返回 `FE=1 (ILLEGAL)`。
   - **最终硬规则**：**绝不手写 `if (pType->Ammo > 0 && pUnit->Ammo == 0) skip;`**，唯一权威门禁是原生 `SelectWeapon` + `GetFireError(pTarget, wIdx, true)`——仅当返回 `FireError::AMMO (6)` 或 `FireError::ILLEGAL (1)`（以及需返航装弹的 `ManualReload` 战机）时判定为不可开火。
2. **`SUPR` 负火力（`FP=-0.50`）实锤给敌人回血，且仅靠“跳过分配”无法止损**：
   - 实测 `Frame=2807 -> 2885` 期间，敌方 `SUPR` 血量从 **`127` 反向涨回 `160`（+33 HP）**；原因是中压制的己方单位在引擎原生自动反击/攻击状态仍会继续射击。
   - **硬规则**：检测到己方 `FirepowerMultiplier <= 0.0` 且 `Target` 指向敌方时，**必须主动调用静默 `CeaseFireSilent` (`SetTarget(nullptr)` + 暂压 `TargetingTimer`) 停火熔断**（绝不发 `EventType::STOP` 以免刹停正在撤退的单位）。
3. **MO “假主武器 + 真副武器”模式扩展至纯 0 伤辅助单位（`SENT` / `AERO2` / `COYO`）**：
   - 实测：`SENT`（`Primary=SentinelFake`, `Secondary=SentinelAA`）、`AERO2`（`Primary=AeroblazeFake`, `Secondary=AeroblazeSniper`）、**Wave 2 新发现 `COYO`（`Primary=OxidizerFake Dmg=0`, `Secondary=OxidizerTarget Dmg=0`）**。
   - **硬规则**：`UnitProfileCache` 建档必须扫描全部武器槽（常规 `0..1`，盖特林 `0..2*WeaponStages-1`），绝不可因 `W[0]->Damage == 0` 误判豁免。
4. **纯 `Damage == 0` 控制/破甲单位（`CRYO` / `COYO`）必须自动识别入 Channel C**：
   - Wave 2 实测铁证：`COYO` 全部武器槽 `Damage=0`，却能对空给 `ZEP` 叠出 `Arm=0.75 -> 0.56 -> 0.42`（2.38× 承伤）；`CRYO` 6 阶段全 `Damage=0`，第 5 阶 `Cryobeam5` 将 `TARCHIA` 打至 `Arm=0.25, Spd=0.00`（4× 承伤 + 定身，第 6 阶 `0.05x + EMP 75 帧`）。
   - **硬规则**：判断 `OptOutAuto` 时，若武器 `Damage == 0` 但弹头**非 `DummyWH`** 且具备有效 `Verses > 0` 并带 Ares 减益/控制属性（`AttachEffect` 减甲/减速/EMP/`DisableWeapons`），绝不可过滤，须标记进入 **Channel C（控制/破甲频道）**，专盯高血量高价值目标且不计入常规伤害的 `AlreadyLethal` 拦截。
5. **多阶段蓄力盖特林武器槽位为 `2*stage` / `2*stage+1`（`PROME` / `TARCHIA` / `CRYO`）**：
   - 实测 `TARCHIA`：`stg=0 -> W[0]`、`stg=1 -> W[2]`、`stg=2 -> W[4]=TarchiaCannon(110×3)`；`PROME` 峰值载荷在 `W[2]=PrometheusBlast`；**Wave 2 实测 `CRYO`：`stg=4/6 -> W[8]=Cryobeam5, rd=1000`**，停火即归零。
   - **硬规则**：`PayloadWeaponIdx` 建档须扫描 `0 .. 2*WeaponStages - 1`；蓄力/装填期 `GetFireError == REARM (3)` 属正常状态不可过滤；`RateDown >= 100` 且 `GattlingValue > 0` 时严格锁死当前目标。
6. **子机航母必须“航母发令 + 子机代理评分”（`VCARR -> VENTREX`）**：
   - 实测 `VCARR` 本体主武器 `VentrexLauncher` 仅 `Dmg=1, WH=Special2 (V=0.029)`，真正伤害由 `Spawns=VENTREX`（`W[0]=VentrexBeam Dmg=30, V=0.399`）打出；且 `VENTREX` 带 `SpawnOwner=VCARR`，不接受独立发令。
   - **硬规则**：求解器跳过 `SpawnOwner != nullptr` 的子机不单独发令，对 `SpawnManager != nullptr` 的航母按 `pType->Spawns` 的武器与护甲克制计算其 DPS 与 `ShotDmg`。
7. **在飞“孤儿弹药”（`pBullet->Owner == nullptr`）仍会正常命中结算**：
   - 实测 `Frame=2334` 抓到发射者已阵亡的 `TarchiaWH` 弹药（`Own=<none>, Dmg=110, V=2.099 -> SHADOW HP=265`），`Frame=2807` 时 `SHADOW` 精准掉血至 `35`（`265 - floor(110 × 2.099) = 35`）。
   - **硬规则**：Step 0 扫描 `BulletClass::Array` 统计 `IncomingRawDmg` 时，**严禁过滤 `pBullet->Owner == nullptr`**。
8. **心控解救（Hostage Redirection）实机对照验证（`MIND` 控我方 `ABRM`）**：
   - Wave 2 `Frame=599` 实测：`MIND` 控住我方 `ABRM #09`（`MCBy=MIND(Orig=P)`，`MIND Cap(1/3)`）；原生 AI 立刻让我方其他 `ABRM` 集火队友将其打到 `66/500` 血，玩家手动点杀 `MIND` 后 `ABRM #09` 在 `Frame=695` 完好归队 `[P]`。
   - **硬规则**：V2 检测到敌方 `MindControlledBy != nullptr && OriginalOwner == Player` 时，不把火力倾泻给“人质”，而是重定向并极高提权其控制源 `MindControlledBy`。
9. **超时空持续抹除中（`TemporalImUsing->Target != nullptr`）严禁切目标**：
   - Wave 2 `Frame=2292` 实测：`CHRTNK` 开火后进入 `TmpUse(rem=4100)`，目标进入 `TmpMe(rem=4100)` 冻结读条，且目标 `EstHP` 瞬间变 `-290`。
   - **硬规则**：凡 `pUnit->TemporalImUsing != nullptr && pUnit->TemporalImUsing->Target != nullptr` 的己方单位，**硬锁定当前目标、绝不重分配**，避免打断已读条进度。
10. **开火自定身（`ROADR Spd=0.00`）与 `MinimumRange` 盲区（`AERO2` `FE=5`）实锤**：
    - Wave 2 实测 `ROADR` 开火瞬间 `Spd` 从 `1.00 -> 0.00` 直至 `Rearm=0` 才恢复；`AERO2` 面对近身 `ABRM` 连续 4 帧卡在 `FE=5 (RANGE)` 无法开火。
    - **硬规则**：V1 强制双边界 `MinRangeSq <= DistSq <= (MaxRange - Margin)^2`；V3 风筝逻辑须跳过 `SpeedMultiplier <= 0.05` 或 `IsSelfRootOnFire` 单位。
11. **`Ctrl+点击` 强制攻击友军/单元格的长期让权规则**：
    - Wave 2 `Frame=2269` 实测玩家用 `CHRTNK` 强攻友军 `CHRTNK`，`Hook C1 (ClickedMission)` 准确捕获 `Mission=1 (Attack), Tgt=友军指针`。
    - **硬规则**：人工接管拆分走位与集火意图（移动不封禁 `OpportunityFire` 选靶；点射敌军 `60` 帧 / 停止 `45` 帧 / 部署 `10` 帧 / 其他 `45` 帧）；且**只要己方单位当前 `pUnit->Target` 指向友军/同盟/中立单位或地面 `CellClass`（强攻拆桥/清障/自触发机制）**，火控应持续让权、绝不强行抢回打敌人。
12. **玩家版 `[CRYO]` 抛射体 `AG=no & AA=no` 门禁与 `BalloonHover` 悬停移动态怪癖（Step 4B.1 实测定位）**：
    - 实测 Match #13/#14 中玩家版 `[CRYO]`（区别于 AI 专用 `[CRYOAI]` 的 `InvisibleHigh AG=yes`）使用抛射体 `InvisibleCryo` / `CryobeamIP`（**`AG=no, AA=no`**），MO 借此封堵 `Ctrl+地面` 预蓄力并使 `WeaponTypeClass::Allowed_Threats()` 返回 `0`；核对逆向源码 `TechnoClass::Can_Fire`（`techno.cpp:3017-3042`）证实：**当目标为地面 `TechnoClass*` 时引擎从不检查 `Bullet->AG`，仅检查 `LandTargeting != Land_Not_OK`**（纯对空弹恒为 `AA=yes, AG=no`）。同时，`BalloonHover=yes` 的 JumpJet（`CRYO`/`SCHP`/`ZEP`/`SENT`）带靶抵达悬停点切入 `HOVERING` 时不清空 `FootClass::Destination`（`jumpjet.cpp:409,816`），`UnitClass::Can_Fire`（`unit.cpp:3813`）专门改查 `Locomotor->Is_Moving_Now()`。
    - **硬规则**：武器对地 `Techno` 能力须判 `!isLandNotOk && (pProj == nullptr || pProj->AG || !pProj->AA)`；`BalloonHover` 单位的实时移动态须对齐 `pFoot->Locomotor->Is_Moving_Now()`。
13. **双槽互补控制车（`[COON]` / `[RACC]`）须双槽解析并按槽位 `ControlMask` 独立分流**：
    - 实测气垫浣熊 `[COON]` / 浣熊 `[RACC]` 的 `Primary = RaccoonEMP`（仅对建筑 `Verses=3%`，触发 `EMP.Duration=5`）与 `Secondary = RaccoonBeam`（仅对载具 `Verses=3%`，触发 `FirepowerMultiplier=0` + `DisableWeapons=8`）分管建筑与载具两类目标。
    - **硬规则**：Channel C 非盖特林单位在 Step 2 须同时扫描 `0/1` 双槽（同时剔除 `COYO` `OxidizerFake` 等 `DummyWH` 假主武器），Step 3 按 `Verses > 0.001f` 自动回退选槽并读取该槽位专属 `ControlMask`（反建筑走 `Emp` 扩散、反载具走 `FirepowerDown` 高威胁缴械扩散）。
