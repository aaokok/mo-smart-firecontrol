# Ares 3.0 分裂弹的选点、抽取和子弹创建

> 文中的实现差异保留第二阶段取证时的状态。当前处理见 [P0 载荷与命中](../24-p0-ares-damage.md)和 [P1 引擎算术](../25-p1-engine-math.md)。

**裁定**　分裂弹的随机选点可以从本机 Ares 直接还原。原目标仍在、射手不在候选池时，现有求解器的期望式有依据。候选集合、子弹落点和母弹和子弹均有伤害配置的武器仍须单独处理。尤其是 URAGAN 的母弹伤害为 25，超出了求解器识别子弹载荷的上限 15。

## 版本与复核入口

[指令索引](ares-splits.csv)使用首选 VA，包含起点、排除终点。下文地址除明确写 VA 外均是模块 RVA。只读分析使用沙箱文件的 x86 代码和 PE 导出表，未改动游戏或火控。

| 文件 | 首选基址 | SHA-256 |
| --- | --- | --- |
| Ares.dll | 0x10000000 | 93ce890f387a6c1b3240a2dd7b674f25fec5a0e96f0b0d0306796b2edf7b5b83 |
| gamemd.exe | 0x00400000 | 7b8a068535d6af06845edf95ae829b113d00c02909330e16f197426cd7db94b6 |
| Ares.dll.inj | 挂点表 | 8877f21a2e4de10cb3612a4a97e801e057489b6a15d39bfd3706ea58c05ed5c4 |
| rulesmo.ini.orig | MO 3.3.6 本地规则副本 | 8607e14e36a3bfeef16427f739123605baa92d094b8370a5f47253dfda29b747 |

挂点表第 244–246 行把原版 VA 0x469EBA、0x468EB9、0x468FFA 分别对应到 Ares 导出 BulletClass_DetonateAt_Splits、BulletClass_Fire_SplitsA 和 BulletClass_Fire_SplitsB。三者 RVA 为 0x1A090、0x1A7E0、0x1A810。共同谓词 0x193A0 是母弹类型的 Airburst 或扩展字段 Splits。引爆还要求 AirburstWeapon 非空。Ares 返回原版 VA 0x46A290，越过原版空爆代码，不能再算第二次。见 SPL01–06。

**偏移交叉核对**　以本库 [YRpp](../../third_party/YRpp/) 头文件在 MSVC x86、/Zp8 下编译 30 个 offsetof 静态断言，均通过。四个虚调用的编译结果分别为 +0x48 GetCoords、+0x54 IsInAir、+0x58 GetCenterCoords、+0x1F0 MoveTo。字段名对应 [BulletClass](../../third_party/YRpp/BulletClass.h)、[BulletTypeClass](../../third_party/YRpp/BulletTypeClass.h)、[WeaponTypeClass](../../third_party/YRpp/WeaponTypeClass.h)、[ObjectClass](../../third_party/YRpp/ObjectClass.h)、[TechnoClass](../../third_party/YRpp/TechnoClass.h)、[HouseClass](../../third_party/YRpp/HouseClass.h)、[WarheadTypeClass](../../third_party/YRpp/WarheadTypeClass.h) 和 [ScenarioClass](../../third_party/YRpp/ScenarioClass.h)。下列扩展偏移由 Ares 自身的初始化、加载和消费指令认定。

| 所属对象 | 字段偏移 | 直接证据 |
| --- | --- | --- |
| 弹体类型 +0x2C4 所指扩展 | +0x1C Splits，+0x1D RetargetSelf，+0x20 双精度 RetargetAccuracy | 0x19326 将 0x0100 写入两字节，按小端顺序默认关闭分裂、允许抽到射手。0x19317 将 0.0 写入精度。0x19451 起按键名加载。SPL07–10 |
| 同一扩展 | +0x28 AirburstSpread，+0x30 AroundTarget，+0x31 已指定标记 | +0x28 初始为 1.5。配置值存在时 +0x31 置 1，未指定时读 Splits。SPL07、10、11、15 |
| 子弹头 +0x1CC 所指扩展 | +0x48 AffectsEnemies，+0x49 AffectsOwner，+0x4A 已指定标记 | 默认允许敌方，未指定本方覆盖。0x5200C 和 0x5201F 的键名与 0x51B70 的分支吻合。SPL12–14、21 |

0x1945F 调用浮点加载函数，沿 0x0EB00 → 0x08E90 → 0x76B60 解析双精度数。含百分号时乘以 0.01，因而 50% 和 0.5 在此等价。见 SPL55–57。

## 先确定搜索中心和候选

1. 从母弹 +0xAC 取类型，从类型 +0x2B0 取子武器，+0x2AC 取 K = Cluster。AroundTarget 有效且母弹 +0x10C 的目标指针存在时取目标的 GetCoords，否则取母弹自己的 GetCoords。SPL15–18。
2. Splits 分支从原版 VA 0xA8EC78 的 TechnoClass 数组遍历。对象必须在战场内 IsInPlayfield（+0x3D5），在地图上 IsOnMap（+0x74），生命 Health（+0x6C）大于零。RetargetSelf 关闭时剔除发射者。此处没有额外的玩家可见性、武装建筑、铁幕、克制倍率或 IsAlive 条件。SPL19–20。
3. 用**子武器**的 Warhead（+0xAC）做阵营判断。射手的所属方与候选的所属方指针相同时，显式 AffectsOwner 优先，否则取原版 AffectsAllies（+0x179）。同索引或射手方 Allies 位图含候选方时也取 AffectsAllies。其余走 AffectsEnemies。射手方、候选对象或弹头指针为空时，阵营函数直接放行。SPL21。
4. 0x1A411 调用候选 GetCoords。三轴差的平方相加后开方，0x1A46F 的 fcompi 和 0x1A473 的 jbe 排除距离大于或等于 1280 的候选。恰好五格在范围外。子弹类型 AA（+0x2A4）为假且候选 IsInAir 时也剔除。此段没有读 AG。SPL22–26。
5. 真实候选数 N 小于 K 时，中心的 X、Y 分别向零取整除以 256，再各加一次闭区间 [−3, 3] 的随机整数。每次从中心格重新取偏移。按 x + 512y 查地图格，索引越界或空指针使用 InvalidCell。允许重复格，补足至 K 个槽位。SPL17、27–29。

普通 Airburst 且未启用 Splits 时走另一支。它按二维地图格距离平方小于等于 AirburstSpread² 收集有效格，用格数替换 K，然后依次向各格创建子弹。默认半径 1.5 时，地图内部是九格。它不走下述随机抽取。SPL18、30、51–54。

## 每枚子弹怎样确定目标

以下伪代码保留读目标、重抽、删除和创建的顺序。R(a,b) 调用场景随机对象的闭区间整数函数，U() 取 R(1, 2147483647) × 2⁻³¹。RVA 0x0AC70 转至原版 RVA 0x25C7E0。SPL30–35、42、47–50。

~~~text
重复 K 次
    t = 母弹当前目标
    如果 t 为空，或 U() > RetargetAccuracy
        i = R(0, 池长 - 1)
        如果 池[i] 是发射者，且 U() > 0.5
            i = R(0, 池长 - 1)
        t = 池[i]
        池[i] = 池尾
        池长减一
    若 t 非空则尝试创建子弹
    若创建成功则另取 R(0,31) 生成初始方向，并调用 MoveTo
~~~

- **锁定绕过候选过滤**。0x1A603 的 jbe 直接去 0x1A69F，不删除候选。因此锁定可以反复指向原目标，即便该目标不能进入候选池。原目标是有效格子指针时也可锁定。目标指针为空时连锁定随机数都不取。
- **普通抽取不放回**。射手重抽使用同一个未缩减的池，最多一次，仍可能抽回射手。只移除最终抽中的槽位。补位格可因重复入池而被多次选中。
- **抽取次数是尝试数**。创建失败不补发。生成方向和其他引擎调用也可能消耗随机数。重放时仅模拟候选抽签不足以逐弹复现。

### 期望值的适用条件

若原目标一直存在、候选中无射手，且将随机调用视作独立均匀抽样，令 M = max(K,N)，p 为锁定概率，则每个唯一真实候选的普通抽取期望为 K(1−p)/M。原目标还要加 Kp，只有原目标本身在候选中才可再加普通抽取项。若原目标为空，锁定概率为零。对 0 到 1 的有限配置值 a，在上述均匀近似下，p = min(2³¹−1, floor(a × 2³¹)) / (2³¹−1)。代码直接比较离散浮点样本，没有把 a 当作子弹数去取整。

若射手也在当前 m 个槽中，记 r = P(U > 0.5)。一次普通抽取选中射手的条件概率变为 (1−r)/m + r/m²，选中某个其他唯一槽的概率为 1/m + r/m²。射手被删后恢复等概率。此式是基于指令流程的概率推导，未验证随机序列的统计独立性。

### 子弹伤害和坐标

0x1924A 直接传子武器 +0xA4 的 Damage，经原版 RVA 0x6B050 → 0x664C0 写入子弹 Health，DamageMultiplier 初始化为 256。此处没有再乘母弹火力倍率。+0x15C 的射程单独处理。SPL35–41。

0x1A742 把母弹 Location（+0x9C）作为发射点。子弹虚表 VA 0x7E46E4 的 +0x1F0 槽为 VA 0x468670。原版先保存初速度与发射点，再对选中对象调用 GetCenterCoords 初始化 TargetCoords。候选球心、发射点、初始瞄准点和最终落点是四个量，不能用其中一个替代其余三个。SPL42–46。

可直接复读的 Ares 小端双精度常量如下。

| RVA | 数值 | 用途 |
| --- | ---: | --- |
| 0x97DB0 | 1280 | 三维候选半径 |
| 0x954C8 | 2⁻³¹ | 精度样本缩放 |
| 0x95EC0 | 0.5 | 射手重抽判据 |
| 0x9E578 | 0.01 | 百分数转换 |
| 0x97AE8 | 1.5 | 普通空爆默认半径 |
| 0x97DA8 | 0.99 | 普通空爆遍历框的半径取整前增量 |

## 沙箱验证与边界

复核种子 529691503、关闭火控的五个 formula28_split_ 归档。地图仅在分组间切换 SeitaadMissileP 的 RetargetAccuracy 和 SeitaadMissileFragWH 的 AffectsEnemies。按 bench_damage.csv 中同帧、同一非零射手、仅一次母弹引爆、原目标 ID 保留、恰有 12 枚伤害 80 的对应子弹发射分组。原目标计数按子弹发射时的 ID。每档只有一个种子，以下用于区分分支。

| 归档后缀 | 精度 | 允许敌方 | 母弹组 | 瞄准原目标 / 子弹总数 | 瞄准任一已登记单位 |
| --- | ---: | --- | ---: | ---: | ---: |
| zero | 0 | 是 | 44 | 25 / 528 | 480 |
| half | 0.5 | 是 | 59 | 396 / 708 | 608 |
| one | 1 | 是 | 66 | 792 / 792 | 792 |
| block | 0 | 否 | 75 | 0 / 900 | 0 |
| lock | 1 | 否 | 77 | 924 / 924 | 924 |

五档合计 321 组均未出现同一母弹重复抽中同一个非中心单位 ID。block 和 lock 说明锁定可以绕过子弹头的敌方候选过滤。此处只观测子弹创建时的目标，不能据此认定造成伤害。[采集器](../../src/bench/bench_damage.cpp)只登记 TechnoClass 的 ID，目标 0 还可能是格子。射手重抽、五格边界、格子补位分布、各阵营组合和非分裂空爆尚未逐项做隔离实测。

独立的 formula28_uragan 关闭组使用种子 314159，按同帧同射手关联母弹与子弹。4 枚 25 点 UraganPunchesP 均引爆，未记录到母弹扣血。每枚均创建 2 枚 65 点 UraganP。8 枚子弹中 7 枚沿用母弹目标，8 枚都有正伤害。按子弹 ID、引爆上下文和子弹头匹配，19 条实际扣血共 1,405 HP，其中子弹各自瞄准对象损失 726 HP，其他对象损失 679 HP。仅凭这一局不能断言该武器每次母弹都无伤害，也不能将 1,405 HP 当作求解器的预测误差。

## 和当前求解器的差异

- [ImpactForecast](../../src/solver/impact_forecast.h)的严格三维半径、AA 和无射手时的期望有二进制依据。[战场快照](../../src/solver/battlefield_snapshot.cpp)过滤不可见、无武装建筑和无敌目标等单位，候选数可能偏小。实际选点时刻与快照也可能不同。现有期望未区分 AffectsOwner 和 RetargetSelf。
- [读取扩展](../../src/solver/live_payload.h)使用规则 INI 和五个 ID 回退。按本地规则副本逐段去除分号注释后计数，94 个指定 AirburstWeapon 的弹体中，88 个走普通空爆，6 个启用 Splits。第六个是 UraganPunchesP。它未指定 AroundTarget，由 Splits 推得真。
- 规则第 13455–13456 行表明 URAGAN 两个等级均使用 UraganPunches。第 76577–76604 行给出母弹伤害 25、Burst 2、子武器 UraganFragment 伤害 65。第 92250–92274 行指定 K 为 2，精度 0.8。[实际火控的载荷选择](../../src/solver/unit_profile_cache.cpp)、[在途母弹判断](../../src/solver/battlefield_snapshot.cpp)和[离线解析](../../sim/rules_loader.cpp)均采用 15 点上限，但 Ares 的分裂入口没有此限制。普通未修正的 25 点母弹在这三处均不能预留其子弹。子弹生成后另行观测。母子弹的弹头与命中点不同，不能仅把母弹伤害替换为 65 或把三个数直接相加。
- [出手伤害](../../src/solver/shooter_builder.cpp)对已识别的子武器直接取基础 Damage，与创建路径一致。最终命中、弹散和旁伤仍需后续路径证据。本次保留所有求解器参数。
