# DcpApply prepared DCP profile 与像素应用切片独立复审（wp6-dcp-apply-review）

> 状态：2026-12-20 的只读复审。仅新增本文档；未改代码、测试、构建或其它既有 docs。固定 ART 提交 `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 由本复审重新下载到独立临时目录并校验 SHA-256 `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855`（68,735,585 字节），解压后只读对照；临时目录、下载包、探针与编译产物在完成后清理。
>
> 复审对象：`lib/include/captraw/dcp_apply.hpp`（551 行）、`lib/src/dcp_apply.cpp`（854 行）、`lib/tests/dcp_apply_smoke.cpp`（2945 行）；对照上游 `src/engine/dcp.cc` 的 `DCPProfile::apply`/`setStep2ApplyState`/`step2ApplyTile`/`needStep2` 与 `ApplyState::Data`、`src/engine/dcp.h`、`src/engine/iccstore.h/.cc` 的矩阵类型/表/方向、`src/engine/iccmatrices.h`、`src/engine/rawimagesource.cc:1272-1297,3739-3758`，以及 `lib/README.md` 的 `captraw_dcp_apply` 节和 `docs/ART-IMPORTS.json`。
>
> 独立验证证据：用 VS 2022 BuildTools MSVC x64 直接编译当前四个源文件与 smoke（`/std:c++17 /EHsc /O2 /W4 /permissive-`，无告警）后运行：
> - 无参数：**1162 checks / 0 failures**；带固定 ART `data/dcpprofiles`：**160 files, 160 parsed, 160 prepared, 160 applied；1642 checks / 0 failures**。
> - `node scripts/art-imports.mjs validate --upstream-root <review temp>/ART-...`：通过，**5 imports / 10 local files / 22 upstream files，22 个上游文件哈希验证通过**。
> - 定向边界探针（另行编译）：见 F1/F2/F3。真实 160 DCP 只验证准备/应用成功与有限性（合成 WB、相机矩阵、ProPhoto 工作空间），**不是 ART 像素或性能 oracle**。本次没有重跑根级 CMake/CTest 的 8/8，也没有链接 ART 运行时或 ICCStore。

## 结论

**切片可接受，无阻断项；没有发现 P0/P1/P2 问题。** 在正常及中等/极端有限但未溢出的输入下，`prepareDcpApply` + `applyCameraRgb` + `applyWorkingSpaceStep2` + `applyComplete` + tile 的矩阵方向、HueSat 快/慢路径、工作空间往返、Look/Tone/baseline 顺序、forward 选择、开关自动 disable、错误不写输出与 ART 固定源码一致。下面 3 个确认问题均为低严重度 P3（公共辅助常量精度/测试假锁定、被移动源对象状态、过保守的 tile 布局拒绝）；另有 1 个从前一 `dcp_color` 复审继承的 P3 状态分类问题。它们不改变正常 prepared profile 的像素结果。

## 确认的问题

### F1（P3，公共常量精度与测试假锁定）：`sRgbWorkingSpace().inverse_matrix` 使用未舍入到 float 的 double 字面量

- **位置**：`lib/src/dcp_apply.cpp:277-296`，尤其 `:281-286` 的 `kSrgbXyz` 九个 double 字面量与 `:291` 直接写入返回的 `DcpWorkingSpace`。头 `lib/include/captraw/dcp_apply.hpp:180-185` 宣称该辅助空间返回 ART 的 `{xyz_sRGB, sRGB_xyz}` 对。固定上游 `src/engine/iccmatrices.h:88-90` 的 `sRGB_xyz` 是 **`constexpr float[3][3]`**，`src/engine/iccstore.h:40` 定义 `TMatrix = const float (*)[3]`，`iccstore.cc:209-221,373-374,471-487` 的 `iwMatrices["sRGB"]` 就是这些 float 的指针。float 提升到 double 时应是 `static_cast<double>(3.1338561f)` 等，而不是 double 字面量 `3.1338561`。生产代码对 ProPhoto 已正确用 `static_cast<double>(float)`（`:260-275`），只有 sRGB 逆矩阵没有。
- **实测**：探针对比 9 个元素全部不同（9/9），最大绝对差 **4.18792725e-8**（`3.1338561` 的 double 字面量与 float 值 3.1338560581207275 之差）；其余如 `-1.6168667` 差 7.80e-9。头 `:141-149` 把 `inverse_matrix` 定义为 `ICCStore::workingSpaceInverseMatrix` 的对应常量、`:180-185` 宣称返回 ART 的 sRGB 对，README `lib/README.md:686` 也称其为 ART 的 sRGB 常量对；在公共 API 的 double 值层面并不精确（ProPhoto helper 在 `:177` 的“Same values”则正确，因为直接由 float 提升）。
- **影响范围**：`prepareDcpApply` 在 `dcp_apply.cpp:484-486` 通过 `toFloatMatrix` 把调用者给的 `DcpWorkingSpace` 转回 float，`sRgbWorkingSpace()` 的这九个值会舍入回与 ART 相同的 float 常量，所以**经 prepare 的像素行为不受影响**（smoke 的 sRGB 像素测试也因 `matrixFlat` 先转 float 而全部通过）。受影响的是直接读取/复用该公共辅助 `inverse_matrix` 做 double 运算的调用者，误差 ≤4.2e-8；不是渲染阻断。
- **测试问题**：`lib/tests/dcp_apply_smoke.cpp:121-124` 的 `kSrgbXyz` 用同一组未舍入 double 字面量，`:733` 用 `srgb.inverse_matrix[r][c] == kSrgbXyz[r][c]` 精确锁定实现，实际把错误精度锁成“真值”；`:732` 对 `xyz_sRGB` 却正确 compare `static_cast<double>(float)`。该断言不是独立 ART 对照。
- **建议**：辅助函数用 float 字面量/ART `sRGB_xyz` float 常量后再 `static_cast<double>`（或暴露/调用与 dcp_color 同一组 float 常量），测试改为锁定 `static_cast<double>(3.1338561f)`，并加“经 prepare 后 float 化与 ART 值逐位一致”。Phase 1/2 的像素逻辑无需改。

### F2（P3，移动语义/状态契约）：默认移动后被移动源仍 `valid()==true` 且 active 标志保留，但表/LUT 已被移走

- **位置**：`lib/include/captraw/dcp_apply.hpp:338-347` 默认 `DcpPreparedProfile(DcpPreparedProfile&&) noexcept = default` / 移动赋值及 `valid()` 契约：“True only after a successful prepareDcpApply() into this object (or a copy/move of such an object)”；`:370-410,412-419` 的 bool 标志与 vector/LUT 字段。默认逐成员移动复制 bool，对 `hue_base_`、`look_data_`、`tone_curve_` 的内部容器是移动走。
- **复现**（真实 `Canon EOS 100D.dcp`，人工补 baseline offset=1.0，ProPhoto 工作空间、默认开关全开、WB 5500/pre_mul=1/cam_wb=I，prepare 成功）：移动前 `applyComplete(30000,12000,8000)` 返回 `Ok` 输出 **63739.6016, 42288.7109, 25050.1074**；`DcpPreparedProfile moved(std::move(plan))` 后，被移动源 `plan.valid()==1`、`hueSatMapActive()==1`、`lookTableActive()==1`、`toneCurveActive()==1`、`needStep2()==1`、`baselineScale()==2`，但再次 `applyComplete(plan,...)` 仍返回 **`Ok`**，输出变成 **57182.7656, 26852.0547, 14657.1689**（HueSat/Look/Tone 表被移走而静默跳过）。移动到的 `moved` 输出与移动前逐位相同；因此不是移动目标问题，而是源对象仍自称有效。同理影响移动赋值后的源对象。
- **影响**：按标准 C++ 用法调用者通常不应继续使用 moved-from 对象；但该类型公开 `valid()` 且像素入口唯一前置条件是 `valid()==true`，源对象返回真且 `Ok` 的降级结果属于契约/静默错误风险。无越界/崩溃/内存错误；正常不复用 moved-from 的工作流不受影响。
- **建议**：实现自定义移动构造/移动赋值，移动后把源对象的 `valid_`（及 active/has 标志、基线等）复位为默认值，确保源对象调用像素函数统一返回 `NotPrepared`；或在头/README 明确 moved-from 对象任何 getter 与像素函数都不得使用。补“移动后源 `!valid()`、像素调用 `NotPrepared` 且出参不变”的测试；当前 `dcp_apply_smoke.cpp:1857-1866` 只检查移动目标，未检查源。

### F3（P3，tile 布局契约过严）：溢出检查拒绝头文件约定为可表示的布局

- **位置**：头 `lib/include/captraw/dcp_apply.hpp:515-518` 定义无效布局为 `stride < width` 或 `((height-1)*stride + width)` 不可表示；实现 `lib/src/dcp_apply.cpp:796-800` 检查 `tile.height > kSizeMax / stride`，等价于要求 `height*stride <= SIZE_MAX`，比头文件条件更强。
- **复现**：`DcpTile{width=1,height=2,stride=2^63,r/g/b 非空}`，按头条件 `(2-1)*2^63+1 = 2^63+1 <= 2^64-1` 可表示，应通过布局检查；实际 `height > kSizeMax/stride`（2 > 1）返回 **`InvalidArgument`（status 13）**，在任何像素调用前即返回。对 `width=1` 的上亿亿行 tile 不可能有真实缓冲，影响只是边界契约/不可达布局；`width=3,height=3,stride=5` 等真实 padded tile 正常。
- **建议**：用不溢出分解精确检查最后所需索引/范围，如先判 `height > 1 && stride > (kSizeMax - (width - 1)) / (height - 1)`（并按头文件 `+width` 约定统一），或保留保守检查但把头文件改成明确要求 `height*stride` 可表示并加边界说明。测试目前只测了 grossly invalid 的 `stride=1<width` 与 `stride=SIZE_MAX/2+3`（`dcp_apply_smoke.cpp:2009-2019`），未覆盖可表示边界。

### F4（继承前一轮的 P3 状态分类，不是新增算法问题）

`dcp_apply.cpp:135-151` 直接透传 `DcpColorStatus`；`dcp_color` 的 `makeXyzCam` 对有限矩阵溢出使行归一化和变为 Inf 时返回 `SingularMatrix`，而 `dcp_apply.hpp:197-206`（同前轮 `dcp_color.hpp`）仍把“非有限中间/最终矩阵”归在 `InvalidInput`。仅错误码分类，输出不写出参/无 NaN 泄漏；本模块的正常路径、真实 160 DCP 与测试不受影响。建议前轮 F1 修复时一并覆盖并在本模块加映射回归；不重复计为阻断项。

## 逐项核对结果（均以固定 ART 源码逐行对照）

### 1. `applyCameraRgb` = ART `DCPProfile::apply`

- **矩阵选择/方向**：`prepare`（`dcp_apply.cpp:465-478`）调用 `makeXyzCam`，`use_forward_matrix = hue_sat_active_ || input.settings.apply_look_table`；`xyz_cam` 是 Camera RGB→XYZ D50；`applyCameraRgb` 快路径预计算 `fast_matrix = work_inverse * xyz_cam`（`:489-493`；`multiplyFloatByDouble` 逐项保持 ART 的 float 累加语义），无 HueSat 时输出 `fast * camera`，不转 ProPhoto、不裁剪。慢路径预计算 `camera_to_prophoto = prophoto_xyz * xyz_cam`（`:494-498`）、`prophoto_to_working = work_inverse * xyz_prophoto`（`:499-504`），`apply` 输出 `prophoto_to_working * (HueSat 处理后相机)`。方向对照 `rawimagesource.cc:3739-3758`、`dcp.cc:1220-1343` 与 `iccstore.cc:209-221,471-487`：`work_matrix = workingSpaceInverseMatrix` 是 XYZ D50→working，`xyz_prophoto` 是 ProPhoto RGB→XYZ D50，`prophoto_xyz` 是 XYZ D50→ProPhoto RGB；`proPhotoWorkingSpace`/`sRgbWorkingSpace` 方向与 helper 映射一致（F1 仅 sRGB 逆矩阵的 public double 精度）。
- **快/慢路径与 HueSat 条件**：`dcp_apply.cpp:543-617` 与 `dcp.cc:1241-1342` 一致。慢路径先做 `camera_to_prophoto`，检查有限后 `rgbToHsvDcp`；只有其返回 true（非负最小通道）才 `applyHsdTable`；应用后 `h<0` 加 6、`h>=6` 减 6 一次，再 `hsvToRgbDcp`，最后 `prophoto_to_working`。负值像素跳过 LUT、仅走矩阵（不是 step2 的 max0）；step2 才 `FCLIP`/`CLIP01`/max0。`applyHsdTable` 返回 false 的防御分支跳过 HSV 变换转换原 ProPhoto 值；输入表/信息已有限，正常不会触发。新增的非有限输入/中间/输出检查返回 `InvalidInput`/`NonFiniteResult` 且不写出参，是安全增强（上游会传播 Inf/NaN）。
- **`apply_look_table` 交互**：ART `apply` 用 `makeHueSatMap` 后若 base 为空自动关 `apply_hue_sat_map`，然后 `makeXyzCam(..., apply_hue_sat_map || apply_look_table)`；第二个 `apply_look_table` 是调用者原始开关，即使 metadata 无 LookTable 也为真，只用于 forward 选择。`prepare` 的 `use_forward_matrix` 正是 `hue_sat_active_`（经 base 非空/有限校验后的有效 HueSat 开关）|| `input.settings.apply_look_table` 原开关（`:439-450,465-478`）。step2 的 Look 是否激活则按 `look_table.empty()` 自动 disable，由 `look_active_` 控制；与 ART `setStep2ApplyState` 的 `if (look_table.empty()) apply_look_table=false` 一致。`hasHueSatMap`/`hasLookTable` 与 parsed metadata 的 data 非空一致；未请求/未使用的畸形表不提前校验是已文档化的安全策略（parser 本身已拒绝畸形依赖），`data2` 仅在真正被选中使用时校验（`makeHueSatMap`）。

### 2. `applyWorkingSpaceStep2` = ART `setStep2ApplyState` + `step2ApplyTile`

- **baseline scale**：`prepare` 只在 `apply_baseline_exposure && metadata.baseline_exposure_offset` 时 `std::pow(2.0f, static_cast<float>(offset))`，非有限 offset/scale 拒绝，否则存 `baseline_scale_` 并置 `baseline_active_`；与 `dcp.cc:1363-1365` 的 `powf(2, baseline_exposure_offset)`（实参转换 float、float 结果）一致。`offset=0` 或下溢到 1/0 等保留 float 语义（下溢 0 允许；`0*finite=0`）；超大上溢到 Inf 被新实现以 `InvalidInput` 拒绝，而 ART 会得到 Inf 像素——已文档化的安全差异。`needStep2()`（`dcp_apply.hpp:361-364`）= `tone_active_ || look_active_ || baseline_scale_ != 1.0f`，逐字对应 `dcp.cc:2187-2190`；不检查 ProPhoto 标志正确。
- **工作空间→ProPhoto/返回矩阵**：`setStep2ApplyState`（`dcp.cc:1367-1392`）非 `"ProPhoto"` 时 `pro_photo = prophoto_xyz * workingSpaceMatrix`、`work = workingSpaceInverseMatrix * xyz_prophoto`；`prepare` 在 `!pro_photo_` 时建 `working_to_prophoto_ = prophoto_xyz * work_matrix`（`dcp_apply.cpp:505-513`），始终建 `prophoto_to_working_ = work_inverse * xyz_prophoto`（`:499-504`）；`pro_photo_ == true` 时 step2 跳过两转换（`:658-663,725-737`），apply 仍照 ART 使用两矩阵。`is_pro_photo` 对应 ART `working_space == "ProPhoto"` 名称判断，ProPhoto 辅助返回 true、sRGB false。
- **快路径**：`dcp_apply.cpp:632-646` 对应 `dcp.cc:1405-1416`：Look/Tone 均不激活时只逐通道乘 `exp_scale`，`exp_scale==1` 立即 `Ok` 不改值；否则结果即使为负或大于 65535 也不 clip、不转换工作空间（测试 `dcp_apply_smoke.cpp:1346-1388` 锁定 baseline only 负值/超 65535）。新实现额外检查 `scaled_*` 有限，溢出 Inf 返回 `NonFiniteResult` 不改输出。
- **慢路径顺序**：`dcp_apply.cpp:648-744` 逐项对应 `dcp.cc:1417-1505`：乘 baseline → 非 ProPhoto 转 ProPhoto → 三通道 `artMax(x,0)` → Look（若活动）：`FCLIP(0..65535.5)`、RGB→HSV、`applyHsdTable(Look)`、`s/v = CLIP01`、`h` 单次回绕、HSV→RGB → Tone（若活动）：`AdobeToneCurve::apply`（LIM 0..65535、LUT、保色相 RGBTone）→ 非 ProPhoto 用 `prophoto_to_working_` 回工作空间。Look 的 `FCLIP` 在 max0 之后、Tone 在 Look 之后、回程转换在 Tone 之后；`s/v` 裁剪只发生在 Look 活动时；Look 不活动但 Tone 活动仍执行 max0 与前后转换。最终输出保持 working-space RGB；ProPhoto 工作空间跳过回程。新增的每步有限检查（`NonFiniteResult` 不写出参）是安全增强。
- **LUT/表不在像素调用重算**：`prepareDcpApply` 一次构建 HueSat 基表、`DcpTableInfo`、Look data 拷贝、AdobeToneCurve 65536 LUT 和全部 float 矩阵，存入 `DcpPreparedProfile`；像素 `applyCameraRgb`/`applyWorkingSpaceStep2`/`applyComplete` 只读这些成员，不调用 `makeXyzCam`/`makeHueSatMap`/`makeLookTableInfo`/`build`，没有全局、静态可变或日志。`pro_photo_` true 时 `working_to_prophoto_` 保持零矩阵，本来就不被 step2 使用。`is_pro_photo=false` 但给 ProPhoto 矩阵的测试（`dcp_apply_smoke.cpp:1578-1599`）与 ART 按名称/显式 flag 行为一致。

### 3. `prepareDcpApply`、开关、错误、可拷贝/移动与 tile

- **校验顺序/错误**：`dcp_apply.cpp:350-523` 按头 `:428-437` 的固定顺序：(1) ColorMatrix1 非零/有限 → (2) working_space.matrix 与 inverse_matrix 有限且可逆（用 `invert3x3` 阈值，不核对互为逆，符合头 `:156-160`）→ (3) 请求的 HueSat dims/base/data 与有限性 → (4) 请求的 Look dims/data 与有限性 → (5) 请求的非恒等 Tone LUT → (6) 请求的 baseline → (7) `makeXyzCam` → (8) float 矩阵累积/有限检查。本地 `plan` 成功后立即移动提交 `out`；前面任一失败/异常 `out` 完全不变。`bad_alloc` 映射 `OutOfMemory`，其余异常 `InternalError`；没有未捕获异常逃出 `noexcept`。校验目的/严重度与 README 基本一致；F1/F2/F3 是上述边界缺口。`hasToneCurve()` 只看存在且至少一点 `x != y`（`toneCurveHasDifference`），全 `x==y` 的恒等（即使手写畸形）按 ART `curve_is_linear` 视为无曲线；该段没有按 `DcpToneCurve::is_identity` 误启用。
- **forward/preferred/0xFFFF**：`prepare` 不自行解析 metadata 的 50779/50722/forward tags，直接透传 `makeXyzCam` 的 `preferred_illuminant` 与有效开关；`makeXyzCam` 已逐项对照固定 ART 的 preferred 过滤、第二光源 raw `0xFFFF` 哨兵、双矩阵混用与 ColorMatrix2 回退（前一切片复审已列）。`prepare` 额外用 `input.settings.apply_look_table` 原开关决定 forward，即使 metadata 无 Look 也如此，属于容易误改但实现正确且 README `:690-709`/头 `:439-450` 明确的 ART 细节。
- **开关与自动 disable**：四个 `DcpApplySettings` 默认全开，一处一个阶段对应 ART 调用者四开关；`apply_hue_sat_map` 只经 HueSat 表选择影响 apply；`apply_look_table` 同时是 apply 的 raw forward 项与 step2 的 Look 有效项；`apply_tone_curve`、`apply_baseline_exposure` 只经各自表/scale；缺表时有效 active=false、scale=1。`needStep2()` 如上。与 `setStep2ApplyState` 的文件内空表禁用逻辑一致；唯一未覆盖 ART 分支是 **Adobe 版权 profile 缺失 50940 时 ART 注入 ACR 默认曲线**，头 `:542-543` 与 README 明确列为未包含，不计为漏做；真实 profile 若依赖该注入，本切片与 ART 输出会有差异，必须在装配层补/声明。
- **拷贝/移动**：拷贝构造/拷贝赋值确实复制完整计划和容器/LUT；移动目标完整。移动源问题见 F2。`prepareDcpApply` 失败时不会把 `valid_` 置真；`DcpPreparedProfile` 默认构造 invalid；通配失败探测 `PlanProbe` 检查 `out` 变换前后一致。
- **tile**：`applyTile`（`dcp_apply.cpp:779-831`）检查 `valid()`→NotPrepared、空 tile→Ok、空指针→InvalidArgument、stride/溢出布局→InvalidArgument（F3 边界比头更强）、**先全 tile 预扫描每个有效元素有限性**→InvalidInput 时不写任何元素，然后逐像素调用同一函数，只在 `Ok` 后回写该像素；`NonFiniteResult` 时当前像素未写、之前成功像素已写，头 `:520-525` 与 README 已明确“调用者丢弃整块输出，严回滚用单像素 API”。padding 严格不读不写；支持 in-place。当前无测试证明 `applyCompleteTile` 在某像素第二步失败时保留该像素旧值但丢弃前面已写（语义正确：单像素出参局部在成功末尾写；可补定向测试）。
- **工作空间 `is_pro_photo`/方向**：`proPhotoWorkingSpace` 的 18 个矩阵值与 ART `xyz_prophoto`/`prophoto_xyz` float 提升到 double 逐位一致（测试 `:706-727` 锁定 18 个值及双向乘积）。sRGB 的 `matrix` 值与 `xyz_sRGB` float 提升一致；`inverse_matrix` 的 F1 偏差见上。`prepare` 不要求两矩阵精确互逆，只判断各自可逆，符合 ART 内置 float 近似互逆现状（产品误差在容差内）。

## 测试评价与真实盲区

- **已实测**：MSVC x64 `/W4` 编译当前源码 + smoke 无告警；默认 **1162/0**，真实目录 **1642/0（160/160/160/160）**；`art-imports validate` **5/10/22 通过且 22 文件哈希一致**。这些是本轮亲自编译运行，不是转述自报数字。
- **测试设计**：`testWorkingSpaceHelpers`、`testStatusMessages`、`testPrepareBasicsAndSwitches`、`testApplyCameraRgb`、`testApplyStep2BaselineAndClip`、`testCompleteReuseAndTile`、`testForwardMatrixAndPreferred`、`testPrepareErrors` 覆盖宽；有手算矩阵/色彩值、独立 double 矩阵参考 `ref::applyHueSatRef`/`ref::step2Ref`、开关组合与优先错误顺序、全异常/不写出参探测、tile padding/预扫描/不完整写入语义。**但** `ref` 的 Look/Tone/HSV 阶段直接调用被测公共 `dcp_tables` 函数（测试 `:214-253,266-341`），不独立重写 HSD/Tone 数值，只独立验证矩阵组合、方向和裁剪/调用顺序；`testWorkingSpaceHelpers` 对 sRGB 逆矩阵的精确断言是假锁定（F1）。它也没有验证 prepare 后 helper 必须转 float 逐位等于 ART float（只是碰巧 `matrixFlat` 转 float，掩盖了 F1 对准备路径无影响的事实）。
- **确认盲区**：① 移动源对象没有断言（F2，`:1857-1866` 只测目标）；② tile 溢出只测明显非法布局，没测可表示边界（F3，`:2009-2019`）；③ `sRgbWorkingSpace().inverse_matrix` 精确值 oracle 错（F1），OR 测试参考不是独立 ART 表；④ 无 ART 运行时/ICCStore/Imagefloat 或真实像素比较，所以不能证明全管线输出与 ART 位级/像素级一致；⑤ 参考用 double 矩阵乘法而实现是 float 逐项，容差 `5e-5` 只能证明近似/方向；⑥ `prepareDcpApply` 的异常分支 `OutOfMemory`/`InternalError` 与 `bad_alloc` 注入没有实际触发测试（只读代码），`prepareDcpApply` 的 `InternalError` 实际不可达；⑦ 真实 DCP 扫描只测试合成 WB/相机/ProPhoto 下 `Ok` 与有限性，未覆盖每个 profile 的 sRGB/自定义工作空间或与 ART 数值比对；⑧ 未做 Linux/GCC/32 位/ASan/UBSan/fuzz 或性能测量（本轮只额外做了编译与边界探针）。
- **不是测试盲区但需装配层注意**：本切片不实现 ICCStore/ICC profile 加载、tile 并行、像素图像容器、DCP 嵌入提取、Adobe 版权默认曲线注入；`applyComplete` 一次性等价两步，不能重复调用任一步；tile 错误后非回滚语义；`DcpApplySettings` 默认全开与 ART 调用者真实默认由装配层负责；`working_space` 矩阵校验可逆阈值会拒绝行列式 <1e-10 的自定义缩放空间（API 已声明阈值）。无 C ABI 变更/不并入 `captraw/kernel.h`；manifest 与 README 中该切片的“未包含”声明一致。

## 建议与验收

**结论：可接受，不阻断合并。** 建议在合并前或紧随修复 F1（改用 float 来源并更正测试锁定，避免把假精度固化）、F2（移动源置无效或文档禁止使用并加测试）、F3（精确溢出检查或修正头文件措辞并补边界测试）；F4 随前轮 dcp_color 状态分类一起修。三项均 P3，不影响两个正常阶段的像素算法与真实 160 DCP 的准备/应用成功。若需宣称完整 ART DCP 输出等价，还必须补 Adobe 默认曲线注入策略、真实 ART pixel oracle 与自动差分（当前未做）。临时下载包/解压 ART、编译 exe、探针与构建脚本均由本复审在独立临时目录中持有，完成后按绝对路径核对并清理；固定上游源码未改。


## Lead 后续处理（P3，2026-12-20）

F1–F3 已由原实现修复：sRgbWorkingSpace inverse 改由 ART float 字面量转 double，并更正测试 oracle；默认移动后源对象复位为未准备（valid false，像素/tile 返回 NotPrepared、不写输出，自移动 no-op）；tile 文档统一为要求 height*stride 可表示（比末行末端条件更保守的 overflow-safe 规则）并加越界测试。另移除 clang-cl 报告的 apply smoke 两个未使用函数；apply smoke 1162→1220 checks，root MSVC 8/8，真实 160 DCP 扫描带扫描 1700 checks/0（metadata 2437/2598）。F4 确认 dcp_color 当前已将非有限行和归 InvalidInput，无需再改。
