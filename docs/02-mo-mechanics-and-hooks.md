# 02. MO 3.3.6 隐藏战斗机制与底层引擎核验手册

> 本文档整合了 MO 3.3.6（YR 1.001 + Ares 3.0，**无 Phobos**）的遭遇战隐藏战斗机制清单、Ares 3.0 零 RVA 内存偏移、引擎函数确定性/副作用审计以及 9 个零冲突 Hook 地址表，作为开发与排障的长期底层参考。

---

## 一、目标二进制与引擎边界

- **引擎基线**：`gamemd.exe`（YR 1.001，大小 `0x497110`，PE 时间戳 `0x3BDF544E`）+ `Ares.dll`（闭源 **Ares 3.0 `20.333.289`**，PE 时间戳 **`0x5FC37EF6`**，`.syhks00` 实际有效 Hook `1,448` 条）+ `cncnet5.dll`（60 条 `.patch`）+ `cncnet5mo.dll`（29 条 `.patch`）+ `Syringe 0.7.3.0 mo`。
- **Phobos 不适用**：MO 3.3.6 不包含 Phobos 引擎，不依赖任何 Phobos 运行期特性。
- **规则读取原则（Single Source of Truth）**：所有兵种、弹头、249 种护甲 `Verses` 与 `PassiveAcquire` 均在运行时直接从内存对象或离线 `rulesmo.ini` 解析，严禁在生产代码中硬编码兵种数值。

---

## 二、MO 3.3.6 遭遇战隐藏机制速查（464 可达单位全量审计）

### 2.1 选择性禁止被动索敌（`PassiveAcquire=no` 与 `1%/2%` 魔法值）
YR/Ares 约定 `0%`=不可攻、`1%`=仅强攻（禁反击/禁被动索敌）、`2%`=禁被动索敌。算法必须缓存并遵守 `VersesData.PassiveAcquire`：
- **镇暴部队 `[RIOT]`**：主武器对载具伤害 `5%` 但设 `PassiveAcquire=no`（沿护甲继承链扩散）；副武器防暴榴弹对 `flak_t1` 高达 `2000%`、对驻军建筑开 `PassiveAcquire=yes`，驱动自动切榴弹清步兵/驻军。
- **伪装碉堡 `[GACPIL]`**：唯一 `Armor=camo`，全表 500+ 弹头统一 `Versus.camo.PassiveAcquire=no`。
- **莫拉莱斯 `[MORALES]`**：玩家版 `[KillDriverWH]` 对载具设 `PassiveAcquire=no`（只自动狙步兵，不自动狙车）。
- **暴风雪 `[BLZZ]` / 雷神 `[THOR]` / 巨人克星 `[BANE]`**：对防御建筑族设 `PassiveAcquire=no`；**毒刺 `[STING]` / 狂怒 `[NAFURY]`** 对全部建筑设 `PassiveAcquire=no`。
- **自杀多功能车 (`[FV]`/`[AMC]`/`[TENGU]` 装蜘蛛/复制人)**：设 `PassiveAcquire=no`，防自动自爆白给。

### 2.2 弹药归零自动切副武器（`Ammo + NoAmmoWeapon=1`）
典型单位：**艾布拉姆斯 `[ABRM]`**（`Ammo=1` 切激光）、**犀牛 `[HTNK]`**（`Ammo=3` 第 4 发切 `Super120mm`）、**战鹰 `[COMA]`**（`Ammo=8` 切导弹）、**九头蛇 `[HCAN]`**、**秃鹰 `[COND]`**、**水上遥控坦克 `[ROBOW]`**、**`[SEITAAD]`**、**`[CBRIS]`**。
- **规则**：禁止手写 `Ammo == 0` 跳过射手；必须按 `Ammo <= NoAmmoAmount` 动态路由至 `NoAmmoWeapon` 槽位及对应通道。

### 2.3 盖特林蓄力锁（`IsGattling=yes` + 高 `RateDown`）
- **高切靶惩罚单位**：冰冻直升机 `[CRYO]`（`RateDown=1000`，6 阶段将敌甲降至 `0.05` 承伤 20 倍）、乳齿象 `[PROME]`（`RateDown=200`）、等离子塔 `[FAAVAL]`（`RateDown=200`）、塔奇亚 `[TARCHIA]`（`RateDown=400`）、骑士坦克 `[MTNK]`（`RateDown=100`）。
- **规则**：已开始蓄力且当前目标有效在射程内时，对其施加硬锁（`HardLock`），禁止常规切靶。

### 2.4 极端 `AttachEffect` 状态陷阱
Ares 3.0 实际承伤为 $\text{ActualDmg} = \text{RawDmg} / \text{ArmorMultiplier}$（`>1` 为减伤，`<1` 为破甲）：
- **负火力反治疗**：压制兵 `[SUPR]` / 终极矿车 `[UMIN]` / 折跃节点 `[GAPOST]` 的 `[SuppressorPartWH]` 施加 `FirepowerMultiplier=-0.5`，继续开火会**给敌人回血** → `cease_fire_guard` 1 帧强制停火。
- **99 倍冻结无敌壳**：西格弗里德 `[SIEG]` 副武器施加 `ArmorMultiplier=99` → `ArmorMultiplier >= 5.0` 硬跳过并停火。
- **可叠层破甲**：氧化者 `[COYO]`（`0.75`）、同步浪人 `[SYNC]`（`0.8`，`Cumulative=yes`）→ 通过 `EstRawHP` 自动抬升全军集火权重。
- **开火自定身**：走鹃 `[ROADR]` 开火后自挂 180 帧 `SpeedMultiplier=0`，微操需自动跳过。

### 2.5 特殊专杀、免疫与原生分配器
- **专杀示例**：巨齿鲨 `[MEGA]` 对同行 `1000%`；契特卡伊 `[CHITZ]` 对恐怖机器人 `300%`；梭鱼 `[FORTRESS]` 对等离子塔 `340%`；拉恩 `[ASSN]` 对预言师 `1%` 但 `PassiveAcquire=yes`。
- **高频免疫**：火焰兵/纵火犯对火焰系 `5%~10%`；辐射系对辐射同行/英雄/多数无人载具 `0%`；军犬对暴徒/镇暴/超时空/英雄 `0%`；心控混乱对空军/英雄/矿车/史诗单位 `0%`。
- **原生分配器**：`VHPScan`（`CHRTNK`/`SENT`/`GAHYPE`/`FAAVAL`/`CASAM`/`DEVOD`）、`DistributedFire`（`LIBRA`/`LIBRC`/`EDRN`/`FAORCI`）。

---

## 三、源码级底层核验红线（7 项关键结论）

1. **禁止用大数 `GetTotalDamage(10000, ...)` 探针测 `Verses`**：`0x489180` 会截断至 `Rules->MaxDamage`（默认 1000）且负伤害短路。首选经 Ares 3.0 侵入指针直读 `VersesData`，兜底仅传正数 `min(100, MaxDamage/4)`。
2. **严禁在决策循环调用 `TechnoClass::GetROF` (`0x6FCFA0`)**：内部调用 `Random_Pick` 会污染同步 RNG 导致联机/录像 Desync；必须使用纯只读公式计算期望 ROF。
3. **放弃原版 `EstimatedHealth (+0x70)`**：子弹与扣血从不维护它，且 `Estimate_Damage` 存在误用射手 `ArmorBias` 的原版 Bug；改用 `Health (+0x6C)` + 扫描 `BulletClass::Array (0xA8ED40)`。
4. **谨慎对待原生 `MEGAMISSION` 副作用**：会清空 `AttackMove` / `NavQueue`（刹停单位）并引发 7 帧红白闪烁；单机直写靶 + 联机 Route B3 静默执行彻底规避刹停与闪烁。
5. **显式过滤铁幕/力场**：原版 `CanFire` 仅对 AI 阵营拦 `IsIronCurtained()`，人类单位不会自动拦截，求解器必须显式硬跳过。
6. **冲突校验以 `.syhks00` 为真值**：`Syringe` 优先读 DLL 的 `.syhks00` 节（`Ares.dll` 实际 1,448 条）而非 `.inj`（1,488 条）；`tools/checks/check_ares_hooks.py` 执行四方全量校验。
7. **兼容 `Syringe 0.7.3.0 mo` 指令边界**：该版本不支持 Zydis 相对跳转重定位，所有 `return 0` Hook 覆写字节必须落在完整指令边界且不含相对 `CALL/JMP/Jcc`。

---

## 四、Ares 3.0 侵入槽偏移与核心函数纯度表

### 4.1 Ares 3.0 (`0x5FC37EF6` / `0x61DAA114`) 零 RVA 侵入指针
- `TechnoClass + 0x154` → `AresTechnoExt*`：`+0x50` `DisableWeaponTimer`，`+0x78` `AttachEffects_ROFMultiplier`（`double`），`+0x9C` `DriverKilled`（`bool`）。
- `WarheadTypeClass + 0x1CC` → `AresWarheadTypeExt*`：`+0x24` `Verses` 向量（元素为 16B `{ double Verses; bool ForceFire; bool Retaliate; bool PassiveAcquire; }`）。
- `TechnoTypeClass + 0x2FC` → `AresTechnoTypeExt*`：`+0x46D` `CanPassiveAcquire_Guard`，`+0x46E` `CanPassiveAcquire_Cloak`。
- **ABI 警示**：`Ares.dll` 为 Release `/MT` 编译，`std::vector` 为 12 字节三指针 `{ first, last, end }`；插件必须用自定义 POD `AresRawVector` 读取，严禁直接强转 `std::vector`。
- **原生写回字段**：`TechnoClass +0x158 ArmorMultiplier`、`+0x160 FirepowerMultiplier`、`+0x3D2 Cloakable`、`+0x504 EMPLockRemaining`、`+0x1C8 Deactivated`；`FootClass +0x580 SpeedMultiplier`。

### 4.2 引擎核心函数调用安全性审计

| 函数 | 地址 | 决策循环可调用性 | 核验要点 |
| :--- | :---: | :---: | :--- |
| `MapClass::GetTotalDamage` | `0x489180` | **安全（纯只读）** | 仅作兜底；传正伤害、勿越界 |
| `TechnoClass::SelectWeapon` | `0x6F3330` | **安全（纯只读）** | 含 Ares `NoAmmoWeapon` 与 `Verses` |
| `TechnoClass::GetFireError` / `WithoutRange` | `0x6FC0B0` / `0x6FC090` | **安全（纯只读）** | 覆盖 `DisableWeapons`/`Ammo`/`CanCapture`；检查 `REARM` 前于射程/LOS |
| `TechnoClass::GetWeaponRange` / `CombatDamage` / `CanPassiveAcquireTargets` | `0x7012C0` / `0x6F3970` / `0x7091D0` | **安全（纯只读）** | 无副作用、不耗 RNG |
| `TechnoClass::CanAutoTargetObject` | `0x6F7CA0` | **仅限人类阵营** | AI 阵营对伪装单位会调 `Random_Pick` |
| `TechnoClass::GetROF` / `GreatestThreat` / `Estimate_Damage` | `0x6FCFA0` / `0x6F8DF0` / `0x6FDB80` | **严禁调用** | 分别污染 RNG、修改状态、含原版除数 Bug |

---

## 五、9 个四路零碰撞安全 Hook 清单

所有 Hook 均经 `tools/checks/check_ares_hooks.py` 对 `Ares.dll` (`.syhks00`)、`Ares.dll.inj`、`cncnet5.dll`、`cncnet5mo.dll` 与 `gamemd.exe` 反汇编核验，零重叠且覆写字节无相对跳转：

| 角色 | 地址 | 长度 | 原始机器码摘要 | 职责 |
| :--- | :---: | :---: | :--- | :--- |
| **Hook A** | `0x0055DE3A` | `0x6` | `mov [00A8B564h], ecx` | `Main_Loop`（紧接 `Logic.AI()` 后、`Queue_AI()` 前），驱动求解、热键与 B3 周期发包 |
| **Hook B** | `0x00533066` | `0x6` | `mov dword ptr [eax], 7EB89Ch` | 注册原生 `CommandClass` 快捷键（`SFC_ProbeDump` / `SFC_ToggleHUD` / `SFC_CycleMode`） |
| **Hook C1** | `0x006FFBE0` | `0x6` | `sub esp, 88h` | `TechnoClass::ClickedMission` 入口，零误报监听玩家鼠标与 `G` 指令 |
| **Hook C2** | `0x006FFE00` | `0x6` | `sub esp, 78h; push esi/edi/ecx` | `TechnoClass::ClickedEvent` 入口，零误报监听 `S/X/D` 指令 |
| **Hook L1** | `0x00683E7F` | `0x7` | `mov byte ptr [00A8E378h], 1` | `ScenarioClass::Start` 对局开始复位 |
| **Hook L2** | `0x00685651` | `0x6` | `mov edx, [00A8B230h]` | `ScenarioClass::ClearClasses` 清场复位（在 Ares `0x685659` 之前） |
| **Hook L3** | `0x00689669` | `0x6` | `add esp, 8; ret 4` | `ScenarioClass::Load` 读档尾部复位 |
| **Hook D** | `0x004F4583` | `0x6` | `mov ecx, [00887640h]` | `GScreenClass::DrawText` 绘制极简/详细/Auto 状态 HUD |
| **Hook E** | `0x004C6CB0` | `0x6` | `sub esp, 370h` | `EventClass::Execute` 入口（早于 Ares `0x4C6CCD` 29B），全端同步执行 Route B3 指令 |
