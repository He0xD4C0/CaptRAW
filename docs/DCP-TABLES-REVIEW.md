# DCP 表、Adobe 色调曲线与基线曝光切片独立复审（wp6-dcp-tables-review）

> 状态：2026-12-20 的只读复审。仅新增本文档；未改动代码、测试、既有文档或固定上游树。所有临时编译产物、探针与脚本都放在系统临时目录，完成后已删除。
>
> 复审对象：`lib/include/captraw/dcp_tables.hpp`（385 行）、`lib/src/dcp_tables.cpp`（1156 行）、`lib/tests/dcp_tables_smoke.cpp`（2353 行）、`lib/README.md:377-519`、`lib/CMakeLists.txt:71-88,199-208`、`docs/ART-IMPORTS.json` 的 `dcp-tables` 记录。对照固定只读 ART 树 `C:\Users\He0xD\AppData\Local\Temp\captraw-art-r6\ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b\`：`dcp.cc`、`dcp.h`、`color.h`、`color.cc`、`curves.h`、`curves.cc`、`diagonalcurves.cc`、`LUT.h`、`rt_math.h`、`utils/curvetypes.h`。
>
> 独立得到的结果：用 VS 2022 BuildTools MSVC x64 直接编译当前 `dcp_metadata.cpp`、`dcp_tables.cpp`、`dcp_tables_smoke.cpp`，**9704 checks / 0 failures**；AddressSanitizer 重建再跑同一 smoke，**9704 checks / 0 failures、退出 0**。另写探针对固定树 `data/dcpprofiles` 实跑：160 个 DCP 全部解析成功；159 个存在的 HueSatMap、55 个存在的 LookTable 全部通过表几何校验；56 个非恒等 tone curve 全部成功构建 LUT，71 个恒等曲线不构建，无失败；共 **1440 次 `applyDcpTables` 调用（160×3 温度×3 首选值）全部 Ok 且输出有限**。`node scripts/art-imports.mjs validate --upstream-root <root>` 通过：2 imports / 11 upstream files，其中本次 9 个上游文件哈希均匹配。没有链接 ART、没有 ART 像素对照、没有做真实渲染 oracle；这些证据不构成像素等价证明。

## 结论

**可接受为纯 CPU 的 DCP 表 / AdobeToneCurve / step2 等价切片，没有阻断项。** 没有发现 P0/P1/P2 级的算法偏移、越界读写、整数 UB、除零、NaN 外泄或错误状态下的像素改写。与固定 ART 逐公式核对后，HSV/HueSat/LookTable/sRGB 表/温度插值/Adobe RGBTone/自然样条与 LUT 索引/阶段顺序都一致。

唯一确认的偏差是一个 **P3 契约一致性问题**（F1）：`AdobeToneCurve::build` 在“所有点精确 x==y”的捷径上先返回 Ok，跳过后续有限性/范围/点数/严格递增校验，因而与头文件和 README 中“越界、非有限、少于 2 点或 x 不严格递增即 InvalidToneCurve”的无条件措辞不符；解析器产出的元数据不会触发它，ART 的 `curve_is_linear` 也确实在未校验的点上直接禁用曲线。另有两处低严重度文档不准（F2、F3）和一个集成期性能注意（F4），均不阻断本切片。`hue_interpolate` 的 `d > 180` 反直觉公式和“原始表项不加 hue 基值/1.0 scale”均确认是上游源代码的原样行为，不是实现错误。

## 1. 发现

### F1（P3，低；契约/校验顺序，非安全或数值错误）：恒等捷径绕过 `AdobeToneCurve::build` 的畸形输入校验

- **代码位置**：`lib/src/dcp_tables.cpp:774-790` 的 `all_equal` 循环先于 `:792-812` 的点数/有限性/范围/严格递增校验；`all_equal` 为真即 `return Ok` 且 `lut_` 为空。`:816-834` 才是 DiagonalCurve 的 9e-6 恒等快捷路径，`:836-846` 才生成 LUT。`applyDcpTables` 的 `:1034-1051` 又先扫 `x != y`，没有任何差分时直接不调用 `build`，把曲线视为未激活。
- **文档/状态声明**：`lib/include/captraw/dcp_tables.hpp:255-267`、`:87`（`InvalidToneCurve` 注释）和 `lib/README.md:460-466` 称少于 2 点、非有限、越出 `[0,1]` 或 x 非严格递增的点会被拒绝并清空 LUT；同时 `:257-259` 又先规定“所有点 x==y 精确成立则 Ok 且 ready()==false”，措辞没有说明校验只适用于非全等曲线。
- **探针实测**（临时 MSVC 程序，仅调用当前头文件与实现）：
  - `empty` → `Ok, ready=0`；`{(0.5,0.5)}` → `Ok, ready=0`；`{(0.1,0.2)}` → `InvalidToneCurve, ready=0`。
  - `{(2,2),(3,3)}`（越界恒等）、`{(0.2,0.2),(1.2,1.2)}`、`{(0.5,0.5),(0.5,0.5)}`（重复 x）、`{(+inf,+inf),(+inf,+inf)}`（非有限）全部 **`Ok, ready=0`**。
- **影响**：`AdobeToneCurve::build` 的公开契约是“返回 Ok 表示曲线被接受；畸形点返回 InvalidToneCurve”。直接调用者（不是走 `parseDcpMetadata`）传入全 x==y 的越界/非有限/重复点时会得到 Ok；`applyDcpTables` 同样直接返回 Ok 并当无曲线处理。因为 LUT 从未生成、`apply()` 也因 `lut_.size()!=65536` 直接返回，不存在越界、未初始化读或 NaN 外泄。`parseDcpMetadata` 的 `lib/src/dcp_metadata.cpp:908-966` 已拒绝 count<4、非有限、越界及 x 非严格递增，所以真实解析路径不会带入这些点。测试 `lib/tests/dcp_tables_smoke.cpp:1226-1236` 明确 pin 了空曲线和单点恒等曲线均为 `Ok/not ready`，与非恒等单点 `InvalidToneCurve` 相对照，说明恒等捷径是有意行为。
- **建议**：二选一并补测试，不要保留现在含混的契约。首选是保持与 ART `curve_is_linear` 的语义一致，把头文件/README 改为“精确 x==y 的恒等捷径先于结构校验；恒等/空曲线返回 Ok 且不生成表；结构校验仅针对需要生成曲线的输入”，并在 smoke 增加全等但越界、重复 x、非有限的用例钉住状态。若项目确实要求所有畸形 `DcpToneCurve` 都返回 `InvalidToneCurve`，则把校验移到 `all_equal` 之前并同步修改单点/空恒等测试；代价是和无曲线 ART 路径有意分叉，但对解析元数据无影响。**不阻断本切片。**

### F2（P3，文档措辞）：`makeHueSatMap` 头注释对非有限白平衡温度的 ART 行为描述不准确

- 位置：`lib/include/captraw/dcp_tables.hpp:236-237`，称“ART has no such check and would propagate NaN through the interpolation”。实现 `lib/src/dcp_tables.cpp:718-722` 对所有非有限 `white_balance_temperature` 回退 data1；`lib/README.md:457-459` 只说“非有限回退 data1（ART 无此检查，NaN 会污染插值）”，较准。
- 上游 `makeHueSatMap`（`src/engine/dcp.cc:1840-1859`）只有 **NaN** 会穿过两个端点的 `<=/>=` 比较、经 `mix` 产生 NaN 权重；`+inf` 会使 `wb >= t2` 为真、`mix=0`，再按 `reverse` 返回 data1 或 data2；`-inf` 走 `wb <= t1`、`mix=1`，同样选端点。实现有意把三种非有限值统一回退 data1，这是已记录的新约定，不是 bug；应把括号改为“NaN 在 ART 会污染插值，±inf 在 ART 按端点比较选表；本实现统一防御性回退 data1”。测试 `dcp_tables_smoke.cpp:1091-1094` 只测了 NaN 和 +inf 且都期望 data1，未测 -inf。

### F3（P3，文档/异常契约）：`applyDcpTables` 的 `bad_alloc` 来源不只是 HueSatMap 基表

- 位置：`lib/include/captraw/dcp_tables.hpp:375` 写“May throw std::bad_alloc when it has to compute a HueSatMap base table”；`lib/README.md:494-495` 写“内部计算 HueSat base table 时 std::bad_alloc 可抛出；其余公开函数按头文件声明为 noexcept 或只可能在返回 vector 时分配”。
- 实际上 `applyDcpTables` 在 tone curve 激活时会调用 `tone_curve.build()`（`dcp_tables.cpp:1044-1050`），`AdobeToneCurve::build`（`:774-848`）会分配结果点数组、样条辅助数组和 65536 个 float 的 LUT；其公开注释（`dcp_tables.hpp:279-282`）已正确写明 `build` 可抛 `std::bad_alloc`。因此即使禁用 HueSatMap，只启用 tone curve，`applyDcpTables` 仍可能因建 LUT 抛 `bad_alloc`。所有分配都发生在写回 `r/g/b` 之前，所以异常时输出保持原值的强保证在代码上成立；只是异常来源文档不全。建议头注释和 README 把 `bad_alloc` 来源写成“准备要使用的表/曲线（HueSatMap 基表或 AdobeToneCurve LUT）时”。

### F4（P3，集成注意；非正确性 bug）：`applyDcpTables` 是逐像素接口，但每次调用都会重建表/LUT

- `applyDcpTables` 接收单个 `(r,g,b)`；tone curve 激活时每次调用都执行 `AdobeToneCurve::build`（65536 点样条求值并分配 LUT，`dcp_tables.cpp:1032-1051,837-846`），HueSatMap 开启且未提供 `hue_sat_base_table` 时每次调用都会跑 `makeHueSatMap`（`:1006-1008,675-760`）。ART 的 `DCPProfile` 是在 profile 构造时建立一次 `tone_curve`/`delta_base`，`step2ApplyTile` 再批量处理整块像素（`dcp.cc:1395-1504`）。这里把“profile 准备”和“像素应用”合并进单像素函数，结果正确，但直接放进百万像素循环会有明显重复计算。
- 这是切片 API 形态的取舍，不是 ART 数值偏差；低层函数 `AdobeToneCurve::build/apply`、`makeHueSatMap`、`applyHsdTable` 已允许调用方自行缓存。建议在 README/头注释明确写“`applyDcpTables` 适合单点/测试；批量渲染应缓存已建 LUT 与基表，或另加 prepared-profile API”，避免被当作高性能 step2 批处理入口。

## 2. 逐项对照 ART 的确认结果（未发现其它实现错误）

### HSV 与 hue 插值

- **`rgbToHsvDcp`**（`dcp_tables.cpp:354-386`）对照 `color.h:275-311`：min/max 的 NaN 比较顺序、`min(r,g,b)`/`max(r,g,b)` 嵌套次序、负最小通道 `false` 且不改 h/s/v、`|del_Max|<0.00001` 灰分支、`v=max/65535`、`s=del/max`、三段 hue 公式、`<0 → +6`、`>6 → -6` 全部一致。非负输入时 `del_Max≥1e-5` 保证 `var_Max>0`、`del_Max>0`，无除零；测试对负 min 输出保持和灰阈值均有断言（`dcp_tables_smoke.cpp:354-384`）。
- **`hsvToRgbDcp`**（`:388-444`）对照 `color.h:350-401`：对 ART 域内输入使用 `trunc(h)` 为 sector、`f=h-sector`、`v*65535`、`vs/p/q/t` 同一运算顺序、case 1..5 与 default 分支逐项一致；`h=6` 落入 default 产生红色。对非有限 h 输出 0、对超出 int 安全范围的有限 h 先 `fmod(...,6)` 是明确记录的防御扩展（`:393-402`），不改变 ART 可定义行为的输入。仅测试侧的 `refHsvToRgb`（`dcp_tables_smoke.cpp:121-166`）对负 hue 先 `fmod/+6`，与 ART 的截断/default 不同；实现本身不是这样。
- **`hueInterpolate`**（`:446-468`）对照 `dcp.cc:721-745`：参数顺序 `(f0,hue0,f1,hue1)`、`fmod(...,360)` 保留被除数符号、`h1>h2` 时同时交换 hue/权重并取反 `d`、`d>180` 分支的 `h1+=360` 与 `(f0*f1)*h1 + f1*(h2-h1)` 再 `fmod(...,360)`、否则 `f0*h1+f1*h2` 一致；是字面 float 移植。测试的手算值与参考公式覆盖 350°/10° 等跨零情况（`smoke:493-522`）。

### 表几何与 `applyHsdTable`

- **`buildTableInfo`/`validInfo`**（`:142-225`）对照 `dcp.cc:1010-1076`：`hue_step=sat_divisions`、`val_step=hue*sat`、`array_count=hue*sat*val`、`h_scale = hue<2 ? 0 : float(hue)/6`、`s_scale=sat-1`、`v_scale=val-1`、三个 `max_*_index0` 全部一致。`buildTableInfo` 校验 h≥1、s≥2、v≥1、int/uint32/乘积上限与 data 数量；错误时不写 out。`validInfo` 逐字段重算并比对（包括所有 pc 字段）与表大小，防御被篡改的 `DcpTableInfo`。`uint64` 先行检查避免 `h*s*v`、`hs` 及 `val_step` 溢出。注意 `val_divisions==1` 时 `max_val_index0`/`v_scale` 为 -1/0，这是上游同类公式的自然结果，2.5D 路径不会用到 val 索引。
- **原始表项**：上游 `dcp.cc:1022-1028`（LookTable）、`:1056-1062`、`:1098-1104`（deltas）直接保存 tag 的浮点值；`hsdApply` `:2025-2034` 才加 `hue_shift*6/360` 并乘 `sat_scale`/`val_scale`，没有 hue 基值或基础 1.0 scale 偏移。新实现 `applyHsdTable` 直接 `h += hue_shift*6/360`、`s *= sat_scale`、`v` 按 gamma/scale 更新（`:661-671`），确认不是漏加常量。
- **2.5D**（`val_divisions<2`，`:505-565`）对照 `dcp.cc:1889-1938`：`h_scaled`/`s_scaled` 计算、h 索引 clamp/`h_last→row0` 回绕、`h_fract0/1` 用回绕后的索引重算、s 索引 `[0,max_sat_index0]`、行/列 offset、先 hue 方向 `hueInterpolate` 再 sat 方向、sat/val scale 的双线性顺序一致。回绕时 `e01` 用带符号差值 `(h_index1-h_index0)*hue_step`，得到 row0 同列，未越界。2.5D 即使 `srgb_gamma=true` 也只在末尾做 inverse（`:668`），不提前 encode，正好复现 ART `:1942-1944` 在 `else` 分支才 encode 的行为；测试 `smoke:959-977` 和 2.5D Look 用例 `smoke:1790-1817` 钉住这一反直觉差异。
- **3D**（`:566-659`）对照 `dcp.cc:1939-2023`：可选 `gammatab_srgb1[v*65535]` 编码、`v_scaled=v_encoded*(v_divisions-1)`、`h/s/v` 三组索引 clamp/wrap、`e00/e01/e10/e11` 的 `val_step`/`hue_step` 偏移与各自的 `+1` 饱和邻居、hue 先内层插值再由 v 混合、最后 s 混合、sat/val 各四角权重及运算顺序一致。有效 `info` 下所有读取索引都在 `[0,array_count)` 内：最坏角索引为 `count-1`（已逐项推导并静态核对）；`validInfo` 和有限 h/s/v 检查使非有限或损坏状态在索引前返回 `false`（`:490-495`）。
- **sRGB gamma**（`:102-137`）对照 `color.cc:108-187`、`color.h:684-717`、`LUT.h:468-496`：使用 `gamma2/igamma2` 的 `0.003040`、`0.039286`、`12.92310`、`1.055`/`0.055`、`2.4` 常量与 double 公式、65536 个 float 值、`gammatab_srgb1`/`igammatab_srgb1` 不做 `*65535` 缩放（只有非 `...1` 表缩放）；按需取表等价于预生成 float 表。`srgbTableLookup` 复现 clip=0 的 `LUTf::operator[]`：负/NaN 从 index 0 外推、`>65534` 从 index 65534 外推、否则截断索引并线性插值；未被误写成 tone LUT 的 clip 语义。3D 末端的 inverse 查找 `v_encoded*val_scale*65535` 与上游 `:2030-2031` 一致。常量/读取到的旧值均有限性前提清楚。

### `makeHueSatMap`

- `dcp_tables.cpp:675-760` 对照 `dcp.cc:1812-1877`：空表/data1 空→空；第二光源仅在 `calibration_illuminant_2` 存在且原始值 `!=0xFFFF` 时生效（`:692-698`，对应 ART `light_source_2 != -1` 及 50779=65535 的有符号 short 哨兵）；无可用 data2 时无论 preferred=2 都回退 data1；preferred=1/2 先于温度判断，其它值走自动；temperature≤0 或相等→data1；倒序 `temperature_1>temperature_2` 时 `reverse` 与 `mix=1-mix` 方向正确；端点/中段 reciprocal 插值公式一致；`mix>=1→data1、mix<=0→data2`；内部 `w1=(float)mix`、`w2=1-w1`、先 `hueInterpolate(w1,d1,w2,d2)`，sat/val 按同权重 float 线性混合。`data2` 尺寸不一致时新实现忽略，属于已文档化的防御（解析器本身保证一致）。哨兵 `0xFFFF`、非哨兵 `0xFFFE`、缺失光源、preferred、倒序/中点均有 smoke 断言（`smoke:1104-1173`）。非有限白平衡温度统一回退 data1 是 CaptRAW 约定，见 F2。

### AdobeToneCurve 构造、LUT 与 RGB 保持色相算法

- **构造**（`dcp_tables.cpp:774-848`）对照 `dcp.cc:1113-1141`、`curves.cc:216-226`、`diagonalcurves.cc:38-147,159-185`：`all_equal` 对“所有点精确 x==y”禁用曲线与 ART `curve_is_linear` 一样；非恒等时 N==2 走线性，N>2 用 natural cubic spline；`DiagonalCurve` 的每点 `|x-y|<0.000009` 且两端点精确 `(0,0)/(1,1)` 的恒等快捷路径（`:816-829`）和 `ToneKind::Empty` 返回 `t` 一致；ART 对重复 x 的 `x[0]==0&&x[1]==0` 等脏数据补丁不触发，因为本 API 在 `:792-812` 先拒绝非严格递增（解析器也拒绝），这是文档化的安全差异。`computeNaturalSpline`（`:260-289`）的三对角系数、前代/回代、边界 `ypp[0]=ypp[n-1]=0` 与 ART `ypp/u` 算法一致；三点菱形用例的手算值（0.078125×65535 等）与 smoke 断言（`smoke:1335-1374`）验证了不是线性或错误多项式。
- **LUT**：每点 `t=double(float(i)/65535.f)`、`getVal` 的区间二分/区间外平延/`CLIPD=max(r,0)`、线性 `y[k]+…`、样条 Hermite 公式和 `(h*h)*0.166666…` 因子、`float(v)*65535.f` 都对照 `diagonalcurves.cc:453-523` 与 `curves.cc:216-226`；`i=0..65535` 共 65536 项，NaN/越界校验后不会出现 `h=0` 除零（x 严格递增）。**F1** 是这条构造路径唯一的契约问题。
- **`setLutValue`**（`:850-873`）：按 `ToneCurve::Set` 默认白系数 1、`whitept=65535`，以及 `curves::setLutVal` 的 LUT 分支与 `LUTf::operator[]` 的 `LUT_CLIP_BELOW|LUT_CLIP_ABOVE` 语义：负/NaN→LUT[0]（apply 由 `LIM` 先变成 0）、`>65534`→LUT[65535]、否则截断索引并线性插值。`apply()` 在 LUT 为空/非 65536 时直接返回，旧 LUT 在失败重建前已清空（`:776`），不会复用陈旧表。
- **`apply`/`RGBTone`**（`:875-930`）对照 `curves.h:425-471`：先 `LIM(.,0,65535)`（保持 ART max/min 对 NaN 的比较顺序），七个通道大小分支与 `g==b` 分支逐行对应；`RGBTone` 固定原值与 LUT 后的最大/最小通道，中间通道 `b'+(r'-b')*(gold-bold)/(rold-bold)` 的浮点顺序一致。所有分支的比较条件保证 `rold!=bold`（相等/反向相等情况都归入无除法分支），正常输入无除零。smoke 的 14 组顺序/平局用例（`:1393-1412`）覆盖七条分支和等值边界，用的是独立 `refAdobeApply` + 手算锚点。

### `applyDcpTables` 阶段、状态与输出

- 阶段顺序与 ART 的对应关系确认：`dcp.cc:1303-1343`（HueSatMap 后 `+6/-6` 单次回绕）→ `setStep2ApplyState` `:1346-1370`（LookTable 空则禁用、`bl_scale=powf(2, offset)`）→ `step2ApplyTile` `:1395-1504`（无 look/tone 且 scale==1 直接返回；否则乘 offset；`already_pro_photo=true` 时无矩阵；`apply_look_table||use_tone_curve` 时每通道 `max(.,0)`；Look 分支 `FCLIP(≈65535.5)`→`rgbToHsvDcp`→`hsdApply`→`CLIP01(s/v)`→h 回绕一次→`hsvToRgbDcp`；tone 分支最后执行）与 `dcp_tables.cpp:982-1153` 一致。额外确认 `already_pro_photo=true` 时 ART 不做任何矩阵，无矩阵/ICC 的精简没有改变本切片内的数值。
- 快路径（无 Look 且无 tone）只乘 `exp_scale`、不裁剪负值/大于 65535 值；慢路径乘 scale 后 `max(.,0)`、Look `FCLIP`、s/v `CLIP01`、tone `LIM` 均按 ART 顺序；HueSatMap 阶段不裁剪 s/v，负最小通道 RGB 在该阶段不处理（ART `rgb2hsvdcp` 返回 false 的行为），在 Look/tone 阶段才进入 `max(.,0)`。`hsdApply` 返回 false（只可能是非有限 HSV，而 FCLIP 后的有限 RGB 不会产生）时保留裁剪后的预表值，是防御分支。
- **错误原子性**：`makeHueSatTableInfo`/`makeLookTableInfo` 对维度/大小错误返回 `InvalidDimensions`/`DataSizeMismatch`；`makeHueSatMap` 结果或调用方提供的 `hue_sat_base_table` 大小与 `array_count` 不符返回 `DataSizeMismatch`；tone build 失败返回 `InvalidToneCurve`。这些校验都在写入 `r/g/b` 前完成；smoke `smoke:2093-2227` 覆盖 HueSatMap 错维/错大小、Look 错维/错大小、tone 错序，且断言原像素保持。未请求的畸形表被忽略（`smoke:2172-2176,2198-2204,2221-2226`），与 README 的 active flag 口径一致。唯一例外见 F1（全 x==y 曲线被当成非活跃而非报错）。
- 异常安全：`applyDcpTables` 的 `r/g/b` 写入都在所有阶段末尾（`:1149-1151`），准备阶段分配失败不会改写出参；但异常来源文档漏了 tone LUT，见 F3。

## 3. 测试能抓住什么、盲区在哪

**能抓住的**：smoke 的 9704 次断言覆盖面在本仓库同类切片中较好：HSV 颜色扇区/边界/阈值、全部 7 个 Adobe 分支与平局、线性/样条手算锚点、样条与恒等回退、LUT 被清空后的 no-op、2.5D 与 3D 的独立手算表值、hue 回绕、饱和/值 clamp 与外推、sRGB 编码/解码及 2.5D 的 inverse-only 特性、全部表几何字段、错误状态和输出不变、显式首选/温度倒序中点/哨兵 0xFFFE/0xFFFF、Look+baseline+tone+HueSat 合并顺序。ASan 下同一套检查通过，支持无内存越界/使用释放内存的结论。

**仍抓不到/未覆盖的**：

1. **F1 类输入没有断言**：空和单点恒等被测试为 Ok，但全等越界/重复 x/非有限未测；若将来有人把校验移到捷径之前，现有测试只覆盖空/单点。应补 test 锁定所选契约。
2. **测试内 srgb/样条参考部分与实现同构**：`refSrgbLut`（`smoke:105-119`）和 `refMakeCurve`（`:177-266`）重复实现逻辑，不是独立 oracle；sRGB 只在正常点 `v∈{0.25,0.5,1}` 的索引取值，未测负索引、`>65534` 外推、NaN/Inf 或 `gamma2/igamma2` 阈值两侧。若 LUT clip 标志写错，正常区间内可能完全看不出来（虽然静态核对了 flags=0）。
3. **`refHsvToRgb` 与 ART 的负 hue 不一致且只用于正 hue**：`smoke:121-166` 先 `fmod` 再 `+6`，而 ART 是 `(int)h` 截断加 default 分支；它无法作为负 hue 对照片；测试只断言大负 h 不崩溃/有限（`:423-428`），未对 `h∈(-1,0)` 的 default 路径做精确值断言。
4. **防御分支覆盖不全**：`applyHsdTable` 的非有限 h/s/v 只有一个 NaN h 一个 Inf v 用例（`:822-828`），没有 hue_divisions=1 的实际 3D/2.5D 应用、没有 3D 的 s/v/负 h/超大 h 外推用例、没有 2.5D/3D 边界索引同时跨 hue/sat/v 极限的组合；`DcpTableInfo` 篡改只改了一个 `pc.s_scale`，未表驱动全部字段；溢出只测了 `0xFFFFFFFF` 和 `100000×100000`，未测 `uint32`/int 门限附近。
5. **非有限像素/异常路径未测**：README/头文件描述了 Look/tone 路径对 NaN/±Inf 像素的 `max/FCLIP/LIM` 结果（NaN→0 等），但 smoke 的 apply 函数只测了有限负值/超过 65535 值与负最小 RGB；没有 `applyHueSatMap`/`applyDcpTables` 的 NaN/Inf RGB 断言，也没有覆盖 `DcpToneCurve` 全等坏点（F1）的校验分支。异常安全（bad_alloc）无可执行测试。
6. **真实样本没有进入这份 smoke**：160 个 ART profile 的实测只是本次临时探针的元数据级验证（全部解析、几何/曲线构建成功、1440 次应用无错误），不是仓库内回归测试，也没有任何逐表项/逐像素 ART 预期值。README `:512-519` 已承认这点；不能由 9704 checks 或本次探针推出 ART 像素等价。

## 4. 残余风险与范围边界（均已核对）

- **不含**：相机 RGB/XYZ/ProPhoto/工作空间/ICC 矩阵、相机白平衡预乘、ICCStore、OpenMP、线程、文件/路径缓存、DNG 内嵌 DCP 提取、Adobe Camera Raw 默认 tone curve 注入、任何像素级 ART oracle。头文件 `:344-375` 与 README `:389-401` 均已写明；若把本模块用于真实 RAW 渲染，调用方必须提供 DCP 空间的 RGB 并自行承担这些阶段。无默认 Adobe 曲线时，仅当 DCP 实际带 50940 tag 才会构建 tone curve，这与“本切片不注入默认曲线”的范围一致，不是实现缺陷。
- **手动构造的元数据**：`makeHueSatMap` 假设 `temperature_1/2` 有效（解析器由 `calibrationIlluminantToTemperature` 填入；直接 POD 填 NaN 会导致插值 NaN）；`hue_sat_base_table` 和手动 `DcpTableInfo`/表向量的元素有限性不在 `applyHsdTable` 的校验范围（它只检查 info 一致性与 h/s/v 有限）。`parseDcpMetadata` 已拒绝非有限表数据，所以正常流水线安全；直接 API 使用者应按头注释保证这一点。这个防御边界在 README/头文件未明说，可与 F2/F3 一起补一行。
- **无动态越界证据**：静态逐路径检查 + ASan smoke 通过；尚未在 MSVC 以外的编译器/32 位平台构建，也没有 sanitizer fuzz。`hue_shift` 等表值来自解析元数据时有限，若手工提供含 Inf/NaN 的表项，`applyHsdTable` 会把 NaN 传播到 s/v 等结果；这是“调用方提供合法表”的显式前置条件（同类于上一条）。
- **`bad_alloc`/大表内存**：`buildTableInfo` 允许理论上接近 `uint32`/int 上限的表几何，但实际数据向量大小与内存由调用方决定；`srgb` 表按需计算不需要 2×65536 常驻额外内存，tone LUT 约 256 KiB/次构建。无总输入大小上限（表 size 由调用方 vector 已决定），恶意巨型表由调用方内存控制；不是本切片安全漏洞，但不应把手工 `DcpTableInfo` 接口暴露给不可信输入。
- **`will_interpolate` / 元数据上层**：本次确认 `dcp_tables` 的 `0xFFFF` 哨兵处理已正确（`makeHueSatMap` `:692-698`）；元数据层的 `will_interpolate` 哨兵修正在当前 `lib/src/dcp_metadata.cpp:250-267` 可见，属于前一文档复审范围，本次不改既有文档。两者语义一致。

## 5. 交付建议（不阻断）

1. 修复/澄清 F1 的恒等捷径契约（首选改头文件 `:255-267`、`README:460-466`，必要时改 `all_equal` 与校验顺序），并补恒等坏点测试；否则“畸形曲线一律 InvalidToneCurve”的文档承诺不可信。
2. 更新 F2 的 ±Inf 说明、F3 的 `bad_alloc` 来源，并在 README 加一句 F4 的“逐像素重建 LUT、批量调用应缓存”的性能/用法提醒。
3. 可选补强测试：sRGB 边界/阈值，非有限像素在 apply 函数中的断言，hue_divisions=1/3D 外推与全部表信息篡改字段，真实 ART 样本的表级冻结值；在链接 ART 或获得真实像素 oracle 前，继续把“公式级与合成用例验证”与“ART 像素验证”分开报告。


## Lead 后续处理（P3，2026-12-20）

F1–F4 已由原实现在头文件与 smoke 中处理：保留 all_equal 恒等捷径并明确其先于结构校验、补全等越界/重复/非有限坏点测试；修正非有限白平衡温度与 bad_alloc 说明；补充逐像素重建 LUT/基表的性能提示。未改算法；tables smoke 由 9704→9763 checks，MSVC 静态/共享各 7/7 CTest 通过（P3 后未重跑 ASan）。
