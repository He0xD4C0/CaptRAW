# CaptRAW 白平衡模块只读复审（WHITEBALANCE-MODULE-REVIEW）

> 复审日期：2026-12-20。对象：`lib/modules/whitebalance/whitebalance_module.cpp`、`lib/tests/whitebalance_module_smoke.cpp`、`lib/include/captraw/colortemp.hpp`、`lib/src/colortemp.cpp`、`lib/include/captraw/kernel.h`、`lib/modules/exposure/exposure_module.cpp` 与 `lib/modules/tonecurve/tonecurve_module.cpp`（ABI 对照）、`lib/CMakeLists.txt`、`lib/README.md` 白平衡节/计数、`docs/TONECURVE-MODULE-REVIEW.md`（仅作参考）。
> 写入范围：只新增本文件；未改任何源码/测试/CMake/README/既有文档；未 commit/push。
> 实跑验证（独立 `%TEMP%\wb-review-20261220` 目录，结束已清理；`lib/` 未改动）：使用 MSVC 14.44 BuildTools（`vcvars64.bat`）+ CMake + Ninja，`BUILD_SHARED_LIBS=OFF` 与 `ON` 两种配置**全量构建并运行完整 CTest**，均 **10/10 通过、0 failures、构建日志 0 warnings**；`dumpbin /exports` 确认两套 `captraw_whitebalance_module.dll` 均只有 1 个导出名 `captraw_module_query_v1`，`/dependents` 确认静态配置不依赖 `captraw_kernel.dll`、共享配置导入它及 CRT。另用临时 C++ 探针（202 checks，0 failures）和独立 Python/Node 脚本复核冻结期望（见 §5）。POSIX/clang/ASan、ART 运行时像素 oracle、160 个真实 DCP 扫描本轮未重跑。

## 0. 结论

- **可接受。未发现白平衡模块本身的功能性 bug**：参数头/长度/端序/非有限值校验顺序与错误码、空参数位级恒等、`ColorTemp(t, g, e, "")` 四参温度模式与 clamp 委托、`(float)((double)in * mul)` 像素语义、ROI/stride/重叠/原位/空 ROI 短路、取消轮询次数与部分写出、异常隔离、descriptor/导出/CMake 均与模块注释及 `lib/README.md` 一致；smoke 2721 checks 两套配置独立复现通过。
- **无高/中严重度问题**。只有 P3 级测试覆盖补充与说明项（F1–F3）和 1 条 P4 级跨平台导出信息（F4），均不阻断。
- 测试不以被测模块或 `ColorTemp::getMultipliers` 作为运行时 oracle：冻结像素向量与 23 个快照乘子经独立脚本复核一致（F1 中的探针项为 smoke 未覆盖边角）。

## 1. 参数契约与像素语义（重点 1）

| 检查项 | 位置 | 结论 |
|---|---|---|
| 空参数恒等 | module:313–317, 381–395；README:1233–1236 | `params_size == 0` 时忽略 `params`（NULL/非 NULL 均可），`identity` 保持 true，仅 `memcpy` 进出、不裁剪不算术 → `-0`、次正规、`>65535`、`±FLT_MAX`、`±Inf`、qNaN/sNaN payload 均逐位保留。探针验证 sNaN `0x7F800001`、负 sNaN、负零等 12 种模式逐位不变；smoke:424–506 覆盖常用模式及非 NULL 垃圾指针。 |
| 头/长度/未对齐解码 | module:189–246；README:1237–1264 | `read_u16/u32/u64_le` 为显式移位，`read_f64_le` 组装 `uint64_t` 后 `memcpy` 成 double；无未对齐类型访问。验证顺序：`params == NULL || size != 36` → magic `0x31425743` / version 1 / flags 0 / reserved 0 → 三 double `std::isfinite`；任一失败 `INVALID_ARGUMENT` 且不写任何输出。smoke 覆盖 NULL、1..35 截断、37..72 尾随、全零、magic 每字节、version/flags/reserved 多值、三字段各 5 种 NaN/±Inf、坏头 + NaN；探针补测 `params_size = UINT64_MAX` 拒且不写、未对齐偏移 1..15 与对齐结果逐位一致。大端字节按小端解码为有限次正规数并 clamp 到 1500 K（smoke:991–1006，探针得到同样边界结果）。 |
| 有限值不预检、交 ColorTemp clamp | module:326–339；colortemp.hpp:50–55, 130–138；colortemp.cpp:344–361, 388–406；README:1255–1267 | 模块不拒绝任何有限 `(t,g,e)`；构造 `captraw::color::ColorTemp(temperature, green, equal, "")`（四参温度模式，非三 double 原始乘子构造），随后 `getMultipliers`。探针验证 `±DBL_MAX`、`-0.0`、`denorm_min` 分别与 `1500/60000`、`0.02/10`、`0.8/1.5` 边界输出逐位一致；5 组非对称 `(t,g,e)` 与直接四参 `ColorTemp` 乘子逐像素一致；180 组参数三角网格全部 `OK`、输出有限正数、G 通道精确 1.0f 且 `max(r,g,b) >= 1`。smoke:774–894 覆盖边界/越界/方向与冻结快照输出。 |
| 异常映射 | module:326–338；colortemp.cpp:310–324, 344–361 | `std::invalid_argument → INVALID_ARGUMENT`、`std::bad_alloc → ALLOCATION_FAILED`、其它 `→ INTERNAL`，捕获块在像素循环之前、不写输出。注意：公开 ABI 下 `execute` 入口已先拒非有限参数、model 固定为 `""`、有限值不抛，故该构造/`getMultipliers` 路径实际无动态分配或可触发异常，三个 catch 属防御性代码，只能代码审查（F2）。 |
| 像素数学/非有限输入 | module:385–393；README:1268–1275 | 每像素每通道 `out = (float)((double)in * mul)`：double 乘法后单次舍入 float，不裁剪。探针用 3200/1/1（r=1.9395…, g=1, b=0.3763…）确认：`±FLT_MAX` 在 r 通道溢出为同号 `±Inf`、g 通道保持 `±FLT_MAX`（含 `-FLT_MAX` 位级不变）、b 通道保持有限；`-0` 保持 `-0`、`+0` 保持 `+0`；`±Inf` 同号传播；qNaN/sNaN 输出 `isnan`；次正规/小数/HDR 均按公式逐位吻合。NaN/Inf 像素返回 `OK`，不产生参数错误。直接使用冻结快照乘子复算，不依赖模块作为 oracle。 |

## 2. ROI / view / 重叠 / 取消 / 异常（重点 2）

| 检查项 | 位置 | 结论 |
|---|---|---|
| 执行前校验顺序/错误码 | module:278–306；executor.cpp:27–59；README:1279–1288 | `request`/输入输出指针 NULL → `INVALID_ARGUMENT`；先 `captraw_buffer_validate(input)` 再 output（NULL data/非正尺寸/reserved/对齐/stride/大小不足/`INT_MAX` 溢出 → `INVALID_BUFFER`；未知 format → `UNSUPPORTED_FORMAT`）；非 `RGB32F_LINEAR` → `UNSUPPORTED_FORMAT`；ROI 合法性、零 halo、各自 bounds → `INVALID_ARGUMENT`。smoke:1161–1320、1471–1610 覆盖；探针复核畸形/未知格式不写输出。 |
| 参数校验 vs 空 ROI | module:313–354；executor.cpp:53–94；README:1285–1288 | 直接 `execute`：坏参数即使空 ROI 也 `INVALID_ARGUMENT`；有效参数/零参数空 ROI → `OK` 不写。经执行器：入口先检查 `params == NULL && params_size != 0` 与入口取消，空输出 ROI 直接 `OK`，空映射输入 ROI 在映射后取消检查后 `OK`，均不调用 execute（坏头/NaN/短载荷被跳过）。smoke:1612–1712 钉住；探针补测空 ROI + 部分重叠视图返回 `OK` 零写、空 ROI + 非零坏参数仍 `INVALID_ARGUMENT`（外层空输出 ROI 先于 `rect_contains`，与 README:1294–1295 一致）。 |
| ROI/stride/padding/寻址 | module:356–397；README:1289–1295 | 只按 `input_roi` 坐标读写；输入/输出可用不同 `row_stride_bytes`，ROI 外像素与行 padding 不动。`uint64_t` 偏移由 `buffer_validate` 的 `size_bytes` 不变量保证不越界、不溢出。smoke:1040–1159 覆盖 ROI 裁剪/padding/小输入大输出；探针补测 `input_roi {2,1,4,3}` 严格位于更大 `output_roi {0,0,8,5}` + 不同 padding stride、`input_roi` 为非空子集，逐位等于独立紧缩缓冲结果且其它区域/padding 不变。 |
| 重叠/原位/相邻 | module:248–272, 349–354；README:1290–1295 | 对声明 `size_bytes` 做饱和端点重叠判定；重叠且非完全相同（data/size/dim/stride/format/reserved 全等）→ `INVALID_ARGUMENT` 不写；完全相同允许原位；相邻不相接允许。smoke:1322–1469 覆盖同视图原位、部分重叠双向、同基址不同 stride、相邻视图；探针补测带 padding stride + 非零子 ROI 的原位与异位逐位一致、声明的 `size_bytes` 有重叠但实际像素不重叠时仍保守拒绝（与 README “对完整声明 size_bytes 保守判定” 一致）。 |
| 取消轮询次数/部分写出 | module:372–380；executor.cpp:75–120；README:1296–1301 | execute 每行前（含恒等）调用 `captraw_cancel_requested(request->cancel)`，非零返回 `CANCELLED`；已写行不回滚。执行器另在入口、映射后、execute 后检查，成功执行完整轮询 = `rows + 3`。smoke:1735–1905 验证 4 行 = 7 次、入口/首行/行间/执行后/空 ROI/恒等/回调抛异常/直接调用；探针验证 1 行 = 4 次、5 行 = 8 次、执行后取消全部行已写、行间取消仅前 k 行写出、直接 execute 第 2 行取消保留第 0 行且后续不动，结果一致。取消回调异常由 `captraw_cancel_requested` 捕获并返回取消，smoke 覆盖 executor 与直接 execute。 |
| 空 ROI/恒等短路与重叠检查的关系 | module:342–354 | 空输出 ROI 或空输入 ROI 在参数处理之后、`rect_contains` 与重叠检查之前返回 `OK`（零写入），故空 ROI 即使视图部分重叠也 `OK`；README:1294–1295 已明写“重叠检查仅非空 ROI 路径”。探针确认。 |
| 异常隔离 | module:326–338, 342–397；executor.cpp:109–113 | 参数处理全部在 `try` 内；行循环仅 `memcpy`/浮点算术/`captraw_cancel_requested`（noexcept 且内部捕获），无异常逃出 C ABI 路径。 |

## 3. Descriptor / ABI / CMake / README / 测试（重点 3）

- **Descriptor 与导出**：module:400–439：算子 id `captraw.whitebalance`、版本 1.0.0、后端 `CAPTRAW_BACKEND_CPU`、输入输出均 `CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR`、`map_input_roi`/`execute` 非空、`state == nullptr`；module manifest id `captraw.modules.whitebalance`、版本 1.0.0、ABI 取 `CAPTRAW_KERNEL_ABI_MAJOR/MINOR/PATCH`、`backend_mask = CAPTRAW_BACKEND_FLAG_CPU`、license `GPL-3.0-or-later`、origin `CaptRAW Contributors`。入口 `extern "C"` + `CAPTRAW_MODULE_EXPORT` + `noexcept`，签名与 `module_loader.h` 一致。smoke:330–372, 1919–1986 校验字段、错误 id/版本、加载/卸载幂等与重载；`dumpbin /exports` 实测静态与共享两套 DLL 均仅导出 `captraw_module_query_v1`（1 function / 1 name）。`captraw_operator_map_input_roi` 经 `captraw_roi_map_input` 返回零 halo 与裁剪结果，NULL 出参/入参或非正输入尺寸返回 `INVALID_ARGUMENT` 并清零非 NULL 出参（smoke:374–422，探针补测 4 组 NULL 出参组合）。
- **链接与依赖**：CMake:184–196 将 `captraw_whitebalance_module` 建为 `SHARED`、`PREFIX ""`、`OUTPUT_NAME captraw_whitebalance_module`，链接 `captraw_kernel` 与 `captraw_colortemp`；`:111–125` 定义的 `captraw_colortemp` 为无依赖 `STATIC`；`:287–300` smoke 链接 `captraw_kernel` 并通过 `$<TARGET_FILE:captraw_whitebalance_module>` 获得实际模块路径。实测静态配置模块 DLL 仅依赖 CRT/KERNEL32，不依赖 `captraw_kernel.dll`；共享配置依赖 `captraw_kernel.dll` 与 CRT，ART 派生的 `captraw_colortemp` 代码静态编入模块；测试可执行只链接 `captraw_kernel`，同一二进制无重复 `ColorTemp` 定义。`/W4 /permissive-`（MSVC 默认 `/EHsc`）两套配置全量构建 0 warnings；模块内异常在 C ABI 之前捕获。
- **README 准确性**：`lib/README.md` 白平衡节（1204–1335）对参数布局/顺序/错误码/有限值 clamp/像素溢出/ROI/重叠/取消的逐条描述与代码一致；`:1339` 两套配置 10/10、2721、76,497、77,138、HDR/NaN 语义与本次独立复验一致。本次两套全量 CTest 输出计数均为：kernel 292、loader 91、exposure 1929、tonecurve 2357、whitebalance 2721、metadata 2437、tables 10,438、color 932、colortemp 54,080、apply 1220；合计 `292+91+1929+2357+2721+2437+10438+932+54080+1220 = 76,497`；在 160 DCP 扫描增量（metadata +161、apply +480）下为 `77,138`（= 76,497 + 641；与 README 的“前轮 74,417 + 本轮 2721”算术一致）。本轮未重跑 160 DCP 扫描，与 README 声明一致。CMake 第 10 个 CTest `captraw_whitebalance_module_smoke` 注册与运行均正确（CTest #5）。
- **测试是否把被测函数当 oracle**：`whitebalance_module_smoke.cpp` 的期望来自硬编码冻结快照/向量（`kSnapshots`、`kFrozen*`），运行时从不调用 `ColorTemp::getMultipliers` 或模块内部函数作为期望；`verify_wb_exact`/`verify_wb_output` 仅用冻结的快照乘子做 `(float)((double)in * mul)` 参考。本次独立 Python 按固定 ART 公式重算 23 个快照乘子，与测试常量 **0 mismatches（最大绝对差 0.0）**；独立 Node 按快照乘子 + float32 单次舍入重算 9 组冻结向量共 60 个通道位模式，**0 mismatches**；23 快照 × 20 值网格的乘积无 NaN/Inf。`test_roi_mapping` 用内核公开 `captraw_roi_map_input` 作为规范映射对照属于一致性校验，可接受；`ALLOCATION_FAILED`/`INTERNAL` 分支与 `ColorTemp` 抛出异常无法经公开 ABI 注入，仅代码审查。

## 4. 发现清单

### F1 [P3｜测试覆盖补充，非功能缺陷] smoke 未覆盖的边角均已由临时探针验证
- **位置**：`lib/tests/whitebalance_module_smoke.cpp` 的 `test_bad_params`（只测 `params_size` ≤ 72，未测 `UINT64_MAX`）、未对齐循环（只测偏移 1..7）、重叠/原位用例（只测紧密 stride）、取消用例（只测 4 行与直接 execute 抛异常取消）、空 ROI 与重叠组合未测。
- **实测**：探针 202 checks 全过（`params_size=UINT64_MAX` → `INVALID_ARGUMENT` 无写；偏移 1..15 与对齐逐位一致；±`DBL_MAX`/denorm/-0 clamp 到边界；`input_roi` 严格子集 + 不同 padding stride；带 padding stride 原位子 ROI；保守声明 `size_bytes` 重叠拒绝；1 行/5 行取消计数 `rows+3`；直接 execute 行间取消部分写出保留；`map_input_roi` NULL 出参零写；180 组参数三角网格）。行为均符合契约，**不是 bug**；如需防回归可选加入 smoke。

### F2 [P3｜测试/说明缺口，非功能缺陷] `INVALID_ARGUMENT`/`ALLOCATION_FAILED`/`INTERNAL` 的 catch 分支实际不可经 ABI 触发
- **位置**：`whitebalance_module.cpp:326–338`；`colortemp.cpp:310–324, 344–361`。
- **说明**：入口 `parse_params` 已拒绝所有非有限参数，`ColorTemp(..., "")` 的 model `""` 合法、有限值不抛，`getMultipliers` 在温度模式下不分配内存；因此 `std::invalid_argument`/`std::bad_alloc`/其它异常映射仅是防御性代码，公开 ABI 下无法构造现实失败路径。异常映射写法、顺序与“错误不写输出”正确（仅代码审查）。

### F3 [P3｜文档措辞/测试可选补充] 空 ROI 短路与重叠检查边界在 smoke 未单独钉住
- **位置**：`whitebalance_module.cpp:342–354`；`README.md:1294–1295`；`whitebalance_module_smoke.cpp:1322–1469, 1471–1712`。
- **说明**：README 已明确“重叠检查仅在非空 ROI 路径执行”，代码也先返回空 ROI 的 `OK`；但 smoke 没有“空 ROI + 部分重叠视图 → OK 零写”和“直接 execute 空输出 ROI + 非包含 input_roi → OK 零写”的组合用例。探针已确认与 README 一致；可选补一条回归测试。

### F4 [P4｜信息，非 Windows 导出卫生] POSIX 上默认可见性可能导出静态链接的 kernel/colortemp 符号
- **位置**：`lib/include/captraw/abi.h:14–15`、`module_loader.h:22–25`；`lib/CMakeLists.txt:184–196`。
- **说明**：Windows 两套配置实测仅导出 `captraw_module_query_v1`，与 README 声明一致；在 ELF/Mach-O 上模块静态链接的 `captraw_kernel`/`captraw_colortemp` 公共符号默认可见，可能一并出现在动态符号表。若希望跨平台单入口导出，可加 `-fvisibility=hidden` 或版本脚本并保留入口 `default` 属性；本轮未构建 POSIX，不阻断。

## 5. 本次独立验证记录

- **构建/测试**：`%TEMP%\wb-review-20261220`（结束清理）用 MSVC 14.44 + CMake/Ninja 分别以 `-DBUILD_SHARED_LIBS=OFF` 与 `ON` 配置全量构建与 `ctest -C Release -V`；两套均 **10/10 passed**，各 smoke 计数：292 / 91 / 1929 / 2357 / **2721** / 2437 / **10438** / 932 / 54080 / 1220，全部 0 failures，合计 **76,497 checks**；构建日志 `warning C|warning LNK|error C|error LNK` 计数均为 0。
- **DLL 导出/依赖**：`dumpbin /exports` 两套 `captraw_whitebalance_module.dll` 均为 `1 number of functions / 1 number of names / captraw_module_query_v1`；静态配置 `/dependents` 无 `captraw_kernel.dll`，共享配置有 `captraw_kernel.dll`。
- **独立数学复核**：Python 按 `colortemp.cpp` 固定公式/表提取并重算 23 个快照乘子，与 `whitebalance_module_smoke.cpp` 的 `kSnapshots` 0 mismatches（最大绝对差 0.0）；Node 按快照乘子 + float32 单次舍入复算 9 组 `kFrozen*` 共 60 通道位模式，0 mismatches；23×20 网格无溢出。
- **临时 C++ 探针（链接静态内核，加载真实模块 DLL；202 checks, 0 failures）**：见 §1–§3 各表与 F1；额外直接验证 `ColorTemp(1000,20,2,"")` 的 `getTemp/getGreen/getEqual/clipped` 为 `1500/10/1.5/true`，`ColorTemp(6500,0,-0.0,"")` 为 `0.02/0.8/true`（与 clamp 契约一致）。
- **未验证**：POSIX/macOS 构建与 `dlopen` 路径、clang/ASan、ART 完整渲染像素 oracle、真实相机白平衡参数差分、160 个真实 DCP 扫描（沿用 README 前轮实测计数）、跨平台导出表（仅 Windows 实测）。

## 6. 结论与建议

**可接受，不阻断合入**。模块实现、smoke 2721 checks（两套配置均独立复现）、README 计数与语义、Windows 导出表均核实一致；无确认的功能 bug。可选后续：按 F1/F3 补几条 smoke 回归（`UINT64_MAX` 参数长度、偏移 8..15、padding stride 原位/子 ROI、行间直接取消、空 ROI 重叠组合），并在未来 POSIX 验证时按 F4 决定是否隐藏静态符号。


## Lead 后续处理（P3/P4，2026-12-20）

F1/F3 的额外边角回归（UINT64_MAX、未对齐偏移、padding 原位/子 ROI、空 ROI+重叠等）未加入仓库 smoke；复审临时探针已验证行为符合契约。F2 的异常分支不可经公开 ABI 触发，仅读码。ASan 报告新 smoke 有 1 条 未使用变量 `full_roi` 警告，root 已删除该未用测试局部量；无行为变化，未重跑 clang 验证。F4 ELF/Mach-O 可见性仍未处理（信息项）。
