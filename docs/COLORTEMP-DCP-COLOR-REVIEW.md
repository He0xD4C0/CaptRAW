# ColorTemp 与 DCP 相机色彩矩阵切片独立复审（wp6-colortemp-color-review）

> 状态：2026-12-20 的只读复审。仅新增本文档；未改代码、测试或其它文档。固定 ART 树 `C:\Users\He0xD\AppData\Local\Temp\captraw-art-r6\ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b\` 保持只读原样；临时编译目录、探针与脚本在本文完成后删除。
>
> 复审对象：`lib/include/captraw/colortemp.hpp`、`lib/src/colortemp.cpp`、`lib/tests/colortemp_smoke.cpp`；`lib/include/captraw/dcp_color.hpp`、`lib/src/dcp_color.cpp`、`lib/tests/dcp_color_smoke.cpp`；对照上游 `src/engine/colortemp.h/.cc` 的 CIE/D 表、`src/engine/dcp.cc` 的 `invert3x3`/矩阵辅助/`xyCoordToTemperature`/`findXyztoCamera`/`neutralToXy`/`makeXyzCam`、`src/engine/iccmatrices.h` 的 `sRGBd65_xyz`/`xyz_sRGB`/`prophoto_xyz`/`xyz_prophoto`、`src/engine/rawimagesource.cc:5310-5336` 的 `inverse33`，以及 `docs/ART-IMPORTS.json` 的 `colortemp`/`dcp-color` 记录。
>
> 独立验证结果：用 VS 2022 BuildTools MSVC x64 直接编译当前源码与两份 smoke（`/std:c++17 /EHsc /O2 /W4 /permissive-`，编译无告警）后运行，**ColorTemp 54,080 checks / 0 failures，DcpColor 922 checks / 0 failures**。本次没有重跑根级 CMake 的静态/共享 CTest 7/7，也没有链接 ART 或真实渲染 oracle。附加临时探针结果：① 300,000 个有限参数的温度模式采样全部得到有限正乘子、`gmul==1`、最大通道 ≥1；② 200,000 轮随机有限极端输入的 `makeXyzCam`/`findXyztoCamera`/`neutralToXy` 调用中没有 `Ok` 携带非有限输出；③ 160 个随包 DCP × 3 温度 × 4 首选值 × forward 开关共 **3840 次 `makeXyzCam` 全部 `Ok` 且输出有限**；④ 用独立 Python 重算 6500/6504/3200/3999.5/4000/4001/7000/25000/60000 K 的乘子与快照在 9e-8 内一致（差值来自快照实现用 float 常数、Python 用 double 字面量）。`node scripts/art-imports.mjs validate --upstream-root <root>` 通过：**4 imports / 8 local files / 18 upstream files**。

## 结论

**两份切片均可接受，没有阻断项。没有发现正常/中等范围内偏离固定 ART 的算法错误、越界、除零、整数 UB 或输出外参的失败污染。** ColorTemp 与 ART 的表、公式、7000/25000 分段、黑体/日光 4000 K 切换、clamp、死区、逆搜索方向一致；DcpColor 的矩阵算术、双光源倒温度混合、首选光源/哨兵 gating、forward 矩阵路径的不对称行为、neutral/pre_mul 与迭代收敛都与上游逐公式一致，且错误路径不写出参。

确认的低严重度问题均为边界/文档层，**不是 P0/P1/P2**：

- **F1（P3，状态分类契约）**：`makeXyzCam` 在有限但极大的输入使行归一化中间量溢出为 Inf/NaN 时返回 `SingularMatrix`，而头文件把“non-finite result”归入 `InvalidInput`、把 `SingularMatrix` 限定为求逆失败/数值零行和。输出保持不变，无 NaN 外泄；仅状态码与文档分类不符（可复现，见下）。
- **F2（P3，边界健壮性/契约缺口）**：`neutralToXy` 对有限但极大、乘积溢出的 `neutral` 会因 `xyzToXy` 的“非有限→D50”防御回退而直接以 `Ok` 返回 D50，而不是报 `InvalidInput` 或给出真实迭代结果。上游在此返回 NaN；代码没有报告 NaN，但把一个未定义结果静默变成 D50（可复现，见下）。`makeXyzCam` 的归一化 neutral 通常不会触发，直接 API 调用者可能触发。
- **F3（P3，文档事实错误）**：头文件和 README 称 ART `invert3x3` 在 `|det|<1e-10` 时返回输入矩阵并记录日志。固定上游实际条件是 `if (fabs(det) < 1e-10 && settings->verbose)`（`dcp.cc:59-63`）：只有 verbose 为真才回退，普通构建会继续除以小 det 并传播异常数值。本切片无条件拒绝是正确且更安全的选择，但“ART 会回退”的说明不准确。

有意差异（非有限抛异常、equal 入口即 clamp/flag、model 只接受 `""`/`"Custom"`、std::exp 近似、4000 K 反演非唯一、错误状态替代 ART 的静默回退）均已在 README/头文件写明，测试也有对应断言，**可接受**；但下游必须遵守 4000 K 附近的非往返限制。

## 1. ColorTemp：核对结果与风险

### 1.1 已确认一致的数学与状态行为

- **常数与表**：`colortemp.hpp:50-62` 的 `MINTEMP=1500`、`MAXTEMP=60000`、`MINGREEN=0.02`、`MAXGREEN=10`、`MINEQUAL=0.8`、`MAXEQUAL=1.5`、`INITIALBLACKBODY=4000`、`MAX_WB_MUL=20` 与 `colortemp.h:29-36` 相同。CIE 表（`colortemp.cpp:58-156`，97×3 个数值）、`daylight_s0`/`s1`/`s2`（`:159-193`）与上游逐个数值比较一致；上游 `s1`/`s2` 声明 `[97]` 但各只显式写 96 个初值、末尾由 C++ 零初始化，新实现同样 96 个初值 + 隐式 0，数值行为一致。`sRGBd65_xyz`（`:54-56`）与 `iccmatrices.h:49-51` 的 float 值相同，并保留 float 类型以复现上游提升到 double 时的精确常量。
- **光谱/色温公式**：`blackbody_spect`（`:199-207`）保留 `3.7417715247e-16`、`1.438786e-2`、`wlm^5` 和分母 `exp(c2/(λT))-1` 的运算；唯一替换是 `std::exp` 代替 sleef `xexp`。`daylight_spect` 的 `int((λ-350)/5)` 索引、`spectrum_to_xyz_daylight`/`blackbody` 的 350–830 nm/5 nm 求和顺序与归一化（`:209-265`）、`temp2mulxyz`（`:267-308`）的 `≤4000` 黑体、`4000<T≤7000`、`7000<T≤25000`、`>25000` 修正项、`x_D/y_D/interm/m1/m2` 公式和 `X=x/y, Z=(1-x-y)/y` 都逐项对照上游 `colortemp.cc` 相同。我的独立 Python 重算也复现了快照（6500 K `r=0.9971378…, b=0.9995975…` 等；差异 ≤9e-8，与 float 矩阵常数舍入一致）。
- **`temp2mul`**（`:441-478`）对照上游 `:374-414`：`clip(temp,green)`、`equal` clamp 到 `[0.8,1.5]`、`adj` 的 `0.9999/1.0001` 死区与 `(100+(1000-1000*float(equal))/20)/100`、`r/g/b` 三行矩阵公式、`std::max(...,1e-05)`、`gmul/=green`、按最大通道归一化、再除 `gmul` 并置 `gmul=1` 的顺序完全相同。对任意有限参数，温度/绿色/equal 被夹在有限范围 `[1500,60000]×[0.02,10]×[0.8,1.5]`，不会除零，结果有限正；探针 300,000 个有限样本全部满足 `gmul==1`、`max>=1`。
- **`mul2temp`**（`:408-439`）对照上游 `:350-372`：初始 `[1500,60000]`、`while (maxtemp-mintemp>1)`、`temp2mul(temp,1.0,equal,...)`、`tmpb/tmpr > bmul/rmul` 更新上界否则下界、中点、最后 `green=(tmpg/tmpr)/(gmul/rmul)`、再 `clip(temp,green)`。对新实现，循环体至少执行一次，输出温度在钳位范围内且与单调段内根的距离 ≤0.5 K；`green` 由最后一次迭代保留的 `tmpg/tmpr` 求得，和 ART 一致。直接 `mul2temp` 失败时先验证参数，`temp`/`green` 和 `this` 状态均不变；`clipped()` 仅在合法调用中根据结果/参数被置位（头文件已写明 const 方法可置位的例外）。
- **构造器/模式**（`:328-386`、`:480-515`）：默认构造为 raw 模式 `(1,1,1)`、`temp=green=-1`、`equal=1`；三 double 是 raw-multiplier 模式并原样保存、同时用 `equal=1` 估 `temp/green`；四 double 是温度模式并用输入乘子反求；`ColorTemp(double equal)` 是 `temp/green=-1` 的温度模式占位符，首次 `getMultipliers()` 在钳位边界（`temp→1500, green→0.02`）求模型并置 `clipped()`，与上游 `clip()` 行为一致。`update` 切到温度模式，`useDefaults` 置 `temp=6504,green=1`；`getMultipliers` 在 raw 模式返回存储三元组、在温度模式重算。模式切换/默认值与上游相同。
- **相等比较**（`:517-527`）：温度模式仅比较 `|temp-other|<1e-10 && |green-other|<1e-10`，忽略 `equal`、`clipped`、raw 存储；raw 模式精确比较三个存储值；跨模式恒不相等——逐条对应上游 `:445-457`。
- **非有限/非法参数契约**：`requireFinite`/`requirePositiveFinite`（`:310-324`）在非有限和乘子 `<=0`（含 `-0.0`）时抛 `std::invalid_argument`；构造器、`update`（先验证后改状态）、`useDefaults`（先验证）、`mul2temp`（先验证后写输出）都满足不产生半改状态；smoke `colortemp_smoke.cpp:506-643` 对每个入口、每个参数、异常后不变量和极端有限值均有断言。

### 1.2 有意差异与 4000 K 非唯一性（可接受但必须限定用法）

- **equal 入口立即 clamp/flag**：上游 `ColorTemp(equal)`、`update`、`useDefaults` 和乘子构造器只把 `equal` 原样存成员，在 `temp2mul` 内才作为局部值 `LIM`，且 `clipped_` 不因 equal 越界而置位；新实现立即 clamp 成员并在越界时置 `clipped()`（`clipEqual` `:400-406`，构造器/`update`/`useDefaults`）。`colortemp_smoke.cpp:336-344,361-374,433-444` 明确把这些当成 CaptRAW 约定来锁定，头 `:111-118` 和 README 也已声明；下游读取 `getEqual()` 或 `clipped()` 时不要假设与上游 raw 值相同。上游 `ColorTemp(t,g,e,model)` 的 equal 本来就存 clamp 值，但新实现还会因 equal 越界置位 `clipped()`，这是同一约定的一部分。
- **model 字符串**：上游忽略 `m`；新实现仅接受 `""`/`"Custom"`，其余抛 `invalid_argument`（`:350-355`）。固定 ART 的调用者只用这两种，因此拒绝 `"Camera"`/`"Auto"` 等可避免静默当成默认模型；属于可接受的范围收紧。
- **三 double 构造**：新实现明确是 raw-multiplier 模式，不归一化（`:375-386`）；要构造温度模式必须用四参带 model 的构造。文档与测试 `:379-409` 已锁定；调用方不能误把 `ColorTemp(r,g,b)` 当 `(T,green,equal)`。
- **非有限白平衡温度/乘子**：上游不做防御，非有限会传播/未定义；新实现抛异常；有限极端值（`±DBL_MAX`、denormal、`-0.0`）被 clamp 并给出有限结果。探针与 `colortemp_smoke.cpp:589-718` 覆盖；头注释“accepted finite extreme”成立。
- **4000 K 反演非唯一**：`temp2mulxyz` 在 `temp<=4000` 使用 Planck 黑体、`>4000` 使用 CIE D 重建，且两分支 b/r 在 4000 K 有约 4–6% 跳变；`mul2temp` 按 `b/r` 单调比较，因此比值落在跳变区内的原温度会被反解到另一分支并由 `green` 补偿。我的探针实测：3950 K → **4045.36057 K / green 1.04660086**，3999 K → **4093.56308 K / green 1.04735262**，4001 K → **3905.21622 K / green 0.95617461**；这些反解再用 `getMultipliers` 得到的乘子相对误差约 `3.7e-5`–`3.9e-4`，与原乘子接近但不相同。头文件 `colortemp.hpp:179-190` 和 README `:603-605` 已明确警告；因此这是**可接受的继承限制**，不是实现 bug。风险在于调用者若把 `mul2temp`/`ColorTemp(mul...,equal)` 得到的 `getTemp()/getGreen()` 当作唯一物理解或用于差 <1 K 的相等判断，会在 3900–4100 K 附近得到约 100 K 的偏差；此区域必须用乘子或显式温度区间约束。`operator==` 比较的是反解后的 `temp/green`，所以原 3950 K 对象与反解 4045 K 对象不相等是预期行为，文档已写明不能期待往返一致。
- **逆搜索端点/绿色越界**：极端乘子会强制 `temp` 到 1500/60000 附近或 `green` 到 `[0.02,10]` 并置 `clipped()`；smoke `:446-458,720-824` 验证了方向/范围/误差上界。探针可见 4000 K 以外反演精度约 `≤0.45 K`（smoke 打印 worst `0.4463 K`，green `1.81e-3`，乘子 `5.07e-3` 相对误差），符合 README 的实测声明。

## 2. DcpColor：核对结果

### 2.1 已确认一致的实现

- **线性代数与常量**（`dcp_color.cpp:288-359`）：`invert3x3` 的 `res00/res10/res20/det` 余子式展开、每个伴随矩阵元素、除以 det 的顺序逐项等价上游 `dcp.cc:51-78`；阈值和“非有限输入/结果/行列式即失败”是新实现的安全包装（见 F3）。`multiply3x3`/`multiply3x3v3`/`mix3x3` 的行主序 `i,j,k` 顺序与上游 `dcp.cc:80-124` 一致。`xyz_sRGB`、`prophoto_xyz`、`xyz_prophoto` 的 27 个 float 数值逐个对照 `iccmatrices.h:68-70,100-106` 相等，D50 sRGB 白与逆矩阵性质有 smoke `:788-835` 的独立断言。
- **Bradford `mapWhiteMatrix`**（`:361-394`）：Bradford 矩阵、线性化锥响应、负值 `std::max(w,0.0)`、比例保护分支 `w1>0 ? w2/w1 : 10`、`[0.1,10]` clamp、`mb^-1 * diag(scale) * mb` 的乘法顺序与上游 `dcp.cc:126-154` 一致；常数 `mb^-1` 的失败回退分支对固定可逆矩阵不可达。smoke `:953-1014` 主要用解析恒等式（cone-space 映射、负锥响应 clamp、D50/D65）验证，并另有测试内 ref 对照；非有限白坐标没有用例（见第 3.2 节）。
- **xy/XYZ 与 xy→温度**（`:400-443`、`:181-258`）：`xyzToXy` 对有限输入 `total>0 ? {X/total,Y/total} : {0.3457,0.3585}`，与 `dcp.cc:156-162` 相同；`xyToXyz` clamp、`x+y>0.999999` 再缩放、`{x/y,1,(1-x-y)/y}` 与 `:164-181` 一致；`xyCoordToTemperature` 的 31 行 `r/u/v/t` 表逐数值一致，循环 `index=1..30`、`dt<=0 || index==30`、`f`、`r` 插值、`1e6/r` 的公式与 `dcp.cc:271-366` 一致（new 去掉 break 后未使用的 `uu/vv/du/dv` 重算，无副作用）。对非有限/退化坐标返回 0 的 CaptRAW 防御是额外安全边界，smoke `:1021-1126` 覆盖了表中整点、锁定色度、钳位和退化输入。
- **`computeCameraNeutral`**（`:449-505`）对照 `makeXyzCam` 的 inline neutral 块 `dcp.cc:1609-1638`：`invert3x3(cam_wb_matrix) * xyz_sRGB`、逐行与 `white_balance.multipliers` 点乘、逐通道除以 `pre_mul`、`max({neutral[0..2]})` 归一化顺序完全一致；额外拒绝非有限输入、零 `pre_mul`、`max<=0/nonfinite`，且只在成功末尾写 `out`。smoke `:1132-1287` 用独立公式、缩放/pre_mul 解析关系及错误不变量覆盖；注意 `pre_mul` 为负但非零的单个通道不在 `InvalidInput` 契约内（代码/文档只要求零和非有限），不作为 bug；如果未来要把 pre_mul 限制为正值，应显式改契约并加测试。
- **`findXyztoCamera`**（`:511-581`）对照 `dcp.cc:1507-1561`：`has_col_1=true`、`has_col_2=secondIlluminantActive`（50779 存在且 raw `!=0xFFFF`），首选 1/2 的禁用顺序、`has_col_2` 时 50722 缺失回退 `color_matrix_1` 的 `effectiveColorMatrix2`、双矩阵时 `wbtemp<=0` 才用 `temperatureFromXy(white_xy)`、`temperature_1 < temperature_2` 的正/反向端点条件、倒数温度 `(1/T - 1/t2)/(1/t1 - 1/t2)`、`mix>=1→C1`、`mix<=0→C2`、中间 `mix3x3` 均等价。`white_xy`/`wbtemp` 有限性、活跃矩阵有限性、负/非有限温度只在真正需要混合时校验，属于 README 已写的安全差异（smoke `:1293-1580` 覆盖自动/反向/首选/0K/NaN/Inf/哨兵/回退和“未使用矩阵不校验”）。`out` 只在成功分支写入。
- **`neutralToXy`**（`:583-635`）对照 `dcp.cc:1563-1597`：从 D50 `{0.3457,0.3585}` 开始、最多 30 次、每轮 `findXyztoCamera → invert3x3 → multiply3x3v3(inv_m,neutral) → xyzToXy`、收敛阈值 `|dx|+|dy| < 0.0000001`、第 30 次不收敛时把 `last_xy` 与 `next_xy` 各取平均后退出，最后写 `out`；迭代调用/输入/退出顺序一致（迭代收敛和末两次平均分支见测试盲区）。
- **`makeXyzCam`**（`:637-873`）对照 `dcp.cc:1599-1809`：先 `computeCameraNeutral`、再 `neutralToXy`（用同一个 `white_balance.temperature` 作为 wbtemp），然后才做 forward/color 的 preferred 过滤；forward 开关与 preferred 1/2 的“有同侧另一矩阵才禁用”不对称规则、颜色矩阵 mix 条件 `(col1&&col2)||(fwd1&&fwd2)`、forward 分支 `camera_white = color_matrix * white_xyz`、`white_diag` 求逆、`invert(fwd * inv(white_diag))`、无 forward 的 `color_matrix * mapWhiteMatrix(D50,white_xyz)`、`cam_rgb = cam_xyz * xyz_sRGB` 按行归一到 D50、`inverse33` 的 `nom` 行列式展开与九个伴随元素、最后 `xyz_sRGB * rgb_cam` 的乘法和顺序均与上游相同（最终 inverse33 只有行列式/非有限保护，见 `:829-854`）。smoke `:1853-2457` 对单/双矩阵、forward 仅一侧的 preferred 不对称、forward 禁用、ColorMatrix2 回退/哨兵、默认 WB、温度 0/NaN/负/Inf、零 pre_mul/奇异矩阵/奇异 forward/零行和等有断言和独立参考值；`out` 只在最后三行 `:869-871` 写入，所有错误路径不写出参。
- **集成前置条件**：`DcpWhiteBalance{temperature,multipliers}` 对应上游 `ColorTemp::getTemp()/getMultipliers()`；`pre_mul`、`cam_wb_matrix` 语义在头 `:210-231` 与 README `:558-565` 已说明。`makeXyzCam` 不读 `metadata.will_interpolate`，只按矩阵存在/温度/首选值决定，smoke 专门用 `will_interpolate=false/true` 验证与上游一致。`dcp_color` 不依赖 `ColorTemp`，两者可独立组合。

### 2.2 确认的问题（均低严重度，非阻断）

#### F1（P3，状态码分类）：有限极大矩阵溢出时 `makeXyzCam` 返回 `SingularMatrix`，与文档的 `InvalidInput` 分类不符

- **位置**：`lib/src/dcp_color.cpp:804-818` 行归一化循环中 `if (!std::isfinite(num) || !std::isfinite(scale) || !(fabs(num) > 1e-12*scale)) return SingularMatrix;`；`lib/include/captraw/dcp_color.hpp:110-116,312-323` 将 `SingularMatrix` 定义为求逆失败/数值零行和，把“non-finite result”列在 `InvalidInput`。
- **复现**（临时探针，当前编译）：`ColorMatrix1 = diag(DBL_MAX, 1e-100, 1.0)`（三个对角元均有限；行列式 `~1.797e208`，`invert3x3` 成功），`calibration_illuminant_2` 缺省，`temperature_1=4000`；`DcpWhiteBalance{4000,{1,1,1}}`、`pre_mul={1,1,1}`、`cam_wb_matrix=I`、`preferred=0`、`use_forward_matrix=false`。`computeCameraNeutral` 与 `neutralToXy` 均返回 `Ok`（`white_xy={0,1}`）；随后 `mapWhiteMatrix(D50,white_xyz)` 第 0 行首项约 `1.1763`，`C1 * mapWhite` 的 `[0][0]` 溢出为 `+inf`，`cam_rgb` 第 0 行为 Inf/Inf/Inf，行和 `num=+inf` → 返回 **`DcpColorStatus::SingularMatrix` (2)**。全程无异常、`out` 未被改写。
- **影响**：只影响有限但接近双精度上限的病态输入的**错误码分类**（调用方无法区分“必须求逆的矩阵奇异”与“大小溢出”）；不会写出部分结果，也没有 NaN 外泄。正常 DCP/现实范围（160 个样本 3840 次调用）不受影响。
- **建议**：将行归一化中的 `!std::isfinite(num) || !std::isfinite(scale)` 返回改为 `InvalidInput`（或修改枚举/文档明确把“非有限中间量”归入 `SingularMatrix`；最终 `nom` 非有限已由文档列在“non-finite determinant”下，可保持 `SingularMatrix`）；为 `diag(DBL_MAX,...)` 等有限溢出输入增加回归测试并断言 out 不变。不做修复也不影响本切片接受，但文档当前分类不实。

#### F2（P3，健壮性缺口）：`neutralToXy` 对溢出中间量静默返回 `Ok` 和 D50

- **位置**：`lib/src/dcp_color.cpp:610-613` 调用 `xyzToXy(next_xyz)`；`xyzToXy`（`:400-410`）在任意分量非有限时返回 D50 `{0.3457,0.3585}`；`neutralToXy` 随后只检查 `next_xy` 有限并可能因 `next_xy == last_xy == D50` 而在第一次迭代即收敛返回 `Ok`。头 `dcp_color.hpp:256-264` 只要求 `neutral`/`wbtemp` 有限，未说明巨大 finite neutral 必须归一化或拒绝。
- **复现**：`DcpMetadata` 为单 `ColorMatrix1 = kC1`、`temperature_1=4000`，`neutral={DBL_MAX, DBL_MAX, DBL_MAX}`（三值均有限），`preferred=0`，`wbtemp=4000`，调用 `neutralToXy` → **返回 `Ok`，`out={0.3457,0.3585}`**。原因：`invert(C1)*neutral` 溢出为非有限 → `xyzToXy` 返回 D50 → 初始 `last_xy` 也是 D50 → 立即收敛。上游同样输入会得到 NaN 而不是 D50；新实现没有泄漏 NaN，但把一个没有数学意义的结果包装成成功。
- **影响**：属于直接公开 API 的极端有限输入契约空洞；`makeXyzCam` 的 `computeCameraNeutral` 会把正常路径 neutral 归一到 max=1、通常不会溢出，但直接调用 `neutralToXy` 可遇到。无越界/UB/部分写出参。
- **建议**：在 `neutralToXy` 对 `multiply3x3v3` 的 `next_xyz` 先做 `finite(next_xyz)` 检查，非有限则返回 `InvalidInput`（而不是让 `xyzToXy` 的 D50 防御分支吞掉）；或者把头文件契约明确为“finite 但非归一化的极端 neutral 由 xyzToXy 回退 D50”，并补一个测试。前者更符合该模块“错误以状态返回”的设计目标。

#### F3（P3，文档事实错误）：`invert3x3` 的 ART verbose 回退条件被省略

- 头 `lib/include/captraw/dcp_color.hpp:133-139` 和 `:324-330` 称 ART 的 `invert3x3` 在 `|det|<1e-10` 时返回输入矩阵并只在 verbose 下记日志；`lib/README.md:571-574` 也以“静默非逆矩阵回退”概括。固定上游 `src/engine/dcp.cc:59-63` 实际是：
  `if (std::fabs(det) < 1.0e-10 && settings->verbose) { std::cerr << ...; return a; }`
  即普通非 verbose 构建不会返回输入，而是继续除以极小 det，产生巨大值/Inf/NaN；只有 verbose 构建才回退。本实现的“无条件拒绝并返回状态”是正确且更安全的行为，不需要迎合上游的 verbose 依赖；但文档应改为“ART 仅在 verbose 模式下回退并打日志，否则会除以阈值以下的行列式；本实现无论日志模式一律拒绝”，否则读者会误以为新实现只是把 ART 已有的回退改成错误码。smoke `:919-935` 验证了本实现的 `|det|` 阈值/严格边界和错误不变量，未声称链接 ART。

### 2.3 未发现问题的边界核对

- `out` 不变性：`invert3x3` 只在成功末尾写 out；`computeCameraNeutral`/`findXyztoCamera`/`neutralToXy`/`makeXyzCam` 的所有返回错误路径均在写 out 之前（`makeXyzCam` 仅 `:869-871` 写结果），smoke 的 `CHECK_MAKE_FAIL`/各节错误用例（`:1224-1286,1441-1730,2274-2457`）逐项断言原值不变。错误返回后调用方不能依赖先前成功调用的值被保留还是垃圾值——API 契约是“本调用不写”，实现符合。
- 没有发现 `makeXyzCam`/`findXyztoCamera` 在普通/中等输入下漏写分支；`has_fwd`/`has_col` 的 preferred 过滤前后校验顺序与 ART 一致：未启用/被 preferred 丢弃的非法 forward 或 ColorMatrix2 被忽略，实际使用的非法矩阵返回 `InvalidInput`（smoke `:1468-1486,2296-2329`）。50779=0xFFFF 时 ColorMatrix2 失效但两个 forward 仍参与混合，已被 smoke `:2165-2195` 与探针验证。
- 随机有限极端探针 `200,000` 轮的 `makeXyzCam`/`findXyztoCamera`/`neutralToXy` 中没有出现 `Ok` 携带非有限矩阵/xy/neutral 的情况；但这是采样，不是数学证明，且没有覆盖所有中间量溢出的排列组合（F1/F2 是定向构造发现）。

## 3. 测试能抓错与盲区

### 3.1 已确认的测试强度

- 两份 smoke 均为 CaptRAW 自写、无 ART 测试源码；`colortemp_smoke.cpp` 有 23 个多温度/绿色/equal 快照（`:141-165`，独立 Python 推导并锁定）、阈值精确切换、所有构造器/占位符/raw 模式/`update`/`useDefaults`/相等/异常原子性/极端有限值和 864 例往返与 216 例 raw 比值；`dcp_color_smoke.cpp` 有手算矩阵/转置、独立 cofactor 逆、独立 `ref::makeXyzCam`（不同逆矩阵算术与独立的 `xyToTemperature`/`mapWhite`）、锁定值、全部 gating/首选/forward 不对称/温度错误和大量 out 不变断言。`CHECK_INVALID` 检查 `std::invalid_argument` 且其它异常也算失败，没有吞异常；负数/零乘子、NaN、Inf、denormal 与 `-0.0` 都有覆盖。
- 当前 MSVC 直接编译运行两份 smoke 的真实结果为 **54,080/0** 和 **922/0**；本轮探针另外确认 160 个真实 DCP 元数据在合成 `cam_wb_matrix/pre_mul/WB` 下可完成 `makeXyzCam`（3840/3840 Ok 且有限），没有把数据库样本的失败藏进统计。

### 3.2 仍抓不到/需要补的

1. **30 次不收敛末两次平均分支没有测试**：`neutralToXy` 在两值振荡/不收敛时的 `pass==29` 平均（`dcp_color.cpp:625-628`）没有任何 smoke 用例能强制命中（没有构造振荡矩阵/neutral；只测了正常收敛的 fixed point）。代码逐行与上游一致，但没有执行证据；应构造交替两值或高条件数示例，并断言平均后的输出与 `ref::neutralToXy` 一致。
2. **极端有限溢出路径未测**：`invert3x3` 的“行列式非有限/逆矩阵元素非有限”、`mapWhiteMatrix` 的非有限白坐标（头文件明确说会吸收到 0.1/10 clamp，但 smoke 只测有限白点）、`makeXyzCam` 的 `cam_rgb`/`nom`/最终 `res` 非有限分支、`neutralToXy` 的 `next_xyz` 溢出均无断言；F1/F2 就是这样漏掉的。建议补有限 `DBL_MAX`/大指数矩阵的错误分类和不写出参测试，并测试 `mapWhiteMatrix({NaN/Inf,...})` 的结果有限性。
3. **测试参考与被测实现共享了部分设计**：`dcp_color_smoke.cpp` 的 `ref::makeXyzCam`/`ref::neutralToXy` 复制了同一固定点迭代和 30 次上限/平均规则；`checkMakeSuccess` 的 neutral/white 期望再直接调用被测 `computeCameraNeutral`/`neutralToXy`（`:1781-1791`，零容差），这部分只能证明一致性、不能独立发现同源算法错；独立 Python/锁定值只覆盖了测试列出的点。真实 ART 运行时、真实 raw/DNG 及 ICCStore 矩阵没有参与（README 已明确）。
4. **编译器与平台**：仅有 MSVC x64 直接编译运行；固定 ART 使用 sleef `xexp`，测试/快照使用 std/Python `exp`，差异仅为浮点末位但不是逐位对照；没有 Linux/GCC、32 位、sanitizer/fuzz 记录（本次仅临时探针）。`std::max`/`std::min` 的 NaN 顺序虽静态核对，`mapWhiteMatrix` 非有限用例仍建议补。
5. **C++ 接口契约未覆盖的合法输入**：`computeCameraNeutral` 允许负的单个 `pre_mul`（只拒绝零/非有限，smoke 只测零、NaN、Inf、全负乘子）；`neutralToXy` 的 direct 调用允许任意大的有限 `neutral`；`DcpColor` 只处理 `metadata` 的 `DcpMatrix3` 值而不重跑 TIFF 解析（由 `dcp_metadata` 负责）。建议在 README 明确 `pre_mul`/`neutral` 的实用范围（正数/归一化），而不是只依赖调用方。

## 4. 范围与验收建议

- 本切片范围（无 ICC/工作空间/ProPhoto/像素/ART runtime oracle）与文档一致，未发现遗漏声明的 ART 分支；`prophoto_xyz`/`xyz_prophoto` 只是暴露给后续装配的常量，未在本切片使用，合理。`DcpColor` 的 `makeXyzCam` 结果就是上游的 `mXYZCAM`（`camera_to_xyz`），下游还需自行组装 working-space/ProPhoto 矩阵，不能把本切片当作完整 DCP 渲染链。
- **ColorTemp 4000 K 风险**：实现忠实保留 ART 的黑体/日光跳变和非唯一逆解；文档已警告，测试已避开该区域把往返当作唯一性证明，**可接受**。若未来用于自动白平衡/相机配置反演，建议在上层加“禁止 3900–4100 K 反求唯一温度”或直接保存乘子的策略，不要把该风险归为需要修改 ColorTemp 的 bug。
- **验收结论**：可接受为两个独立切片。建议合并前修正 F1 的状态分类与回归测试、在 F2 处对 `next_xyz` 加有限性检查（或明确契约）、把 F3 的文档措辞改准；均为 P3、不阻断本切片；同时补 30-pass 平均、非有限/溢出与 `mapWhiteMatrix` 非有限输入的 smoke 覆盖。未验证项已列在第 3 节，不能把本轮 54,080/922 checks 或临时探针表述为 ART 运行时/像素 oracle 等价。


## Lead 后续处理（P3，2026-12-20）

F1–F3 已由原实现修复：neutralToXy 对非有限 inverse(camera)*neutral 返回 InvalidInput 且不改出参；makeXyzCam 行归一化非有限中间量按 InvalidInput 归类并补测试；invert3x3 文档改为“ART 仅 verbose 构建回退、普通构建继续除小 det”，头/README 同步。另移除 clang-cl 报告的 3 个未使用变量/函数，clang-cl 单编 dcp_color.cpp/smoke 无警告；DcpColor smoke 922→932 checks，MSVC 静态/共享 7/7 CTest 通过（P3 后未重跑 ASan）。
