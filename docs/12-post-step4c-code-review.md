# 12. Step 4C 后的 B3 联机、求解器与离线验证审查

| 项目 | 记录 |
| --- | --- |
| 审查日期 | 2026-12-01 |
| 审查范围 | `4a701e2..5447fed`，兼查必要的 Step 4C 集成边界 |
| 目标环境 | Mental Omega 3.3.6（YR 1.001 + Ares 3.0，32 位 x86，无 Phobos） |
| 验证状态 | 本轮完成静态审查与公式核算。本轮未运行构建、离线仿真、局域网、录像或性能测试。 |

行号对应 `5447fed`。引擎行为依据仓库内 YRpp 和既有核验记录。历史审计使用的 `references/` 和 `rulesmo.ini.orig` 需要另行取得，才能复核目标二进制和原始规则。参见 [Step 4C 核验](11-v2-tri-audit-integration.md)、[引擎核验笔记](06-source-verification-notes.md)和 [B3 协议说明](mp-b3-reference/01-b3-protocol-and-architecture.md)。

## 1. 总体架构评价

单机求解后直接改靶，联机把本地求解结果交给同步事件执行。定长缓存、空间网格和共用评分管线也让主要成本与行为更容易定位。目前联机最重要的问题是**所有接收端是否具备一致的执行语义，以及包到达时是否仍代表玩家意图**。离线共用了求解算法，但还没有复现在线输入、派发和实际伤害结算，因此竞技场结果不能直接外推到实战。

## 2. 问题详单

### Blocker

#### [B-1] 未检查接收端兼容性，Auto 开局即可发送战斗包

**代码位置**

[`probe_hooks.cpp:757`](../src/hooks/probe_hooks.cpp#L757)（Hook A）、[`mp_b3_transport.cpp:415`](../src/bridge/mp_b3_transport.cpp#L415)（`HandleRxModeStatus`）、[`mp_b3_transport.cpp:809`](../src/bridge/mp_b3_transport.cpp#L809)（`SubmitSilentRetarget`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　Auto 首个允许帧设为 `AllUnits`，无需等接收端确认。F4 的协议版本仅记录，不参与发令资格。若房间允许缺 DLL 或执行语义不兼容的玩家或观战者加入，首个有效 F2/F3 就可能只在部分端改靶或改计时器。同提交 Debug/Auto 的混装行为列入三端验收。此项按开放混装房间的发布阻断项定级。同一提交且所有接收端均加载插件时，尚无此项导致分歧的证据。缺 DLL 的已知故障见 [故障手册](mp-b3-reference/02-troubleshooting-and-desync-playbook.md#L50)。

**建议改法**

联机默认禁发战斗包，直到所有必需的接收端确认执行协议一致。兼容标识反映执行语义，不区分纯 UI 版型。若游戏内不能可靠枚举观战者或识别缺 DLL 端，先在受控 LAN 启动流程做清单校验。状态广播失败应可重试，诊断 Ping 不代替协商。

**验收**

同提交 Debug/Auto/OB 组合可开启。缺 DLL、版本不符、未确认或队列满时不得提前发 F2/F3。

### High

#### [H-1] 人工指令与 F8 关闭不能撤销在途包

**代码位置**

[`probe_hooks.cpp:468`](../src/hooks/probe_hooks.cpp#L468)（`HandleCycleMode`）、[`probe_hooks.cpp:619`](../src/hooks/probe_hooks.cpp#L619)／[`probe_hooks.cpp:694`](../src/hooks/probe_hooks.cpp#L694)（C1/C2）、[`mp_b3_transport.cpp:963`](../src/bridge/mp_b3_transport.cpp#L963)（`ClearPendingUnit`）、[`mp_b3_transport.cpp:489`](../src/bridge/mp_b3_transport.cpp#L489)（`HandleRxSilentRetarget`）、[`mp_b3_transport.cpp:612`](../src/bridge/mp_b3_transport.cpp#L612)（`ShouldApplyDeterministicCeaseFire`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　旧包入队后，C1/C2 清的是本机记录，`+MaxAhead` 只抑制本机后续发令。若人工 Attack 先执行，F2 仍可在 `Mission::Attack` 中改靶。旧 `SolverClear` 可清掉新靶。F8 关闭不撤销旧包，这条不以手动事件重排为前提。[需实机/反汇编核验] 普通局域网中人工事件能否先于已发 B3 包执行。验收时应按实际事件执行帧排序，单凭鼠标点击帧不能判定玩家最终目标被覆盖。

**建议改法**

在同步命令执行侧维护每单位的人工指令代次，战斗包携带预期代次，落地时不匹配则拒绝。停火另比对应射手的预期目标。F8 明确显示“停止新发令”和“同步取消生效”的区别。若支持取消，使用全端可见的模式代次。不要靠发送端本地状态决定公共结果。

**验收**

人工 Attack、Stop、Deploy 与旧包分别先后执行，同帧也覆盖。新人工意图落地后，旧包不得覆盖它。关闭后不再产生新包。旧包符合明确的取消或排空契约。

#### [H-2] F2 接收侧漏验射程、LOS 和部分特种条件

**代码位置**

[`mp_b3_transport.cpp:187`](../src/bridge/mp_b3_transport.cpp#L187)（`IsRxFireErrorOk`）、[`mp_b3_transport.cpp:517`](../src/bridge/mp_b3_transport.cpp#L517)（`HandleRxSilentRetarget`）、[`solver_pipeline.h:408`](../src/solver/solver_pipeline.h#L408)（`RunSolveAndDispatch`）、[`shooter_builder.cpp:462`](../src/solver/shooter_builder.cpp#L462)（`BuildFriendShootersAndSort`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　发令时目标可打，飞行期间越崖或出射程。若接收时射手处于 `REARM/BUSY`，根据 Step 4C 核验，`GetFireError` 可能在射程与 LOS 检查前返回。发送端有预算内补验，接收端直接放行。固定槽心控发送前拦满槽，接收侧却仅调用 `CanCapture`，而满槽时该查询仍可能为真。

**建议改法**

用落地帧的同步态、当前选槽复核范围、LOS、槽容量和持续时空施法保护。敞篷乘客的能力以实际射手为准。接收复核的上限应由同步事件数或固定规则决定。

**验收**

发包后越最小/最大射程、越崖、心控满槽、开始时空抹除或更换乘客，逐端比对拒绝原因和最终目标。

#### [H-3] 在途表单记录覆盖与错误核销

**代码位置**

[`mp_b3_transport.cpp:123`](../src/bridge/mp_b3_transport.cpp#L123)（`ComputeMinRetargetSwitchDelay`）、[`mp_b3_transport.cpp:148`](../src/bridge/mp_b3_transport.cpp#L148)（`FindOrInsertPending`）、[`mp_b3_transport.cpp:631`](../src/bridge/mp_b3_transport.cpp#L631)（`HandleRxSilentCeaseFire`）、[`mp_b3_transport.cpp:826`](../src/bridge/mp_b3_transport.cpp#L826)（`SubmitSilentRetarget`）、[`mp_b3_transport.cpp:895`](../src/bridge/mp_b3_transport.cpp#L895)（`SubmitSilentCeaseFire`）、[`shooter_builder.cpp:508`](../src/solver/shooter_builder.cpp#L508)（虚拟目标）。

**确认度**　`[源码已证实]`

**触发路径与根因**　逻辑删除保留 `UnitUid`，插入先找同键再复用，探测链能继续查找。F2 和 F3 共用同 UID 的记录。`切 A → 停火 → 再切 A` 可丢掉旧 F2 的去重。旧 F3 按 `Kind` 即可清除新 F3。同类停火原因变化也被抑制。32 个探测位全活时可以淘汰活条目。前瞻要求靶仍在敌方快照，发送去重对旧靶却只看存活和无敌，可能压住有效的替代靶。

`SendRate=7` 时，`MaxAhead=21/42` 分别得到 TTL `32/53`、发送侧最短换靶间隔 `28/49`、求解器冷却 `33/54` 帧。协议文档所述的 `10/16` 是旧口径。当前冷却从入队成功开始，拒收不会自动撤回它。

**建议改法**

分别追踪 F2/F3，按完整包标识核销。容量不足时拒绝入队并保留活记录。前瞻、去重和冷却共享在途有效性规则，区分发送成功、被拒收和有效落地，并同步更新协议文档。

**验收**

纯状态机测试碰撞链、探测上限、连续不同原因停火、旧确认不清新包、在途目标易主/出界、`MaxAhead` 从 42 降到 21。

#### [H-4] 联机 Guard 不是一帧停火，接收端停火谓词也不等价

**代码位置**

[`probe_hooks.cpp:741`](../src/hooks/probe_hooks.cpp#L741)（Hook A）、[`cease_fire_guard.cpp:198`](../src/solver/cease_fire_guard.cpp#L198)（`RunFastCeaseFireGuard`）、[`mp_b3_transport.cpp:544`](../src/bridge/mp_b3_transport.cpp#L544)（`ShouldApplyDeterministicCeaseFire`）、[`order_dispatcher.cpp:120`](../src/control/order_dispatcher.cpp#L120)（`ExecuteCeaseFireSilentDirect`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　Hook A 在 `Logic.AI()` 后检测，联机版本只排队。包落地前不会阻止射击，落地后延长目标计时也不是持续禁火。MIND 可能因低价值靶发出停火，但落地时已换成允许心控的高价值靶，接收端只验危险槽数仍会清靶。僵尸友军停火只复核阵营，不复核当前武器是否有害。一个乘客触发可清掉其他乘客的有效靶。

**建议改法**

发送端和接收端共享可重复计算的停火谓词，按实际射手及目标限定清理范围。若要求立即禁止反治疗射击，另行核验全端同帧的开火前保护。在此之前只承诺每帧检测和延迟缓解。

**验收**

负火力跨越和短于 `MaxAhead` 的两类脉冲。MIND 临界槽低价值换高价值。友军支援武器。敞篷车混装乘客。核对触发帧、实际停火帧和包在途期间的射击。

### Medium

#### [M-1] 接收边界对未知字段放行，传感器下标无独立校验

**代码位置**

[`mp_b3_transport.cpp:240`](../src/bridge/mp_b3_transport.cpp#L240)（`IsEnemyVisibleToHouse`）、[`mp_b3_transport.cpp:455`](../src/bridge/mp_b3_transport.cpp#L455)（F2 校验）、[`mp_b3_transport.cpp:648`](../src/bridge/mp_b3_transport.cpp#L648)（F3 原因码）、[`battlefield_snapshot.cpp:30`](../src/solver/battlefield_snapshot.cpp#L30)（`IsVisibleToPlayer`）、[`CellClass.h:427`](../third_party/YRpp/CellClass.h#L427)（YRpp 布局）。

**确认度**　`[源码已证实]`

**触发路径与根因**　F3 原因 `6–15` 落入默认放行。F2 的保留位未拒绝。接收端校验了 `HouseClass::Array`，但 `Sensors_InclHouse` 直接索引另一个 24 项数组，发送端也未检查该数组范围。正常 MO 地图是否能出现活动发送方 `ArrayIndex >= 24` 尚未确认。

**建议改法**

严格校验字段，未知值拒绝，统一检查传感器下标的实际容量。

**验收**

覆盖合法/未知原因、保留位、`-1/23/24` 和原生 Archive 不受影响。

#### [M-2] F9 丢高差 LUT，且只能复现试算而非实际派发

**代码位置**

[`decision_snapshot.h:321`](../src/solver/decision_snapshot.h#L321)（`WriteDecisionSnapshotJson`）、[`decision_snapshot.h:267`](../src/solver/decision_snapshot.h#L267)（`RecordingDryRunOps::AssignTarget`）、[`snapshot_replay.cpp:388`](../sim/snapshot_replay.cpp#L388)（`ReplayDecisionSnapshot`）、[`fire_control_solver.cpp:283`](../src/solver/fire_control_solver.cpp#L283)／[`fire_control_solver.cpp:347`](../src/solver/fire_control_solver.cpp#L347)（`Tick`／`ExportDecisionSnapshot`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　32 项高差 LUT 只序列化 8 项，回放剩余项为零。例如无额外高地奖励时，基础射程和水平距离都是 1024 lepton、高差为 8 级，在线直射在射程内，回放判超距。F9 的切靶预算为 20 条，联机上限为 16 条。试算派发总返回成功，回放中缺少限流和入队失败的结果。

**建议改法**

版本化格式、完整保存 LUT。区分试算、实际入队和落地结果。旧格式应标记高差数据不完整。

**验收**

加高差 7/8/31、联机第 17 条候选和队列满的测试。

#### [M-3] 竞技场的负火力、叠层与散布模型不支持实战外推

**代码位置**

[`rules_loader.cpp:312`](../sim/rules_loader.cpp#L312)（`CollectWeaponControlEffects`）、[`sim_real_arena.cpp:213`](../sim/sim_real_arena.cpp#L213)（`ApplyDebuffsToUnit`）、[`sim_real_arena.cpp:284`](../sim/sim_real_arena.cpp#L284)（`DetonateRealPayload`）、[`sim_real_arena.cpp:686`](../sim/sim_real_arena.cpp#L686)（在飞伤害账本）。

**确认度**　`[源码已证实]`

**触发路径与根因**　`-0.5` 火力被改成 `+0.5`，结算还截断负伤害。可叠加效果在运行时只取最小倍率，共用到期时间。飞行账本折扣 `Inaccurate`，实际却以落弹时目标的位置为中心，未抽样散布命中点。同模型做对照不能消除这些与策略相关的差异。

**建议改法**

保留火力符号，以实例和到期帧管理效果。散布使用固定种子和实际样本命中点，无法验证的机制标为模型限制。

**验收**

用反治疗、两层错峰破甲、向移动目标射击和小建筑散布四组账本比对。

#### [M-4] 在线和竞技场的目标资格及武器槽不一致

**代码位置**

[`battlefield_snapshot.cpp:189`](../src/solver/battlefield_snapshot.cpp#L189)（`BuildBattlefieldSnapshot`）、[`sim_real_arena.cpp:642`](../sim/sim_real_arena.cpp#L642)（竞技场快照）、[`rules_loader.cpp:747`](../sim/rules_loader.cpp#L747)（`ResolveUnit`）、[`sim_real_arena.cpp:159`](../sim/sim_real_arena.cpp#L159)（`PickRealWeaponIndex`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　线上移除无武装敌楼，竞技场仍可将其作为 Tier 2 候选。线上按实时盖特林阶段取槽，离线固定初段或 `Weapon5`。离线先走空中目标 AA 分支，与 Step 4C 核验的 Verses 优先顺序不同。共用评分管线不等于两端候选和武器槽相同。

**建议改法**

共用目标资格与选槽规则，动态阶段和未建模兵种须显式标记。

**验收**

用同一组输入比较候选集合、当前槽、分数和最终指令，覆盖电厂、冷却炮塔、AA 槽免疫、充能阶段、母舰/子机。

#### [M-5] 性能遥测没有覆盖整个主循环，且日志自身可能拖慢帧

**代码位置**

[`fire_control_solver.cpp:206`](../src/solver/fire_control_solver.cpp#L206)（`Tick`）、[`logger.cpp:91`](../src/bridge/logger.cpp#L91)（`Logger::Log`）、[`config.cpp:112`](../src/bridge/config.cpp#L112)（`Save*`）、[`target_scoring.cpp:80`](../src/solver/target_scoring.cpp#L80)（`EvaluateAoeTotalScore`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　QPC 测 Guard 和求解段，不包含之前的热键、同步 INI、F9，也不包含 D/E 或尖峰日志自身。日志持锁逐条 `fflush`，不能把它当成无成本操作。AOE 邻域遍历也不受 Step 4 探针预算覆盖。实际是否超过 5 ms 未测。

**建议改法**

先端到端测 Hook A/D/E，另测快照、评分、原生探针和 I/O。按数据决定有界缓冲日志、合并 INI 写入及 AOE 限额。

**验收**

压测密集交战、慢盘、事件突发、冷缓存与 F9，报告 p99/max。不以本机耗时决定同步事件去留。

#### [M-6] 损坏的 F9 索引可使离线回放越界

**代码位置**

[`snapshot_replay.cpp:531`](../sim/snapshot_replay.cpp#L531)（`ReplayDecisionSnapshot`）、[`solver_pipeline.h:236`](../src/solver/solver_pipeline.h#L236)（`RunSolveAndDispatch`）。

**确认度**　`[源码已证实]`

**触发路径与根因**　回放把快照中的 `cur_e` 收窄并交给求解器。锁定当前目标的分支只验证非负，未验证索引小于本次快照的敌人数。损坏的快照因此可能导致离线工具读到无效条目或越过固定数组。

**建议改法**

在收窄前验证数值，读取完毕后统一验证交叉索引及其允许哨兵。`cur_e` 仅允许 `-1` 或合法敌人索引。

**验收**

在解码器单测中覆盖哨兵、上下界、超宽数和截断 JSON，断言非法值在调用求解器前被拒绝，并报出字段名。

### Low

#### [L-1] 热键按键边沿跨局残留

**代码位置**

[`probe_hooks.cpp:91`](../src/hooks/probe_hooks.cpp#L91)（`ResetMatchState`）、[`probe_hooks.cpp:785`](../src/hooks/probe_hooks.cpp#L785)（Hook A）。

**确认度**　`[源码已证实]`

**触发路径与根因**　若上局最后一次采样 F8 为按下，结算时松开，新局首次采样前重新按下，旧 `PrevF8Down` 会吞掉第一次切换。F7/F9 同理。

**建议改法**

在新局或恢复焦点时重建键态基线，明确跨局按住是否触发。

**验收**

测试 LAN→单机、读档、跨场景一直按住或重新按下。

## 3. 证据边界与实机待核验

以下路径可逐项复核上述边界。事件入队与分流分别见 [`mp_b3_transport.cpp:281`](../src/bridge/mp_b3_transport.cpp#L281)（`EnqueueArchiveSentinel`）和 [`mp_b3_transport.cpp:766`](../src/bridge/mp_b3_transport.cpp#L766)（`OnEventExecute`）。Hook E 的返回点见 [`probe_hooks.cpp:735`](../src/hooks/probe_hooks.cpp#L735)（`SFC_HookE_EventClass_Execute`），原生双目标载荷见 [`EventClass.h:351`](../third_party/YRpp/EventClass.h#L351)。生命周期入口见 [`probe_hooks.cpp:559`](../src/hooks/probe_hooks.cpp#L559) 起的 L1/L2/L3。

| 领域 | 已从源码确认 | 尚待核验 |
| --- | --- | --- |
| Hook A | 正常联机派发走 `OutList`，不会从派发器直写单位。未找到调用已知耗 RNG 的 `GetROF`/`GreatestThreat` 的路径。该路径会写网络队列和本机 UI 状态。| `[需实机/反汇编核验]` 实际引擎虚调用、F9、提示与 HUD 在目标版本上是否改变 RNG 或同步态。|
| Hook E 与双版本 | `CurrentPlayer` 参与本地核销、统计、提示，不决定战斗写入。接收战斗路径不读本地选择、INI 或 HUD，隐形按发送方阵营查传感器。| `[需实机/反汇编核验]` 玩家/OB 帧一致性与实际 Ares 虚调用。验收以公共战斗结果为准。|
| Archive 与录像 | YRpp 的 `EventClass` 声明了 `Archive` 双目标布局。仓库文档记录普通哨兵在原版分支空转的依据。Hook E 不论接受或拒绝均返回 `0`。| `[需实机/反汇编核验]` Ares 后续路径、录像包保留与回放次序。若调整 Hook 返回路径，先核对原版执行器的事件记账。|
| 单位与生命周期 | 死亡、`InLimbo`、当前归属不匹配及母舰/子机有门禁。AttackMove 赶路时不延长车体索敌计时。L1/L2/L3 清控制表、B3 表、LOS、类型与伤害缓存。| `[需实机/反汇编核验]` 投降/掉线后的在途包。同一进程连续对局及读档回退。`DllMain` 摘要和关日志在退出时是否产生阻塞。|

## 4. 回归用例清单

已有测试入口为 [`sim_unit_tests.cpp:409`](../sim/sim_unit_tests.cpp#L409)（`RunOfflineUnitTests`）与 [`sim_unit_tests.cpp:962`](../sim/sim_unit_tests.cpp#L962)（`RunRealRulesUnitTests`）。其中已有冷却炮塔和非精确散布用例，以下增量重点是跨端输入、派发结果和时序。

### 离线单元测试与快照回放

- [ ] **在途表与核销（H-3）**。构造同一探测链上的多个 UID，逻辑删除首项后仍可查询后项。依次发 F2(A)、F3、F2(A)，再交付旧确认，断言新版记录仍有效。覆盖 32 槽探测窗口饱和、42→21 帧变化、旧目标易主及同单位连续两种停火原因。
- [ ] **协议与下标边界（M-1）**。用表驱动测试覆盖合法字段、未知原因、非零保留位及阵营下标边界。断言非法输入在读取传感器或写入控制态前被拒绝，原生 Archive 由原有路径处理。
- [ ] **F9 往返与输入边界（M-2、M-6）**。覆盖高差 7、8、31，逐项比较源快照与回放的 LUT、判距和首条决策。联机候选第 17 至 20 条以及队列满场景，应能区分试算结果与真实派发结果。损坏、截断或超宽的索引应给出字段级错误。
- [ ] **在线与离线输入等价（M-3、M-4）**。用同一组射手和目标逐帧比较候选资格、当前武器槽、预估伤害、实际账本和最终指令。覆盖无武装建筑、冷却炮塔、盖特林后段、AA 槽免疫、母舰与子机、负火力、错峰叠层、非精确散布。

### 局域网、录像与性能验证

- [ ] **混装门禁与观察者（B-1、M-1）**。分别部署同提交 Debug + Auto + OB、缺 DLL、协议不一致和状态广播入队失败。记录每端第一个 F2/F3 的发令与处理帧。满足兼容条件后才能发令，公共目标、计时器及校验结果应逐帧一致。另录制普通 Archive 与合法哨兵并对照录像回放。
- [ ] **人工意图与过期指令（H-1、H-2、H-4）**。用 21/42 帧两种延迟，排列 F2/F3 与人工 Attack、Stop、Deploy 执行顺序，包含同帧两种顺序及 F8 关闭。发包后改变射程、LOS、单位归属或乘客，填满固定心控槽，并让短时负火力在落地前结束。核对各端应用/拒绝原因、最终目标和在途期间的射击。
- [ ] **生命周期与尾延迟（M-5、L-1）**。同进程运行 LAN→单机→LAN 和读档回退，跨局分别释放并重按或持续按住热键。记录各局初始状态。密集交战中分别触发冷缓存、事件突发、F9 和慢盘，采集 Hook A/D/E 的 p99、最大耗时与耗时 ≥5 ms 的帧数。

## 5. 修复优先级路线图

| 顺序 | 工作项 | 合入前验收 |
| --- | --- | --- |
| 1. 联机止血 | B-1、M-1、H-1。默认禁发、兼容门禁、严格解码、同步人工代次。明确录像支持范围。| Debug+Auto+OB 三端，同档/错档/缺 DLL。普通 Archive 和合法哨兵。同帧人工指令顺序。记录 `Event.Frame`、结果、目标 UID、RNG/同步校验。|
| 2. 实战正确性 | H-2、H-3、H-4。对齐收发期条件，分离在途记录，限制停火作用范围。| 21/42 帧与延迟下降。队列饱和。目标死亡/易主。越崖、心控槽、敞篷车、母舰/子机、AttackMove。三个端应同帧得到同一应用/拒绝结果。|
| 3. 工具可信度 | M-2、M-6 先防坏输入和回放失真，再处理 M-3、M-4。| 全 LUT 往返、损坏快照拒绝、试算与实发区分。用已确认的规则机制做逐帧对照，再解读 A/B 胜率。|
| 4. 尾延迟与复位 | M-5、L-1。补全退出和多局验证。| 密集 AOE、冷缓存、慢盘、F9 与事件突发的每 Hook p99/max。LAN→单机→LAN 及读档路径无错误继承。|

`sfc_sim` 的构建目标目前未包含 B3 传输层。见 [`CMakeLists.txt:128`](../CMakeLists.txt#L128)。建议先抽出不依赖 YRpp 的编解码与在途状态测试单元，将表碰撞、旧确认、TTL 和代次测试放进离线测试。帧调度、底层 Hook、Ares 和录像仍需用受控局域网验证。

## 6. 项目评价

这是一个有明确引擎约束、可拆分求解算法和基础验证工具的单机原型，也已具备受控局域网实验的基础。联机交付需要验证发令资格、落地有效期和所有接收端的执行帧。在这些条件和录像路径得到验证前，不建议宣称“100% 同步”或把离线胜率视作实战收益。
