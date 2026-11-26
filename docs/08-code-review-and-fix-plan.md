# 08. 业务代码与架构设计全面审查报告（Step 4A 基线）

> **实机复核与落地状态提示**：本文档为外部审计初始提案；结合本机 `rulesmo.ini.orig`、`ra2-decomp` 与帧性能预算的逐项复核纠偏、已合入的零风险项及 `src/solver/` 拆解记录已独立归档至 [09-v2-audit-review-and-solver-refactor.md](09-v2-audit-review-and-solver-refactor.md)。

本文档基于当前 `Step 4A V2 Core` 全部业务源码（`src/` 下 18 个文件），结合本地逆向参考库（`ra2-decomp` 原版引擎源码、`Antares` Ares 3.0 重构源码、`YRpp` 内存布局定义）进行逐行交叉核验，汇总当前存在的所有**业务逻辑缺陷、引擎状态机冲突与架构边界隐患**，并按严重程度给出排序与修复方案。

---

## 一、为什么前期压测表现优异，但仍藏有重大隐患？

前期压测基准图 `test.map` 是一张 **`50×50` 纯平地、无悬崖、无桥梁、无平民驻军楼、零手动微操、双方纯新兵对称 `Mission::Hunt` 对撞** 的理想竞技场，且本机 `Ares.dll` 始终命中直读路径。因此：
- 凡是依赖**真实遭遇战复杂地形**（悬崖高差、不可穿透围墙、桥上桥下、大型 `4×4` 建筑边缘射程、超过 `128×128` 的大地图）的问题均未触发；
- 凡是涉及**多态容器单位**（驻军建筑、多功能步兵车、战斗要塞敞篷车、三星精英单位混编）的静态缓存污染问题均未暴露；
- 凡是涉及**人类实战微操**（`AttackMove` 攻击移动推进、右键长途奔袭点杀敌方后排核心）的状态机互搏问题均未覆盖。

一旦进入真实单人战役或常规遭遇战地图，下述问题会直接引发**隔山哑火死锁、冲阵送死、半途丢目标、驻军楼隐身**等严重故障。

---

## 二、全局问题严重度总览表

按对实战的破坏程度分为三级：
- **P0（阻断级 / 严重故障，共 5 项）**：触发后导致单位停火发呆、违背玩家核心指令送死、缓存整局永久污染或兜底机制彻底瘫痪，**必须在进入下一阶段新功能开发前优先修完**。
- **P1（重要级 / 明显战术失真，共 5 项）**：特定兵种配合或交战状态下出现反向微操（如被贴脸小兵吓停火、无视贴脸被控重坦、废掉双武器切枪），显著拉低实战下限。
- **P2（常规级 / 规模扩展与长局隐患，共 4 项）**：大地图右下半区性能退化、超多建筑关卡截断前线单位、长局哈希表老化及重复扫描开销。

| 编号 | 级别 | 所属模块 | 问题简述 | 典型实战症状 | 修复复杂度 |
| :---: | :---: | :--- | :--- | :--- | :---: |
| **P0-1** | **P0** | `FireControlSolver` | Step 4 `GetFireError` 误传 `check_range=false` + 单候选盲赌无回退 | 隔着悬崖/围墙锁定打不着的敌人**永久哑火发呆**；拆 `4×4` 大建筑边缘误判超射程；航母放飞机时 `BUSY` 无法换靶 | 中 |
| **P0-2** | **P0** | `UnitProfileCache` | 按静态 `TechnoType*` 缓存，却读取首个动态实例 `pUnit` 的武器槽 | **空碉堡/平民楼进兵后整局不被接管**、敌驻军楼被当成空电厂无视；新兵与三星精英互串武器；多功能车/战斗要塞威胁与选靶错乱 | 中 |
| **P0-3** | **P0** | `OrderDispatcher` + `Solver` | 移动切靶续命 `TargetingTimer` 饿死原生 `AttackMove` 状态机 | 玩家下令 `AttackMove` 推进时，艾布拉姆斯/磁能坦克**遇敌不停步**，一路顶着移动状态冲进敌阵中心白给 | 低 |
| **P0-4** | **P0** | `FireControlState` + `Solver` | 玩家手动点杀敌军仅保护 `60` 帧（2 秒），未绑定手动目标生命周期 | 右键点杀敌后排英雄/超武，部队走 2 秒后被篡改目标打前排小兵，触发引擎原地刹停，**吞掉玩家斩首指令** | 低 |
| **P0-5** | **P0** | `AresInterop` + `DamageMatrixCache` | `QueryVerses` 走 Fallback 分支时末尾误写 `return false` | 一旦处于非直读回退模式或个别护甲下标越界，缓存永久写入 `Valid=false`，全军 **100% 失明停摆** | 极低 |
| **P1-1** | **P1** | `FireControlSolver` | AOE 友军误伤未排除射手自身（`!DamageSelf`），且漏判 `AffectsOwner` | 1 个动员兵贴到未来坦克/女娲脸上，重炮把**自己**算进友伤打出巨额负分，**主动停火任人白打** | 低 |
| **P1-2** | **P1** | `UnitProfileCache` | 扫描弹头控制链未过滤 `AffectsEnemies=no` | 走鹃开火自定身、西格弗里德自冰封无敌壳被反判为“对敌强控/对敌 240 帧 EMP”，虚增威胁并污染控制通道 | 极低 |
| **P1-3** | **P1** | `FireControlSolver` | 双武器盲选主武器 `w0`，未校验 `w0` 的 `PassiveAcquire` 与射程盲区 | 废掉镇暴部队 `[RIOT]` 自动切副武器榴弹清驻军楼能力；主武器盲区时不切副武器；低估榴弹 10 倍伤害与友伤 | 中 |
| **P1-4** | **P1** | `FireControlSolver` | 心控人质无条件压至 `0.06×` 权重，不检查心控源是否可及/无敌 | 敌心控源在远端（心灵信标/悬崖后）或开铁幕时，只要射程边缘有 1 个小兵，全军就**无视贴脸屠杀己方的被控重坦** | 低 |
| **P1-5** | **P1** | `FireControlSolver` + `Dispatcher` | 蓄力单位锁死 Stage 0 射程/丢防空槽；敞篷车乘客负火力漏停火；慢弹假死；未完工心控混入直伤通道 | 升阶加射程单位断蓄力；车内乘客中压制后给敌人加血；高抛慢弹打移动目标提前标死漏补刀；`MIND` 专抓残血小兵 | 中 |
| **P2-1** | **P2** | `SpatialGrid` | 空间网格仅覆盖 `256×256` 格，未对齐 YR 等距地图 `512×512` 上界 | 常规大地图（`>128×128`）右下半区所有单位全部挤进第 `31` 号边缘桶，退化为长链表遍历 | 极低 |
| **P2-2** | **P2** | `FireControlSolver` | 敌/友快照硬上限 `512` 按原数组顺序截断 | 大型战役或 8 人混战中，排在数组最前面的数百栋无武装建筑占满槽位，后造出的**前线敌军主战坦克被截断隐身** | 低 |
| **P2-3** | **P2** | `FireControlState` | `1,024` 槽手动状态哈希表无过期清理机制 | 长局累计阵亡/新建超千单位后全表无空槽，每次未命中查询永久退化为跑满 32 步线性探测 | 低 |
| **P2-4** | **P2** | `probe_hooks` | 主循环每 4 帧额外重扫全图弹丸；热键切换缺少单机合规门禁 | 每 4 帧绕过缓存白跑一次全弹丸遍历；非单机模式下误按热键仍弹本地提示文字 | 极低 |

---

## 三、P0 级阻断性问题详析与修复方案

### P0-1：Step 4 漏检地形弹道遮挡（`check_range=false`）+ 单候选盲赌死锁

* **源码定位**：
  * [fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L591-L596)（Step 3 纯 2D 距离判定）
  * [fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1670-L1697)（Step 4 单目标复核与派发）
  * [fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L291-L303)（`IsFireErrorAcceptable` 状态白名单）
* **引擎底层核验依据**：
  * 对照原版引擎 [techno.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/techno.cpp#L1520-L1602)（`TechnoClass::In_Weapon_Range`）与 [techno.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/techno.cpp#L3137-L3139)（`TechnoClass::Can_Fire` 末尾）：引擎中所有的**悬崖/不可破坏围墙弹道遮挡检测（`TrajectoryHelper::FindFirstImpenetrableObstacle`）、抛物线武器高差合法性（`Is_Projectile_Trajectory_Valid`）、桥下打桥上高度阻挡及三维真实射程**，全部封装在 `In_Range` 函数内部。只有当 `Can_Fire` 的第三个参数 `check_range == true` 时才会执行！
* **故障链条拆解**：
  1. **隔山/隔墙死锁哑火**：当前 Step 4 第 1673 行调用的是 `f.Ptr->GetFireError(pBestPtr, wIdx, false)`。当坦克站在悬崖下或围墙后，悬崖上方 5 格有一辆残血敌坦（2D 水平距离在射程内，但直射弹道被悬崖挡死），Step 3 给出最高分，Step 4 因 `check_range=false` 直接放行并返回 `FireError::OK`，随后通过 `AssignTargetSilent` 强行写入 `TarCom` 并把 `TargetingTimer` 设为 12 帧。到了下一帧，引擎自身的开火逻辑 `UnitClass::Firing_AI`（[unit.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/unit.cpp#L635)）调用 `Can_Fire(TarCom, primary, true)` 发现弹道被挡返回 `FIRE_RANGE`，一炮都打不出来；等原版清掉目标后，插件每 4 帧又把悬崖上的目标塞回来，形成**永久哑火死锁**，任由悬崖下贴脸的敌人白打。
  2. **单候选盲赌无回退**：如果直接把第 1673 行改成 `true`，又会触发第二个漏洞——Step 3 只向 Step 4 传递了唯一一个最高分目标 `bestIdx`。一旦第 1 名因悬崖遮挡被 `GetFireError(..., true)` 拒绝，第 1683 行 `if (!dispatched)` 直接放弃本轮切靶，**完全不会回退尝试排第 2、第 3 名的无遮挡敌人**。
  3. **大型建筑射程少算 1~2 格**：原版 `In_Weapon_Range`（[techno.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/techno.cpp#L1580-L1582)）对建筑物目标会额外加上 `((Height + Width) << 6)` Leptons 的占地半宽补偿（例如 `4×4` 建造场/超武补偿 `512` Leptons = `2.0` 格）。而 Step 3 直接拿建筑中心点算距离还扣了 `RangeMargin = 80`，导致按原版射程停在建筑外围拆楼的部队在 Step 3 中被一律判为“超出射程（`curTargetInvalid = true`）”。
  4. **航母放子机期间无法换靶**：子机正在弹射起飞时，`UnitClass::Can_Fire`（[unit.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/unit.cpp#L3774-L3776)）返回 `FireError::BUSY`，而 `IsFireErrorAcceptable` 未包含 `BUSY`，导致航母切靶被拒。
* **修复方案**：
  1. 在 `EnemySnap` 中为建筑预存占地射程补偿 `BldgRangeBonusLeptons = ((Width + Height) << 6)`（并在计算有效射程平方时纳入，同时考虑高地射程加成或留给 Step 4 精确裁决）；
  2. 将普通单目标分支与 AOE 分支统一收敛为维护固定大小的小顶堆/有序数组 **`TopCand[3~5]`**；
  3. Step 4 按得分从高到低依次对 `TopCand[k]` 执行 `GetFireError(pCand, wIdx, true)`（开启完整射程与弹道遮挡核验），取**第一个通过核验**的目标下发并扣减 `AllocHp`；若当前目标 `curIdx` 在本帧前已被悬崖挡住（`GetFireError(pCur, curWpn, true)` 返回 `RANGE`/`ILLEGAL`/`CANT`），立即标记 `curTargetInvalid = true` 允许零迟滞换靶；
  4. 在 `IsFireErrorAcceptable` 中加入 `case FireError::BUSY: return true;`。

---

### P0-2：`UnitProfileCache` 静态类型键混入动态实例状态（多态单位整局永久污染）

* **源码定位**：
  * [unit_profile_cache.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/unit_profile_cache.cpp#L93-L294)（`BuildProfile(pUnit, pType)`）
  * [unit_profile_cache.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/unit_profile_cache.cpp#L303-L328)（按 `pType` 单键查表）
  * [order_dispatcher.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/control/order_dispatcher.cpp#L36-L40)（`OpenTopped` 强写全体乘客目标）
* **问题原理**：
  `UnitProfileCache` 的设计初衷是缓存“兵种静态属性”（以 `TechnoTypeClass*` 为唯一 Key，整局只构建一次）。但 `BuildProfile` 接收了首次触发未命中的动态单位指针 `pUnit`，并在第 122、162 行调用虚函数 `pUnit->GetWeapon(s)`。在 YR 引擎中，以下四类单位的运行时武器取决于**单个实例当时的动态状态**而非 `TechnoType`：
  1. **驻军建筑（平民楼 / 战斗碉堡，`CanBeOccupied=yes`）**：对照 [building.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/building.cpp#L6506-L6518)，建筑空置时 `GetWeapon(0)` 返回空指针，进驻步兵后返回驻军步兵的 `OccupyWeapon`。若开局空碉堡或空楼先被扫到，整类建筑被永久缓存为 `OptOutAuto = true, HasAnyWeapon = false`——之后我方塞满步兵也**完全不被智能火控接管**；敌方塞满反坦兵的大楼在 Step 1（[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1085-L1088)）也被当成“无武装空电厂（`Tier=2, LiveThreat=0`）”遭全军忽视。反之若驻兵楼先被扫到，全图同型号空楼都会被误判为有武装建筑优先集火。
  2. **三星精英单位（`EliteWeapon`）**：对照 [techno.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/techno.cpp#L8221-L8225)，`pUnit->GetWeapon(s)` 在单位三星时返回 `EliteWeapon`。若战役开局先扫到 1 台精英单位，全图后续造出的新兵（尤其是直接引用 `prof.PayloadWeapon` 的蓄力单位如乳齿象 `PROME`、塔奇亚 `TARCHIA`）全部拿精英武器算伤害与弹头；反之新兵先入库，升到三星后的蓄力单位永远拿不到精英载荷。
  3. **多功能步兵车（`Gunner=yes`，如 `FV` / `AMC` / `TENGU`）**：拥有近 20 个武器槽，随乘客实时切换 `CurrentWeaponNumber`。`BuildProfile` 只扫 `0..1` 槽，导致敌方装了重装/狙击/磁暴/英雄的多功能车永远按空车小飞弹估算威胁；若某型 `Gunner` 车空车无正伤武器，装人后仍被永久 `OptOutAuto` 屏蔽。
  4. **敞篷载具（`OpenTopped=yes`，如战斗要塞 `BFRT`、半履带车）**：乘客上车后 `InLimbo == true`，被 Step 0/2 跳过，全靠车体 `SetTargetForPassengers` 统一指派目标。但当前算法只看车体自带武器（如近程反步兵小机枪），完全不读车内乘客武器：我方装满 5 名反坦重装兵的战斗要塞在远距离（乘客够得着、车体机枪够不着）不索敌，近距离按小机枪挑动员兵并强迫 5 名重装兵把反坦导弹全砸在动员兵身上；敌方满载战斗要塞的威胁度也被低估 5~10 倍；纯敞篷无本体武器运兵车更是直接 `OptOutAuto`。
  5. **航母子机建档盲区（[unit_profile_cache.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/unit_profile_cache.cpp#L115-L145)）**：硬编码只读子机 `GetWeapon(0)` 且未乘 `SpawnsNumber`，遇到“假主武器 `Dmg=0` + 真副武器 `W[1]`”的子机时 `PayloadWeapon` 为空。
* **修复方案**：
  1. **彻底剥离动态指针**：`UnitProfileCache::GetOrBuild(TechnoTypeClass* pType, bool isElite)` 仅接收类型与是否精英（键合并 `uintptr_t(pType) | (isElite ? 1 : 0)`），内部只调 `pType->GetWeapon(s)` / `pType->GetEliteWeapon(s)`；子机建档同样遍历子机 `0..1` 槽并乘入 `pType->SpawnsNumber`。
  2. **动态容器实时解析**：在 Step 0（算敌友威胁）和 Step 2（我方选靶）遇到以下三类单位时，不依赖静态 `OptOutAuto`，改为实时读取当前有效载荷：
     - `pUnit->CanOccupyFire()` 为真的驻军建筑：直接通过 `pUnit->GetWeapon(0)` 读取驻军武器并乘以驻军人数 `GetOccupantCount()` 估算威胁与选靶；
     - `pType->Gunner` 多功能车：按实时 `CurrentWeaponNumber` 槽位实时评估威胁与选靶；
     - `pType->OpenTopped && pUnit->Passengers.NumPassengers > 0` 敞篷车：遍历 `Passengers.FirstPassenger` 链表汇总车内乘客真实威胁，我方选靶时以车内主力乘客武器（如最高单发/DPS 乘客的 `OpenTransportWeapon` 或 `Weapon[0]`，射程叠加 `Rules->OpenToppedRangeBonus`）作为选靶依据。

---

### P0-3：移动切靶重置 `TargetingTimer` 饿死原生 `AttackMove`（攻击移动变无脑冲阵送死）

* **源码定位**：
  * [order_dispatcher.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/control/order_dispatcher.cpp#L31-L34)（`AssignTargetSilent` 设 `TargetingTimer.Start(12)`）
  * [order_dispatcher.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/control/order_dispatcher.cpp#L70-L72)（`CeaseFireSilent` 设 `TargetingTimer.Start(16)`）
* **引擎底层核验依据**：
  * 对照 [techno.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/techno.cpp#L2186-L2188) 与 [foot.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/foot.cpp#L4147-L4159)：单位处于 `AttackMove` 推进途中（`MegaMission == Mission::AttackMove && !HaveAttackMoveTarget`）时，`CurrentMission` 为 `Move`。引擎**仅在 `TargetingTimer.Value() == 0` 的那一帧**才会调用 `UpdateAttackMove()`，探测周围敌人并执行 `QueueMission(MISSION_ATTACK); HaveAttackMoveTarget = true;` 让部队停下脚步列阵歼敌。
* **故障链条拆解**：
  当玩家框选艾布拉姆斯 `ABRM` 或磁能坦克 `TTNK`（`OpportunityFire=yes`）下达 `AttackMove` 推进指令时：坦克刚进入敌军前哨射程，智能火控就介入切靶并把 `TargetingTimer` 刷成 `12` 帧；前线交火目标每 4~8 帧稍有变化又继续刷成 `12` 帧，导致 `TargetingTimer` 长期无法归零，`UpdateAttackMove()` 被彻底饿死！结果玩家明明下的是稳步推进的“攻击移动”，坦克却变成**不停步强行移动，一路开着炮冲进敌军防线包围圈中心送死**。
* **修复方案**：
  在 `AssignTargetSilent` 中检查 `FootClass` 状态：若 `pFoot && pFoot->MegaMissionIsAttackMove() && !pFoot->HaveAttackMoveTarget`，**严禁拉长 `TargetingTimer`**（甚至可在移动中首次赋靶时主动协助切入停步交战，或直接跳过尚未停步锁敌的 `AttackMove` 赶路帧，等原生 `UpdateAttackMove` 切入 `HaveAttackMoveTarget = true` 停稳后的同一帧/次帧再无损接管目标分配）。

---

### P0-4：玩家手动点杀敌方核心仅保护 2 秒（60 帧），半途被篡改目标并原地刹停

* **源码定位**：
  * [fire_control_state.h](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/control/fire_control_state.h#L48)（`kManualAttackCooldownFrames = 60`）
  * [fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1202-L1215)（仅对友军/中立/地面格永久让权）
  * [probe_hooks.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/hooks/probe_hooks.cpp#L546-L564)（`Hook C1` 人工指令捕获）
* **故障链条拆解**：
  1. 玩家在团战中最关键的操作是“框选己方坦克/狙击手/英雄，右键点杀敌方后排的心灵支配者、沃尔科夫或防空车”。从前排绕路走到敌后排通常需要 3~6 秒（90~180 帧），长装填重炮打一发也需要 4~12 秒。
  2. 当前代码只给手动点射敌军设了固定的 **60 帧（2.0 秒）倒计时**。走到第 61 帧时冷却到期，智能火控看到该单位（例如带 `OpportunityFire` 的坦克）射程内有敌方前排残血小兵，立刻调用 `SetTarget(前排小兵)`。
  3. 下一帧，引擎执行 `PCP_END`（[foot.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/foot.cpp#L1765-L1768)）：检测到单位处于 `Mission::Attack` 且当前 `TarCom`（刚被插件偷换成的前排小兵）已在射程内，**当场执行 `Assign_Destination(NULL)` 原地刹停**！玩家的后排斩首指令在半路上被彻底吞掉。
  4. 附带交互瑕疵：玩家若先按 `S` 停止（挂上 45 帧 `ManualHoldUntilFrame`），0.3 秒后按 `G`（警戒）或 `AttackMove` 希望立刻恢复自动交火，`Hook C1` 的 `default` 分支没有清除 `ManualHoldUntilFrame`，导致部队继续发呆。
* **修复方案**：
  1. 在 `UnitControlEntry` 中新增 `uint32_t ManualTargetUniqueId = 0`；在 `Hook C1` 捕获到 `Mission::Attack` 且 `pTarget` 为敌方 `TechnoClass` 时，记录该目标的 `UniqueID`；
  2. 在 Solver Step 2 中：只要单位当前 `CurrentMission == Mission::Attack` 且 `pUnit->Target` 的 `UniqueID == ManualTargetUniqueId`（说明玩家点杀的目标还没死、玩家也没改命令），**全程持续让权，绝不半途换靶**；只有当该目标阵亡/无敌或玩家改下其他指令后，才恢复自动火控；
  3. 在 `Hook C1` 收到 `Move / AttackMove / Area_Guard / Guard / Hunt` 等积极指令时，主动清零旧的 `ManualHoldUntilFrame`。

---

### P0-5：`AresInterop::QueryVerses` 回退分支返回值写反，导致 Fallback 路径 100% 失效

* **源码定位**：
  * [ares_interop.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/bridge/ares_interop.cpp#L145-L155)
  * [damage_matrix_cache.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/damage_matrix_cache.cpp#L70-L82)
* **故障链条拆解**：
  `AresInterop::QueryVerses` 在直读 `ReadVersesDirect` 失败后，调用了 `ReadVersesFallback`（通过 `MapClass::GetTotalDamage` 计算伤害倍率）并填好了 `out` 结构体，但函数最后一行写成了 **`return false;`**。而调用方 `DamageMatrixCache::Query` 判断 `if (ok)` 为假时，直接丢弃 `vd`，将 `Verses = 0.0f, Valid = false` 永久写入哈希缓存。一旦换用不同编译时间戳的 `Ares.dll` 触发回退模式，或遇到任何未展开护甲槽的特殊弹头，全军所有武器在缓存中全部变成不可攻击（`Valid=false`），插件直接瘫痪。
* **修复方案**：
  在 `AresInterop::QueryVerses` 的回退分支中，校验 `pWH != nullptr && std::isfinite(v)` 后返回 `true`。

---

## 四、P1 级战术机制与算法失真详析

### P1-1：AOE 友伤未排除射手自身（`!DamageSelf`）+ 漏判 Ares `AffectsOwner`

* **源码定位**：[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L457)、[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L736-L788)、[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1600-L1605)
* **问题原理**：
  1. 原版爆炸结算 `Explosion_Damage`（[combat.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/combat.cpp#L220-L221)）明确规定：`if (object != source || source->Techno_Type_Class()->DamageSelf)`——除非单位配置了 `DamageSelf=yes`，否则**开火者自身完全免疫自己炮弹的直爆溅射**。
  2. 但 `EvaluateAoeTotalScore` 扫描友军网格 `g_allyGrid` 时，没有排除开火者自身 `a.Ptr == f.Ptr`。当 1 个 `$100` 的敌方动员兵贴到 `$2,000` 的未来坦克或女娲加农炮脸上（且进入最小射程外侧）时，算法把射手自己算作“零距离承受满额重炮友伤的高价值友军”，算出极端负分并触发 `CeaseFireSilent` 强制停火，站在原地被贴脸小兵白打。
  3. 此外，Ares 3.0 将友伤细分为 `AffectsAllies`（盟友阵营）与 `AffectsOwner`（玩家自身阵营，默认继承 `AffectsAllies`，见 [Body.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/Antares/src/Ext/WarheadType/Body.cpp#L371-L374)）。单人模式中 99% 的误伤对象都是玩家自己的同阵营单位，应优先按 `AffectsOwner` 判断自家单位误伤、按 `AffectsAllies` 判断友军 AI 误伤。
* **修复方案**：
  在 `EvaluateAoeTotalScore` 中，当 `a.Ptr == f.Ptr && !f.Type->DamageSelf` 时跳过直爆伤害累加（仅保留非免疫护甲的残留辐射 `RadSite` 评估）；在 `AresWarheadExtInfo` 中补读 `AffectsOwner` 可选布尔值区分己方与盟友。

---

### P1-2：`UnitProfileCache` 扫描弹头控制链未过滤 `AffectsEnemies=no`

* **源码定位**：[unit_profile_cache.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/unit_profile_cache.cpp#L48-L79)、[ares_interop.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/bridge/ares_interop.cpp#L197)
* **问题原理**：
  MO 3.3.6 大量使用 `AirburstWeapon` 或副武器配合 `AffectsEnemies=no, AffectsAllies=yes` 给自身/友军挂载状态（例如走鹃 `[ROADR]` 开火后给自己挂 180 帧 `SpeedMultiplier=0` 定身；西格弗里德 `[SIEG]` 给自身及友军挂 240 帧 `EMP + 99x` 护甲冻结壳）。`InspectWeaponChain` 未检查 `ext.AffectsEnemies`，把这两个纯自用弹头识别成了“对敌强减速 / 对敌 240 帧超长 EMP 控制武器”，不仅白送西格弗里德 `+140` 威胁 DPS，还会把它们错误打上 `ChannelBits::Control` 标签干扰后续控制通道开发。
* **修复方案**：
  在 `InspectWeaponChain` 读取 `ext` 后，若 `ext.Valid && !ext.AffectsEnemies`，跳过对敌 EMP / 缴械 / 负面 `AttachEffect` 标记（顺便可用 `!ext.AffectsEnemies && ext.AttachEffectSpeedMult == 0.0` 自动精确置位 `prof.IsSelfRootOnFire = true`！）。

---

### P1-3：双武器切枪模型盲选 `w0`，短路 `PassiveAcquire` 与主副射程差

* **源码定位**：[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L544-L603)
* **问题原理**：
  当单位拥有主副两个武器（`f.WeaponCount == 2`）时，`ScoreFriendVsEnemyBase` 只要看到主武器 `w0` 对地面目标的 `Verses > 0.001f` 就强制选定 `wi = 0`，既不检查 `w0` 的 `PassiveAcquire`，也不检查 `w0` 的射程是否覆盖目标：
  1. **废掉镇暴部队 `[RIOT]` 攻楼与榴弹评估**：`[RIOT]` 主武器对驻军建筑 `Verses = 5% (> 0.001)` 但 `PassiveAcquire = false`，副武器防暴榴弹对驻军建筑 `PassiveAcquire = true`。代码盲选 `wi = 0` 后在第 601 行因 `!cv.PassiveAcquire` 直接返回 `false`，导致 `[RIOT]` 永远不会自动选驻军建筑；面对 `flak_t1` 步兵时引擎实际会切 `2000%` 倍率的副武器 AOE 榴弹，代码却按主武器小枪算分，少算 10 倍伤害且漏掉榴弹友伤检测。
  2. **远近双武器射程盲区短路**：若主武器有最小射程盲区（或射程短于副武器），目标处于 `w0` 射程外但 `w1` 射程内时，代码盲选 `wi = 0` 后在第 594 行因距离不符直接返回 `false`，不尝试副武器。
* **修复方案**：
  对 `WeaponCount == 2` 的非盖特林单位，改为同时验证两个槽位的（空地层 + 射程区间 + `PassiveAcquire`），若仅有一个槽位合法则选该槽位；若两个槽位均合法，对齐原版/Ares 威胁择优逻辑（或对预筛选出的候选调用纯函数 `SelectWeapon` 校准实际开火槽位）。

---

### P1-4：心控源不可及或无敌时，人质无条件降权导致全军放弃自卫

* **源码定位**：[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L978)、[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1020-L1026)、[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1093-L1096)
* **问题原理**：
  当前只要敌方单位是我方被心控的人质（`e.IsHostage == true`），就无条件将其价值乘以 `0.06`（比动员兵还低一半）并降为 `Tier = 2`。如果敌方心控源躲在 15 格外的悬崖后、或是远端心灵信标/心灵控制增幅器、或是心控车套了**铁幕**（在 Step 0 第 978 行被跳过，`masterIdx < 0`），我方根本打不到/打不死心控源；此时只要我方射程边缘站着 1 个敌方动员兵，全军就会把炮口全部转去打远处的动员兵，**完全无视贴在脸上疯狂屠杀己方部队的满血被控重坦**。
* **修复方案**：
  人质保护降权必须以**“解救可行性”**为前提：在 Step 1 中，仅当 `masterIdx >= 0`（心控源可见且未套铁幕/无敌壳）且心控源距离至少一名我方受管作战单位不超过合理交战半径（例如 `MaxWeaponRange + 5` 格，且非超武级建筑）时，才将人质乘以 `0.06` 保护系数；若心控源不可及或处于铁幕无敌态，人质应恢复 `0.5~0.8×` 正常自卫权重，优先止损保命。

---

### P1-5：蓄力阶梯射程、敞篷车停火、慢弹账本与未完工特种单位的边界漏洞

1. **蓄力盖特林锁死 Stage 0 射程且丢失防空槽**（[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1302-L1306)）：
   * 无论当前升到第几阶段，一律取 `GetWeapon(0)` 作为射程上限。像骑士中坦 `[MTNK]` 升阶后射程从 `6.0` 增至 `6.5`，用 Stage 0 射程裁剪不仅浪费射程，还会在 `HardLocked` 校验时把 `6.1~6.5` 格内的当前目标误判为超射程而解锁断蓄力。应改为读取当前阶段 `GetWeapon(CurrentGattlingStage * 2)` 的射程，并补齐奇数槽防空副武器。
2. **敞篷车乘客负火力与无敌壳停火漏管**（[order_dispatcher.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/control/order_dispatcher.cpp#L54-L66)、[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L367)）：
   * `CeaseFireSilent` 未调用 `SetTargetForPassengers(nullptr)`；且每帧极速守卫 `RunFastCeaseFireGuard` 跳过了 `InLimbo == true` 的车内乘客，导致乘客中压制兵 `-0.5x` 负火力后仍在车内持续开火给敌人回血。应在 `RunFastCeaseFireGuard` 中对 `OpenTopped` 载具同步检查车内乘客的 `FirepowerMultiplier` 并在 `CeaseFireSilent` 中清空乘客目标。
3. **在飞弹丸账本对无制导高抛慢弹 100% 采信必中**（[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1041-L1067)）：
   * 榴弹炮/女娲等 `ROT == 0 && (Arcing || Inaccurate)` 的非制导慢弹射击移动目标时极易落空（原版 [techno.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/techno.cpp#L6693) 专门排除了 `IsInaccurate`），当前全额计入 `IncomingRawDmg` 会把移动中的残血敌人提前标为 `AlreadyLethal = true` 导致全军停止补刀。应对瞄准移动中目标的非制导抛物线弹丸乘以 `0.35~0.50` 折信系数。
4. **专属通道完工前，特种单位混入直伤通道引发反向微操**（[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1194)）：
   * 心灵支配者 `MIND` 等心控单位因带微量伤害未被 `OptOutAuto`，在 Step 4B Channel M 尚未实装前混入 `Direct` 直伤通道，被“残血优先”公式驱动去控残血小兵。在 Channel M / C 正式上线前，应对主武器为 `MindControl` 的单位暂置 `OptOutAuto = true` 保留原版索敌，避免负优化。
5. **步兵抬枪动画帧（`InfantryClass::IsFiring`）切靶吞枪**（对照 [infantry.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/references/ra2-decomp/src/infantry.cpp#L2981-L3062)）：
   * 步兵在几帧抬枪前摇（`IsFiring == true`）期间若被换到不同射程或不同主副武器的目标，到达发射帧 `firestage` 时校验不通过会直接作废本次射击。Step 2 中若步兵 `IsFiring` 且原目标仍合法未死，可暂缓本周期切靶。
6. **场上仅剩人质时，`Ammo==0` 切副武器与 `DeployFire` 探针失效**（[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1031-L1037)、[#L1308](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L1308)）：
   * `pSampleGroundEnemy` 排除了 `e.IsHostage`；当场上仅剩被心控人质且空弹 `ABRM` 当前无目标时，`pProbeTgt == nullptr`，导致空弹激光副武器无法解析而停火。允许人质作为兜底 `pSampleGroundEnemy` 即可消除该盲区。

---

## 五、P2 级大地图扩展与长局运行隐患

### P2-1：`SpatialGrid` 仅覆盖 `256×256` 格，大地图右下半区发生桶坍缩

* **源码定位**：[spatial_grid.h](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/spatial_grid.h#L11-L24)
* **引擎底层核验依据**：
  YR 引擎采用 45° 等距投影网格，[MapClass.h](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/third_party/YRpp/MapClass.h#L180) 与 [#L254](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/third_party/YRpp/MapClass.h#L254) 定义 `GetCellIndex = (Y << 9) + X`，即合法 `Cell` 坐标上限为 **`512 × 512`（`131,072` Leptons）**，一张 `160×160` 地图的等距坐标即可达到 `~320` 格（`81,920` Leptons）。而当前 `kGridDim = 32, kCoordShift = 11` 仅覆盖 `256` 格（`65,536` Leptons），大地图右下半区所有单位全部被 `ToBucketCoord` 截断挤压进边缘第 `31` 号桶中。
* **修复方案**：
  仅需将 `kCoordShift` 从 `11`（8 格/桶）改为 **`12`**（16 格/桶，`4096` Leptons），静态内存保持 **`3 KB` 零增加**，即可原生 100% 覆盖 `512×512` 全图坐标空间。

---

### P2-2：`512` 定长快照在大型战役/多阵营混战中被前排建筑占满

* **源码定位**：[fire_control_solver.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L40-L42)、[#L940](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L940)、[#L971](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/solver/fire_control_solver.cpp#L971)
* **问题原理**：
  `TechnoClass::Array` 中地图预置建筑、电厂、平民科技楼、灯柱等排在最前面，战斗中新建的坦克步兵排在数组末尾。在大型战役或 6~8 人遭遇战中，敌方/友方建筑总数常超过 400~500 栋，直接把 `kMaxEnemies = 512` 或 `kMaxAllies = 512` 塞满，导致排在数组后面的**前线主战部队被直接丢弃**（敌坦在求解器中隐形不打，友坦不在 `g_allyGrid` 中惨遭自家重炮误伤）。
* **修复方案**：
  将 `kMaxEnemies` / `kMaxAllies`（及 `SpatialGrid::kMaxItems`、`kPtrMapSize`）扩容至 `1024`（或 `1536`，仅多占几十 KB 静态内存），或在槽位过半（如 `> 384`）时跳过无武装非驻军普通建筑，优先保障作战单位与防御塔 100% 入表。

---

### P2-3：`FireControlState` 哈希表无过期清理，长局探测退化

* **源码定位**：[fire_control_state.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/control/fire_control_state.cpp#L61-L112)
* **问题原理**：
  每次自动切靶都会向 `g_entries[1024]` 插入单位 `UniqueID`，但阵亡单位永不清除。一局超过 20 分钟的大规模战斗累计产生超 `1,024` 个己方单位后，表中再无 `UniqueId == 0` 的空槽，此后每帧对未入表单位的 `Find` 查询都会从 1 次访存永久退化为跑满 32 次探测。
* **修复方案**：
  每隔 `300` 帧（10 秒）在 `Tick` 入口扫描一次 `g_entries[1024]`（仅 `20 KB`，耗时 `< 2 μs`），保留仍在手动覆盖期（含 `ManualTargetUniqueId != 0`）或最近 `300` 帧活跃的条目并原地表内紧凑重哈希，清空陈旧死条目。

---

### P2-4：主循环重复弹丸扫描与非单机热键提示漏防

* **源码定位**：[probe_hooks.cpp](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/hooks/probe_hooks.cpp#L434-L442)、[#L682-L685](file:///c:/Users/LENOVO/Documents/Google日常/项目/mo-smart-firecontrol/src/hooks/probe_hooks.cpp#L682-L685)
* **修复方案**：
  1. 删除 `Hook A` 中每 4 帧调用的 `MeasureBulletScan()`（仅在按 `F9` 抓快照时调用；HUD 直接读取 `BulletClass::Array.Count` 即可，消除每 4 帧绕过缓存调 `AresInterop::QueryVerses` 的冗余遍历）；
  2. 在 `HandleCycleMode` 与 `SfcToggleHudCommandClass::Execute` 入口加上 `if (!IsAllowedSession()) return;` 守卫。

---

## 六、建议的分阶段修复施工顺序

为保证每次改动可独立验证、不引入回归风险，建议在启动 Step 4B 新通道（Channel C/M/T 与空军）之前，分 **3 个小批次** 完成上述问题收敛：

1. **第一批（基座与数据结构速修，零算法风险）**：
   - 修复 **P0-5**（`QueryVerses` 回退返回值）；
   - 修复 **P1-2**（`InspectWeaponChain` 过滤 `AffectsEnemies=no`）；
   - 修复 **P2-1 / P2-2 / P2-3 / P2-4**（`SpatialGrid` `kCoordShift=12`、快照扩容 `1024`、状态表定期清理、移除冗余弹丸扫描）。
2. **第二批（玩家操控体验与地形遮挡闭环，核心稳定性）**：
   - 修复 **P0-1**（建筑半宽补偿 + `TopCand` 候选回退 + Step 4 `GetFireError(..., true)` 开启遮挡/3D 射程核验 + `FireError::BUSY`）；
   - 修复 **P0-3**（保护未交战 `AttackMove` 的 `TargetingTimer` 不被饿死）；
   - 修复 **P0-4**（绑定 `ManualTargetUniqueId` 持续保护玩家手动点杀目标 + 积极指令清零停止锁）。
3. **第三批（多态容器与战术细节精修，拉齐实战上限）**：
   - 修复 **P0-2**（`UnitProfileCache` 剥离动态 `pUnit`，按 `(pType, isElite)` 建档；动态支持驻军楼 `CanOccupyFire`、多功能车 `Gunner` 与敞篷车 `OpenTopped` 乘客代理）；
   - 修复 **P1-1 / P1-3 / P1-4 / P1-5**（AOE 排除 `!DamageSelf` 自身与区分 `AffectsOwner`、双武器双槽合法性校验、心控人质解救可达性门控、蓄力阶段实时射程、敞篷车乘客停火、慢弹折信与暂豁免未完工心控单位）。
