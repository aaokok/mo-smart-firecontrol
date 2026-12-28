# 普通弹体从开火到扣血的二进制证据

> 文中的实现差异保留第二阶段取证时的状态。当前处理见 [P0 载荷与命中](../24-p0-ares-damage.md)和 [P1 引擎算术](../25-p1-engine-math.md)。

适用于这份 MO 3.3.6 沙箱，范围为已允许开火的普通正伤害、非强制受击、有限正倍率、常规 32 位数值。治疗、控制、EMP 等分支单独处理。[指令清单](engine-damage.csv)列出左闭右开区间。本文 G 和 A 分别表示下列模块的**首选 VA**，RVA 等于 VA 减基址。Ares 装入地址可变。

| 文件 | 首选基址 | SHA-256 |
| --- | --- | --- |
| gamemd.exe | 0x00400000 | `7b8a068535d6af06845edf95ae829b113d00c02909330e16f197426cd7db94b6` |
| Ares.dll | 0x10000000 | `93ce890f387a6c1b3240a2dd7b674f25fec5a0e96f0b0d0306796b2edf7b5b83` |
| Ares.dll.inj | — | `8877f21a2e4de10cb3612a4a97e801e057489b6a15d39bfd3706ea58c05ed5c4` |

**取证方法**　从 [MapClass](../../third_party/YRpp/MapClass.h) 的 `DamageArea` 和 `GetTotalDamage`、[HouseClass](../../third_party/YRpp/HouseClass.h) 的 `GetArmorMultiplier`、[采集器](../../src/bench/bench_damage.cpp)的引爆与扣血入口交叉追踪调用。Ares 按 .inj 的地址和导出名找到接管函数，再追踪返回地址。返回 0 走原指令，指定地址时从该处继续。按 [Syringe 的 REGISTERS](../../third_party/YRpp/Syringe.h)，上下文 +08、+0C、+10、+14、+18、+1C、+20、+24 分别对应 EDI、ESI、EBP、ESP、EBX、EDX、ECX、EAX。字段名由 [YRpp](../../third_party/YRpp/) 的对象布局、[类型枚举](../../third_party/YRpp/GeneralDefinitions.h)、Ares 读取的 INI 键和调用者共同标定。地址和常数来自本机 PE，源码名用来解释语义。

## 1. 数值精度与发射

下文 `T` 表示向零转整数。G 6BBFB7 以 300h 为掩码和值调用浮点控制例程。G 7CC052 将其转换为 RC=0C00h，G 7CBF41 执行 FLDCW。G 6BBFC9 调用 7C5EE4，将当时的控制字写入 822D80h。G 7C5F00 每次转换先比较当前控制字，如不同就重新载入，再 FISTP。PE 数据初值 0E7Fh 对应 53 位有效精度及向零舍入，[本轮采集](../bench/formula_hits.csv)的发射及受击校验行均直接读到 0E7Fh。SSE 和 x87 的舍入环境不能互相替代。

- G 6FE31C → A 1004A370，依据武器两个原版条件及可选扩展覆盖，清零发射值返回 G 6FE3DF，或继续至 G 6FE32F。
- G 6FE337 先 `fld qword [house+188h]`、`fmul qword [unit+160h]`、`fimul damage`。结果为 `T(所属方火力 × 单位火力 × 基础伤害)`。具有 FIREPOWER 时再取 `T(d × VeteranCombat)`，Rules+670h 为 double。G 6FE3E3 起按条件依次乘驻军、碉堡、敞篷倍率，Rules+F40h、F4Ch、F58h 均为 float，**每次乘完单独转整数**。G 6FE53F → A 1001ADE0 把当前 EDI 作为创建弹体的伤害参数传入。
- G 469A56 用 `imul edx,[esi+6Ch]`、`sar edx,8`，G 469A83 调用 G 489280。普通引爆值为 `(弹体 Health × DamageMultiplier) >> 8`。原版取乘积低 32 位并算术右移，[hit_damage.h](../../src/solver/hit_damage.h) 使用宽乘法与饱和，常规正值无溢出时一致。
- 晋升判定共用 G 74FF90 与 750010。老兵区间 [1,2)，精英为 ≥2。普通火力和加强护甲各检查单独的能力位，精英可继承老兵位。上述路径与 [live_damage.h](../../src/solver/live_damage.h) 的主干顺序相符。发射倍率链有多次浮点运算，逐位相等还取决于实际舍入环境。

## 2. 进入溅射候选表

G 4892DD 取 `R = T(CellSpread × 256)`。弹头 +124h 为 float，G 7E2224 的 float 常数为 256。爆点从引爆参数传入，中心目标当前所在坐标只是预测输入。

### 空中

G 489377 把所在格中心送入 G 578080 求地面高度。原版 G 4893BA 比较地面高度和爆点 Z，仅在后者更高时枚举空中对象。该指令被 .inj 的 `DamageArea_DamageAir` 接管。

- A 10052E60 在弹头 +1CCh 存扩展指针。A 10051927 清零 EAX，A 10051973 将扩展 +80h 初始化为 0。A 10052139 通过字符串 100A1748h 读取 `DamageAirThreshold` 到该字段。A 1002AD7D 从 General 读取 `DamageAirConsiderBridges` 到规则扩展 +111h。
- A 100533A0 算 `h = 爆点 Z − 格中心地面高`。若 `h ≥ 416`、格 +140h 的 100h 位有效且启用桥面修正，先减 416。随后 `cmp`、`cmovg`，仅 **h > DamageAirThreshold** 返回 G 4893C3，否则跳过空中枚举至 G 48955E。阈值为 −1 时地面高度差为零也可进入。
- G 4893C3 先以 `T(CellSpread)` 启动空中候选枚举。G 489416 从单位 +9Ch 取位置，对爆点求三维整数距离。G 489475 的 `jg` 在**折半之前**排除大于 R 的对象。G 4894B4 再算一次，把距离写入记录 +4。
- G 489A59 经虚表 +2Ch 判断类型等于 2，并经 +54h 判断 IsInAir，二者满足才把距离除 2 向零取整。类型 2 为 Aircraft，火箭飞行兵为类型 15 的 Infantry。G 489A91 对所有路径的最终距离再次应用 `d ≤ R`，之后通过虚表 +16Ch 进入受击。这里核实了减半的位置和对象，未完整复原空中空间索引的分桶。

### 地面及建筑

G 489592 先加 G 7E5160 的 double 常数 0.99，再转整数。G 4895B8、4895C7、4899BE 由 A 100531F0、10053250、10053270 接管。对于非负 CellSpread，地面格枚举上限 `n = min(256, T(CellSpread + 0.99))`。枚举格偏移的等价条件为

```text
u = abs(cell_dx), v = abs(cell_dy)
max(u,v) + floor(min(u,v) / 2) ≤ n
```

该式来自逐分支复写迭代器后的有限域穷举。A 100532AE 换圈，起点 (−1,−r)，A 100532CB 横向推进或镜像，A 1005331B 以 `~(2 × (r − |y|))` 为候选起点，视其与 −|y| 的差选相邻格或 `−r + floor(|y|/2)`。圈 0 到 256 共 175,789 个坐标，逐点圈号均与上式一致，无重复或缺漏。这是静态推导的计算复核，尚未对所有格逐一实机采样。

- G 4896BF 根据桥层取格上的对象链。G 4898A7 对地面非建筑使用虚表 +A4h 的目标坐标，计算三轴差后调用相同的近似开方。G 48976B 对建筑以**当前枚举格**为准。首格若爆点高差不超过 `2 × [89E870h]` 就取零，超过则三维距离减该门槛。其他格直接用格坐标求三维距离。该全局量的运行时数值未核定。
- G 4899DA → A 10053400 读取 `CellSpread.MaxAffect`，由 A 10052116 的 100A1730h 键写入扩展 +7Ch，A 10051A7E 默认 −1。负值直接放行。非负值 N 按同一对象指针分组，A 10053553 比较记录 +4 的距离，保留最近 N 条并清理余项，N=0 清掉全部。这一步在最终折半和受击之前。多格建筑可能有多条候选记录。

[共用预测器](../../src/solver/impact_forecast.h) 只检查中心与邻居的空地状态相同，且按每个对象一次计算。引擎有独立的空中高度门槛和地面格遍历，地面遍历仍可在空爆后发生。位置、桥面、可见性、建筑占格及命中次数均会影响差异。

### 三维距离的查表开方

G 41C380 对三轴平方求和，G 4CAC40 在零值直接返回零，正值先写为 float，再按无偏指数奇偶位和尾数高 13 位查表，低 10 位尾数被丢弃。G 4CAC99 读表首址 8650BCh，共 16,384 个 32 位尾数，G 41C3AC 跳至整数转换。地面 G 48991A 也调用同一开方例程。

下列公式可独立生成表的指纹。已与本地 PE 逐项对比，16,384 / 16,384 一致。代码只生成数学值用于复核，不保存表文件。

```python
from hashlib import sha256
from math import isqrt
from struct import pack

def mantissa(j):
    return isqrt((8192 + j % 8192) << (33 + (j >> 13))) - (1 << 23)

table_hash = sha256(b"".join(pack("<I", mantissa(j)) for j in range(16384)))
assert table_hash.hexdigest() == "0a03bb84ceab037ab48004c1bfb0156279a21e7c6fbc6089a052118bfe31a248"

def engine_distance(dx, dy, dz):
    s = dx*dx + dy*dy + dz*dz
    assert s <= 1 << 24
    k = max(0, s.bit_length() - 14)
    return isqrt((s >> k) << k)
```

当三轴平方和不超过 2²⁴ 时，整数可被 float 精确表示。查表保留输入最高 14 个有效二进制位，表内开方尾数向下截取，再取整即上式。例如 (129,0,0) 返回 128，(255,32,0) 返回 256。精确开方取整分别为 129 和 257，后一例在 R=256 时可改变入圈判定。更大的数值还需考虑输入转 float 所用的舍入模式。

## 3. 受击、护甲和免疫

进入普通步兵路径时，G 517FC1 → A 100539A0。非强制且已部署的步兵取 `T(d × Damage.Deployed)` 后跳到 G 517FF9，避开普通卧倒分支。A 10051FF9 将键 100A1618h 读入扩展 +30h，默认 1。普通卧倒正伤害由 G 517FD9 计算 `max(1,T(d × ProneDamage))`。G 518042 调用 Foot，G 4D742C 调用 Techno。

G 701914 → A 1004ACF0 记录是否正伤害，继续 G 701939。G 701952 调用 G 50BD30 的分类护甲取值。G 50BDC4 是从类型号减 3 开始的 38 字节索引表，G 50BDB0 是五项地址表。实际读取所属方 +34h 指向的国家类型。

| 类型号 | 分支 VA | 国家分类倍率字段，float |
| --- | --- | --- |
| InfantryType 16 | G 50BD56 | +100h |
| UnitType 40 | G 50BD64 | +104h |
| AircraftType 3 | G 50BD72 | +108h |
| BuildingType 7 | G 50BD80 | 类型 +E08h 的 BuildCat 为 5 即 Combat 时取 +110h，其他取 +10Ch |
| 其他 | G 50BDA5 | 返回 1 |

G 701957 以 `fmul qword [unit+158h]` 将分类倍率与单位护甲相乘，再 `fdivr` 用伤害除乘积。G 7019C4 只有 STRONGER 生效才再除 Rules+688h 的 double。G 7019D8 做保底。验证的运算顺序为

```text
d1 = T(d / (国家分类倍率 × 单位护甲))
d2 = STRONGER ? T(d1 / VeteranArmor) : d1
armored = max(1, d2)
```

此链未再除所属方通用 ArmorMultiplier。G 7019E3 检查 TypeImmune 并要求同型、同所属方。G 701B67 检查碉堡关联及弹头 +146h 的穿透标志。G 701BFE → A 1004A950 还处理以下分支。

- A 1004A974 按 2、1 两个晋升阈值分档。辐射、心灵武器、毒素分别读取原版免疫位和类型扩展中的老兵 / 精英位对 12Dh / 134h、132h / 139h、130h / 137h。老兵看第一位，精英两位取或。命中免疫条件时 A 1004AA57 返回 G 701C1C 清零。求解器当前读原版三种免疫，未读这些扩展位。
- A 1004AA5F 从射手或来源方取所属方，A 10051B70 检查伤害关系。同所属方若扩展 +4Ah 指明设置了 AffectsOwner，采用 +49h 的值，否则同阵营看原版 +179h 的 AffectsAllies，敌方看扩展 +48h 的 AffectsEnemies。拒绝时返回 G 701CC2 清零。当前 [在途估计](../../src/solver/battlefield_snapshot.cpp) 有盟友与敌方检查，缺少该所有者覆盖。
- 普通路径 A 1004AB45 返回 G 701DCC，G 701DF8 调用 Object。G 5F5390 还检查已有血量、输入为零及类型免疫。

## 4. 百分比伤害、衰减与截血

### Ares 的 RelativeDamage

G 5F53E5 → A 10053A80。当扩展 +E0h 启用时，A 10051C50 用对象类型选择带符号整数 p。A 100521A7 依次从 100A17C8h 等 INI 键读取开关及 Buildings、Aircraft、Infantry、Vehicles、Terrain 的比例到 +E4h、+E8h、+ECh、+F0h、+F4h。Unit 还可按其类型 +D96h、+D97h 改分到 Aircraft 或 Infantry。A 10051CB6 的两个有符号常数乘法和移位实现按 100 除并向零截断，常规正伤害为

```text
p < 0    d = T(当前 HP × (−p) / 100)
p > 0    d = T(最大 HP × p / 100)
p = 0    d = 0
```

这里替换掉护甲后的数值，保留原请求符号。之后仍经过衰减与 Verses。当前求解器没有这个覆盖。以本机 `rulesmo.ini.orig` 为例，明确启用的有 JudgementWH 与 HalfLifeWH，均不能仅靠基础伤害推算。

### GetTotalDamage

G 5F540F 将 ECX 伤害、EDX 弹头和栈上的护甲索引、距离送到 G 489180。以下只描述正值路径。用 `f32` 表示按当时环境存为 float，`d` 为上一节的受击值，`x` 为已处理折半的实际距离。

```text
B = f32(d)
E = f32(d × PercentAtMax)
R = T(CellSpread × 256)
b = d                                  若 B == E 或 R == 0
b = T(((B − E) × (R − x)) / R + E)     其他情况
v = T(max(0, b) × Verses[armor])
request = min(MaxDamage, v)
```

- G 4891C6 的 FILD、FST、FMUL、FSTP 分别落 B、E 两个 float，乘 E 的源仍是原整数。G 489206 至 489220 的 FSUB、FIMUL、FIDIV、FADD 连续在 x87 上完成，中间没有再存 float。G 489227 对 b 做非负钳制。[hit_damage.h](../../src/solver/hit_damage.h) 采用 float 中间式，可能在整数边界出现 1 点差异。例如给定 B=41、R=68、x=0、PercentAtMax 约 0.22，按 x87 上述顺序结果 41，按逐步 binary32 最邻近舍入为 40。[air_round 实测](../bench/formula_hits.csv)的 128 次正中均为 41，当前预测函数均为 40。
- 原版 G 48923D 的 `[wh+A0h+8×armor]` double 乘法被 G 489235 → A 10054230 接管。Ares 从 `[wh+1CCh]` 得到扩展，+24h 取表起点，`add ecx,ecx` 后按 ×8 寻址，等价于步长 16。A 10054254 为 FMUL qword，A 100772B0 的常用路径 FISTTP，结果写回上下文 EAX，跳回 G 489249 再按 Rules+16C8h 限制 MaxDamage。这与 [Ares 桥接](../../src/bridge/ares_interop.cpp) 的直接读取布局一致。
- G 5F5416 对 CanC4 关闭的建筑再取至少 1。G 5F5456 → A 10053A10 在正伤害且通过 A 10052590 的 Culling 条件时用当前 HP 覆盖。G 5F5498 按当前 HP 截断，G 5F5505 扣血。G 5F551D 起还有未爬行的 Cyborg 步兵在普通致死伤后恢复 `max(1,T(最大 HP × 0.25))` 并切换爬行状态的分支，常数见 G 7EF250。Culling 的全部等级条件和特殊存活均未实战覆盖。

## 5. 证据边界

以上只追踪指定二进制中的计算路径。表项和格圈号的验证为静态数值复核。实际命中需另查引爆位置、对象状态、候选枚举和最终扣血。诊断地图改变的规则仅用于识别分支。对一般主目标的正伤害样本完全吻合，也不能排除未触发的扩展机制。此轮未改求解器或参数。
