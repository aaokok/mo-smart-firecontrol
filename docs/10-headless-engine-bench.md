# 10. MO 3.3.6 原引擎无头实测交接

基线 `9914f62` · 2026-12-18 · **阶段一待验收，尚无有效对局数据**

目标是在独立的离线游戏副本中运行 `gamemd.exe`，固定地图和种子，观察真实引擎里的刷兵、交火和退出过程。先验证快进能否保留对局行为，再用同一套场景评估 SmartFireControl（SFC）。[离线模拟器](07-solver-v2-implementation-and-milestones.md) 继续承担快速回归，原引擎用于复核寻路、转向、命中与战损等容易产生仿真偏差的环节。

**接手顺序**　先核查渲染 Hook 的指令边界和返回路径，再跑无 SFC 的单机对照。只有双方都出现、帧持续推进且进程正常退出，才进入 SFC 共存验证。当前没有可报告的快进倍率、胜率或火控收益。

## 1. 交付范围与证据

实验分支 `exp/headless-engine-bench` 包含下列原型源码和构建配置。基线已提供 [Hook 检查工具](../tools/check_ares_hooks.py)、[首测地图](../tools/Game%20Map/test.map) 和 [机动测试地图](../tools/Game%20Map/test2_mp.map)。游戏本体、编译产物、参考 DLL 和运行日志均未随原型提交。

| 原型文件 | 职责 | 当前限制 |
| --- | --- | --- |
| [CMakeLists.txt](../CMakeLists.txt) | 可选开关 `SFC_BUILD_BENCH`，默认关闭 | 需显式启用，原脚本默认不构建测试 DLL |
| [bench_harness.cpp](../src/bench/bench_harness.cpp) | 控制渲染与帧同步，采样、心跳、写摘要并请求退出 | 保留临时 `[TICK]` 诊断，尚未证实首帧 |
| [dsound_stub.cpp](../src/bench/dsound_stub.cpp)、[dsound_stub.def](../src/bench/dsound_stub.def) | 在沙盒内提供静音用的 `dsound.dll` | 仅用于该版本的独立副本 |
| [run_bench_sandbox.py](../tools/run_bench_sandbox.py) | 部署测试 DLL、生成配置、启动进程、监测超时并清理 | 同一沙盒只跑一局，重复 ID 会清除旧结果 |

### 历次尝试

| 运行 ID | 可据此判断的进度 |
| --- | --- |
| `proto_test_map_01` | 前序记录显示带有 `[Other1]` 时等待远端握手。当前配置已移除远端玩家节。 |
| `proto_test_map_02`、`proto_diag_03`、`proto_diag_sfc_04` | 前序记录显示加载后停滞。留存目录仅有配置和日志，无法据此确认进入主循环或 SFC 正常工作。 |
| `proto_sp_ff_01` | 已生成配置，日志有 `PROCESS_ATTACH`，未见 `[TICK]` 或 `[START]`。没有心跳、轨迹、摘要或完成标记。此次尝试中断，原因未定。保留现场，复测换新 ID。 |

当前运行器生成的 `spawn.ini` 含 `IsSinglePlayer=yes`、`AIPlayers=yes`、`PlayerCount=2`、`Host=True`、`GameSpeed=0`，无 `[OtherN]`。**单机配置变更能否解除停滞仍待实测。** [YRpp 枚举](../third_party/YRpp/GeneralDefinitions.h#L872-L878) 定义 `0=Campaign`、`3=LAN`、`4=Internet`、`5=Skirmish`。原型只采集模式 0 和 5。旧记录将 5 解释为 LAN，与仓库定义冲突。复测应同时记录实际模式、参与方和等待位置，不能仅凭模式值归因。

## 2. 运行前的技术审查

核对对象为 YR 1.001、MO 3.3.6、Ares 3.0、Syringe 0.7.3.0 mo 及现有的 x86 原型 DLL。下述检查只读取文件，未启动游戏。

| 检查 | 结论与适用范围 |
| --- | --- |
| 地图 | 仓库与沙盒的 `test.map` SHA-256 相同，均为 `AD4A07F37815EAAD7A0282BA0BDF98039802B10C0DDB90615F19DA8028A2FC1B`。 |
| 引擎 | 沙盒 `gamemd.exe` 文件大小 `0x497110`，PE 时间戳 `0x3BDF544E`。更换版本需重新核查。 |
| 静态冲突 | 检查脚本对 4 个 Hook 均报通过。3,032 条比对记录来自 Ares、Ares 的 INJ 超集和两个 CnCNet DLL，含重复范围。 |
| SFC 共存 | 另行比较原型 DLL 的 4 个 Hook 与本地 `SmartFireControl_ref.dll` 的 9 个 Hook，未发现区间重叠。上述脚本不会自动纳入 SFC。换用其他构建需重新比对并实跑。 |

### 首轮复测前必须处理的风险

1. **H2 覆盖长度落在指令中间。** `GScreenClass::DoBlit` 入口读取到 `83 EC 08 | A1 1C 73 88 00`，前两条指令分别长 3 和 5 字节。原型声明覆盖 6 字节，第二条指令被截断。先按[指令边界检查方法](06-source-verification-notes.md)复核并修正，再测试渲染开关两条路径。脚本通过无法排除此问题。
2. **H1/H2 的跳转目标需要确认。** 无头分支返回各自的 Hook 入口地址。核实该版 Syringe 如何处理返回值，排除重复进入同一 Hook 的风险。当前没有证据说明这就是停滞原因。
3. **H3 的提速效果需要对照。** H3 旨在跳过帧等待，H4 负责帧采样和退出。运行器会同步切换 `FastForward` 与 `ForceMaxSpeed`，故开关对比只能衡量组合效果。若要单独归因于 H3，需先拆分开关。

## 3. 最小复测流程

分支中的原型已通过 MSVC x86 编译和运行器 `--help` 检查。**启动游戏前，先处理第 2 节中的渲染 Hook 风险。** 只在自备的离线独立副本中运行，原游戏安装目录保持只读，禁止接入公共联机环境。运行器会覆盖沙盒内的配置、地图副本、DLL 和日志，内置路径检查仅识别一个预设安装路径，不能证明任意目录已隔离。

### 准备与构建

使用 Windows、MSVC x86 开发环境、CMake 3.24+、Ninja 和 Python 3.10+。在仓库根目录用 PowerShell 执行。先将环境变量 `MO_BENCH_SANDBOX` 设为已核实的独立游戏副本绝对路径，使用短 ASCII 路径。确认该副本包含启动器、游戏程序、配套 DLL 及与仓库一致的 `Maps\Custom\test.map`。

```powershell
$sb = $env:MO_BENCH_SANDBOX
if (-not $sb) { throw '请先指定独立沙盒目录' }
$build = 'build/x86-release-bench'
cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSFC_BUILD_BENCH=ON
if ($LASTEXITCODE) { throw '配置失败' }
cmake --build $build --target SfcBenchHarness dsound_stub
if ($LASTEXITCODE) { throw '构建失败' }
python tools/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SfcBenchHarness.dll"
```

检查输出中的缺失文件警告、导出表、占用范围和指令边界。确认通过后，按下表逐行执行。每次运行使用新的短 ID，仅含英文字母、数字、下划线或连字符。先保存本局控制台输出和沙盒根目录日志，再开始下一局。

```powershell
$common = @('--sandbox', $sb, '--map', 'Maps\Custom\test.map',
            '--seed', '1039655866', '--max-frames', '1500',
            '--sample-interval', '30', '--strict-frames', '--timeout', '90')
```

| 顺序 | PowerShell 命令 | 本局要回答的问题 |
| --- | --- | --- |
| A | `python tools/run_bench_sandbox.py @common --run-id sp_base_01 --no-fast-forward` | 保持无头和静音，能否进入单机、生成双边样本并退出？ |
| B | `python tools/run_bench_sandbox.py @common --run-id sp_ff_02` | 同地图同种子开启快进后，对局轨迹是否可比，耗时是否下降？ |
| C | `python tools/run_bench_sandbox.py @common --run-id sp_sfc_01 --with-sfc --sfc-dll $sfcDll` | 预先将 `$sfcDll` 设为待测 x86 DLL 的实际路径。能否确认 SFC 已加载、参与决策且稳定退出？ |

这里建议使用 90 秒总超时，为关闭快进的对照留出时间。原型默认每 50 帧写心跳，首个心跳限时 20 秒，后续停滞限时 10 秒，完成后等待正常退出 2.5 秒。超时可打印窗口信息并关闭 Job Object。**每局仍需核对本次产生的进程是否全部退出。**

## 4. 验收与故障定位

每局输出位于沙盒的 `bench_out/<run-id>/`。先判定对局是否有效，再比较性能。运行器返回 0 只表示摘要存在且没有记录外部强制结束，不能独立作为通过条件。

| 验收项 | 应查看的证据 | 不通过时优先检查 |
| --- | --- | --- |
| 首帧与推进 | `bench_harness.log` 有 `[START]`，`bench_trace.jsonl` 的 `frame` 递增，摘要 `sim_frames > 0` | 只有加载日志时查 `syringe.log`、窗口、H1/H2 控制流。有 `[TICK]` 无首帧时查模式和帧号。 |
| 双方交战 | 同一采样帧可见 `f_units > 0` 且 `e_units > 0`，随后检查双方 HP 与数量变化 | 若始终单边，核对地图 `<Player @ A>`、`<Player @ B>` 的创建、触发器、当前玩家和盟友分类。 |
| 正常结束 | 控制台 `[FINISHED]` 行中 `forced_reason=None`，核对启动器退出码、`bench_done.flag`、可解析的 `bench_summary.json` 和进程清理结果 | 将 `job_cleanup_after_done` 或其他强制退出单列为异常，即使已有摘要也不计入性能对照。 |
| 可比性 | A/B 对齐种子、地图、起止帧和 `exit_reason`，逐帧对齐采样点的兵力、HP 和 `crc` | 记录首个分歧帧并复跑。先确认同配置可重复，不能只比较末帧 CRC。 |
| SFC 生效 | C 组核对 `SmartFireControl.log` 中的初始化、模式和实际决策证据 | 仅有 DLL 加载记录时标为“已加载，效果未证实”。 |

**指标解释**

- `exit_reason` 来自 DLL 摘要，`forced_reason` 来自运行器控制台。到达帧上限为 `frame_cap`。`--strict-frames` 关闭无接触和僵局早退，仍可能因一方清空而提前结束。移除此参数后，可另测默认的 900 帧无接触和 1,200 帧僵局保护。
- `damage_events` 统计相邻采样间双方总 HP 下降超过 1 或任一方数量下降的次数。增援可能抵消伤害，单位离场也可能造成误判。它只能提示交火，精确命中、击杀与伤害归因需要事件记录。
- `sim_fps` 使用首帧后的模拟时长。建议 A/B 各完成至少 3 次有效配对，记录每对 `B.sim_fps / A.sim_fps` 的中位数，同时保留控制台总耗时。未达到同等模拟进度的结果单列。
- 每局至少保留提交号、DLL 和地图哈希、种子、开关、运行 ID、模拟帧数、耗时、退出原因、首处分歧及异常日志。对外分享前移除绝对路径和本机标识。

## 5. 阶段二规划（尚未实现）

阶段一通过后，优先补齐“允许开火 → 实际开火 → 弹体落点 → 受伤 → 离场”的事件链。区分击杀、回收和进入载具，避免把所有离场都计作击杀。随后使用 `test2_mp.map` 或定制场景验证移动射击、炮塔转向、射线遮挡和换弹时序。

| 数据层 | 拟保留内容 | 用途 |
| --- | --- | --- |
| 全局汇总 | 每局一条 `runs.sqlite` 记录 | 按版本、场景、种子检索配对结果 |
| 战斗事件 | 每局紧凑二进制事件流 | 定位首次行为分歧，复核伤害和火控决策 |
| 诊断快照 | 异常局及约 5% 的抽样局保留 F9 快照 | 重现疑难场景，限制日志体积 |

后续产出为配对差异报告、`real_engine_calibration.json` 和小规模回归样本。校准时保留独立场景验证效果。主线求解器修补及[既有审查待办](08-active-review-backlog.md)不纳入本实验验收。
