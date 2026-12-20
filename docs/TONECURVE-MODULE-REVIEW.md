# CaptRAW 色调曲线模块只读复审（TONECURVE-MODULE-REVIEW）

> 复审日期：2026-12-20。对象：`lib/modules/tonecurve/tonecurve_module.cpp`、`lib/tests/tonecurve_module_smoke.cpp`（2140 行）、`lib/include/captraw/dcp_tables.hpp`、`lib/src/dcp_tables.cpp` 的 `AdobeToneCurve` 实现、`lib/include/captraw/kernel.h`、`lib/modules/exposure/exposure_module.cpp`（ABI 对照）、`lib/CMakeLists.txt`、`lib/README.md` 相关节（1057–1178、1182、1196–1205、1314–1318）。
> 写入范围：只新增本文件；未改任何源码/测试/CMake/README/既有文档；未 commit/push。
> 实跑验证（独立 `%TEMP%` 目录，结束已清理；`lib/` mtime 未变）：使用 `vcvars64.bat`（MSVC 14.44.35207）+ CMake + Ninja 的 `Release`、`BUILD_SHARED_LIBS=OFF` 配置构建 `captraw_tonecurve_module` 与 smoke，运行 `ctest -R captraw_tonecurve_module_smoke` → **2357 checks, 0 failures，Passed**；`dumpbin /exports captraw_tonecurve_module.dll` → **1 function / 1 name：`captraw_module_query_v1`**。另用 Node 独立重算 15 个冻结向量与线性手算值，并用临时 C++ 探针跑了 10 项 smoke 未覆盖的边角（见 §2、§3）。共享配置、POSIX、clang/ASan、ART 运行时 oracle 未由本次复验。

## 0. 结论

- **可接受。** 未发现色调曲线模块自身（参数容器解析、ROI/stride/重叠/取消/错误码/异常处理/descriptor/链接）的功能性 bug；smoke 2357 checks 本次独立复现通过，冻结向量经独立实现重算吻合。
- **1 个继承自 `captraw_dcp_tables` 的数值边界（低，已探针复现，非模块新增逻辑）**：x 间距为有限但极小的非恒等曲线可通过 `AdobeToneCurve::build` 校验，样条系数在 double 中溢出，模块返回 `OK` 却写出 NaN（F1）。
- 其余为低严重度文档措辞/测试缺口/平台信息项（F2–F4），不阻断。
- 上一轮复审 `KERNEL-ABI-REREVIEW` 的 L2（执行器空 ROI 短路跳过算子参数校验）在色调曲线模块中已被 README 明写并由 `test_executor_short_circuit_params`（smoke:1784–1865）钉住；L3 越界枚举强转已改用 `enum_from_bits`（smoke:41–47, 1433, 1438）；A/B 输出别名修复之外的参数/像素缓冲重叠也经探针确认安全。

## 1. 参数契约与解码（重点 1）

| 检查项 | 位置 | 结论 |
|---|---|---|
| 空参数恒等 | module:317–345、388–395；README:1084–1087 | `params_size == 0` 时完全忽略 `params`（可 NULL/非 NULL）；`identity` 保持 true，仅做 `memcpy` 进出，不做 LIM/算术 → `-0.0`、负数、>65535、±Inf、NaN payload（含 signaling NaN）位级保留。smoke:622–721 覆盖 qNaN payload/±0/±Inf/越界；本次探针 A 额外确认 sNaN（0x7F800001）等位级不变（0 mismatches） |
| 头字段小端/顺序 | module:189–219, 224–246；README:1088–1103 | `read_u16/u32/u64_le` 为显式移位，`read_f64_le` 组装 uint64 后 `memcpy` 成 double；全程无未对齐类型访问。magic `0x31505443` → 字节 `C T P 1`；version=1、flags=0、reserved=0 任一不符即 `INVALID_ARGUMENT`，随后才判 count 上下限、再判 `params_size == 16 + 16*N`；`params` 为 NULL 或 `size<16` 先行拒（不会读越界）。与 README 校验顺序一致 |
| 长度溢出/边界 | module:237–253 | `count` 先限制 1..65536，随后 `uint64_t(16) + uint64_t(count) * 16` 最大 1,048,592，无溢出；`0xFFFFFFFF` 在乘法前被拒；`params_size` 精确相等（尾随字节/截断均拒）后才 `points.resize(count)`（≤65536）并逐点读 16 字节。smoke:1115–1237 覆盖 magic/version/flags/reserved、count 0/65537/0xFFFFFFFF、1..15 短头、截断、4/5 点错配、尾随字节；:1280–1329 覆盖 count=65536 合法上限并可执行；本次探针确认 `params_size=UINT64_MAX` 配有效头 → `INVALID_ARGUMENT` |
| 恒等捷径与空曲线 | dcp_tables.cpp:781–790；module:237–240 | `all_equal` 用 `p.x == p.y`（NaN 不满足故 NaN 对被拒；`+0.0 == -0.0` 满足，本次探针 E 确认按恒等逐位复制；`(+inf,+inf)` 接受）；空点集在 `build` 中是恒等 Ok，但模块容器层 `count==0` 已先拒，故不可达，与 README:1097 一致。smoke:687–718 覆盖全等、两点 `(0,0)-(1,1)` 非斜坡、越界重复、`(+inf,+inf)`、单点 `(0.5,0.5)`；本次探针确认 NaN 对 `INVALID_ARGUMENT` |
| 非恒等校验委托 | dcp_tables.cpp:792–812；module:334–339 | N<2、非有限、越界 [0,1]、x 非严格递增 → `InvalidToneCurve` → `INVALID_ARGUMENT`，LUT 为空、不写输出。smoke:1239–1257 的 11 组畸形曲线逐项对应（单点/递减/重复 x/越界 x/y/NaN/Inf/非严格递增）；本次正规 3 点对照曲线输出有限且合理（32768 灰 → 16384.2） |
| 恒等判定 | module:322–339；dcp_tables.cpp:298–299, 774–848 | `identity = !curve.ready()`：全 x==y 时 `build` 返回 Ok 且 LUT 空 → true；近恒等（endpoints (0,0)/(1,1) 且 abs(x−y)<9e-6）走 `ToneKind::Empty` 仍生成 65536 项 LUT → `ready()==true`、`identity=false`，受 LIM 裁剪（smoke:884–929 验证 `-10→0`、`70000→65535`、NaN→0、32768→32768）；非恒等合法曲线 → `ready()==true`；`build` 失败已在 `:336–338` 提前返回，不会误判恒等 |

## 2. 数学与像素语义（重点 1 续）

- **ART 语义核对**（`dcp_tables.cpp:71–83, 850–921`）：`artLim(v,0,65535)` 的 `artMax(low, artMin(v, high))` 顺序使 NaN→0、负→0、>65535→65535；`setLutValue` 先 `artMax(value,0)`，`index != index` 防 NaN，`index > 65534` 取 `lut_[65535]`，否则 float 索引线性插值；`apply` 七个比较分支 + `rgb_tone` 先保存 `rold/gold/bold` 再映射 r、b 并算中间通道 `g' = b' + (r'−b')·(g−b)/(r−b)`。与 `dcp_tables.hpp:301–311` 及 README:1118–1123 一致。
- **冻结向量独立重算**：按自然三次样条（`computeNaturalSpline:260–289`，端点二阶导 0）、65536 项 float LUT（`build:836–845`：`t=(double)(float(i)/65535)`，`lut=(float)getVal(t)*65535`，`ToneKind::Spline` 截断负溢出 `std::max(r,0)`）与 ART RGBTone 公式用独立 Node 程序（`Math.fround` 模拟 float32）重算 `kCurveC` 的 15 个输入用例：**15/15 全部吻合（最大绝对误差 ≤0.25，实际 <0.01；0 mismatches）**；线性两点曲线手算值 `32767.75`、`46383.75/31383.75/21383.75`、`49151.25/16383.75/16383.75` 精确一致；LUT 端点 `LUT[0]=3276.75`、`LUT[65535]=62913.59765625`、`LUT[32768]=35036.40234375` 与冻结值一致。**期望值不是用被测模块或 `AdobeToneCurve` 生成的**（测试文件头/README 声明属实；测试内 `ref_linear_apply` 为独立线性参考，`verify_curve_c_output` 用冻结表查值）。
- **HDR/非有限像素**：+1 EV 之外此处为色调曲线；`1000` 经 LIM 后映射到 LUT，不额外裁剪输出；负值、>65535、NaN、±Inf 按 LIM+RGBTone 处理（smoke:273–287, 764–783 断言了 >65535/负值通道结果、NaN→0、比例保色相 0.4）。输出写入后输入缓冲逐位不变（每用例 `expect_storage_equal`）。
- **每次 execute 构建 LUT**：`AdobeToneCurve curve;` 局部、无静态缓存/全局状态；参数、LUT 全部局部，无跨调用残留。所有失败路径在进入像素循环前返回，不写输出。

## 3. ROI/stride/重叠/取消/异常（重点 2）

| 检查项 | 位置 | 结论 |
|---|---|---|
| 前置校验顺序/错误码 | module:287–315；executor.cpp 既有顺序 | request/input/output NULL → `INVALID_ARGUMENT`；视图校验透传 `INVALID_BUFFER`/`UNSUPPORTED_FORMAT`；仅接受 RGB32F_LINEAR（RGBA 有效 → `UNSUPPORTED_FORMAT`）；非法 ROI、非零/负 halo、越界 ROI → `INVALID_ARGUMENT`。smoke:1331–1498 全量覆盖；畸形 view 涵盖 data NULL、size 0/143、宽高 0/负、reserved、stride 44/50、未对齐、`INT_MAX×INT_MAX` 溢出 |
| 参数解析在空 ROI 之前（直接 execute） | module:317–350 | 直接调用 `op.execute`：坏参数即使 ROI 为空也 `INVALID_ARGUMENT`；有效参数/零参数空 ROI → `OK` 不写。smoke:1747–1767；经执行器时短路顺序与 README:1132–1135 一致，smoke:1784–1865 明确钉住（坏曲线/短载荷/坏 magic 被跳过返回 OK；NULL+非零 size 仍 `INVALID_ARGUMENT`；已映射空输入跳过；直接 execute 同参数 `INVALID_ARGUMENT`） |
| 包含关系与寻址边界 | module:351–397 | `rect_contains(output_roi,input_roi)` 在两者均非空且各自合法、位于各自 bounds 内时成立；`origin_x/origin_y/columns/rows` 均来自 `input_roi`，输入按 `input.row_stride_bytes`、输出按 `output.row_stride_bytes` 同行列坐标寻址。偏移上界 `(h−1)·stride+row_bytes ≤ size_bytes`（validate 保证），输入/输出均可证明不越界；纯计算无整数溢出路径。支持不同 padding stride、x/y 偏移 ROI、大/小输入输出（smoke:932–1113 覆盖，期望逐 float 校验、ROI 外与 padding 逐位不变） |
| 只写映射 ROI | module:377–397 | 写 `out_row+offset` 仅覆盖 `input_roi`；identity 也按 input_roi 复制；输入只读（smoke 所有成功/失败用例断言输入不变） |
| 视图重叠 | module:257–281, 354–359；README:1136–1141 | 对声明的 `[data, data+size_bytes)` 做饱和端点重叠判定；重叠且非完全相同视图（全字段相等才允许原位）→ `INVALID_ARGUMENT` 不写；相同视图允许逐像素原位（smoke:1513–1565，结果与异位逐位一致，含空参数 NaN/±0 位级不变）；部分重叠双向、同基址不同 stride/size 拒绝且存储不变（:1567–1609）；相邻不重叠接受且输入不变（:1611–1649）。本次探针 C 额外验证带 padding stride 的内部 ROI 原位 == 异位（0 diffs） |
| 取消 | module:377–380；executor 三检查；README:1142–1147 | 每行处理前调用 `captraw_cancel_requested(request->cancel)`，非零 → `CANCELLED`；恒等模式同样轮询；执行器入口/映射后/execute 后共 +3，4 行成功 = 7 次。smoke:1934–2060 验证完成 7 次、入口取消（1 次、不写）、首行取消（3 次、不写）、行间取消（4 次、仅第 0 行已写、后续/填充不变）、执行后取消（7 次、全写但 `CANCELLED`）、空 ROI 取消优先/OK、恒等取消（4 次、仅第 0 行复制）、取消回调抛异常（执行器入口与直接 execute 都 `CANCELLED`、不写输出）。核对一致 |
| 异常映射 | module:328–345 | `parse_params` 的 `points.resize` 与 `curve.build` 的 vector/LUT 分配都在 `try` 内；`std::bad_alloc` → `ALLOCATION_FAILED`，其他异常 → `INTERNAL`，均不写输出；`AdobeToneCurve` 默认/移动构造为 `= default` 不抛。循环内 `memcpy`/`apply`/`captraw_cancel_requested` 均 noexcept/不抛（取消回调异常已在 `captraw_cancel_requested` 捕获）。无异常逃出 C ABI 的路径 |

## 4. Descriptor / 链接 / CMake / README / 测试（重点 3）

- **Descriptor 与导出**：module:401–429 `captraw.tonecurve` 1.0.0、CPU、RGB32F_LINEAR→RGB32F_LINEAR、`state==nullptr`、函数指针非空；manifest `captraw.modules.tonecurve` 1.0.0、ABI 取 `CAPTRAW_KERNEL_ABI_*`、`backend_mask=CAPTRAW_BACKEND_FLAG_CPU`、GPL-3.0-or-later、CaptRAW Contributors；入口 `extern "C"`、`CAPTRAW_MODULE_EXPORT`、`noexcept`、签名与 `module_loader.h` 契约一致。smoke:529–570 逐字段断言；加载 identity 错配/版本错配拒、加载/卸载幂等/重载在 main:2074–2134 覆盖。**Windows 静态配置实测 `dumpbin /exports`：仅 1 个导出名 `captraw_module_query_v1`**（与 README:1068–1069 的 Windows 声明一致；共享配置本次未重跑，采信 lead 实跑）。
- **链接/ODR**：模块只包含 `captraw/module_loader.h` 与 `captraw/dcp_tables.hpp` + C++ 标准头（module:69–79），不引用内核私有头/状态；`AdobeToneCurve` 实现只来自静态 `captraw_dcp_tables`（其 PUBLIC 传递 `captraw_dcp_metadata`），测试可执行只链接 `captraw_kernel`（不链接 dcp 静态库），同一二进制内无重复定义；模块自身为每次调用局部对象、无全局可变状态、无线程。CMake:73–88 定义静态 `captraw_dcp_tables`/链接 metadata；:173–182 模块 `SHARED`、`PREFIX ""`、`OUTPUT_NAME`、链接 `captraw_kernel`+`captraw_dcp_tables`、`/W4 /permissive-`；:258–271 smoke 链接 `captraw_kernel`、`add_dependencies(... captraw_tonecurve_module)`、参数 `$<TARGET_FILE:captraw_tonecurve_module>`；总 CTest 9 个（kernel:193、loader:235、exposure:253、tonecurve:268、metadata:282、tables:293、color:304、colortemp:315、apply:326），与 README:150–154 的 9/9 一致。本次实跑 CTest 显示 tonecurve 注册为 test #4，参数解析正确。
- **README 计数准确性**：逐项相加 `292+91+1929+2357+2437+9763+932+54,080+1220 = 73,101` ✓；叠加 160 DCP 扫描 `+161（metadata 2437→2598）+480（apply 1220→1700）= 73,742` ✓。tonecurve 2357 本次独立复现；其余 8 项计数仅核对 README 内部一致（未重跑）。README:1057–1178 的模块契约、校验顺序、重叠/取消/异常语义、未验证清单（无 ART oracle、POSIX、clang/ASan、真实 DCP 驱动）与代码和本次观察一致。
- **测试不以被测函数当 oracle**：冻结向量来自文件头声明的独立 Python 实现（不是模块或 `AdobeToneCurve`），本次用另一份独立 Node 实现重算吻合；测试内线性参考/手算值独立；`test_roi_mapping` 用 `captraw_roi_map_input` 算期望值与被测映射包装对比，属于内核公开规范映射的一致性校验（包装本身还会重算校验），可接受。测试覆盖不到 `ALLOCATION_FAILED`/`INTERNAL` 分支属于 ABI 注入限制。

## 5. 发现清单（按严重度）

### F1 [低｜已确认，继承自 captraw_dcp_tables，非模块新增逻辑] 极小但有限的 x 间距使样条溢出，模块返回 OK 却输出 NaN
- **位置**：`dcp_tables.cpp:260–289`（`computeNaturalSpline` 的 `(ys[i+1]-ys[i])/(xs[i+1]-xs[i])` 除以极小 dx 溢出为 ±inf，回代出现 `-inf*0` → NaN）、`:325–329`（`std::max(r,0.0)` 对 NaN 返回 NaN，LUT 全 NaN）；触发路径 `tonecurve_module.cpp:334–345`（`build` 返回 Ok、`ready()` 为 true）→ `:390–397`（apply 后写出 NaN）；README:1110–1113 仅列 N≥2/有限/[0,1]/严格递增为“合法”。
- **复现**（本次探针，经真实模块 DLL + `captraw_execute_serial`）：参数曲线 `{(0,0),(1e-310,0.5),(1,1)}`（同样 `1e-320`）各点有限、x 严格递增，输入灰 `(32768,32768,32768)` → 返回 **status=0 (OK)**，输出 **(-nan(ind),-nan(ind),-nan(ind))**；对照正规三点 `{(0,0),(0.5,0.25),(1,1)}` → status=0，输出有限 16384.2。均值/单调样条在极小间距下 double 中间量溢出，而校验与 LUT 生成未检查非有限性。
- **影响**：合成/恶意参数可让合法返回码输出 NaN；真实 DCP ProfileToneCurve 的坐标间距为正常量级，不易触发；ART 派生算法同样存在此数值上限，模块按契约完全委托 `build`。
- **建议最小修复**：在 `AdobeToneCurve::build` 计算样条后检查 `ypp` 或生成的 65536 项 LUT 是否全有限（任一非有限 → 返回 `InvalidToneCurve` 并清空 LUT，模块自然映射为 `INVALID_ARGUMENT`、不写输出）；若不改 ART 语义，则在 README:1110–1113 明确“极小间距可能产生非有限 LUT，未做数值防御”，并补一条测试锁定。严重度低，不阻断当前接受。

### F2 [低｜文档措辞/测试小缺口] “重叠视图一律 INVALID_ARGUMENT”未限定空 ROI 短路
- **位置**：`README.md:1138–1141` vs `tonecurve_module.cpp:347–350`（空输出 ROI 或空输入 ROI 的 `OK` 返回早于 `:354–359` 重叠检查）；`tonecurve_module_smoke.cpp:1500–1650` 的重叠用例均使用非空 ROI。
- **说明**：非空 ROI 下重叠且非完全相同的视图确实 `INVALID_ARGUMENT` 且零写入；但当 `output_roi` 或 `input_roi` 为空时，代码先返回 `OK`，完全不检查重叠（也不会有写入）。README:1130–1131 的流程顺序已隐含这一点，但 :1138–1141 的绝对措辞与测试未钉住。建议在 :1138 加“（非空 ROI 时）”并补一条空 ROI + 重叠视图返回 `OK` 且零写入的直接/执行器用例。

### F3 [低｜测试覆盖补充]
- `ALLOCATION_FAILED` / `INTERNAL` 分支（`tonecurve_module.cpp:340–344`）无法通过当前公共 ABI 注入 `bad_alloc`，只有代码审查；本次确认 `AdobeToneCurve` 构造/移动不抛、所有可能分配均在 `try` 内。
- 恒等捷径的 `+0.0/-0.0` 点对、NaN 点对、signaling NaN 像素、参数缓冲与输入/输出像素缓冲重叠、带 padding stride 的原位内部 ROI、`params_size=UINT64_MAX`：smoke 未覆盖，本次临时探针均验证安全/符合 `==` 语义（见 §6）。可选加入 smoke 防回归。
- 取消行间/执行后部分写出的测试使用两点线性曲线（`test_cancellation`），未用 N=5 样条；两者共用同一循环，风险极低。

### F4 [低｜信息，非 Windows 导出卫生]
- 任务背景“导出仅 `captraw_module_query_v1`”与 README:1068–1069 的 Windows `dumpbin /exports` 陈述本身准确（本次静态配置实测确认）。在 ELF/Mach-O 上，模块静态链接的 `captraw_dcp_tables`/`captraw_dcp_metadata`（及静态内核配置下的 `captraw_*` 公共函数）没有 `-fvisibility=hidden`/版本脚本，默认可见性会把这些 C++/C 符号一并导出；不是功能错误，若希望跨平台单入口导出，需给模块目标加 hidden visibility 或导出列表（并保留 `CAPTRAW_MODULE_EXPORT` 的 default 属性）。POSIX 未构建验证。

## 6. 本次独立验证记录

- **构建/运行**：`vcvars64.bat` + `cmake -S lib -B <temp> -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF`，目标 `captraw_tonecurve_module captraw_tonecurve_module_smoke`；`ctest -R captraw_tonecurve_module_smoke -V` → `captraw_tonecurve_module_smoke: 2357 checks, 0 failures`，`1/1 Passed`，约 0.03 s。构建目录与脚本已删除；仓库文件未改动。
- **导出**：`dumpbin /nologo /exports captraw_tonecurve_module.dll` → `1 number of functions / 1 number of names`，唯一名称 `captraw_module_query_v1`。
- **冻结向量**：独立 Node（double 样条 + `Math.fround` LUT/RGBTone）对 15 组 `kCurveCCases` 0 mismatches（容差 0.25）；线性三点手算值精确；LUT 端点与关键值一致。
- **临时 C++ 探针（链接静态内核、经 `captraw_module_load` 加载真实模块 DLL，全部通过，fails=0）**：A 恒等空参数对 sNaN/qNaN payload/负零位级保留；B 参数缓冲位于输出像素缓冲内 → `OK`，灰 32768 输出 `35036.402`；C padding stride 内部 ROI 原位 == 异位逐位相同；D 空 ROI + 相同视图 → `OK` 零写入；E `(0,-0)` 恒等点对接受且位级复制、NaN 点对与 `UINT64_MAX` size 均 `INVALID_ARGUMENT`；F 参数缓冲位于输入像素缓冲内 → `OK`，`(60000,30000,10000)` 输出 `60101.988/28924.000/8138.676`。
- **数值边界探针**：见 F1（`1e-310`/`1e-320` 间距 → OK + NaN，已复现）。
- **未验证**：共享配置本轮未重跑（采信 lead 两套 9/9 报告），POSIX/macOS 构建与 dlopen 路径，clang/ASan 下本模块，ART 完整渲染像素 oracle，`/WX`；真实 `data/dcpprofiles` 驱动本模块也未跑。

## 7. 结论

**可接受**：模块实现与 README 契约逐条一致、smoke 实测通过、冻结期望独立重算成立、Windows 导出表符合声明。建议不阻断合入；可选后续：按 F1 在 `build` 增加非有限 LUT 防御或至少记录已知数值边界；按 F2/F3 补一处措辞与几条边角用例；若追求跨平台最小导出面，按 F4 加隐藏可见性。


## Lead 后续处理（TONECURVE P3 后续，2026-12-20）

F1 已由 dcp-tables 在 `AdobeToneCurve::build` 修复：样条 ypp 或最终 float LUT 任一非有限即返回 `InvalidToneCurve`，清空旧 LUT、不残留 NaN，模块自动映射 `INVALID_ARGUMENT` 且不写；精确 `(0,0),(1e-310,0.5),(1,1)` 及多种近退化间距补回归，正常 `1e-8` 小间距仍接受；dcp_tables smoke 9763→10438 checks。F2：lib/README 已补充“空 ROI 在更早步骤 OK 零写入，重叠检查仅在非空 ROI 路径执行”。F3：sNaN payload/参数重叠/原位 padding/空 ROI 重叠等未全部加入仓库 smoke（复审临时探针已验证），仅保留新增数值守卫回归。F4 仍为跨平台可见性信息，本轮未改导出策略。root MSVC 静态 9/9 通过（tables 10438，总 73,776）；P3 修复后未重跑 Clang ASan。
