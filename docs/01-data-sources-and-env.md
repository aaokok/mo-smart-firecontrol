# 01. 数据来源、游戏环境勘测与社区 SDK 清单

本文档记录项目所依赖的所有**本地一手数据来源**、**实测统计结果**、**原版二进制逆向结论**以及**外部社区开发文档**，确保后续研发中所有内存地址、规则假设与依赖库均有据可查。

---

## 一、本地游戏环境勘测（一手来源）

所有本地数据均来自游戏根目录 `d:\心灵终结\`（只读勘测，严禁直接覆盖原始 `.mix` 档案）。

### 1.1 运行时基线信息

数据来源：`d:\心灵终结\syringe.log`、`d:\心灵终结\Resources\ClientDefinitions.ini`、`gamemd.exe` PE 头。

| 项目 | 实测值 | 说明 |
| :--- | :--- | :--- |
| 游戏版本 | Mental Omega 3.3.6 | 基于 Red Alert 2: Yuri's Revenge 1.001 |
| 主程序 | `d:\心灵终结\gamemd.exe` | 32-bit x86, `FileVersion: 1.11` |
| 主程序校验 | `dwExeSize=0x00497110`, `dwExeCRC=0x54CC0A13`, `dwTimestamp=0x3BDF544E` | 与标准 YR 1.001（含 MO 修改）匹配 |
| 注入启动器 | `d:\心灵终结\Syringe.exe` | `Syringe 0.7.3.0 mo`，启动参数 `-SPAWN -CD -SPEEDCONTROL -LOG` |
| 引擎扩展 DLL | `Ares.dll` (`20.333.289`) + `Ares.dll.inj` | **Ares 3.0（闭源）**，PE Timestamp **`0x5FC37EF6`**；`.syhks00` 实际活跃 Hook **`1,448` 条**（`.inj` 共 `1,488` 条，多出 40 条为注释/未导出条目） |
| 联机/客户端 Shim | `cncnet5.dll`, `cncnet5mo.dll` | 由 Syringe Shim 自动加载（分别含 `60` / `29` 条 `.patch`）；**原版 MO 3.3.6 未使用 Phobos 引擎** |
| 启动器文件限制 | `Resources\ClientDefinitions.ini` L39 | `ForbiddenFiles=rulesmo.ini,artmo.ini,soundmo.ini,aimo.ini` |
| 本地备份/恢复机制 | `d:\心灵终结\_MO_Mod_Backup\` | 含 `rulesmo.ini.orig`、`一键恢复原版.bat`、`一键写入Mod.bat` |

### 1.2 MO 3.3.6 规则体量实测统计

数据来源：`d:\心灵终结\_MO_Mod_Backup\rulesmo.ini.orig`（MO 3.3.6 原版完整规则）。

| 规则类别 | 数量 | 对算法与架构的影响 |
| :--- | ---: | :--- |
| 自定义护甲 `[ArmorTypes]` | **238** | 叠加原版 11 种护甲，静态组合巨大，必须采用运行时查表 + 懒加载缓存 |
| 弹头 `[Warheads]` | **734** | 同上；其中 `Versus.<Armor>=` 显式覆盖条目高达 **8,679** 条 |
| 步兵 / 载具 / 飞行器 / 建筑 | **151 / 364 / 51 / 1,156** | 共 **1,722** 种 `TechnoType`，不可为单单位硬编码逻辑 |
| AOE 溅射 `CellSpread=` | **537** | 必须在评分中支持局部溅射收益 + 友军误伤惩罚 |
| 光环/状态 `AttachEffect.*` | **820** | 不可在插件侧重算 820 条 Buff 规则，应直接读取实体最终实时属性 |
| 免疫心控 `ImmuneToPsionics=` | **208** | 心控通道必须做硬门控过滤 |
| 特种弹头标记 | `EMP.Duration`(28), `Radiation`(14), `IvanBomb`(12), `MindControl`(5), `Temporal`(3), `Parasite`(2) | 按武器能力抽象为 4 个独立评分通道，避免与纯 DPS 混算 |
| 原生火控标记 | `VHPScan=`(8), `DistributedFire=`(75), `OmniFire=`(177), `Turret=`(376) | 炮塔朝向字段可直接复用；注：经源码核验 `EstimatedHealth` **并非**真实在飞弹丸账本，算法改用 `BulletClass::Array` 实扫（见 [06-source-verification-notes.md](06-source-verification-notes.md)） |
| 特殊武器与载具特征 | `MinimumRange>0`(253), `Damage==0`(131), `Damage<0`(11), `AreaFire`(126), `Suicide`(14), `IsGattling`(20), `Gunner`(6), `OpenTopped`(10), `CanBeOccupied`(176) | 必须支持最小射程盲区、蓄力载荷武器映射、维修/自杀/全图波自动豁免及原生 `SelectWeapon` 复用 |

### 1.3 `Ares.dll` 关键战斗 Hook 勘测（与本项目直接相关的引擎入口）

数据来源：`d:\心灵终结\Ares.dll` `.syhks00`（`1,448` 条活跃 Hook）与 `Ares.dll.inj`（`1,488` 条），并经 `Antares` / `ra2-decomp` 源码复核（完整纠偏见 [06-source-verification-notes.md](06-source-verification-notes.md)）：

| 引擎地址 | Ares Hook 标识 | 对本插件架构的直接意义（已同步源码核验结论） |
| :--- | :--- | :--- |
| `0x489235` | `GetTotalDamage_Verses` | `MapClass::GetTotalDamage` 原生支持 238 自定义护甲与 734 弹头，但有 `MaxDamage` 截断与负伤害短路；因此**首选**经 Ares 3.0 侵入指针 `WarheadTypeClass + 0x1CC -> +0x24` 直读 `VersesData`，仅将小正伤害 `GetTotalDamage(min(100, MaxDamage/4), ...)` 作为兜底 |
| `0x6F7D3D` / `0x7091D6` | `TechnoClass_CanAutoTargetObject_Verses` / `CanPassiveAquire_KillDriver` | Ares `PassiveAcquire=no` 与 `1%/2%` 门禁在此执行；直读 `VersesData.PassiveAcquire` 即可无副作用获取该门禁，`CanPassiveAcquireTargets` (`0x7091D0`) 已透明包含 `DriverKilled` 检查 |
| `0x6F3410` / `0x6F36E3` | `TechnoClass_SelectWeapon_NoAmmoWeapon` / `_Verses` | 引擎 `SelectWeapon` (`0x6F3330`) 已完整涵盖 `NoAmmoWeapon`、`Gunner` 载员、老兵武器与 `Verses` 且 **100% 纯只读**，可在 Step 2 直接复用（注：`Ares.dll.inj` 中的 `0x6F3330` 实际未在 `.syhks00` 导出） |
| `0x6FD0BF` | `TechnoClass_GetROF_AttachEffect` | **严禁在求解器调用 `GetROF`**（原版内部调用同步 RNG 会导致 Desync）；已由 `Antares` 源码证实火力/护甲/速度/隐形均直接写回原生 `TechnoClass` / `FootClass` 字段，`AttachEffects_ROFMultiplier` 位于 `AresTechnoExt + 0x78` |
| `0x71AE50` | `TemporalClass_CanWarpTarget` | 时空抹除合法性判定已被 Ares 扩展接管 |

---

## 二、原版引擎火控机制逆向数据来源

数据来源：直接分析 `d:\心灵终结\ra2md.mix` 内原版 `rulesmd.ini`、`d:\心灵终结\gamemd.exe` 反汇编代码以及 `ra2-decomp` 源码，已验证以下精确地址与字段偏移：

### 2.1 `VHPScan`（原版爱国者 `[NASAM]` 实际采用的机制）
- **INI 配置**：原版 `ra2md.mix` 中仅 `[NASAM]` 配置了 `VHPScan=Strong`；MO 3.3.6 中 `[NASAM]` 移除了该项，改为 7 个单位使用 `Strong`（`CHRTNK`, `CHRTNK2`, `SENT`, `NAGRUM`, `GAHYPE`, `FAAVAL`, `CASAM`）、1 个单位使用 `Normal`（`DEVOD`）。
- **引擎偏移与逻辑**：
  - 解析函数：`0x00477590`（`0=None`, `1=Normal`, `2=Strong`），写入 `TechnoTypeClass + 0x394`。
  - 实时血量与原版预估血量：`ObjectClass + 0x6C`（`Health`），`ObjectClass + 0x70`（`EstimatedHealth`）。
  - 评估函数 `TechnoClass::Evaluate_Object`：
    - `0x006F7CF7..0x006F7D18`：若 `VHPScan == Strong(2)` 且 `target->EstimatedHealth <= 0`，直接跳转 `0x006F894F` 置威胁值 `0` 并返回 `false`（彻底跳过必死目标）。
    - `0x006F8723..0x006F8756`：若 `VHPScan == Normal(1)`，`EstimatedHealth <= 0` 则威胁值减半；若 `<= Strength/2` 则威胁值翻倍（优先补刀残血）。
- **源码核验纠偏（重要）**：经后续查证 `ra2-decomp` 源码，`BulletClass` 与 `ReceiveDamage` **从未维护 `EstimatedHealth`**——它仅在单位被动索敌瞬间调用含 Bug 的 `Estimate_Damage` 扣减一次，随后在 `TechnoClass::AI` 中按 `+0.5 HP/帧` 盲目回弹（详见 [06-source-verification-notes.md](06-source-verification-notes.md) §1 #3）。因此**本项目放弃依赖 `EstimatedHealth (+0x70)`**，改为以真实 **`Health (+0x6C)`** 为基线，并线性扫描 **`BulletClass::Array` (`0xA8ED40`)** 构建精准的真实在飞伤害账本。

### 2.2 `DistributedFire`（轮询分散火力机制）
- 标志位位于 `TechnoTypeClass + 0x6B0`；MO 3.3.6 中仅 `[LIBRA]`, `[LIBRC]`, `[EDRN]`, `[FAORCI]`, `[ORCINX]` 等启用。
- 核心成员：`CurrentTargets`（`+0x458`）、`CurrentTargetThreatValues`（`+0x440`）、`PreviousTargets`（`+0x470`）。
- 机制为开火后将当前目标压入 `PreviousTargets`（`0x006FF87E`），下次选靶时过滤已打过目标直至全员轮询一遍（`0x00709946 -> 0x00709550`），无伤害优化与多单位协同能力。

---

## 三、外部权威社区文档与 SDK 来源

| 资源 | 地址 | 用途与定位 |
| :--- | :--- | :--- |
| **YRpp** | https://github.com/Phobos-developers/YRpp | **核心 C++ 头文件库**：提供 `TechnoClass`、`ObjectClass`、`BulletClass`、`EventClass`、`MapClass`、`HouseClass`、`CaptureManagerClass` 等完整引擎内存布局与虚函数/成员函数封装（已浅克隆至 `references/YRpp/`） |
| **CnCNet/yrpp-spawner** | https://github.com/CnCNet/yrpp-spawner | **无 Phobos 的官方生态轻量 `YRpp + Syringe` 注入 DLL 实战范本**：CnCNet 官方维护（`cncnet5.dll` 开源继任者），用于对照 Win32 x86 C++20 构建参数（`Spawner.props`）、极简 Hook 入口与 Debug 脱离 Syringe 调试器方案（已浅克隆至 `references/yrpp-spawner/`） |
| **Antares** | https://github.com/Phobos-developers/Antares | **闭源 Ares 3.0p1 开源重构参考**：直接查阅 MO 3.3.6 所用 Ares 3.0 的 `AttachEffect` 写回、自定义护甲、`EMP`、`NoAmmoWeapon` 与 `PassiveAcquire` 实现（已浅克隆至 `references/Antares/`） |
| **ra2-decomp** | https://github.com/gibbo101/ra2-decomp | **`gamemd.exe` 1.001 字节匹配反编译源码**：验证原版函数纯净性、发令副作用与主循环精确时序（已浅克隆至 `references/ra2-decomp/`） |
| **SyringeEx** | https://github.com/Phobos-developers/SyringeEx | Syringe 注入器协议、`SyringeHandshake` 导出约定及开源替代注入器（已浅克隆至 `references/SyringeEx/`） |
| **Ares 3.0 官方文档** | https://ares-developers.github.io/Ares-docs/ | 查阅 MO 3.3.6 所依赖的 Ares 3.0 特性定义（自定义 `ArmorTypes`、`AttachEffect`、`EMP`、`Versus.*` 等规则语义） |
| **ModEnc 百科** | https://modenc.renegadeprojects.com/ | 尤里的复仇原生 INI 标签、伤害公式、武器/弹头/行为机制百科 |
| **Mental Omega Wiki** | https://moapyr.fandom.com/ | 用于后续编写 `smart_fire_overrides.ini` 轻量覆盖表时核对特殊英雄、史诗单位与隐藏机制 |

> **说明**：原版 MO 3.3.6 未使用 Phobos 引擎，因此 Phobos 项目及文档不作为本项目运行期参考（本地 `references/Phobos/` 已清理）。

---

## 四、运行时数据读取原则（Single Source of Truth）

1. **战斗实体状态**：唯一数据源为进程内实时 YRpp 对象数组（`TechnoClass::Array`、`BulletClass::Array`、`HouseClass::CurrentPlayer`），**不通过外部读内存或截图识别**。
2. **护甲/弹头伤害系数**：唯一数据源为游戏/Ares 运行时已加载的内存规则与伤害计算例程，**不重复手写一套 INI 解析器去猜 Ares 的内部逻辑**。
3. **少量人工策略偏置**：仅对无法从通用数值推导的特殊战术语义（约 30~50 个 MO 特色单位，如特殊自爆单位、隐藏光环车、英雄优先度）使用外部只读配置 `smart_fire_overrides.ini` 补充。
