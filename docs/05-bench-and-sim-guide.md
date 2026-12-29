# 05. 无头实测和离线模拟操作指南

MO 3.3.6 · YR 1.001 · Ares 3.0 · 共享求解器与 v6 决策快照

日常在同一开局比较 `payload` 和 `cycle`（后者考虑国家步兵护甲、射击间隔和坦克循环武器）。排查电击用 `chain`，检查受击后的目标切换用 `retaliate`。命令行默认仍是 `squad`。混编与纯地面组的收益误差方向可能不同，模型结论不一致、差距较小或涉及地形与特殊武器时，用独立游戏副本复核。**当前证据不足以仅靠离线模型给接近的算法排位。**

- 五轮离线校准（`sim05`–`sim09`）汇总数据与停止依据见 [06-offline-validation-summary.md](06-offline-validation-summary.md)。
- 早期原图 `test.map` 因存在大量增援原地停滞已从仓库移除；新实验统一使用双人交火图 [test_contact.map](../tools/maps/test_contact.map)，且**只跟踪第 91 帧增援（不计基地），切勿与含基地的历史口径混算**。

第二阶段的[同兵力和少打多对照](22-volley-forecast.md)另有六种阵容。用 `python -B tools/bench_pressure.py` 生成两种出生位的地图，计分只跟踪第 91 帧的双方增援。

| 核对内容 | 依据 |
| --- | --- |
| 核对爆距、x87 衰减、时空初值和合束上限 | [P1 复算与无头实测](25-p1-engine-math.md) |
| 检查分裂弹、阵营覆盖、空爆门槛和相对伤害 | [P0 对照与实机预留](24-p0-ares-damage.md) |
| 确认当前二进制是否适用 | [公式来源、版本指纹和地址校验](23-engine-formulas.md) |
| 校验晋升、分类护甲和免疫 | [逐发比对、实战回归与原图复测](21-hit-damage.md) |
| 追溯国家步兵护甲漏算及晋升倍率偏差 | [历史版本、原图和 28 组双向对照复核](20-armor-audit.md) |
| 核对神盾的首轮分弹、追射和实际战损 | [密集防空无头实测与离线误差](19-aegis-engine.md) |
| 比较密集防空时的在途导弹浪费 | [9 艘神盾对 33 名火箭飞行兵，三种阵型离线对照](18-aegis-rocketeer.md) |
---

## 一、只复核已提交的数据

在仓库根目录用 Python 3.10+ 执行，无需游戏或编译器：

```powershell
python -B tools/checks/check_bench_sim.py --results-only
```

校验五轮开局摘要、实战记录在各模型间的一致性、样本数、飞行时间与按弹头扣血误差。仓库 [docs/bench/](bench/) 仅保留回归必需的 17 份开局与汇总 CSV，原始逐帧轨迹保存在本地沙盒。

---

## 二、日常离线筛选

需要 Windows、MSVC x86、CMake、Ninja 和自备 MO 3.3.6 规则（路径替换方式见 [README](../README.md)）：

```powershell
cmd.exe /d /c scripts\run_sim.bat --tests-only --strict
if ($LASTEXITCODE) { throw '模拟器构建或测试失败' }
python -B tools/checks/check_bench_sim.py
if ($LASTEXITCODE) { throw '波次回归失败' }
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
python -B tools/bench/bench_sim.py run --seeds 27183 38197 --models payload cycle --out "build/$tag-mix"
python -B tools/bench/bench_sim.py run --ground --seeds 27183 38197 --models payload cycle --out "build/$tag-ground"
```

- [批跑工具](../tools/bench/bench_sim.py)对每个种子分别跑 A、B 两个位置，各自关闭和开启火控。`--ground` 移除空中小队，可用 `--sim` 和 `--rules` 指定自定义路径。
- 每批使用独立输出目录。先读 `pairs.csv` 的 `sim_gain_301/601/901/1501`，再读 `summary.csv` 的逐局人数、血量、造价与净值。
- 单局命令示例：`build/x86-release/sfc_sim.exe --wave docs/bench/contact_opening.csv --wave-model cycle --seed 27183 --smart --csv build/one.csv`（去掉 `--smart` 即关闭火控）。
- 调整参数后应另选未参与开发的种子与场景，固定模型和观察帧后再评分；换边属于同一种子的重复测量。

---

## 三、原引擎沙盒复核

只使用独立的离线游戏副本。运行器会替换副本中的配置、地图副本、DLL 和日志，默认在独立 Windows 桌面运行（`--no-headless` 可在当前桌面排查渲染问题）。

### 3.1 副本登记与构建

先把游戏完整复制到独立短 ASCII 路径目录，将 `MO_GAME_DIR` 指向原安装目录，`MO_BENCH_SANDBOX` 指向可写副本，并把 [test_contact.map](../tools/maps/test_contact.map) 放入副本的 `Maps\Custom`。

**启动前必须先登记副本**（在副本根目录创建 `.sfc-bench-sandbox.json`，严禁把正式安装目录作为 `--sandbox` 或拷贝标记文件）：

```powershell
$sb = $env:MO_BENCH_SANDBOX
if (-not $sb -or -not $env:MO_GAME_DIR) { throw '请指定原安装目录和独立副本' }
python -B tools/bench/bench_sandbox_guard.py --source $env:MO_GAME_DIR --sandbox $sb
if ($LASTEXITCODE) { throw '副本登记失败，请检查路径和链接' }
$build = 'build/x86-release-bench'
cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSFC_BUILD_BENCH=ON
if ($LASTEXITCODE) { throw '配置失败' }
cmake --build $build --target SfcBenchHarness dsound_stub SmartFireControl_Auto
if ($LASTEXITCODE) { throw '构建失败' }
python tools/checks/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SfcBenchHarness.dll"
if ($LASTEXITCODE) { throw 'Bench Hook 检查失败' }
python tools/checks/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SmartFireControl_Auto.dll"
if ($LASTEXITCODE) { throw 'SFC Hook 检查失败' }
```

> **可选逐次扣血探针**：需要 `--trace-damage` 与 `tools/bench/analyze_bench_damage.py` 核对引擎逐次 HP 写入时，在独立构建目录额外开启 `-DSFC_BENCH_DAMAGE=ON`（增加 6 个诊断采集 Hook，默认关闭）。

### 3.2 同种子开关对照

地图脚本要求**两个实际玩家位**。[运行器](../tools/bench/run_bench_sandbox.py)默认使用 `Maps\Custom\test_contact.map`：

```powershell
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
$common = @('--sandbox', $sb, '--map', 'Maps/Custom/test_contact.map',
            '--seed', '27183', '--strict-frames', '--max-frames', '1500',
            '--sample-interval', '30', '--timeout', '90', '--trace-units', '--trace-projectiles')
python -B tools/bench/run_bench_sandbox.py @common --run-id "${tag}_off"
if ($LASTEXITCODE) { throw '关闭组失败' }
python -B tools/bench/run_bench_sandbox.py @common --run-id "${tag}_on" --with-sfc
if ($LASTEXITCODE) { throw '开启组失败' }
$dirs = @("$sb/bench_out/${tag}_off", "$sb/bench_out/${tag}_on")
python -B tools/bench/bench_sim.py score --models payload cycle --out "build/$tag-score" @dirs
if ($LASTEXITCODE) { throw '实战评分失败' }
python -B tools/bench/analyze_bench_flights.py @dirs
```

- 换位时给两局都加 `--swap-spawns`。
- 纯地面组先执行 `python -B tools/bench/bench_sim.py ground-map "$sb/Maps/Custom/ground_check.map"` 生成无空军地图，再替换 `--map` 并给 `score` 加 `--ground`。
- 重新导出开局时，用专门的 A 位混编校准局（关闭火控）运行 `python -B tools/bench/bench_sim.py prepare "$sb/bench_out/<校准局ID>" build/opening.csv`。

### 3.3 产物验收清单

每局保存在 `bench_out/<run-id>/`（重复 ID 自动拒绝；首心跳 20s、停滞 10s、超时由 Job Object 清理进程树）：

| 文件 | 验收重点 |
| :--- | :--- |
| `runner_result.json`、`spawn.ini`、`bench_config.ini` | 地图与 DLL 哈希、种子、耗时、`forced_reason` 与 `validation_error` 均为空 |
| `bench_harness.log`、`debug.log`、`syringe.log` | 两个出生位、两次种子初始化、DLL 加载与干净退出码 |
| `bench_heartbeat.txt`、`bench_done.flag`、`bench_summary.json` | 严格推进 1500 帧（第 1 → 第 1501 帧），`exit_reason=frame_cap` |
| `bench_trace.jsonl` | 51 个采样点；第 91 帧混编每侧 335 对象、纯地面每侧 267 对象（均含 1 初始基地） |
| `bench_units.csv` / `bench_projectiles.csv` | 单位状态、编队、血量、弹药及逐帧可见弹体记录 |
| `SmartFireControl.log`、`SmartFireControl_snapshot_f*.json` | 开启组检查全军模式 2、累计改派与求解轮数 |

---

## 四、快进与种子确定性复现依据

[采集 DLL](../src/bench/bench_harness.cpp)在随机数初始化前写入种子，首帧后跳过渲染与拷屏并独立控制等待。在种子 `1039655866`、速度 0、关闭火控下，常规与快进模式采样文件逐字节一致（SHA-256 `6e4813b9ad4e94e437e0dd080152128d205e476ea626716c945ef5d718f5977e`）；限速 2 的 301 帧短测中快进将模拟帧率由 31.13 提至 242.00 FPS。更换游戏版本时须按 [02-mo-mechanics-and-hooks.md](02-mo-mechanics-and-hooks.md) 重新核验指令边界。
