# MO Smart Fire-Control (`mo-smart-firecontrol`)

面向 **心灵终结 3.3.6（Mental Omega 3.3.6 / Yuri's Revenge 1.001 + Ares 3.0，不含 Phobos）** 的 32 位 x86 C++20 Syringe 智能火控插件。

> **v0.6.4** · [下载已发布版本](https://github.com/aaokok/mo-smart-firecontrol/releases/latest)　提供 Auto（纯净自动）与 Debug（带 HUD/热键/F9 快照）两版，均为 `SmartFireControl.dll`。隔离 LAN 全端（含观战端）须使用同一构建指纹版本。
>
> **合规边界**：仅用于单人遭遇战、战役、离线沙盒及双方知情同意的隔离局域网实验，严禁用于 CnCNet 公开联机大厅。卸载请运行 `scripts/deploy_local_test.ps1 -Action uninstall` 或删除游戏根目录 `SmartFireControl.dll`。

---

## 一、核心能力与边界

1. **实时护甲克制与最优集火**：兰彻斯特评分 + 真实在飞弹丸账本（替代原版 `EstimatedHealth`）+ 分类护甲/晋升能力/免疫/分裂载荷/剩余连发建模，消除常规火力溢出与残血鞭尸。
2. **MO 3.3.6 特殊机制感知**：铁幕/99× 冻结壳跳过、心控人质溯源、三档溢出保护、EMP/破甲/心控/时空独立通道、负火力反治疗与过载红线 1 帧停火、AOE 溅射与友军误伤惩罚。
3. **单机与隔离 LAN 分轨**：单机静默直写靶；隔离 LAN（默认开启 `ExperimentalLAN=1`，自动/固定匹配 2–8 人）经 [Route B3 v2](docs/mp-b3-reference/01-b3-protocol-and-architecture.md) 全员确认后同步执行；Internet 与未知模式保持静默。玩家操作绝对优先。
4. **共享离线仿真器**：生产 DLL 与独立 `sfc_sim.exe` 编译同一套 `src/solver/` 纯数据核心，支持合成/真实规则回归、F9 快照回放与波次推演。
5. **海战选敌**支持台风双形态、鹦鹉螺、巨型乌贼和扁鲨主武器。扁鲨按迷幻控制分配目标，部署技能仍由玩家操作。固定翼飞机、航母和由子机或独立导弹攻击的载具继续使用原生选敌。

---

## 二、文档导航

| 文档 | 内容说明 |
| :--- | :--- |
| [01-architecture-and-solver.md](docs/01-architecture-and-solver.md) | 分层架构、V2 求解器模块与数学模型、精度边界、编译与回归基线 |
| [02-mo-mechanics-and-hooks.md](docs/02-mo-mechanics-and-hooks.md) | MO 3.3.6 隐藏机制、Ares 3.0 零 RVA 扩展偏移、函数纯度审计与 10 Hook 总表 |
| [03-active-backlog.md](docs/03-active-backlog.md) | 现行未闭环待办（崩溃排查、联机 B3 实测与协议加固、离线工具边界） |
| [04-v3-tactical-micro-design.md](docs/04-v3-tactical-micro-design.md) | Step 5 局部战术微操（V3）精简设计方案（尚未实施） |
| [05-bench-and-sim-guide.md](docs/05-bench-and-sim-guide.md) | 离线批跑、独立沙盒无头复核与产物验收手册 |
| [06-offline-validation-summary.md](docs/06-offline-validation-summary.md) | 离线波次五轮留出校准总结（`sim05`–`sim09`）与 17 份基线 CSV 索引 |
| [docs/mp-b3-reference/](docs/mp-b3-reference/README.md) | 联机 Route B3（`EventType::Archive 0x1E`）协议规范、不同步排障与上游源码坐标 |

---

## 三、目录结构

```text
mo-smart-firecontrol/
├── CMakeLists.txt                  # MSVC x86 C++20 正式 DLL 构建与 LAN 兼容指纹
├── cmake/Offline.cmake             # 离线仿真器 sfc_sim 与可选沙盒采集目标
├── third_party/YRpp/               # 锁定版本的 YRpp 头文件
├── src/
│   ├── hooks/                      # 10 个零碰撞 Hook 与 F9 快照转储
│   ├── bridge/                     # Ares 3.0 只读互操作、配置/日志、规则摘要、B3 编解码/传输/HUD
│   ├── control/                    # 模式/手动让权状态表与双轨发令漏斗
│   ├── solver/                     # 零堆分配纯数据求解核心（与 sfc_sim 共享）
│   └── bench/                      # 沙盒无头采集 DLL 与静音桩（不入发行包、不计入 LAN 指纹）
├── sim/                            # 离线竞技场（arena/）、单测（tests/）、规则解析与 F9 回放
├── tools/                          # checks/（校验门禁）、bench/（沙盒运行与评分）、maps/
├── scripts/                        # build_x86.bat / run_sim.bat / deploy_local_test.ps1
└── docs/                           # 6 份核心文档 + mp-b3-reference/ + bench/（17 份基线 CSV）
```

---

## 四、快速构建与校验

> 外部环境复现时请显式传入本机游戏目录与规则文件路径（脚本默认路径为作者本地路径）。

```powershell
# 1. 编译 Debug/Auto 双版 DLL 并执行四方 Hook 校验（需 MSVC x86 环境）
cmd /c scripts\build_x86.bat

# 2. 编译离线仿真器并跑全量单测与回归门禁
cmd /c scripts\run_sim.bat --tests-only --strict
python -B tools/checks/check_sim_regressions.py
python -B tools/checks/check_bench_sim.py --results-only   # 无需游戏与编译器
python -B tools/checks/check_bench_sandbox.py              # 无需游戏与编译器
python -B tools/checks/check_build_compat.py

# 3. 本地部署 / 拉日志 / 卸载
.\scripts\deploy_local_test.ps1 -Action install -Edition auto -GameDir "<MO目录>"
.\scripts\deploy_local_test.ps1 -Action uninstall -GameDir "<MO目录>"
```

---

## 五、开源协议与致谢

- 本项目以 **GPL-3.0** 开源（见 [LICENSE](LICENSE)）。依赖 [third_party/YRpp](third_party/YRpp)（源自 Phobos-developers/YRpp，锁定 commit `166878e`）。
- 感谢 Ares、Phobos、CnCNet/Syringe 与 Mental Omega 社区。本项目为非官方第三方技术研究插件。
