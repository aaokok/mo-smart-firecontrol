# 04. Step 5 局部战术微操（V3）预研设计

> **状态**：架构预研（未实施）。面向 MO 3.3.6（YR 1.001 + Ares 3.0），复用现有 10 Hook 与 `sfc_sim.exe`。

---

## 一、定位与 5 条铁律

V1/V2 仅写炮塔目标（`TarCom`）；**V3** 首次引入“短缰绳局部战术反射（Short-Leash Micro）”，严守五条铁律：
1. **短缰绳微位移**：单次位移仅限 **1–4 格**局部邻域，累计偏离交战锚点 ≤ 5 格，禁止长距寻路。
2. **双轨玩家意图隔离**：在 `FireControlState` 拆分 `ManualMoveUntilFrame` 与 `ManualAttackUntilFrame`。玩家点 `Move` 允许 V2 换靶，但冷却窗（~75 帧 + `MaxAhead`）内禁止 V3 位移；`AttackMove/Stop/Deploy/Enter/PlanningPath` 均压制 V3。
3. **零新增 Hook、零堆分配、零 RNG 污染**：完全复用现有 Hook，不硬编码 `Ares.dll` RVA，不调用触碰同步 RNG 的函数。
4. **独立开关 + 默认保守**：5A（慢弹规避）、5B（残血后撤）、5C（装填风筝）各自独立 INI 开关，受总模式门控，联机默认全关。
5. **影子模式先行（`ShadowOnly=1`）**：先只读评估与遥测统计，验证耗时与误触发后再灰度放行发令。

---

## 二、前置地基依赖

编码前须先闭环 [03-active-backlog.md](03-active-backlog.md) 的三项地基：
- **`H-1` 同步人工指令代次**：防止联机 `MaxAhead` 期间旧位移包覆盖玩家新走位。
- **`H-3` 分离在途表**：避免切靶（`F2`）、停火（`F3`）与微操位移（预留 `F6`，`0xF5` 已被 B3 v2 `Capability` 占用）共槽覆写。
- **`Hook C1` 移动让权记录**：补录 `RecordHumanMove()` 写入 `ManualMoveUntilFrame`。

---

## 三、引擎底层核验要点

- **只读地形检测安全**：`CellClass::Is_Clear_To_Move` 为纯只读（零 RNG/副作用，~25–50 ns）；`CellClass::RadLevel` 可直读以避辐射坑；空中 `Jumpjet` 须规避同格空中友军防止互踢。
- **`FootClass::Assign_Destination` 关键陷阱**：若 `LocomotorTarget != nullptr`（磁电/牵引武器工作中），下达移动令会触发 `ReleaseLocomotor(true)` 摔落目标 → **必须硬跳过**。此外，立项前需补验 `Mission_Move` 对 `TarCom` 与 `AttackMove` 终点的保留行为。
- **慢弹落点预测**：`Arcing` / `Inaccurate` / `ROT==0` 弹丸的 `TargetCoords` 已锁定，可由速度/重力纯数学估算剩余飞行帧；制导追踪 AOE 弹（`ROT>0 && Spread>=1.0`）触发周边友军径向散开。

---

## 四、MO 3.3.6 单位适配矩阵

| 类别 | 判定依据与代表单位 | V3 策略 |
| :--- | :--- | :--- |
| **硬禁移动（全跳过）** | `Teleporter` / Teleport（`CLEG`/`SIEG`/`CMIN` 等 9 种，防瞬移定身）；持续时空照射中；`Tunnel` 掘地（4 种）；`DeployToFire` / `DeploysInto` / 正在部署；`LocomotorTarget != null`；EMP/失能/司机阵亡/车内/碉堡内；开火自定身（`ROADR`）及 `SpeedMultiplier <= 0.05`；蓄力中盖特林（`CRYO`/`PROME`）；机场战机、子机、自爆、矿车、工程师、规划路径单位 | **5A/5B/5C 全部跳过** |
| **无炮塔慢转体** | `!Turret && ROT <= 4`（36 种：`EMPR`/`MIND`/`DRED` 等） | 禁 5C 风筝；仅开 5A/5B |
| **`Jumpjet` 悬浮** | 52 种（`COMA`/`THOR`/`JUMPJET` 等） | 忽略地面障碍与辐射，排斥空中友军重格 |
| **海军 / 气垫 / 两栖** | 按真实 `SpeedType`、`MovementZone`、`Zone` 调用 `IsClearToMove` | 防跨区选非法格 |
| **`OpportunityFire=yes`** | 113 种主力（`ABRM`/`MAMM`/`THOR`/`COMA` 等） | 5B/5C 优先单位，边移边保留 `TarCom` 输出 |
| **廉价炮灰** | `Cost < 700` 且未晋升常规步兵/轻甲 | 禁 5B 后撤（防堵死后排）；仅 5A 超大 AOE 有限散开 |

---

## 五、两级混合场与三大子模块

1. **数据结构（静态额外内存 ~32–48 KB）**：
   - **粗粒度威胁图（`CoarseThreatMap`，16–32 KB）**：复用 `64×64` 网格，Step 1 顺手写入敌军射程威胁（< 10 μs）。
   - **动态危险源表（`HazardZone[32]`，~1.5 KB）**：Step 0 扫 `BulletClass::Array` 时顺手收集高危慢弹（`Dmg >= 80` 或 `Spread >= 1.0`，剩余帧单机 `12..120`、联机 `> MaxAhead+18`）与近身自爆车。
   - **按需局部采样**：每周期最多评估 12 单位、发令 **4–6 单位**（严控次帧引擎 A* 寻路尖峰）。按 8 方向 × 2 半径（1.5/3 格）筛选 `IsClearToMove` 合法格，综合扣减危险源、局部敌火、辐射、友军拥挤度与步长成本。
2. **三子模块（按优先级）**：
   - **5A `MicroDodge`**：落入 `HazardZone` 时向低威胁方向移 1–3 格脱圈（冷却 14 帧）。
   - **5B `MicroRetreat`**：高价值/晋升单位 `HP < 35%`（退出 `> 55%`）且邻格威胁明显下降时短距后撤（锚点 ≤ 5 格，被包围则原地拼命，冷却 24 帧）。
   - **5C `MicroKite`**：仅限非自定身/有炮塔/非部署且射程领先 ≥ 1.5 格的高速单位；`OpportunityFire` 保持 `[0.82, 0.94]×MaxRange` 滑步，非移动开火单位仅在 `Rearm >= 25` 滑步、`<= 9` 前停稳（冷却 22 帧）。
3. **联机 B3 协议预留（`0xF6 SilentMicroMove`，`0xF5` 已由 B3 v2 `Capability` 占用）**：
   - 复用 10 字节 `Archive (0x1E)`：`Whom1=(0xF6, unitUid)`，`Whom2.m_ID=(humanGen12 << 20) | (cellX10 << 10) | cellY10`（覆盖 512×512 地图并携带 12-bit 人工代次），`Whom2.m_RTTI` 存原因码与 `keepTar`；每发送帧限 4 包且要求 `OutList.Count < 88`。

---

## 六、分阶段实施路线

1. **5.0 地基**：闭环 `H-1` / `H-3` / `Hook C1` 走位记录，补验 `BulletClass::AI` 与 `Mission_Move`。
2. **5.1 影子模式**：落地 `MicroCapBits`、混合场与 `ShadowOnly=1`，验证增量耗时 < 50 μs、特殊单位零误触、全帧 p99 无退化。
3. **5.2 → 5.4 灰度上线**：按 `5A 慢弹规避` → `5B 残血后撤` → `5C 长手风筝` 逐项在真实 MO 3.3.6 验收，再评估接入联机 `0xF6`。
