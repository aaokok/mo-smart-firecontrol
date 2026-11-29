# 联机排障与不同步（Desync）排查手册

## 1. 遇到 `Reconnection Error`（不同步）三步快速定位法

当联机测试弹出 `Yuri's Revenge has detected a desynchronization!` 时，请**双方都点“是”生成快照**，然后按以下顺序检查三份日志：

### 第一步：核对原版规则校验和（排除 INI / MOD 残留）
打开 `d:\心灵终结\debug\snapshot-<时间戳>\SYNC0.TXT`（主机为 `SYNC0.TXT`，客机为 `SYNC1.TXT`），检查第 265~272 行的规则校验和：

**MO 3.3.6 原版纯净基准校验和（已实测确认）：**
```text
Rules=8C3656F2
Art=29416188
AI=4D34BF39
```
- 如果任意一方与上述 3 个值不一致，说明该机器游戏目录残留了修改过的 `rulesmo.ini` / `artmo.ini` / `aimo.ini` / `expandmo*.mix`，必须先清理恢复纯净原版。

### 第二步：对比 `SYNC*.TXT` 中的 Houses 与首个分歧帧
查看 `SYNC0.TXT` 与 `SYNC1.TXT` 的差异项（可用 `diff` / VS Code 对比）：
1. **看 `CurrentFrame`**：若报错在 `Frame = F`，真正发生分歧的逻辑帧大约在 `F - MaxAhead`（例如 `259 - 42 = 217`）。
2. **看 `Houses` 段**：检查双方的 `Visionary`、`MapIsClear`、`PowerOutput`、`Balance` 是否对称。
   - **经典已踩坑案例（`test2.map` 第 259 帧不同步）**：
     - 现象：即便一次探针键都没按、自动火控关闭，双方一交火立刻不同步。
     - 证据：`SYNC0.TXT` 显示 `House[0]: Visionary=1, House[1]: Visionary=0`。
     - 根因：单人地图触发器 `TAction 16`（`Reveal All Map`）只对本机 `PlayerPtr` 调用 `Map.Map_Cell`，导致主机与客机视野状态不对称。
     - 修复：联机全图测试地图必须删除 `Action 16`，改用原版联机对称方案——给全部 5 阵营主基地（`GACNST`/`NACNST`/`YACNST`/`YACXST`/`FACNST`）配置 `SpySat=yes` + `FreeRadar=yes`（见 [tools/Game Map/test2_mp.map](../../tools/Game%20Map/test2_mp.map)）。
3. **看 `Random` 种子与 `Units` 段**：
   - 若 `Random` 种子先分歧 -> 排查是否有代码在仅本机路径误调了带 RNG 的引擎函数（如 `GetROF`、`GreatestThreat`）。
   - 若某单位的 `Target` 先分歧 -> 检查 [SmartFireControl.log](file:///d:/心灵终结/SmartFireControl.log) 确认双方是否都加载了**同一版本** `SmartFireControl.dll`（核对 `[DLL]` / `[HANDSHAKE]` 与 `Shift+F12` 回包）。

### 第三步：核对 `SmartFireControl.log` 联机遥测
打开双方的 `d:\心灵终结\SmartFireControl.log`，重点看 `[MP-B3][NET]` 行：
```text
[MP-B3][NET] F=1500 Mode=3(LAN) MaxAhead=21 SendRate=7 OutList=0(Peak=13) DoList=3(Peak=19) | TX(R=88 C=7 Dedup=19 Cap=0) RX(R=86 C=7 St=1 Drop=2 Bad=0)
```
健康指标检查：
- `Bad=0`：必须恒为 `0`（若非 0 说明协议版本不匹配或包损坏）。
- `PeakOutList < 96`：若长期接近 96 且 `Cap`（限流跳过）快速增长，可适当提高 `FireControlSolver::kSolveIntervalFrames`（如 4 -> 6）或微调 `kMaxRetargetPerFrame`。
- `Drop`（拦截计数）：少量非 0 属于正常且健康的现象（例如敌人在 21 帧网络飞行途中被打爆、无敌壳提前消散，双端确定性同步拦截）。
- 双方 `RX(R=..., C=..., Drop=...)` 在同一帧号上应当**完全相等**。

---

## 2. 常见已知坑位速查

| 现象 | 原因 | 解决方案 |
| :--- | :--- | :--- |
| 按 `F10` 游戏画面卡死，鼠标点一下才恢复 | Windows 把 `F10` 当作 `WM_SYSKEYDOWN` 系统菜单激活键 | **永远不要绑定裸 `F10`**；同步自检键已改为 `Shift+F12` |
| 联机自定义全图测试图一交火就不同步 | 地图使用了单人触发 `Action 16 (Reveal All Map)` | 改用 `SpySat=yes` 全阵营基地开全图（参考 `test2_mp.map`） |
| 仅一方装了 DLL 联机立刻不同步 | Route B3 需要双方及观战者运行同一份 DLL 才能解析 `0xF2`/`0xF3` 包 | 确保房间内**所有玩家和 OB** 都安装了相同时间戳的 `SmartFireControl.dll`；需要做“开 vs 不开”测试时，双方都装 DLL，一方按 `F8` 开启、另一方保持 `Off` 即可 |
| `GameMode` 在 `Scenario_Start` 时打印 `4` 而非 `3(LAN)` | 引擎在 `Scenario_Start` 时尚未跑完 `Create_Connections` | 联机模式判断与默认 `Off` 初始化必须放在 Hook A 首个逻辑帧，不可依赖 `Scenario_Start` 时的 `GameMode` |
| `tools/check_ares_hooks.py` 漏检 `cncnet5.dll` 补丁 | `cncnet5.dll` `.patch` 节第 60 项为 0 长度占位 | 脚本已修复跳过 0 长度项，确保全部 67 条补丁全量校验 |

---

## 3. 比赛对照实战测试清单（推荐流程）

### 阶段 A：基础同步校验（2 分钟）
1. 双方（及 OB，如有）安装同一份 `SmartFireControl.dll`（确认 SHA256 或 `Timestamp` 一致）。
2. 进入 `Test2 MP (Sync All-Reveal)` 或官方 1v1 联机地图。
3. 开局确认双方左上角均显示 `智能火控 [联机B3·关闭 | 延迟:xxf]`。
4. 任意一方按 `Shift+F12`，确认双方屏幕均弹出 `[智能火控 B3] 同步检测#1 OK`。

### 阶段 B：一方开 vs 一方不开（ON vs OFF 对照）
1. 仅 A 方按 `F8` 切到 `[仅选中单位]` 或 `[全军自动]`；确认 B 方和 OB 均收到广播 `[智能火控] P0(...) 切换火控 -> [全军自动]`。
2. 实战测试以下高频微操场景：
   - **移动集火 / 走 A 拉扯**：天启、犀牛、磁能等单位边走边打，确认不停步、无红框闪烁、自动分散不鞭尸。
   - **手动集火优先**：玩家右键强点指定目标，确认火控让权不抢目标；按 `S` 急停不乱打。
   - **特殊机制熔断**：`SUPR`（负火力反转治疗）、铁幕 / `SIEG` 99 倍无敌壳、尤里/心控过载、悬崖高低地遮挡。
3. 打完至结算界面，确认 0 `Reconnection Error`。

### 阶段 C：双方全开（BOTH ON 强压测试）
1. 双方均按 `F8` 切到 `[全军自动]`，进行大规模混编团战。
2. 按 `Shift+F7` 展开详细 HUD，观察 `队列`（`OutList`）、`限流`（`Cap`）与单帧求解耗时（`us`）。
3. 对局结束后收集双方 `SmartFireControl.log` 核对 `RX` 计数一致性与峰值延迟。
