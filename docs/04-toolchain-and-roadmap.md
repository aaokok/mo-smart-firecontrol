# 04. 本地编译环境体检报告与研发路线图

---

## 一、本地编译环境体检报告（2026-11-23 实测）

经实际命令检测与 **32-bit x86 C++20 DLL 真实编译链接冒烟测试**，当前机器的编译环境 **完全健全，可直接投入 x86 Syringe DLL 开发**。

### 1.1 工具链实测清单

| 组件 | 状态 | 版本 / 路径 | 说明 |
| :--- | :---: | :--- | :--- |
| **Visual Studio** | ✅ 已安装 | Visual Studio Community 2026 (`18.11.4`)<br>`E:\Microsoft Visual Studio\Community` | 含完整 C++ 桌面开发与 x86 工具集 |
| **MSVC x86 编译器 (`cl.exe`)** | ✅ 实测通过 | `19.51.36263 for x86`（VCTools `14.51.36231`） | 已实测 `/std:c++20 /O2 /MT /LD` 编译通过 |
| **链接器 (`link.exe`)** | ✅ 实测通过 | `14.51.36263.0` | 成功产出 `14C machine (x86)` 32 位 DLL 并导出 `SyringeHandshake` |
| **Windows SDK** | ✅ 已安装 | `10.0.26100.0`<br>`E:\Windows Kits\10\` | 头文件与 x86 系统库（`kernel32`/`user32` 等）完整 |
| **CMake** | ✅ 已安装 | `4.3.1-msvc1`（VS 内置） | 需初始化 `vcvarsall.bat x86` 后使用 |
| **Ninja** | ✅ 已安装 | `1.13.2`（VS 内置） | 极速增量构建，适合高频进游戏调试 |
| **MSBuild** | ✅ 已安装 | `18.11.1.51303` | 备用构建后端 |
| **Git** | ✅ 已安装 | `C:\Program Files\Git\cmd\git.exe` | 已拉取 `YRpp` / `Antares` / `ra2-decomp` / `SyringeEx` / `yrpp-spawner` 至 `references/` |
| **Python** | ✅ 已安装 | Python 3.12 (`...\Python312\python.exe`) | 用于 `.syhks00` / `.inj` / `.patch` 四路冲突扫描与规则分析脚本 |
| **磁盘空间** | ✅ 充足 | `C:` 51.8 GB / `D:` 153.4 GB / `E:` 174.5 GB | 无空间瓶颈 |

### 1.2 环境使用注意点（提前避坑）

1. **未加入全局 `PATH`**：`cl`、`cmake`、`ninja`、`msbuild` 默认不在系统全局 `PATH` 中，所有编译脚本必须先调用：
   ```bat
   call "E:\Microsoft Visual Studio\Community\VC\Auxiliary\Build\vcvarsall.bat" x86
   ```
   （脚本中优先用 `vswhere.exe` 动态定位，找不到时回退到 `E:\Microsoft Visual Studio\Community`）。
2. **MSVC 19.51 (VS 2026) 与 `YRpp` 兼容性及编译基线（参照 `references/yrpp-spawner/Spawner.props`）**：
   - `YRpp` 主线长期基于 VS 2022 (`v143` / MSVC 19.3x~19.4x) 测试；在 VS 2026 (`19.51`) 上编译时，Step 1 接入 `YRpp` 后需重点验证是否存在更严格的 C++20 模板检查或 `_MSC_VER` 宏告警，必要时通过构建参数（如 `/permissive-` 调整或定点补丁）解决。
   - 关键开关严格对齐 `references/yrpp-spawner/Spawner.props`：`Win32 (x86)`、`/std:c++20`、字符集 `NotSet`（MBCS）、`SYR_VER=2;HAS_EXCEPTIONS=0;NOMINMAX;_CRT_SECURE_NO_WARNINGS`、`/Zp8`、`/EHs-c-`、`/GR-`、`/GS-`、`/arch:SSE2`；**建议显式关闭 LTCG (`/GL`)**（或经 `dumpbin /HEADERS` 确认 `.syhks00` 节未被裁剪）。
   - Debug 联调参考：`references/yrpp-spawner/src/Main.Ext.cpp` 中的 `TryDetachFromDebugger()` 演示了如何在运行时脱离 Syringe 调试器以挂载 VS 断点。
3. **运行时库选择**：
   - 统一使用 **`/MT`** 静态链接 CRT（与 `yrpp-spawner` 及本工作区其他桥接程序一致），避免目标游戏目录缺少特定版本的 `vcruntime140.dll`；同时避免将 Debug `std::vector` 直接强转到 Release `Ares.dll` 内存布局（详见 [06-source-verification-notes.md](06-source-verification-notes.md) §2.2）。
4. **必须严格限定 32-bit x86**：
   - `gamemd.exe` 是 32 位进程，任何 x64 产物都无法注入；所有构建配置必须锁定 `x86` / `Win32`。

### 1.3 沙盒测试工具链（WAE + 对称竞技场测试地图）
- **World Altering Editor (`tools/WAE/`)**：本地已部署 WAE 地图编辑器及 **`MapEditorMCP.dll`**（支持通过 MCP 程序化编辑地图与触发器），可快速构造对称压测与特种机制测试场景。
- **对称宽正面竞技场地图 (`tools/Game Map/test.map`)**：已通过 WAE MCP 升级为 `50×50`（`LocalSize=4,6,42,38`）`TEMPERATE` 中心对称 12 路径点宽正面交火图，双方完全等量（`60 E2 + 30 ABRM + 4 PROME = 94` 作战单位 / `\$58,200`）并统一执行 `Script Action 11, 15 (Mission::Hunt)`，彻底消除单点螺旋出生偏差与 Patrol 巡逻不还击干扰（原版基准 A/B 验证 50/50 互换）。

---

## 二、分阶段研发路线图与验收状态

### Step 1：最小注入与只读感知原型（✅ 已完成并实机验收）
- **核心交付**：
  1. `tools/check_ares_hooks.py` 四路零碰撞校验（覆盖 `Ares.dll` 1,448 条 + `Ares.dll.inj` 1,488 条 + `cncnet5.dll` 60 条 + `cncnet5mo.dll` 29 条 = `3,025` 区间），并校验覆写字节不含相对跳转。
  2. `third_party/YRpp` + `CMake + Ninja (x86)` 构建基线（`/utf-8 /MT /Zp8`，关闭 `/GL`），VS 2026 x86 零警告编过。
  3. 8 个零碰撞 Hook 全部上线并通过 `Ares.dll`（`0x5FC37EF6`）实机自检（`126/126` 零误差一致，`BulletClass::Array` 在飞账本、负火力/破甲/99× 冻结壳/心控/超时空实机字段全部命中）。

### Step 2：双轨安全发令通路与防抢手机制（✅ 已完成并实机验收）
- **核心交付**：
  1. 升级为**双轨安全发令**：轨 1 静默直写靶 `SetTarget` + `ShouldLoseTargetNow = true`（支持 `OpportunityFire && !DeployToFire` 移动开火且零刹停/零闪烁/不丢路径）；轨 2 保留 `EventClass::OutList` 节流通道（`Count < 110`, `<= 20/frame`）；负火力/无敌壳改用静默 `CeaseFireSilent` 不刹停。
  2. 双入口人类指令监听（`Hook C1 0x006FFBE0` + `Hook C2 0x006FFE00`）拆分走位与集火意图（点射 `60f` / 停止 `45f` / 部署 `10f` / 其他 `45f` / `Ctrl+点击` 友军地面无限让权）。
  3. 原生 `CommandClass` 注册 `F7`（HUD 开关）、`F8`（`OFF / SEL / ALL` 三档循环）、`F9`（战场与求解器快照）。

### Step 3：智能交火算法 V1（✅ 已完成并实机验收，详见 [07-step3-v1-solver-implementation.md](07-step3-v1-solver-implementation.md)）
- **核心交付**：
  1. 零堆分配静态核心：`DamageMatrixCache`（`192 KB` 开放寻址哈希，Ares 3.0 直读 `Verses + PassiveAcquire`）、`UnitProfileCache`（全槽位载荷映射、`MinimumRange`、`OptOutAuto`、`IsSelfRootOnFire`）、`SpatialGrid`（`4 KB` L1 静态链表 `32×32` 网格）、`FireControlSolver`（四阶段零引擎内层循环求解器）。
  2. 覆盖分档 `AllocHP`（`AlreadyLethal` 防鞭尸）、`BulletClass::Array` 真实在飞账本（含孤儿弹丸）、铁幕/99× 冻结壳硬过滤、心控人质溯源悬赏 + 低权重不停火兜底、负火力静默停火、蓄力 `Gattling` 与超时空硬锁、炮塔转向成本与切靶迟滞。
- **首轮干净单变量 A/B 实测结果（零手动操作，94 vs 94 对称 `Hunt` 图）**：
  - **原版对照（`Managed=0`）**：双方拉锯 74 秒（`F=2225`）惨烈互换，终局仅剩 `2` 台残血 `PROME`（`\$4,800`，残存 **8.2%**）；
  - **智能火控（`Mode=2 ALL`）**：30 秒（`F=903`）完胜，终局残存 **`20 ABRM + 4 近满血 PROME`**（`\$39,600`，残存 **68.0%**，残存作战资产 **8.25×**）；
  - **性能**：单帧求解 **`20.3–91.7 μs`**（< 0.1 ms），`DamageMatrixCache` 命中率 **`99.9%`**，零崩溃无报错。（*当前阶段持续多场复测以排除偶然方差。*）

### Step 4：MO 特色机制 V2 与三方审计加固（✅ Step 4A / 4B / 4B.1 已实机验收；Step 4C 整合基线已编译待实机回归）
- **已完成交付**：
  1. **Step 4A / 4B / 4B.1**（详见 [09](09-v2-audit-review-and-solver-refactor.md)、[10](10-step4b-v2-hardening-and-special-channels.md)）：`src/solver/` 模块拆解、`64×64` L1 空间网格、预算制地形 LOS 与高地射程、多态容器（`Gunner` / `OpenTopped` / 驻军建筑）、Two-Stage Top-5 AOE 溅射与友伤惩罚、以及特种三通道（Channel C / M / T，含 `CRYO` / `COON` / `MIND` 专项适配）；300+ 单位压测稳态 `104~151 μs`。
  2. **Step 4C 三方审计择优整合**（详见 [11](11-v2-tri-audit-integration.md)）：基于 `ra2-decomp` / `Antares` / `rulesmo.ini.orig` 底层真值，完成 Tier 0 饱和、飞弹 `SpawnOwner` 保护、敞篷车全链路停火、AOE/MIND `MustClearCurrent` 解耦、1 帧 MIND 过载硬线、手动长程锁靶、双武器 Ares 3.0 真值对齐、每射手 2 槽 LOS 记忆 + `REARM` 穿透 `IsCloseEnough`、32 级高地 LUT 与轻量 `[SOLVER-JITTER]` 观测。
- **既定边界与后续可选**：
  - **`AircraftClass`**：51 种机场战机按既定产品决策维持原版逻辑，不新增专用分支（见 `10`）。
  - **外部配置 `smart_fire_overrides.ini`**：保留为后续按需扩展项。

### Step 5（可选扩展）：局部战术微操 V3
- **核心任务**：基于现有空间网格叠加威胁热力图，逐步按需开启残血后撤、长手装填期风筝（自动跳过 `IsSelfRootOnFire` 单位）、慢弹规避。
- **验收标准**：提供独立子开关，保证不破坏原有阵型且不与玩家编队移动指令冲突。
