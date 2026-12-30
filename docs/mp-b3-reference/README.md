# 联机火控（Route B3）参考资料与查修中心

本目录归档 **《心灵终结 3.3.6》（YR 1.001 + Ares 3.0 + `cncnet5.dll` / `cncnet5mo.dll`，无 Phobos）** 联机帧同步火控（Route B3）的全部设计规范、网络协议、Hook 地址表、排障手册与开源上游参考索引，方便后续查修、补丁适配与版本迭代。

---

## 目录导航

| 文档 | 核心内容 | 适用场景 |
| :--- | :--- | :--- |
| [01-b3-protocol-and-architecture.md](01-b3-protocol-and-architecture.md) | **Route B3 架构与 10 字节协议规范**：`EventType::Archive (0x1E)` 哨兵包格式（`0xF1` / `0xF2` / `0xF3` / `0xF4` / `0xF5`）、单机/联机双轨分流、在途去重表、虚拟目标前瞻、动态 `MaxAhead` TTL、接收端确定性二次校验、观战者同步策略 | 理解联机同步原理、新增联机指令类型、调整发包限流/防过期参数 |
| [02-troubleshooting-and-desync-playbook.md](02-troubleshooting-and-desync-playbook.md) | **联机排障与不同步（Desync）排查手册**：`SYNC0.TXT` / `debug.log` / `SmartFireControl.log` 三联查法、MO 3.3.6 原版校验和基线、常见地图坑（如 `TAction 16` 单人开全图 vs `SpySat=yes` 联机对称开全图）、快捷键冲突规避、实战测试清单 | 排查 `Reconnection Error`、核对双端配置、搭建比赛对照测试环境 |
| [03-upstream-projects-and-code-map.md](03-upstream-projects-and-code-map.md) | **上游开源项目清单与引擎关键代码定位**：`YRpp` / `Antares` / `ra2-decomp` / `SyringeEx` / `yrpp-spawner` 及社区逆向资料目录、网络同步/指令队列/AI/Ares 精确文件与行号索引、一键浅克隆还原命令 | 查阅引擎原版反编译代码、确认内存偏移/函数签名、排查 Ares 兼容问题 |

---

## 核心代码入口速查（本仓库）

| 模块 | 文件路径 | 职责说明 |
| :--- | :--- | :--- |
| **联机 B3 传输层 & 接收端** | [src/bridge/mp_b3_transport.h](../../src/bridge/mp_b3_transport.h) / [src/bridge/mp_b3_transport.cpp](../../src/bridge/mp_b3_transport.cpp) | `EventType::Archive` 哨兵编解码、1024 槽零堆分配在途去重表、单帧限流与 `OutList` 余量保护、`Hook E` 确定性校验执行、`F8` 状态广播、观战/联机 HUD |
| **单机/联机统一发令漏斗** | [src/control/order_dispatcher.h](../../src/control/order_dispatcher.h) / [src/control/order_dispatcher.cpp](../../src/control/order_dispatcher.cpp) | 单机走 0 延迟直写（`Execute*Direct`），联机自动转走 `MpB3Transport`，从架构上杜绝本地误改帧同步状态 |
| **Hook 挂载与生命周期** | [src/hooks/probe_hooks.cpp](../../src/hooks/probe_hooks.cpp) | 10 个零冲突 `.syhks00` Hook（含 `Hook E @ 0x004C6CB0`）、实验 LAN 全员兼容确认、手动点击延迟补偿（`+MaxAhead`）与在途表清理 |
| **求解器与 1 帧熔断护盾** | [src/solver/fire_control_solver.cpp](../../src/solver/fire_control_solver.cpp) / [src/solver/shooter_builder.cpp](../../src/solver/shooter_builder.cpp) / [src/solver/cease_fire_guard.cpp](../../src/solver/cease_fire_guard.cpp) | 联机虚拟目标前瞻（`GetPendingRetargetTarget` 防延迟窗口内过量集火）、分原因停火熔断（防反转治疗/无敌壳/心灵过载/友军误伤） |
| **四方 Hook 冲突检验脚本** | [tools/checks/check_ares_hooks.py](../../tools/checks/check_ares_hooks.py) | 自动校验 `SmartFireControl.dll` 的 `.syhks00` 与 `Ares.dll` / `Ares.dll.inj` / `cncnet5.dll` / `cncnet5mo.dll` / `gamemd.exe` 零字节重叠 |
| **联机对称全图测试图** | [tools/maps/test2_mp.map](../../tools/maps/test2_mp.map) | 移除单机 `TAction 16`，使用 5 阵营基地车 `SpySat=yes` 实现联机双端 100% 对称开全图 |

---

## 10 个已验证零冲突 Hook 总表（MO 3.3.6 / YR 1.001）

| Hook | 地址 | 长度 | 原版字节 | 作用 | 与 Ares / CnCNet 关系 |
| :--- | :---: | :---: | :--- | :--- | :--- |
| `SFC_HookB_CommandClass_Register` | `0x00533066` | `0x6` | `C7 00 9C B8 7E 00` | 注册原生 `CommandClass` | 紧随 Ares `0x533058` 之后，零重叠 |
| `SFC_HookL1_Scenario_Start` | `0x00683E7F` | `0x7` | `C6 05 78 E3 A8 00 01` | 对局启动状态重置 | 零重叠 |
| `SFC_HookL2_Scenario_ClearClasses` | `0x00685651` | `0x6` | `8B 15 30 B2 A8 00` | 清理战场对象时重置 | 位于 Ares `0x685659` 之前，零重叠 |
| `SFC_HookL3_Scenario_Load` | `0x00689669` | `0x6` | `83 C4 08 C2 04 00` | 读档尾部状态重置 | 零重叠 |
| `SFC_HookL4_Foot_RevertDestination` | `0x004D8F8C` | `0x6` | `8B 8E A8 05 00 00` | 退出清理时跳过恢复移动目的地 | 成功返回至 `0x004D8F9F`，零重叠 |
| `SFC_HookC1_Techno_ClickedMission` | `0x006FFBE0` | `0x6` | `81 EC 88 00 00 00` | 捕获玩家点击攻击/移动/停火/部署 | 零重叠（联机叠加 `MaxAhead` 保护窗） |
| `SFC_HookC2_Techno_ClickedEvent` | `0x006FFE00` | `0x6` | `83 EC 78 56 57 51` | 捕获玩家快捷键 `S`/`X`/`D` | 零重叠 |
| **`SFC_HookE_EventClass_Execute`** | **`0x004C6CB0`** | **`0x6`** | **`81 EC 70 03 00 00`** | **联机 B3 同步包确定性执行入口（全员+OB运行）** | **位于 Ares `0x4C6CCD` 之前 29 字节，零重叠** |
| `SFC_HookA_MainLoop_PreQueueAI` | `0x0055DE3A` | `0x6` | `89 0D 64 B5 A8 00` | `Logic.AI()` 后、`Queue_AI()` 前主循环 | 零重叠 |
| `SFC_HookD_GScreen_DrawText` | `0x004F4583` | `0x6` | `8B 0D 40 76 88 00` | 顶层屏幕文字 HUD 渲染 | 零重叠 |

## 实验 LAN 双版本产物

同一次构建的 Debug 和 Auto 共享 B3 v2 兼容指纹。实验 LAN 默认开启（`ExperimentalLAN=1`、`ExpectedLanParticipants=0` 自动人数，旧配置缺项同默认值），全员（含初始观战端）安装同批构建即可自动确认；如需关闭可显式设 `ExperimentalLAN=0`，如需锁定人数可填入 2–8。核心规则摘要只校验选定字段，仍须核对完整规则和地图。旧版本不可混用。详见 [准入与验收](01-b3-protocol-and-architecture.md)。

| 版本 | 编译宏 | 产出位置（已重命名为标准名防冲突） | 特性与适用对象 |
| :--- | :---: | :--- | :--- |
| **调试版（Debug Edition）** | `SFC_AUTO_EDITION=0` | `build/release/debug/SmartFireControl.dll` | 联机开局默认 `Off`；左上角极简/详细遥测 HUD（`F7` / `Shift+F7`）、`F8` 切模式广播、`Shift+F12` 同步检测、`F9` 快照导出。适合开发者、OB 观战与排障。 |
| **自动纯净版（Auto Clean Edition）** | `SFC_AUTO_EDITION=1` | `build/release/auto/SmartFireControl.dll` | **全员确认后默认全军自动（`AllUnits`）**；零左上角 HUD、零开局/弹窗遮挡；仅在**左下角底部工具栏上方**挂一条极简状态提醒（`智能火控: 全军自动`）；保留 `F8` 随时开关与 `F7` 隐藏提醒。仅限受控实验。 |

> **常用构建与部署命令**（在仓库根目录执行）：
> - 一键编译双版本 + 四方 Hook 校验：`cmd /c scripts\build_x86.bat`
> - 离线求解器回归测试：`.\build\x86-release\sfc_sim.exe --tests-only`（完整 70 局对比竞技场可直接运行 `cmd /c scripts\run_sim.bat`）
> - 部署调试版到本地 MO 目录：`.\scripts\deploy_local_test.ps1 -Action install -Edition debug`
> - 部署自动纯净版到本地 MO 目录：`.\scripts\deploy_local_test.ps1 -Action install -Edition auto`
> - 收集日志：`.\scripts\deploy_local_test.ps1 -Action collect-log`
> - 干净卸载：`.\scripts\deploy_local_test.ps1 -Action uninstall`
