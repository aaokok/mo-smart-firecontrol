# 02. MO 3.3.6 隐藏战斗机制与底层引擎核验手册

> 面向 **MO 3.3.6（YR 1.001 + Ares 3.0，无 Phobos）** 的战斗机制速查、Ares 3.0 零 RVA 扩展偏移、函数纯度审计与 10 Hook 地址表。

---

## 一、二进制基线与原则

- **目标版本**：`gamemd.exe`（YR 1.001，PE `0x3BDF544E`）+ 闭源 `Ares.dll`（Ares 3.0 `20.333.289`，PE **`0x5FC37EF6`**，`.syhks00` 有效 Hook `1,448` 条）+ `cncnet5.dll`（60 补丁）+ `cncnet5mo.dll`（29 补丁）+ `Syringe 0.7.3.0 mo`。
- **规则读取原则**：所有护甲 `Verses` 与 `PassiveAcquire` 在运行时直读内存或离线解析 `rulesmo.ini`，不硬编码常规兵种数值；坚持**零模块 RVA**（只读对象侵入扩展槽）。

---

## 二、MO 3.3.6 核心隐藏战斗机制速查

1. **选择性禁被动索敌（`PassiveAcquire=no` 与 `1%/2%` 魔法值）**：
   - `0%`=不可攻、`1%`=仅强攻、`2%`=禁被动索敌。必须缓存并遵守 `VersesData.PassiveAcquire`：
     - `[RIOT]` 主武器对车 `5%` 但 `PA=no`，副武器榴弹驱清步兵/驻军；`[GACPIL]` `Armor=camo` 全表 `PA=no`；`[MORALES]` `[KillDriverWH]` 对车 `PA=no`；`[BLZZ]/[THOR]/[BANE]` 对防御建筑 `PA=no`；`[STING]/[NAFURY]` 对全建筑 `PA=no`；自杀多功能车 `PA=no`。
2. **空弹切副武器（`Ammo + NoAmmoWeapon=1`）**：
   - 代表：`[ABRM]`、`[HTNK]`、`[COMA]`、`[HCAN]`、`[COND]`、`[ROBOW]`、`[SEITAAD]`、`[CBRIS]`。禁止 `Ammo==0` 跳过，须按 `Ammo <= NoAmmoAmount` 动态切换槽位。
3. **盖特林高 `RateDown` 蓄力锁**：
   - `[CRYO]`（`RateDown=1000`）、`[PROME]/[FAAVAL]`（200）、`[TARCHIA]`（400）、`[MTNK]`（100）。蓄力中且目标有效在射程内施加 `HardLock`。
4. **极端 `AttachEffect` 陷阱**（承伤 = `RawDmg / ArmorMultiplier`）：
   - **负火力反治疗**：`[SUPR]/[UMIN]/[GAPOST]` 施加 `FP=-0.5` 会治疗敌人 → 1 帧强制停火；
   - **99× 冻结无敌壳**：`[SIEG]` 副武器 `Armor=99` → `Armor >= 5.0` 硬跳过并停火；
   - **可叠层破甲**：`[COYO]`（`0.75`）、`[SYNC]`（`0.8`, `Cumulative`）→ 经 `EstRawHP` 自动抬升集火权重；
   - **开火自定身**：`[ROADR]` 开火自挂 180 帧 `Speed=0`。
5. **专杀与原生分配器**：`[MEGA]` 对同行 `1000%`、`[CHITZ]` 对蜘蛛 `300%`、`[FORTRESS]` 对等离子塔 `340%`、`[ASSN]` 对预言师 `1%` 但 `PA=yes`；`VHPScan` / `DistributedFire` 见原版规则。

---

## 三、底层核验红线（7 条）

1. **禁止大数 `GetTotalDamage(10000, ...)` 测 `Verses`**：`0x489180` 会截断至 `MaxDamage` 且负伤短路；首选 Ares 直读，兜底传正数 `min(100, MaxDamage/4)`。
2. **严禁调用 `TechnoClass::GetROF` (`0x6FCFA0`)**：内部调 `Random_Pick` 会导致联机/录像 Desync。
3. **放弃 `EstimatedHealth (+0x70)`**：引擎不维护且 `Estimate_Damage` 存在原版除数 Bug；改用 `Health (+0x6C)` + `BulletClass::Array`。
4. **避免原生 `MEGAMISSION`**：会清空 `AttackMove/NavQueue` 刹停并闪烁；单机直写靶、联机走 Route B3。
5. **显式跳过铁幕**：原版 `CanFire` 仅拦 AI 阵营，人类单位须求解器显式拦截。
6. **冲突校验以 `.syhks00` 为准**：用 `tools/checks/check_ares_hooks.py` 执行四方全量核验。
7. **`Syringe 0.7.3.0 mo` 指令边界**：所有 `return 0` Hook 覆写字节须落在完整指令边界且不含相对跳转。

---

## 四、Ares 3.0 零 RVA 扩展槽偏移与函数纯度

### 4.1 侵入指针偏移（Release `/MT`，`AresRawVector` 为 12B `{first, last, end}`）
- **`TechnoClass +0x154` (`AresTechnoExt*`)**：`+0x50` `DisableWeaponTimer`、`+0x78` `ROFMultiplier (double)`、`+0x9C` `DriverKilled (bool)`。
- **`WarheadTypeClass +0x1CC` (`AresWarheadTypeExt*`)**：`+0x0C` `EmpDuration`、`+0x10` `EmpCap`、`+0x24` `Verses` 向量（16B/项）、`+0x48` `AffectsEnemies`、`+0x8C/+0x90/+0xA0/+0xA8/+0xB0/+0xB8` `AttachEffect`、`+0xFC` `DisableWeaponsDuration`；仅 `0x5FC37EF6` 启用：`+0x38` `TemporalHealthFactor`、`+0x49/+0x4A` `AffectsOwner`、`+0x80` `AirThreshold`、`+0xE0/+0xE4` `RelativeDamage`。
- **`BulletTypeClass +0x2C4` (`AresBulletTypeExt*`，仅 `0x5FC37EF6`)**：`+0x1C` `Splits`、`+0x1D` `RetargetSelf`、`+0x20` `Accuracy (double)`、`+0x30/+0x31` `AroundTarget`。
- **`TechnoTypeClass +0x2FC` (`AresTechnoTypeExt*`)**：`+0x46D` `CanPassiveAcquire_Guard`、`+0x46E` `CanPassiveAcquire_Cloak`。
- **原生写回字段**：`TechnoClass +0x158 ArmorMultiplier`、`+0x160 FirepowerMultiplier`、`+0x1C8 Deactivated`、`+0x3D2 Cloakable`、`+0x504 EMPLockRemaining`；`FootClass +0x580 SpeedMultiplier`。

### 4.2 核心引擎函数安全性

| 函数 | 地址 | 可调用性 | 说明 |
| :--- | :---: | :---: | :--- |
| `MapClass::GetTotalDamage` | `0x489180` | 纯只读（仅兜底） | 传正数且 ≤ `MaxDamage/4` |
| `TechnoClass::SelectWeapon` | `0x6F3330` | 纯只读 | 含 `NoAmmoWeapon` 与 `Verses` |
| `TechnoClass::GetFireError` / `WithoutRange` | `0x6FC0B0` / `0x6FC090` | 纯只读 | 覆盖 `DisableWeapons/Ammo/CanCapture` |
| `GetWeaponRange` / `CombatDamage` / `CanPassiveAcquireTargets` | `0x7012C0` / `0x6F3970` / `0x7091D0` | 纯只读 | 无副作用、不耗 RNG |
| `TechnoClass::CanAutoTargetObject` | `0x6F7CA0` | 仅人类阵营 | AI 对伪装目标会调 `Random_Pick` |
| `GetROF` / `GreatestThreat` / `Estimate_Damage` | `0x6FCFA0` / `0x6F8DF0` / `0x6FDB80` | **严禁调用** | 污染 RNG / 改状态 / 原版除数 Bug |

---

## 五、10 个零碰撞安全 Hook 清单

| 角色 | 地址 | 长度 | 原始机器码摘要 | 职责 |
| :--- | :---: | :---: | :--- | :--- |
| **Hook A** | `0x0055DE3A` | `0x6` | `mov [00A8B564h], ecx` | `Main_Loop` 主驱动（求解、热键、B3 周期发包） |
| **Hook B** | `0x00533066` | `0x6` | `mov dword ptr [eax], 7EB89Ch` | 注册快捷键 `CommandClass` |
| **Hook C1** | `0x006FFBE0` | `0x6` | `sub esp, 88h` | `TechnoClass::ClickedMission` 监听鼠标与 `G` |
| **Hook C2** | `0x006FFE00` | `0x6` | `sub esp, 78h; push esi/edi/ecx` | `TechnoClass::ClickedEvent` 监听 `S/X/D` |
| **Hook L1** | `0x00683E7F` | `0x7` | `mov byte ptr [00A8E378h], 1` | `ScenarioClass::Start` 复位 |
| **Hook L2** | `0x00685651` | `0x6` | `mov edx, [00A8B230h]` | `ScenarioClass::ClearClasses` 复位 |
| **Hook L3** | `0x00689669` | `0x6` | `add esp, 8; ret 4` | `ScenarioClass::Load` 读档复位 |
| **Hook L4** | `0x004D8F8C` | `0x6` | `mov ecx, [esi+5A8h]` | S-1，退出清理时跳过恢复移动目的地 |
| **Hook D** | `0x004F4583` | `0x6` | `mov ecx, [00887640h]` | `GScreenClass::DrawText` 绘制 HUD |
| **Hook E** | `0x004C6CB0` | `0x6` | `sub esp, 370h` | `EventClass::Execute` 同步执行 Route B3 |

### 5.1 S-1 退出保护

原引擎批量析构对象时，目标失效通知可触发 `FootClass::Mission_Revert`。恢复目的地会引发步兵停步和格子占用检查，格子链中已析构的对象可能使虚调用跳到 `0x404E0000`。在此路径上，`0x534450` 处的清理函数在遍历目标索引前递增 `ScenarioInit`。

L4 在原任务恢复成功后检查 `!Game::IsActive && Unsorted::ScenarioInit > 0`。两者同时满足时跳过 `SetDestination`，从 `0x004D8F9F` 走原成功返回路径。其余情况执行原指令。构建和部署会校验这段代码直至 `ret`。复测办法见[退出回归](05-bench-and-sim-guide.md#33-s-1-退出回归)。
