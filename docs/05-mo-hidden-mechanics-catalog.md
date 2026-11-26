# 05. 心灵终结 3.3.6 遭遇战隐藏战斗机制实测清单

本文档基于对干净原版规则文件 [rulesmo.ini.orig](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig) 的全量静态解析，从全表 `1,722` 个 `TechnoType` 中筛选出 **`464` 个遭遇战可达单位**（涵盖 12 子阵营可建造单位、部署形态、子机、初始载员、超武空投/支援单位、秘密科技及中立可占领科技建筑），系统梳理所有**非显性、易误导常规集火算法**的 Ares 3.0 / YR 底层战斗机制。

---

## 一、基准案例：镇暴部队 `[RIOT]` 的四层索敌逻辑

镇暴部队（[L9685](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L9685)）之所以表现为“不主动打载具、专挑优势步兵并自动切防暴榴弹”，并非独立脚本，而是四层 INI 规则的组合：

1. **Ares 显式禁被动索敌 + 护甲继承扩散**：主武器 `[RiotGun]`（弹头 `[RiotGunWH]` [L93739](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L93739)）对载具伤害倍率实际为 **`5%`**，但显式写了 `Versus.light/medium/heavy.PassiveAcquire=no`（及 10 类防御建筑）。Ares 会将其沿 `[ArmorTypes]` 继承链自动扩散至 105 个衍生载具护甲。
2. **原版 `1%` 魔法值门禁**：YR/Ares 约定 `0%` = 不可攻击，`1%` = 仅可强制攻击、不可反击/不可被动索敌，`2%` = 可强攻/可反击、不可被动索敌。副武器 `[RiotGrenadeWH]`（[L105538](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L105538)）对载具与建筑均写 `1%`，同样被挡在主动索敌之外。
3. **自定义护甲超高倍率分流**：副武器对 `flak_t1`（大兵/重装/动员兵/防空步兵/新兵/弓箭手）倍率高达 **`2000%`**，对 `n_knight`（骑士框架）与 `n_cove`（枪骑兵）为 **`1000%`**，同时对驻军建筑 `garrison_a/b/c` 显式打开 `PassiveAcquire=yes`，驱动引擎自动切换榴弹清场或清驻军。
4. **手动点射与反击保留**：主武器对载具 `5% > 1%` 且未设 `Retaliate=no`，故玩家手动点车或遭车攻击时仍可开火；仅禁止“主动去打载具”。

---

## 二、遭遇战全量隐藏机制五大分类清单

### 2.1 选择性无视目标（`PassiveAcquire=no` / `1%` 魔法值）

这类单位**能对特定目标造成实际伤害，但引擎故意阻止其自动索敌**，常规算法若只判断“伤害 > 0”就会破坏原版战术行为：

| 单位 / 装备 | INI 位置 | 核心机制与行为表现 |
| :--- | :--- | :--- |
| **伪装碉堡 `[GACPIL]`** | [L46128](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L46128) | 遭遇战唯一 `Armor=camo` 单位；全表 500+ 个武器弹头统一配置 `Versus.camo.PassiveAcquire=no`，使其即使未被掩盖也不会被路过单位自动索敌，只能靠反击或手动点射。 |
| **莫拉莱斯 `[MORALES]`** | [L10460](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L10460)<br>[L105652](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L105652) | 主武器带 `Airburst` 触发 `KillDriver=yes`（击杀驾驶员），但 `[KillDriverWH]` 对 `light/medium/heavy` 设了 `PassiveAcquire=no`——**玩家版不会自动狙车，只自动狙步兵**；AI 专用版 `[AIMORA]` 则反向设置 `PassiveAcquire=yes`。 |
| **暴风雪坦克 `[BLZZ]`**<br>**雷神炮艇 `[THOR]`**<br>**巨人克星 `[BANE]`** | [L95694](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L95694)<br>[L98086](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L98086)<br>[L110490](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L110490) | 主武器统一对 `defense / defense_b / tesla / risen / lrod / armory / armory_b / armory_2 / ncoat / bfg` 等防御建筑护甲设置 `PassiveAcquire=no`，避免自动交火时与防御塔硬刚刮痧。 |
| **毒刺无人车 `[STING]`**<br>**部署狂怒无人机 `[NAFURY]`** | [L98071](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L98071)<br>[L104575](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L104575) | 对 `wood / steel / concrete` 全体建筑设 `PassiveAcquire=no`，自动索敌时跳过一切建筑、专打活动单位。 |
| **武装采矿车 `[HARV]`**<br>**枪骑兵 `[COVE]`**<br>**部署清道夫 `[FASWPR]`** | [L93886](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L93886)<br>[L99196](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L99196)<br>[L110582](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L110582) | 武装矿车屏蔽敌方矿车与岩石（`harvester/cmin/nmin/rock/rockb`）；枪骑兵屏蔽可破坏岩石（`rock/rockb`）；部署清道夫屏蔽坦克碉堡（`tbnk/tbnk2`）。 |
| **M.A.D.地雷 `[FAMMIN]`**<br>**病毒狙击手 `[VIRUS]`** | [L96431](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L96431)<br>[L101192](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L101192) | M.A.D.地雷对步兵 `1%` + `PassiveAcquire=no`，仅对载具触发引爆；病毒狙击手底层使用 `IvanBomb=yes` 挂毒，对载具和陷阱设 `1%`，仅自动打步兵但允许手动强点载具/陷阱。 |
| **装自爆蜘蛛/复制人的多功能车**<br>`[FV]` / `[AMC]` / `[TENGU]` | [L105596](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L105596)<br>[L105508](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L105508) | 装自爆蜘蛛（`Weapon18`）时对几乎全部护甲设 `PassiveAcquire=no`；装复制人（`Weapon19`）时对步兵设 `PassiveAcquire=no`——避免自杀式（`Suicide=yes`）武器自动冲锋白给，强制要求玩家手动操作。 |

> **补充（`Retaliate=no`）**：疯狂伊文 `[IVAN]`、海豹 `[GHOST]`、谭雅 `[TANY]` 的炸弹/C4 武器对建筑设了 `Retaliate=no`；间谍/劫持者/破坏者等伪装兵种的 `MakeupKit` 对步兵设了 `Retaliate=no`，防止挨打时自动暴露或乱贴炸弹。

---

### 2.2 弹药耗尽切换武器（`Ammo + NoAmmoWeapon=1`）

以下 6 个遭遇战单位利用“弹药归零自动切换至副武器（索引 1）”的引擎特性，实现冷却期补输出或周期性强化射击：

| 单位 | INI 位置 | 弹药配置 | 实际运行机制 |
| :--- | :--- | :--- | :--- |
| **艾布拉姆斯坦克 `[ABRM]`** | [L19709](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L19709) | `Ammo=1, Reload=75, NoAmmoWeapon=1` | 主炮 `145mm`（130 伤，对步兵 `0%`）开火后弹药归 0；在 75 帧装填期间自动切换副武器 `AbramsLaser`（`15×2` 伤，对步兵 `100%`/载具 `75%`）持续补刀。 |
| **犀牛重型坦克 `[HTNK]`** | [L22002](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L22002) | `Ammo=3, Reload=140, NoAmmoWeapon=1` | 连打 3 发普通 `120mm`（95 伤 `AP`）后，第 4 发自动切换为强化炮 `Super120mm`（105 伤 `TeslaAP`，`0.6` 格溅射，对步兵 `60%`）。 |
| **战鹰 `[COMA]`** | [L18960](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L18960) | `Ammo=8, Reload=20, NoAmmoWeapon=1` | 激光机炮（8 发）与 4 连发反甲导弹（`ComancheStrike`, `75×4`）按弹匣交替。 |
| **九头蛇炮 `[HCAN]`** | [L22262](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L22262) | `Ammo=24, Reload=10, NoAmmoWeapon=1` | 24 发速射反步兵机炮后自动切 `HydraStrike`（80 伤导弹）。 |
| **秃鹰 `[COND]`** | [L29595](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L29595) | `Ammo=1, Reload=200, NoAmmoWeapon=1` | 主武器高爆弹冷却期间切副武器机炮持续输出。 |
| **水上遥控坦克 `[ROBOW]`** | [L17086](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L17086) | `Ammo=3, Reload=44, NoAmmoWeapon=1` | 3 发反步兵激光后切鱼雷（`Robotorpedo`，对重甲 `100%`）。 |

---

### 2.3 借壳盖特林的蓄力/叠层机制（`IsGattling=yes` + 高 `RateDown`）

MO 大量复用原版 `IsGattling=yes` 状态机实现“持续照射叠层 / 蓄力开炮 / 阶段变武器”，**一旦在蓄力中途切换目标，高 `RateDown` 会瞬间清空全部蓄力进度**：

| 单位 | INI 位置 | 盖特林参数 | 隐藏战斗逻辑与切靶风险 |
| :--- | :--- | :--- | :--- |
| **冰冻直升机 `[CRYO]`** | [L19052](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L19052) | 6 阶段 (`100..600`), **`RateDown=1000`** | 持续照射同一目标将对方 `ArmorMultiplier` 从 `0.8` 降至 **`0.05`（承伤 20 倍！）**、移速降至 `0`，6 阶段触发 75 帧 EMP，全程 `Malicious=no`（不引仇恨）。**中途切靶瞬间归零！** |
| **乳齿象 `[PROME]`** | [L31599](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L31599) | 3 阶段 (`90,100,120`), **`RateDown=200`** | 1 阶段 `PrometheusCharge`（0 伤蓄力），达 2 阶段才打出 `PrometheusBlast`（150 伤高爆）。中途切靶永远打不出主炮。 |
| **等离子塔 `[FAAVAL]`** | [L52808](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L52808) | 3 阶段 (`290,300,320`), **`RateDown=200`** | 同上，长蓄力后释放高爆，且带 `VHPScan=Strong`。 |
| **塔奇亚重炮 `[TARCHIA]`** | [L30259](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L30259) | 3 阶段 (`200,250,400`), **`RateDown=400`** | 1~2 阶段仅打 1 伤瞄准弹，第 3 阶段才发射 3 连发 `TarchiaCannon`（`110×3`，射程 18）。 |
| **骑士中型坦克 `[MTNK]`** | [L16732](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L16732) | 2 阶段 (`100,200`), **`RateDown=100`** | 持续射击进入 2 阶段后 `ROF` 从 `45` 加速至 `30` 且射程从 `6` 增至 `6.5`。 |
| **帕拉丁坦克杀手 `[PANTHER]`** | [L21096](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L21096) | 2 阶段 (`210,280`), `RateDown=10` | 1 阶段主炮（180 伤），持续开火进 2 阶段切换为 2 连发导弹（`300×2`，射程 9）。 |
| **长吻鳄 `[GHTNK]` / 鞭尾鳐 `[MANTA]` / 畸鸟 `[TERA]` / 空中要塞 `[GOTTER]`** | [L31833](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L31833) 等 | 多阶段, `RateDown=1` | 借盖特林循环交替发射多种主/副武器（冷却慢，切靶惩罚小）。 |

---

### 2.4 极端 `AttachEffect` 状态陷阱（直接反转/颠覆伤害计算）

> **Ares 3.0 数值方向核实**：在 Ares 3.0 中，实际受到的伤害为 $\text{ActualDmg} = \text{RawDmg} / \text{ArmorMultiplier}$。
> 因此 `ArmorMultiplier > 1` 表示**减伤/更硬**（等效血量扩大），`ArmorMultiplier < 1` 表示**破甲/易伤**（等效血量缩小）。

| 机制类型 | 代表单位与弹头 | 关键参数 | 实战后果 |
| :--- | :--- | :--- | :--- |
| **负火力反转（打敌人 = 给敌人回血！）** | 压制兵 `[SUPR]` / 终极矿车 `[UMIN]` / 折跃节点 `[GAPOST]`<br>弹头 `[SuppressorPartWH]` ([L102060](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L102060)) | `FirepowerMultiplier=-0.5`<br>`Duration=120`, `Malicious=no` | 中招单位在 120 帧（8 秒）内武器伤害变负，继续向敌人开火会**直接治疗/修复敌方单位**！ |
| **99 倍护甲近乎无敌壳** | 西格弗里德 `[SIEG]` 副武器<br>弹头 `[ChronoFreezeWH]` ([L95503](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L95503)) | `ArmorMultiplier=99`, `EMP=240`<br>`FirepowerMultiplier=0`, `AffectsEnemies=no` | 西格弗里德为自身及周围友军开启 240 帧冻结保护壳，承伤降至 ~1%；若对我方而言敌方处于此状态，集火等于白费 99% 火力。 |
| **高额自我/友军减伤光环** | 天秤 `[LIBRA]` ([L94932](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L94932))、黑寡妇 `[WIDOW]` ([L107663](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L107663))、雷神守线 `[THOR]` ([L101326](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L101326))、纳米涂层 `[FACOAT]` ([L103515](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L103515)) | `ArmorMultiplier = 1.5 ~ 2.5` | 实时等效血量翻 1.5~2.5 倍，必须按实时 `ArmorMultiplier` 计算残血斩杀线。 |
| **可无限叠加的破甲标记** | 氧化者 `[COYO]` ([L101506](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L101506))<br>同步浪人 `[SYNC]` ([L102348](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L102348)) | `ArmorMultiplier=0.75 / 0.8`<br>**`Cumulative=yes`** | 可无限叠层破甲（且同步浪人 `Malicious=no`），叠层后极脆，应大幅提高全军优先集火权重。 |
| **零火力缴械（无仇恨）** | 浣熊 `[RACC]` / 气垫浣熊 `[COON]` ([L108850](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L108850))<br>预言师 / 巨人克星蜘蛛网 ([L102624](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L102624)) | `FirepowerMultiplier=0` 或 `EMP=120`<br>`Malicious=no` | 瘫痪敌方火力且不触发自动反击与 EVA 警报；己方若中此效果同理应停止无效发令。 |
| **开火自定身** | 走鹃 `[ROADR]` ([L101534](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L101534)) | `SpeedMultiplier=0, Duration=180`<br>`AffectsAllies=yes, AffectsEnemies=no` | 开火后通过 `AirburstWeapon` 给自身挂 180 帧定身（12 秒无法移动），V3 拉扯微操时不可误判为卡路。 |

---

### 2.5 自定义护甲隐藏专杀 / 免疫，以及原版分配器全名单

#### A. 跨级专杀与反直觉倍率
* **巨齿鲨 `[MEGA]`**（[L94821](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L94821)）：主武器对普通重甲仅 `3%`，唯独对同行 **`Versus.mega=1000%`**（附带 `SpeedMultiplier=0.2` 减速）。
* **契特卡伊 `[CHITZ]`**（[L95348](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L95348)）：对恐怖机器人 **`Versus.tdrn=300%`**。
* **梭鱼 `[FORTRESS]`**（[L108521](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L108521)）：对焚风等离子塔 **`Versus.bfg=340%`**。
* **百夫长 `[CNTR]`**（[L96836](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L96836)）：对防御建筑族 **`250%`**；**中国原子核心 `[NATEK]`**（[L94745](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L94745)）对普通钢甲仅 `10%`，但对城墙/防御/电塔/战壕高达 **`310%~330%`**。
* **拉恩 `[ASSN]`**（[L105951](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig#L105951)）：对普通步兵 `180%~200%`，却唯独对预言师 **`Versus.n_clair=1%` + `PassiveAcquire=yes`**（防止一枪秒杀/变异预言师，但仍允许自动锁定）。

#### B. 高频踩坑的隐藏免疫
* **火焰抗性**：喷火兵 `[FLAMER]`、纵火犯 `[ARSO]` 对全部火焰系武器（`BorilloWH` / `PyroWH` / `BuratinoWH` / `TurretFireWH` / `VultureBombsWH`）仅受 **`5%~10%`** 伤害。
* **辐射免疫**：`[DESO]` / `[DESOR]` / `[REAP]` / `[WASTE]` 的辐射武器对辐射同行、云茹、马尔维、预言师、沃尔科夫、契特卡伊及多数无人载具/飞行器均为 **`0%`**。
* **军犬/幽灵犬免疫**：`HollowPointAnimal` 对暴徒 `[BRUTE]`、镇暴 `[RIOT]`、超时空军团 `[CLEG]`、渡鸦 `[MOTHRA]`、英雄均为 **`0%`**。
* **心理混乱免疫**：`[CONF]` / `[SHARK]` / `[FACONF]` 对全部空军、英雄、矿车、MCV、史诗重甲单位均为 **`0%`**。
* **时空抹除免疫**：`[CLEG]` / `[CHRTNK]` / `[SIREN]` 对西格弗里德、百夫长、M.A.D.M.A.N.、渡鸦、部署波伊德/虎鲸等为 **`0%`**（超时空军团打同行与未部署虎鲸仅 `5%`）。

#### C. 引擎自带火力分配器的遭遇战全名单
* **`VHPScan`（基于 `EstimatedHealth +0x70` 防溢伤）**：
  * `Strong`：冥河坦克 `[CHRTNK]`、哨兵 `[SENT]`、海伯利昂 `[GAHYPE]`、等离子塔 `[FAAVAL]`、科技防空碉堡 `[CASAM]`
  * `Normal`：巨像防空态 `[DEVOD]`
* **`DistributedFire=yes`（每发轮换目标）**：
  * 天秤 `[LIBRA]`、天秤克隆 `[LIBRC]`、蜻蜓无人机 `[EDRN]`、部署虎鲸 `[FAORCI]`

---

## 三、已同步至架构与算法设计的 4 条硬性规则

本次扫描的全部结论已作为强制约束并入 [02-architecture-design.md](02-architecture-design.md) 与 [03-algorithm-design.md](03-algorithm-design.md)：

1. **缓存并尊重 Ares `PassiveAcquire`（含 `1%/2%` 魔法值）**：非玩家强制集火模式下，`DamageMatrixCache` 同时缓存 `CanPassiveAcquire` 门禁位，避免强迫镇暴、莫拉莱斯、暴风雪、毒刺、自爆多功能车攻击禁索敌目标。
2. **蓄力/叠层单位强目标锁（Gattling Lock）**：对 `IsGattling=yes` 且 `RateDown >= 100` 且已开始蓄力的单位（冰冻直升机、乳齿象、等离子塔、塔奇亚、骑士坦克），只要当前目标仍有效且在射程内，禁止算法常规切靶。
3. **实时读取 `AttachEffect` 火力与护甲乘数**：
   - 己方 `FirepowerMultiplier <= 0`（中了压制/折跃节点/浣熊）→ **强制停火**，杜绝帮敌人加血；
   - 敌方 `ArmorMultiplier >= 5.0`（西格弗里德 99 倍冻结壳）→ **硬门禁跳过**；
   - 修正虚拟血量公式为 $\text{EstRawHP} = \max(0,\ \text{Health} \times \text{EffectiveArmorMult} - \text{IncomingRawDmg})$（先在未减伤原始伤害空间将真实血量乘以综合护甲倍率，再扣除 `BulletClass::Array` 实测在飞原始伤害，放弃不可靠的 `EstimatedHealth`，使破甲单位自动获得高集火权重；详见 [03-algorithm-design.md](03-algorithm-design.md) 与 [06-source-verification-notes.md](06-source-verification-notes.md)）。
4. **`NoAmmoWeapon` 动态武器预测**：计算单发伤害与克制倍率时按实时 `Ammo` 状态动态选择当前生效武器（艾布拉姆斯/犀牛/战鹰等）。
