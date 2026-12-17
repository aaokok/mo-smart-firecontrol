# 10. MO 3.3.6 原引擎无头实测交接

实验分支 `exp/headless-engine-bench` · 2026-12-18 · **双人位遭遇战、固定种子复跑和 SFC 共存已实测通过**

目标是在独立的离线游戏副本中运行 `gamemd.exe`，固定地图和种子，观察真实引擎里的刷兵、交火和退出过程。先验证快进能否保留对局行为，再用同一套场景评估 SmartFireControl（SFC）。[离线模拟器](07-solver-v2-implementation-and-milestones.md) 继续承担快速回归，原引擎用于复核寻路、转向、命中与战损等容易产生仿真偏差的环节。

[多种子实测报告](11-headless-paired-results.md)汇总了关闭火控、历史 Auto 版本和 V2.1 五项单独回退的 96 局配对结果，并附复跑命令和逐局数据。

## 1. 已验证的结果

在 Windows 独立沙盒中，使用 [test.map](../tools/Game%20Map/test.map)、种子 `1039655866`、`GameSpeed=0`、每 30 帧采样。三局均从第 1 帧推进到第 1501 帧，得到 51 个采样点，按 `frame_cap` 结束。游戏和启动器退出码均为 0，未触发外部强制清理。

| 运行 ID | 快进 | SFC | 模拟帧/秒 | 启动至退出（秒） | 末帧我方 / 敌方对象数 | 末帧我方 / 敌方 HP |
| --- | --- | --- | ---: | ---: | ---: | ---: |
| `verify_base_02` | 关 | 关 | 202.33 | 12.713 | 241 / 145 | 66690 / 33816 |
| `verify_ff_02` | 开 | 关 | 210.24 | 12.713 | 241 / 145 | 66690 / 33816 |
| `verify_sfc_02` | 开 | Auto | 215.63 | 12.667 | 250 / 83 | 67948 / 22415 |

- **脚本触发**　地图要求 `MinPlayer=MaxPlayer=2`。首帧引擎记录 A 位本地玩家、B 位 AI，双方各有 1 个对象。按触发器 `01000020`、`01000066` 的编队清单，每方应增援 318 + 16 个单位。第 61 帧仍为 1 / 1，第 91 帧已达 335 / 335，随后数量和 HP 均出现下降。统计包括建筑，不能直接作为存活作战单位数。
- **复现性**　两局无 SFC 的完整 JSONL 文件逐字节一致，SHA-256 为 `6e4813b9ad4e94e437e0dd080152128d205e476ea626716c945ef5d718f5977e`。较早的 `fixed_base_01` 和 `fixed_ff_01` 也得到同一摘要。仅验证了采样字段。本机遭遇战的引擎 CRC 始终为 0，不能据此证明所有内部状态一致。
- **快进**　默认最高速下未观察到稳定的整局耗时收益。另设 `--game-speed 2 --max-frames 301`，`paced_base_02` 与 `paced_ff_02` 的采样文件也完全一致，模拟速度分别为 31.13 和 242.00 帧/秒，含启动的总耗时分别为 14.75 和 6.71 秒。约 7.8 倍仅适用于这对限速短测的模拟阶段。
- **SFC 生效**　末帧调用已有 `SFC_ProbeDump` 命令。运行日志 `[SOLVER]` 显示全军模式 2，累计 2,474 次自动切靶、24 次停火，最后一轮管理 222 个对象。另存的 F9 JSON 是末帧只读试算，不能把其中的单帧结果当作整局实发命令。单地图、单种子、固定时长的差异不足以推断胜率或稳定收益。

## 2. 从原型到可运行版本

旧记录 `proto_test_map_01/02`、`proto_diag_03`、`proto_diag_sfc_04`、`proto_sp_ff_01` 只保留加载阶段证据，无法锁定当时停滞的唯一原因。以下修正已一起复测。

| 组件 | 行为与边界 |
| --- | --- |
| [运行器](../tools/run_bench_sandbox.py) | `IsSinglePlayer=no`、`PlayerCount=2`、`AIPlayers=1`，给 Multi1 / Multi2 指定出生点 0 / 1，给 AI 指定阵营、颜色、难度。无远端 `[OtherN]`。实测 [GameMode](../third_party/YRpp/GeneralDefinitions.h#L872-L878) 为 5（Skirmish）。 |
| [渲染与时序](../src/bench/bench_harness.cpp) | H1 / H2 在首帧后分别跳至本函数的 `ret 0xC` 和 `ret`，避免回跳入口。H2 覆盖两条完整指令（3 + 5 字节）。H3 只跳过等待，快进开关不再同时改写游戏速度。H4 只采集遭遇战。 |
| 随机种子 | 早期两次仅写入 spawn.ini，游戏日志却显示不同种子，采样在第 91 帧分歧。H5 在本地随机数生成器初始化前设定种子。复测两次初始化都记录 `Seed is 3df7e3ba`，摘要读取实际 `Game::Seed`。 |
| 无头与静音 | 默认在独立 Windows 桌面启动，不切换用户桌面。引擎仍需 Windows 图形会话、窗口与 DirectDraw 初始化。首帧后抑制渲染和拷屏。[静音 DLL](../src/bench/dsound_stub.cpp) 和 [导出定义](../src/bench/dsound_stub.def) 仅放入离线副本。 |
| SFC | 使用 `[SmartFireControl]` 配置节，禁用实验 LAN，在末帧计时结束后取快照。原型的 `[General]` 节无法被当前配置读取器识别。 |

本次环境为 YR 1.001、MO 3.3.6、Ares 3.0、Syringe 0.7.3.0 mo，`gamemd.exe` 大小 `0x497110`，PE 时间戳 `0x3BDF544E`。地图 SHA-256 为 `ad4a07f37815eaad7a0282ba0bdf98039802b10c0ddb90615f19da8028a2fc1b`。Bench 的 5 个 Hook 与 SFC Auto 的 9 个 Hook 分别通过 [静态检查](../tools/check_ares_hooks.py)（3,032 条占用记录），另行交叉比对无重叠。变更引擎版本时须重新核对[指令边界和返回路径](06-source-verification-notes.md)。

## 3. 复测步骤

只使用自备的独立离线副本，每个沙盒同时只跑一局。运行器会替换沙盒根目录配置、地图副本、DLL 及日志。不要指向原安装目录或公共联机环境。[构建开关](../CMakeLists.txt) 默认关闭，仓库不包含游戏、DLL 或实测日志。

### 准备与构建

使用 Windows、MSVC x86 开发环境、CMake 3.24+、Ninja 和 Python 3.10+。在仓库根目录用 PowerShell 执行。先将环境变量 `MO_BENCH_SANDBOX` 设为已核实的独立游戏副本绝对路径，使用短 ASCII 路径。确认该副本包含启动器、游戏程序、配套 DLL 及与仓库一致的 `Maps\Custom\test.map`。

```powershell
$sb = $env:MO_BENCH_SANDBOX
if (-not $sb) { throw '请先指定独立沙盒目录' }
$build = 'build/x86-release-bench'
cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSFC_BUILD_BENCH=ON
if ($LASTEXITCODE) { throw '配置失败' }
cmake --build $build --target SfcBenchHarness dsound_stub SmartFireControl_Auto
if ($LASTEXITCODE) { throw '构建失败' }
python tools/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SfcBenchHarness.dll"
if ($LASTEXITCODE) { throw 'Bench Hook 检查失败' }
python tools/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SmartFireControl_Auto.dll"
if ($LASTEXITCODE) { throw 'SFC Hook 检查失败' }
```

### 按顺序运行

```powershell
$common = @('--sandbox', $sb, '--map', 'Maps\Custom\test.map',
            '--seed', '1039655866', '--max-frames', '1500',
            '--sample-interval', '30', '--strict-frames', '--timeout', '90')
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
python tools/run_bench_sandbox.py @common --run-id "${tag}_base" --no-fast-forward
if ($LASTEXITCODE) { throw '对照局失败' }
python tools/run_bench_sandbox.py @common --run-id "${tag}_ff"
if ($LASTEXITCODE) { throw '快进局失败' }
$a = Get-FileHash "$sb\bench_out\${tag}_base\bench_trace.jsonl"
$b = Get-FileHash "$sb\bench_out\${tag}_ff\bench_trace.jsonl"
if ($a.Hash -ne $b.Hash) { throw '轨迹分歧，请逐行对照采样' }
python tools/run_bench_sandbox.py @common --run-id "${tag}_sfc" --with-sfc
if ($LASTEXITCODE) { throw 'SFC 局失败' }
```

可用 `--sfc-dll` 指定其他兼容构建。默认使用本次构建目录的 `SmartFireControl_Auto.dll`。若要定位渲染问题，`--no-headless` 会在当前桌面显示游戏。切换到[机动测试地图](../tools/Game%20Map/test2_mp.map)时需单独核查触发条件。

## 4. 结果和排错

每局使用新的 `bench_out/<run-id>/`。省略 ID 自动按时间生成，重复 ID 会被拒绝。首个心跳限时 20 秒，后续停滞限时 10 秒，完成后等待退出 2.5 秒。超时由 Job Object 清理该局进程树。

| 文件 | 看什么 |
| --- | --- |
| `runner_result.json`、`spawn.ini`、`bench_config.ini` | 记录请求种子、地图与 DLL 哈希、总耗时和启动器退出码。检查 `forced_reason` 与 `validation_error` 都为 null。 |
| `bench_harness.log`、`debug.log`、`syringe.log` | 依次核对种子、两条 `[HOUSE]`、首帧、Hook 计数、游戏退出码。独立桌面运行时 Syringe 记录了 `0xE06D7363` 异常通知，来源未定位。上述各局均继续推进并正常退出。 |
| `bench_heartbeat.txt`、`bench_done.flag`、`bench_summary.json` | 末次心跳核对 PID 和绝对帧号。摘要 v2 的起始数量取首帧。`--strict-frames` 禁止无接触、僵局和一方清空早退，未达到帧数判失败。 |
| `bench_trace.jsonl` | 核对起止帧与采样间隔。已知 test.map 在第 91 至 121 帧内有采样时自动检查 335 / 335。若跳过该窗口会警告，不能认定脚本通过。 |
| `SmartFireControl.log`、`SmartFireControl_snapshot_f*.json` | 仅 SFC 局。日志核对末帧 `[PROBE]`、`[SOLVER]` 的模式和累计决策。快照核对 `frame`、`live_mode` 和 `truncated`。 |

`damage_events` 统计相邻采样间双方总 HP 下降超过 1 或任一方数量下降的次数，增援、转控和离场都会影响它。后续性能对照应在相同地图和配置下至少做三对有效复跑，记录首处分歧和模拟速度比的中位数。对外分享前移除绝对路径和本机标识。

## 5. 阶段二规划（尚未实现）

下一步优先补齐“允许开火 → 实际开火 → 弹体落点 → 受伤 → 离场”的事件链。区分击杀、回收和进入载具，避免把所有离场都计作击杀。随后使用 `test2_mp.map` 或定制场景验证移动射击、炮塔转向、射线遮挡和换弹时序。

| 数据层 | 拟保留内容 | 用途 |
| --- | --- | --- |
| 全局汇总 | 每局一条 `runs.sqlite` 记录 | 按版本、场景、种子检索配对结果 |
| 战斗事件 | 每局紧凑二进制事件流 | 定位首次行为分歧，复核伤害和火控决策 |
| 诊断快照 | 异常局及约 5% 的抽样局保留 F9 快照 | 重现疑难场景，限制日志体积 |

后续产出为配对差异报告、`real_engine_calibration.json` 和小规模回归样本。校准时保留独立场景验证效果。主线求解器修补及[既有审查待办](08-active-review-backlog.md)不纳入本实验验收。
