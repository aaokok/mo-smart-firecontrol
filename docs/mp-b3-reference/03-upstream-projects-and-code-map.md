# 上游开源项目清单与引擎关键源码定位

本仓库的 `references/` 目录在 `.gitignore` 中被忽略（体积 ~70 MB，不纳入 Git 提交）。本文档汇总了联机同步开发与排障所依赖的全部开源项目、社区资料、关键源码路径及本地还原方法，供后续查修与二次开发随时检索。

---

## 1. 本地 `references/` 五大核心只读参考仓

| 本地目录 | 上游 Git 仓库 | 锁定版本 / Commit | 联机开发核心用途 |
| :--- | :--- | :--- | :--- |
| `references/YRpp/` | https://github.com/Phobos-developers/YRpp | `phobos-dev` @ `166878e` | `EventClass`、`SessionClass`、`HouseClass`、`TechnoClass`、`TargetClass`、`QueueClass`、`Syringe.h` 等完整 x86 内存布局（项目实际编译依赖已锁定在 `third_party/YRpp/`） |
| `references/ra2-decomp/` | https://github.com/gibbo101/ra2-decomp | `main` @ `4783421` | `gamemd.exe` 1.001 字节匹配 C++ 反编译源码——排查联机帧同步、`EventClass::Execute`、`Queue_AI`、`MaxAhead`、地图触发器不同步问题的终极权威参考 |
| `references/Antares/` | https://github.com/Phobos-developers/Antares | `master` @ `792ead3` | 闭源 Ares 3.0p1 开源重构参考——核查 Ares `AttachEffect`、自定义护甲 `Verses`、EMP、`PassiveAcquire` 与 `EventClass` 相关 Hook 偏移 |
| `references/yrpp-spawner/` | https://github.com/CnCNet/yrpp-spawner | `master` @ `3b56c3e` | CnCNet 官方无 Phobos 的轻量级 `YRpp + Syringe` 注入 DLL 范本——学习联机 Spawner、`cncnet5.dll` 兼容策略、x86 `/MT /Zp8` 编译基线 |
| `references/SyringeEx/` | https://github.com/Phobos-developers/SyringeEx | `master` @ `7dbb780` | Syringe 注入器源码——查阅 `SyringeHandshake`、`.syhks00` 补丁长度与 `Syringe 0.7.3.0 mo` 指令重定位规则 |

### 新机器一键恢复 `references/` 命令（PowerShell）
```powershell
mkdir references -Force; cd references
git clone --depth 1 https://github.com/Phobos-developers/YRpp.git
git clone --depth 1 https://github.com/Phobos-developers/Antares.git
git clone --depth 1 https://github.com/gibbo101/ra2-decomp.git
git clone --depth 1 https://github.com/Phobos-developers/SyringeEx.git
git clone --depth 1 https://github.com/CnCNet/yrpp-spawner.git
```

---

## 2. 其他值得参考的开源项目与社区文档（在线检索）

| 项目 / 文档 | 地址 | 参考价值 |
| :--- | :--- | :--- |
| **CnCNet YR Client / Spawner 生态** | https://github.com/CnCNet/yrpp-spawner <br> https://github.com/CnCNet/xna-cncnet-client | 了解 `spawn.ini`、`spawnmap.ini`、LAN / Tunnel 协议参数、`FrameSendRate` 与联机房间启动流程 |
| **Phobos（仅查逆向文档，不作编译依赖）** | https://github.com/Phobos-developers/Phobos | 查阅社区成熟的 `YRpp` Hook 示例与事件扩展思路（注意：MO 3.3.6 **不含 Phobos**，绝不可直接引入 Phobos ABI） |
| **Ares 官方文档** | https://ares-developers.github.io/Ares-docs/ | 查阅 MO 3.3.6 使用的 Ares 3.0 规则标签（`AttachEffect`、`ArmorTypes`、`Versus`、`EMP`、`DisableWeapons`） |
| **ModEnc（YR 引擎逆向百科）** | https://modenc.renegadeprojects.com/ | 查阅 YR 1.001 经典引擎行为、触发器动作编号（如 `TAction 16`）、地图 INI 机制 |
| **Mental Omega 官方 Wiki** | https://mentalomega.com/ | 查阅 MO 3.3.6 阵营子单位、特殊武器与机制（如 `SUPR` 反转、`CRYO` 冰冻、`MIND` 无限心控） |

---

## 3. 联机帧同步与排障高频源码坐标（`ra2-decomp` / `YRpp`）

后续如果需要修改网络协议、排查不同步或调整 Hook 点，可直接跳转到以下精确位置：

### A. 网络事件、帧同步队列与 `MaxAhead`
- `references/ra2-decomp/src/event.cpp`
  - `EventClass::EventLength[]`：各 `EventType` 线协议字节长度表（确认 `EventType::Archive = 0x1E` 固定为 `10` 字节）
  - `EventClass::Execute`（`0x004C6CB0`）：所有联机事件的确定性执行总入口（`Hook E` 挂载点）
  - `case EventType::Archive`：原版调用 `Whom1.As_Techno()`，当 `m_RTTI != 0x34` 时返回 `nullptr` 直接跳过
- `references/ra2-decomp/src/queue.cpp`
  - `Queue_AI()`：处理 `OutList -> 打包发网 -> 收包解压 -> DoList -> Execute_DoList` 全流程
  - `Compute_CRC()` & `Execute_DoList()`：每帧计算 `CurrentFrameCRC`，发现不同步时调用 `Print_CRCs_Current_Player` 输出 `SYNC*.TXT`
  - `Response_Time` / `MaxAhead` 动态调整逻辑（实测局域网从 42 帧自动收敛至 21 帧）
- `third_party/YRpp/EventClass.h`
  - `EventClass::OutList`（`0x00A802C8`，容量 `128`）、`EventClass::DoList`（`0x008B41F8`，容量 `16384`）
  - `EventClass::LatestFramesCRC`（`0x00B04474`）、`EventClass::CurrentFrameCRC`（`0x00AC51FC`）
- `third_party/YRpp/SessionClass.h`
  - `GameMode`、`CommProtocol`、`MaxAhead`、`FrameSendRate`、`IsSingleplayer()`、`IsMultiplayer()`

### B. 视野、开全图与不同步陷阱
- `references/ra2-decomp/src/taction.cpp:1035-1049`
  - `TAction_REVEAL_ALL`（Action 16）：仅对本机 `PlayerPtr` 置位并调用 `Map.Map_Cell`，联机使用必不同步
- `references/ra2-decomp/src/house.cpp:6616-6628` & `references/ra2-decomp/src/map.cpp:5730-5773`
  - `SpySat=yes` 触发 `Map.Reveal(this)`：所有客户端对所有有 `SpySat` 的阵营对称置位 `MapIsClear`，仅对本机 `PlayerPtr` 清黑幕，联机 100% 同步

### C. 战斗、索敌与指令接口
- `references/ra2-decomp/src/techno.cpp`
  - `TechnoClass::Player_Assign_Mission`（`0x006FFBE0`，`Hook C1`）
  - `TechnoClass::Clicked_Event`（`0x006FFE00`，`Hook C2`）
  - `TechnoClass::Select_Weapon`（`0x006F3330`，纯只读）
  - `TechnoClass::Can_Fire` / `GetFireError`（`0x006FC0B0`，纯只读；注意 `REARM`/`BUSY` 早于 `In_Range` 和悬崖 LOS 返回）
  - `TechnoClass::Get_ROF`（**调用 RNG，严禁本机调用**）
- `references/ra2-decomp/src/capturemanager.cpp` & `temporal.cpp`
  - `Can_Capture` / `Can_Warp_Target`（纯只读无 RNG；仅 `Overload_Damage` 和 `Free_Random` 用 RNG）

### D. 本项目配套技术文档（`docs/`）
- [docs/02-architecture-design.md](../02-architecture-design.md)：整体插件架构与双轨设计
- [docs/03-algorithm-design.md](../03-algorithm-design.md)：V2 四通道贪心求解算法规范
- [docs/05-mo-hidden-mechanics-catalog.md](../05-mo-hidden-mechanics-catalog.md)：MO 3.3.6 隐藏机制大全（反转火力、无敌壳、冰冻、心控、Ares 护甲）
- [docs/06-source-verification-notes.md](../06-source-verification-notes.md)：Ares 3.0 (`0x5FC37EF6`) 侵入槽偏移与 ABI 安全实测记录
