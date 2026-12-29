# 21. 第一阶段逐发伤害与免疫校验

本次基线是[已修正国家步兵护甲的 Auto](20-armor-audit.md)。对照使用相同的 MO 3.3.6、Ares 3.0、地图、种子和出生位。普通伤害计算更接近引擎，28 局交战测试没有显示稳定的战果提升。未调评分、补刀、换靶、溅射搜索范围或安全余量。

## 逐发核对

三张图各取一局。选择弹头、弹体能在射手前两个武器槽中找到唯一基础伤害的正伤害发射。命中则选择同一引爆上下文、同一射手和弹头、能读取实时护甲与 Ares 倍率的正扣血。两组样本分别筛选，包含双方和旁伤。对照同种子普通采集器，每张图的单位、伤害、战场轨迹文件均逐字节相同。

| 图和种子 | 发射值相符 | 截血前伤害相符 | 实际 HP 变化相符 | 正中样本 |
| --- | ---: | ---: | ---: | ---: |
| Contact 555113555 A | 5,788 / 5,788 | 6,459 / 6,459 | 6,459 / 6,459 | 4,991 |
| Ground 668780043 A | 3,854 / 3,854 | 4,579 / 4,579 | 4,579 / 4,579 | 3,517 |
| 神盾 1337 | 309 / 309 | 297 / 297 | 297 / 297 | 286 |

[按晋升等级分组的数据](bench/hit_probes.csv)含 26 次老兵、39 次精英发射，118 次受害者拥有 STRONGER 的正扣血。校验器从引爆时弹体读取输入，独立计算护甲后数值，再对照原生 GetTotalDamage、截血前请求值和最终血量。护甲后中间值是重算值，没有在该指令单独插桩。观察时已知实际距离、目标姿态和临时效果，故这些数字只检验结算公式，不能推断发射前命中率或整轮调度准确率。

在其中 8,794 次距离为 0 的正伤害上，固定引爆值、护甲和晋升状态，代入原来的单精度克制与连续除法，平均绝对误差 0.598 HP，5,055 次超过 0.5 HP。新公式在这组样本上为零。这个对比隔离了受击计算，未把老兵开火高估算入旧值。另在 28 局的末帧快照中，9 名老兵 E2 和 13 名老兵 SHOCK 的估值分别从 22.4、112 修正到 16、80，和这 22 名射手同等级时的 119 次发射全部相符。

### 专项检查

[分类护甲和卧倒的逐级汇总](bench/hit_special.csv)单独统计，不并入上表。两项均使用种子 1337，每 5 帧采样一次。

- 原 Ground 图的 E2 所用图像不支持卧倒，单改 Fearless 没产生卧倒样本。换成支持卧倒的 RIOT 图像，同时设置 E2 的 Fearless=no、Strength=180 和 SA 的 ProneDamage=50%。跑 1,500 帧，4,502 条发射和 5,870 条正伤害均吻合。1,998 条卧倒受击中有 613 条来自 SA，42 条同时具有 STRONGER。

- 神盾图把国家步兵、载具护甲分别改成 2 和 1.5，三档难度 Armor 一律改成 2。实机读回所属方通用护甲 2。137 次飞行兵受击和 234 次舰艇受击全部吻合分类护甲公式。额外再除通用护甲会算错。
- [免疫专项](bench/hit_immunity.csv)在神盾图分别启用 Radiation、Poison、PsychicDamage 并给 JUMPJET 对应免疫。关闭火控，种子 1337，截到第 451 帧。每组 142 枚 Medusa 引爆均无正扣血，辐射去掉免疫的对照组有 48 条正扣血。全员辐射免疫时开启 Auto，记录为 0 次改派，原生 AI 仍发射了 150 枚。求解器不会计入这些伤害，未改变无替代目标时的原生开火行为。
- 碉堡攻击、穿透分流、敞篷、同所属方同型免疫有源码依据和数值边界测试，尚缺带真实驻车、乘客或同型友军的专项实战。碉堡首轮未观察到坦克进驻，改用基地车展开的两次启动未进入对局，均未作为有效样本。仅修正当前已建模的武器，未增加乘客聚合或接管驻军建筑。

## 与上次实测比较

[神盾逐局表](bench/hit_aegis.csv)对应 9 艘神盾对 33 名火箭飞行兵，密集阵型，种子 1337～1356。失效指原目标已死且该弹未扣到任何飞行兵 HP。清场从双方第一发算至最后一名飞行兵阵亡，含首尾帧。关闭组来自[第 19 篇](19-aegis-engine.md)。

| 实机均值 | 关闭 | 仅修步兵护甲 | 本次 |
| --- | ---: | ---: | ---: |
| 发射数 | 343.85 | 148.45 | 148.55 |
| 失效数 | 213.10 | 17.25 | 16.90 |
| 失效率 | 61.97% | 11.62% | 11.38% |
| 所有未扣血弹 | 217.80 | 23.35 | 23.00 |
| 清场帧 | 875.15 | 265.50 | 265.85 |
| 舰队损血 | 3,680.40 | 1,193.85 | 1,197.00 |
| 存舰 | 4.95 | 9 | 9 |

开启组首轮均为 4＋4＋1，17/20 局单位轨迹哈希不变。每名满血飞行兵仍需 4 次正中。离线 3 种阵型各 20 种子、两种策略共 120 局，逐局指标文件与上版相同，密集组开启时清场 241.65 帧，失效 8 枚。

[混编和地面逐局表](bench/hit_pairs.csv)以第 91 帧增援 ID 跟踪至第 1501 帧，净收益为开启与关闭火控之间的双方剩余造价差增量。沿用原关闭组，复核上版开启组文件哈希，抽取 Contact、Ground 各一对双向和神盾一局重新跑旧 DLL，5 份单位文件全部复现。

| 实机 | 局数 | 上版净收益 | 本次净收益 | 均值变化 | 变化绝对值均值 | 提高局数 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Contact | 14 | 213,764 | 213,022 | −741 | 10,014 | 7 |
| Ground | 14 | 194,606 | 194,310 | −296 | 11,603 | 7 |
| 合计 | 28 | 204,185 | 203,666 | −519 | 10,809 | 14 |

两版均 28/28 高于关闭。单局变化从 −25,440 到 +34,460。按第 20 篇的方法，先平均 A/B，再将 14 个种子整组重采样 10,000 次，均值变化 95% 区间约 [−6,271，+5,213]。每局日志末次报告的活跃求解平均耗时再按局平均，299.3 → 322.0 微秒，约 +7.6%。两批测量的机器负载和战斗轨迹并不相同。

离线 cycle 同步调整了双方的伤害结算，28 个关闭组末帧净值均有变化。按各自关闭组计算，平均净收益 195,065 → 198,588，收益变化方向只与实机吻合 15/28 局。单个出生位的收益绝对误差均值 48,829 → 49,125。常规竞技场另跑 7 场景 × 5 种子 × 双向，智能方两版均 65/70 胜，平均净收益 27,273 → 27,172。该模式沿用未开国家倍率的设置。

[原图 8 个种子](bench/hit_history.csv)沿用第 20 篇的 test.map、A 位和全场剩余造价差。逐局通过原矩阵的验收。相对关闭的平均净收益从 69,368.75 提至 90,166.25，增加 20,797.50，6 局上升、2 局下降。两版均为 8/8 高于关闭。原图有[增援停滞](https://github.com/aaokok/mo-smart-firecontrol/blob/97d3dc8d6d8fdf95109202be2263fa5dd137daaf/docs/13-headless-map-contact.md)，指标也与上述两图不同，未合并统计。这轮只复跑当前 Auto，不能用它给两套历史策略重新排名。

## 退出异常与验收

正式 56 局均在第 1501 帧完成并通过正常退出检查。19 份有射手的末帧快照共 2,648 名射手，逐份用 `sfc_sim.exe --strict --replay` 验收，3,956 / 3,956 个弹头与护甲组合使用实机数据，无克制回退。

另有一个短局问题未解决。Ground 原图和第一版步兵改图使用种子 1337、A 位、每 5 帧采样、开启伤害追踪和本次 Auto，设上限 450 帧时，写完第 451 帧并结束游戏主循环后，Syringe 记录 C0000005，地址 0x404E0000。发布版也能复现。关闭末帧 F9 导出、换回普通采集器均复现。第一版改图换旧 DLL 或关闭火控可正常结束，使用新 DLL 改跑 400、500、600、1500 帧均通过。Ground 原图跑 1500 帧也通过。该改图未触发实际卧倒，和上面的 RIOT 卧倒样本分开。

[较早的 v20_order 记录](https://github.com/aaokok/mo-smart-firecontrol/blob/97d3dc8d6d8fdf95109202be2263fa5dd137daaf/docs/12-headless-ablation.md)在另一张图与种子 9129319 上也出现过相同异常地址。现有证据不足以判定是否同一根因。以上异常运行均保留原日志并排除，未降低验收条件。复现时用原图 `Maps/Custom/test_ground05.map`，参数 `--seed 1337 --with-sfc --strict-frames --max-frames 450 --sample-interval 5 --trace-damage`，指定本次 Auto DLL。

## 计算依据和边界

- [发射顺序](https://github.com/gibbo101/ra2-decomp/blob/eef08d2b1afc0ba3b4c65b6f4c3900e0946288ff/src/techno.cpp#L3832-L3850)与[晋升能力](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/techno.cpp#L2647-L2658)决定逐级截断。实战分开查询 FIREPOWER、STRONGER、ROF。离线波次未生成动态晋升。
- [卧倒](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/infantry.cpp#L204-L218)、[分类护甲](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/house.cpp#L7644-L7660)、[个体护甲与免疫](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/techno.cpp#L3951-L4023)、[距离和上限](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/combat.cpp#L77-L95)、[不可 C4 建筑例外](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/object.cpp#L780-L799)按顺序执行。在途先取[引爆伤害](https://github.com/gibbo101/ra2-decomp/blob/4783421/src/bullet.cpp#L614-L622)。原版还原代码和 [Antares 的 Ares 克制参考](https://github.com/Phobos-developers/Antares/blob/792ead3/src/Ext/WarheadType/Hooks.Verses.cpp#L7-L16)不能单独证明实际 MO 扩展行为。
- [公共计算](../src/solver/hit_damage.h)保留 double 克制。实机 80% 略小于 0.8，100 乘此值直接按最近舍入可能得到 80。仅在可能跨过整数的乘积处检查舍入残差。猛犸打普通 E2 从 130 先除分类护甲得到 100，再乘克制截断为 79。未写武器特例。[采集器](../src/solver/live_damage.h)与离线规则分别提供输入，F9 v3 保留计算依据和兜底标志，v1/v2 延续旧快照的连续估算。
- 原有高护甲自动跳过、小于半格的溅射搜索、剩余连发、分裂弹分布、散布估计、辐射持续收益、时空进度、持续威胁评分均未重新标定。

## 复核

[专项地图生成脚本](../tools/prepare_hit_maps.py)默认写到构建目录，复核了 7 份文件的 SHA-256，均与实测记录相符。重测时将生成的地图放入独立沙盒 Maps/Custom。使用 1337、A 位、5 帧采样、严格帧上限和逐发校验采集器，crawl 跑 1,500 帧，其他跑 450 帧，crawl、category 和 rad2 开启 Auto，其余关闭。

原始记录保存在独立沙盒。普通跑分使用同一采集 DLL，逐发校验另建目录并同时打开 SFC_BUILD_BENCH、SFC_BENCH_DAMAGE 和 SFC_BENCH_HIT_AUDIT。校验器复用既有六个观察点。两类均通过 [沙盒启动器](../tools/bench/run_bench_sandbox.py) 运行，采集器不随生产 DLL 发布。

```powershell
python -B tools/prepare_hit_maps.py
python -B tools/audit_hit_damage.py D:/MO336_HeadlessSandbox/bench_out --probes check1_test_ground05 check1_test_contact check1_test_aegis
python -B tools/audit_hit_damage.py D:/MO336_HeadlessSandbox/bench_out --probes probe3_crawl probe1_category --out build/hit-audit/special
python -B tools/audit_hit_damage.py D:/MO336_HeadlessSandbox/bench_out --immunity probe1
python -B tools/audit_hit_damage.py D:/MO336_HeadlessSandbox/bench_out --prefix hit27
python -B tools/bench_aegis.py --out build/hit-audit/offline
build/x86-release/sfc_sim.exe --arena-only --strict --swap --seeds 5 --csv build/hit-audit/arena.csv
```

普通对照沿用第 19、20 篇参数和运行名，分别比较 aa27、arm27_new 与 hit27 前缀。原图各局的目录为 `hit27_hist_<种子>`。见[二进制哈希](bench/hit_hashes.json)。独立编译的测试版与发布版 Auto 文件哈希不同，两者代码段 SHA-256 均为 `4f71799256c8674a08ee4ec0856e990818f881c7eb092add4840035cf59a7991`，LAN 构建号均为 `9b065543`。
