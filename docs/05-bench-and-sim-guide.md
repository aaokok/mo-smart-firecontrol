# 05. 无头实测与离线模拟操作指南

> 面向 MO 3.3.6（YR 1.001 + Ares 3.0）。五轮离线校准汇总见 [06-offline-validation-summary.md](06-offline-validation-summary.md)。

日常在同一开局对比 `payload` 与 `cycle`（后者含国家步兵护甲、射速抖动与循环武器；命令行默认仍为 `squad`）。**离线模型仅用于快速筛查回归，差距较小时必须以独立沙盒原引擎实测为准**。所有新实验统一使用 [test_contact.map](../tools/maps/test_contact.map)，仅统计第 91 帧增援净值（不计基地）。

---

## 一、零依赖复核归档基线

只需 Python 3.10+（无需游戏与编译器），校验 [docs/bench/](bench/) 保留的 17 份基线 CSV：

```powershell
python -B tools/checks/check_bench_sim.py --results-only
python -B tools/checks/check_bench_sandbox.py
```

---

## 二、日常离线筛选（需 MSVC x86 与本地规则）

```powershell
cmd /c scripts\run_sim.bat --tests-only --strict
python -B tools/checks/check_sim_regressions.py
python -B tools/checks/check_bench_sim.py
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
python -B tools/bench/bench_sim.py run --seeds 27183 38197 --models payload cycle --out "build/$tag-mix"
python -B tools/bench/bench_sim.py run --ground --seeds 27183 38197 --models payload cycle --out "build/$tag-ground"
```

- 批跑工具对每个种子跑 A/B 换位及开/关对照，输出 `pairs.csv`（301/601/901/1501 帧收益）与 `summary.csv`。
- 单局示例：`build/x86-release/sfc_sim.exe --wave docs/bench/contact_opening.csv --wave-model cycle --seed 27183 --smart --csv build/one.csv`。

---

## 三、独立沙盒原引擎复核

**严禁直接对正式游戏安装目录运行**。先把游戏完整复制到独立短 ASCII 路径并复制 `test_contact.map` 至副本 `Maps\Custom\`，设置 `MO_GAME_DIR`（原目录）与 `MO_BENCH_SANDBOX`（可写副本）：

### 3.1 登记副本并构建沙盒 DLL

```powershell
$sb = $env:MO_BENCH_SANDBOX
python -B tools/bench/bench_sandbox_guard.py --source $env:MO_GAME_DIR --sandbox $sb
$build = 'build/x86-release-bench'
cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSFC_BUILD_BENCH=ON
cmake --build $build --target SfcBenchHarness dsound_stub SmartFireControl_Auto
python tools/checks/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SfcBenchHarness.dll"
python tools/checks/check_ares_hooks.py --game-dir $sb --verify-dll "$build/SmartFireControl_Auto.dll"
```

> 需 `--trace-damage` 追踪逐次 HP 写入时，在独立构建目录额外传 `-DSFC_BENCH_DAMAGE=ON`。

### 3.2 同种子开关对照与验收

```powershell
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
$common = @('--sandbox', $sb, '--map', 'Maps/Custom/test_contact.map',
            '--seed', '27183', '--strict-frames', '--max-frames', '1500',
            '--sample-interval', '30', '--timeout', '90', '--trace-units', '--trace-projectiles')
python -B tools/bench/run_bench_sandbox.py @common --run-id "${tag}_off"
python -B tools/bench/run_bench_sandbox.py @common --run-id "${tag}_on" --with-sfc
$dirs = @("$sb/bench_out/${tag}_off", "$sb/bench_out/${tag}_on")
python -B tools/bench/bench_sim.py score --models payload cycle --out "build/$tag-score" @dirs
python -B tools/bench/analyze_bench_flights.py @dirs
```

- 换位加 `--swap-spawns`；纯地面先用 `bench_sim.py ground-map` 生成地图并在 `score` 加 `--ground`。
- **产物验收**：检查 `bench_out/<run-id>/` 下 `runner_result.json` 无错误字段、`bench_summary.json` 严格跑满 1500 帧（`exit_reason=frame_cap`）、`bench_trace.jsonl` 含 51 采样点（第 91 帧混编每侧 335 对象、纯地面 267 对象）及 `SmartFireControl.log` 正常改派与退出。
- **快进确定性**：采集 DLL 在 RNG 初始化前锁种子并跳过渲染，常规与快进模式采样逐字节一致（速度提升约 7.8×）。

### 3.3 S-1 退出回归

使用已登记的独立副本和 3.1 的普通采集器。显式指定待发布的 Auto，避免误用沙盒构建目录的旧 DLL。以下两个截止点曾分别在写完第 301 和 375 帧后崩溃。

```powershell
$sb = $env:MO_BENCH_SANDBOX
$tag = Get-Date -Format 'yyyyMMdd_HHmmss'
foreach ($cap in 300, 374) {
    $id = "s1_${tag}_$cap"
    python -B tools/bench/run_bench_sandbox.py --sandbox $sb --run-id $id `
        --map Maps/Custom/test_contact.map --seed 555113555 --strict-frames `
        --max-frames $cap --sample-interval 30 --with-sfc --trace-units `
        --sfc-dll build/release/auto/SmartFireControl.dll
    if ($LASTEXITCODE) { throw "S-1 failed at $cap frames" }
    $out = Join-Path $sb "bench_out/$id"
    if ((Select-String 'C0000005' "$out/syringe.log") -or
        !(Select-String 'Logger closed cleanly' "$out/SmartFireControl.log")) {
        throw "S-1 abnormal shutdown at $cap frames"
    }
}
```

验收时核对 `runner_result.json` 中的 `sfc_sha256` 和待发布 DLL 一致，且 `validation_error` 为空。相同火控逻辑下可逐字节比较修复前后的 `bench_trace.jsonl`、`bench_units.csv` 和末帧快照。启动器的返回码单独无法证明游戏正常退出。
