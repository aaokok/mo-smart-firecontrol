# 10. 无头实测和离线模拟操作指南

MO 3.3.6 · YR 1.001 · Ares 3.0 · 共享求解器与 v6 决策快照

日常在同一开局比较 `payload` 和 `cycle`，后者考虑国家步兵护甲、射击间隔和坦克循环武器。排查电击用 `chain`，检查受击后的目标切换用 `retaliate`。命令行默认仍是 `squad`。混编与纯地面组的收益误差方向可能不同，模型结论不一致、差距较小或涉及地形与特殊武器时，用独立游戏副本复核。**当前证据不足以给接近的算法排位。**

第二阶段的[同兵力和少打多对照](22-volley-forecast.md)另有六种阵容。用 `python -B tools/bench_pressure.py` 生成两种出生位的地图，计分只跟踪第 91 帧的双方增援。

| 要做的事 | 使用的证据 |
| --- | --- |
| 核对爆距、x87 衰减、时空初值和合束上限 | [P1 复算与无头实测](25-p1-engine-math.md) |
| 检查分裂弹、阵营覆盖、空爆门槛和相对伤害 | [P0 对照与实机预留](24-p0-ares-damage.md) |
| 确认当前二进制是否适用 | [公式来源、版本指纹和地址校验](23-engine-formulas.md) |
| 校验晋升、分类护甲和免疫 | [逐发比对、实战回归与原图复测](21-hit-damage.md) |
| 追溯国家步兵护甲漏算及晋升倍率偏差 | [历史版本、原图和 28 组双向对照复核](20-armor-audit.md) |
| 核对神盾的首轮分弹、追射和实际战损 | [密集防空无头实测与离线误差](19-aegis-engine.md) |
| 比较密集防空时的在途导弹浪费 | [9 艘神盾对 33 名火箭飞行兵，三种阵型离线对照](18-aegis-rocketeer.md) |
| 检查步兵提前减员、武器阶段和收益误差 | [护甲、射速、连锁与反击，14 个新种子共 56 局](17-offline-combat-validation.md) |
| 核对真实扣血、溢出和分裂弹的目标 | [装填与分裂弹，6 个新种子双向验证](16-offline-damage-events.md) |
| 看弹道、伤害和寻路的误差 | [四种模型，10 个新种子、24 局实战](15-offline-flight-routing.md) |
| 了解第 91 帧开局、弹药和小队参数 | [首轮离线验证，5 对实战](14-offline-wave-validation.md) |
| 检查增援原地停滞 | [Contact 与原图的活动对照](13-headless-map-contact.md) |
| 复核历史 Auto 或 V2.1 消融 | [原图对照与消融](12-headless-ablation.md)，包含旧版第 11 篇的结果与复跑方法 |

## 只复核已提交的数据

在仓库根目录用 Python 3.10+ 执行，无需游戏或编译器。

```powershell
python -B tools/check_bench_sim.py --results-only
```

检查五轮开局摘要、实战记录在各模型间的一致性、样本数和配对收益，输出第 301、601、901、1501 帧的收益平均绝对误差、可见弹体的飞行时间误差和各弹头伤害绝对误差之和。后两轮还输出总血量、经济净值、地面步兵数和按种子平均两个出生位后的收益误差。归档只有[开局和汇总表](bench/)，原始逐帧记录保留在本地。逐次命中、单局轨迹和运行耗时不能靠汇总表重新生成。

## 日常离线筛选

使用 Windows、MSVC x86、CMake、Ninja 和自备的 MO 3.3.6 规则。默认规则路径及替换方式见 [README](../README.md)。下例在 PowerShell 中执行，已编译时可跳过第一行。`run` 只启动本地模拟器。

```powershell
cmd.exe /d /c scripts\run_sim.bat --tests-only --strict
if ($LASTEXITCODE) { throw '模拟器构建或测试失败' }
python -B tools/check_bench_sim.py
if ($LASTEXITCODE) { throw '波次回归失败' }
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
python -B tools/bench_sim.py run --seeds 27183 38197 --models payload cycle --out "build/$tag-mix"
python -B tools/bench_sim.py run --ground --seeds 27183 38197 --models payload cycle --out "build/$tag-ground"
```

- [批跑工具](../tools/bench_sim.py)对每个种子分别跑 A、B 两个位置，各自关闭和开启火控。换位交换归属，`--ground` 移除空中小队。通过 `--sim` 和 `--rules` 指定其他程序和规则路径。`run` 默认只跑 `squad`，`score` 默认复现首轮的 `legacy squad`，对照本轮请显式写 `--models`。
- 每批使用独立输出目录。先读 `pairs.csv` 的 `sim_gain_301/601/901/1501`，再读 `summary.csv` 的逐局人数、血量、造价与净值。单局命令为 `build/x86-release/sfc_sim.exe --wave docs/bench/contact_opening.csv --wave-model flight --seed 27183 --smart --csv build/one.csv`。去掉 `--smart` 即关闭火控。
- 配对时固定阵容、种子、位置、模型和实验阶段。只跟踪第 91 帧的增援，按当前归属计算己方在场造价减敌方在场造价。火控收益为开减关。**原图历史报告计入基地，两个口径不能混算。**
- 例子中的种子供试跑。调整参数后另选未参与开发的种子和场景，固定模型和观察帧后再评分。换边属于重复测量。

## 原引擎复核

只使用独立的离线游戏副本。运行器会替换副本中的配置、地图副本、DLL 和日志。每次启动一个游戏进程。默认在独立 Windows 桌面运行，仍需图形会话和 DirectDraw。`--no-headless` 可在当前桌面排查渲染问题。

### 准备与构建

在 MSVC x86 开发环境中使用 PowerShell、CMake 3.24+ 和 Ninja。先把游戏完整复制到独立目录，使用短 ASCII 路径。将 `MO_GAME_DIR` 指向原安装目录，`MO_BENCH_SANDBOX` 指向可覆盖的副本。把 [test_contact.map](../tools/Game%20Map/test_contact.map) 放入副本的 `Maps\Custom`。仅复现历史实验时还需 [test.map](../tools/Game%20Map/test.map)。

**先登记可写副本。** 下面的登记命令只在副本根目录创建 `.sfc-bench-sandbox.json`，不会替你复制游戏。启动前检查标记与目录身份、可写文件硬链接和输出目录重定向。不得将正式安装目录作为 `--sandbox`，也不要把登记标记拷贝到新目录。副本迁移后，先确认新路径与原安装目录独立，再移走副本中的旧标记并重新登记。历史文档中的运行命令也需要此步骤。读取已有记录和运行离线模拟无需登记。

```powershell
$sb = $env:MO_BENCH_SANDBOX
if (-not $sb -or -not $env:MO_GAME_DIR) { throw '请指定原安装目录和独立副本' }
python -B tools/bench_sandbox_guard.py --source $env:MO_GAME_DIR --sandbox $sb
if ($LASTEXITCODE) { throw '副本登记失败，请检查路径和链接' }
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

### 同种子开关对照

地图脚本要求**两个实际玩家位**。[运行器](../tools/run_bench_sandbox.py)设置本地遭遇战，一名玩家和一名 AI。明确指定 Contact，省略 `--map` 会使用原图。以下命令沿用上面的 `$sb` 和已编译的模拟器。

```powershell
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
$common = @('--sandbox', $sb, '--map', 'Maps/Custom/test_contact.map',
            '--seed', '27183', '--strict-frames', '--max-frames', '1500',
            '--sample-interval', '30', '--timeout', '90', '--trace-units', '--trace-projectiles')
python -B tools/run_bench_sandbox.py @common --run-id "${tag}_off"
if ($LASTEXITCODE) { throw '关闭组失败' }
python -B tools/run_bench_sandbox.py @common --run-id "${tag}_on" --with-sfc
if ($LASTEXITCODE) { throw '开启组失败' }
$dirs = @("$sb/bench_out/${tag}_off", "$sb/bench_out/${tag}_on")
python -B tools/bench_sim.py score --models squad flight routing combined --out "build/$tag-score" @dirs
if ($LASTEXITCODE) { throw '实战评分失败' }
python -B tools/analyze_bench_flights.py @dirs
```

换位时给两局都加 `--swap-spawns`。纯地面组先执行 `python -B tools/bench_sim.py ground-map "$sb/Maps/Custom/ground_check.map"` 创建新图，再替换两局地图并给 `score` 加 `--ground`。混编和纯地面分开评分。部署其他构建可指定 `--harness-dll`、`--sfc-dll` 和 `--dsound-dll`。同批评分使用相同的采集 DLL 和火控 DLL。

如果只复核战损，可省略 `--trace-projectiles` 和最后的飞行时间分析。重新导出开局时，用专门的 A 位混编校准局关闭火控，执行 `python -B tools/bench_sim.py prepare "$sb/bench_out/<校准局ID>" build/opening.csv`，再传入 `--opening build/opening.csv`。留出局只参与评分。

### 验收与排错

每局保存在 `bench_out/<run-id>/`，重复 ID 会被拒绝。首个心跳限时 20 秒，后续停滞限时 10 秒，完成后等待退出 2.5 秒。超时由 Job Object 清理该局进程树。

| 文件 | 验收重点 |
| --- | --- |
| `runner_result.json`、`spawn.ini`、`bench_config.ini` | 地图与 DLL 哈希、种子、总耗时、启动器退出码。`forced_reason` 与 `validation_error` 均为空 |
| `bench_harness.log`、`debug.log`、`syringe.log` | 两个实际出生位、两次种子初始化、DLL 加载及游戏退出码。启动器返回 0 时游戏仍可能异常退出 |
| `bench_heartbeat.txt`、`bench_done.flag`、`bench_summary.json` | 严格推进 1500 帧，从第 1 帧到第 1501 帧，`exit_reason=frame_cap` |
| `bench_trace.jsonl` | 51 个采样点。第 91 帧混编每侧 335 个对象，纯地面每侧 267 个，均含一个初始基地 |
| `bench_units.csv` | `--trace-units` 记录单位、目标、编队、血量和装填等。小队编号仅在同一帧内有效 |
| `bench_projectiles.csv` | `--trace-projectiles` 逐帧记录可见弹体。消失可能来自失效或离场，命中仍需受伤事件确认 |
| `SmartFireControl.log`、`SmartFireControl_snapshot_f*.json` | 开启组检查全军模式 2、累计改派和求解轮数。F9 快照是末帧试算 |

`damage_events` 统计采样间总 HP 下降超过 1 或任一方数量下降的次数。增援、转控、载入和离场都会影响它。需要逐次扣血时使用[独立诊断构建和 `--trace-damage`](16-offline-damage-events.md#复跑)。默认构建不包含这六个额外采集点。

## 快进和种子复现依据

原图种子 1039655866、速度 0、关闭火控，`verify_base_02` 与 `verify_ff_02` 的采样文件逐字节一致，SHA-256 为 `6e4813b9ad4e94e437e0dd080152128d205e476ea626716c945ef5d718f5977e`。两局总耗时均为 12.713 秒。限速到 2 的 301 帧短测中，快进将模拟帧率从 31.13 提至 242.00。最高速没有观察到稳定的整局耗时收益。可给关闭组另取运行 ID，增加 `--no-fast-forward` 后对比采样文件。

[采集 DLL](../src/bench/bench_harness.cpp)在随机数初始化前写入种子，首帧后跳过渲染与拷屏，并独立控制等待。遭遇战 CRC 始终为 0，只能确认已采样字段一致。历史环境使用 Syringe 0.7.3.0 mo，`gamemd.exe` 大小 `0x497110`、PE 时间戳 `0x3BDF544E`。变更版本时重新检查[指令边界和返回路径](06-source-verification-notes.md)。
