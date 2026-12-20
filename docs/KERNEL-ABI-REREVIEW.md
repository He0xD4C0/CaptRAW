# CaptRAW 内核候选只读复审（KERNEL-ABI-REREVIEW）

> 复审日期：2026-12-20。基线：2026-12-20 08:29 的 `lib/`（30 个文件：`README.md`、`CMakeLists.txt`、11 个公共头、10 个 `src/` 文件、`modules/exposure/exposure_module.cpp`、6 个测试/夹具文件）与 `.github/workflows/lib-kernel.yml`；背景材料：`docs/KERNEL-ABI-REVIEW.md` §8 及其后的实际构建记录、lead 的 `wp3-abi-rereview` 任务说明。
> 方法：**只读静态复审**——重读当前全部 `lib/` 头/源码/测试/CMake/README 与 CI workflow，对照前次评审的 C1/C2、S1–S9、G1–G5、R1–R5 逐项复核。**未修改任何源码、测试或既有文档；只新增本文件；未 commit/push。**
> 本次评审环境仍无工具链（`cl`、`clang++`、`g++`、`cmake`、`ctest` 均不在 PATH）；**本次未编译、未运行 CTest、未复现任何运行时行为**。Windows x64 MSVC 14.44 静态/共享两套构建与 CTest 各 3/3 通过（module loader smoke 91 checks、exposure module smoke 1904 checks）是 lead 的实跑报告（见 `docs/KERNEL-ABI-REVIEW.md` §8 与任务说明），本复审只核对这些报告与源码/README 的一致性（其中 loader smoke 的 91 与静态成功路径计数吻合，见 §5）。

## 0. 结论

- **新确认功能性 bug：0 项。** C1/C2 修复成立，新增的 Windows 模块加载器与曝光模块的核心逻辑、错误码、取消语义与 README 一致。**当前 `lib/` 可作为候选 ABI 骨架接受**；下列低严重度事项与测试补强建议在冻结 ABI 1.0 前处理即可，不阻断接受。
- **C1 别名修复**：对全部带出参的导出函数逐一核对成立——输入先复制进局部值，计算完成后才写出参；失败路径在读完输入后清零。README 列出的全部别名调用（含 `captraw_params_hash`、`captraw_cache_key_size`、`captraw_cache_key_serialize` 的 `out_bytes`/`out_written_bytes` 重叠）经代码推演安全，测试覆盖到位。
- **module_loader**：UTF-8→UTF-16 宽度两段式转换、`GetFullPathNameW` 两轮缓冲循环（成功返回值不含 NUL、不足时含 NUL 的语义处理正确）、搜索 flags（`LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32`，无回退）、错误码映射、失败时 RAII 卸库与 `*out_handle` 清零、入口异常捕获、卸载幂等与 `noexcept` 链均核对通过。仅 1 个未复现的低风险：`GetFileAttributesW` 位于错误模式窗口之外（L1）。
- **exposure 模块**：ROI 映射规范性、正/负坐标与边界、任意带填充 stride 的寻址、输入/输出不同 stride、小输入大输出、取消轮询（每行一次 + 执行器 3 次，`rows + 3`）、参数无跨调用残留、全部错误码均与 README 一致；测试期望值抽查核对正确。1 处执行器短路与参数校验的边界说明（L2）。
- **新发现 4 个低严重度事项**（L1 疑似平台行为、L2 契约边界/文档、L3/L4 语言细节），**测试盲区**见 §3。

### 新确认 bug 列表

**无（0 项）。**

### 低严重度 / 疑似 / 疑似语言细节汇总

| ID | 级别 | 类型 | 位置 | 摘要 |
|---|---|---|---|---|
| L1 | 低 | 疑似（未复现） | `lib/src/module_loader.cpp:146-152` vs `:160-169`；`lib/README.md:248-252` | `GetFileAttributesW` 在 `SetThreadErrorMode` 窗口外；离线共享/未就绪可移动介质路径仍可能触发 hard-error 对话框（与已修问题同源、不同调用点） |
| L2 | 低 | 契约边界/文档 | `lib/src/executor.cpp:53-55, 75-80, 89-94`；`lib/modules/exposure/exposure_module.cpp:157-168`；`lib/README.md:309-310, 325-326` | 经执行器调用且 ROI 为空时短路不调用 `execute`，因此不校验 EV 值/`params_size`；直接 `execute` 则校验。文档与测试未钉住这两种差异 |
| L3 | 低 | 语言细节（S3 同类回归） | `lib/tests/module_loader_smoke.cpp:54`；`lib/tests/exposure_module_smoke.cpp:712, 717` | 新增测试重新使用越界整数 `static_cast` 到无固定底层类型的 enum（C++ UB 类问题）；`kernel_smoke` 已用 `enum_from_bits` 规避 |
| L4 | 低 | 语言细节（严格别名/对象生命周期） | `lib/src/cache_key.cpp:109`；`lib/tests/kernel_smoke.cpp:1111-1118`；`lib/README.md:119` | `captraw_params_hash` 直接写 `*out_hash`，测试把 `uint8_t[8]` 强转成 `uint64_t*` 传入；改为 `memcpy` 写回即可对任意字节存储良定义 |
| G1–G7 | — | 测试/文档建议 | 见 §3 | loader 负面夹具缺失、长路径/相对路径/非法 UTF-8 未测、exposure NaN/Inf 输入与 `params_size==0 && params!=NULL` 未测、C 头编译检查缺失、POSIX 仅静态审查等 |

---

## 1. 重点复审

### 1.1 C1 修复：全部导出函数出参核对

| 函数 | 位置 | 机制 | 结论 |
|---|---|---|---|
| `captraw_buffer_alloc` | `src/buffer.cpp:150-167` | `:162` 先局部复制 `*allocator`；`buffer_alloc_impl` 全部写入局部 `result`；`:165` 最后一次性写 `*out_buffer` | 成立 |
| `captraw_buffer_free` | `src/buffer.cpp:169-190` | `:175` 局部复制 allocator 并校验；`:179-180` 先保存 `data` 再清零 `*buffer`；`:184-188` 才调用 `free` | 成立（C2 同处） |
| `captraw_rect_intersect` | `src/buffer.cpp:192-240` | `:202-203` 局部复制 `a`/`b`；局部 `result`；`:238` 最后写 `*out_roi` | 成立 |
| `captraw_rect_expand_halo` | `src/buffer.cpp:242-298` | `:252-253` 局部复制 `roi`/`halo`；局部 `result`；`:296` 写出 | 成立 |
| `captraw_rect_clip_to_bounds` | `src/buffer.cpp:300-319` | `:311` 局部复制 `roi`；经局部 `intersect` 写入局部 `result`；`:317` 写出 | 成立 |
| `captraw_roi_map_input` | `src/buffer.cpp:321-345` | `:333-334` 局部复制 `output_roi`/`halo`；局部 `expanded`/`result`；`:343` 写出 | 成立 |
| `captraw_operator_map_input_roi` | `src/operator.cpp:28-90` | `:40-41` 局部复制 `op`/`output_roi`；`halo`/`mapped` 为局部；`:83-88` 最后写两个出参 | 成立（两个出参不得互叠，README:122-123 已写明） |
| `captraw_params_hash` | `src/cache_key.cpp:88-111` | 哈希结果存局部 `result`，`:109` 读完全部输入后才写 `*out_hash` | 成立（严格别名见 L4） |
| `captraw_cache_key_size` | `src/cache_key.cpp:113-131` | `:122` 局部复制 `spec`；`:129` 最后写出 | 成立 |
| `captraw_cache_key_serialize` | `src/cache_key.cpp:133-213` | `:144` 局部复制 `spec`；`:154-167` 先复制 id 到局部 `id_copy`、再 `memmove` 输入键到最终槽位；`:169-200` 才写头部/尾部；`:211` 最后写 `out_written_bytes` | 成立 |
| `captraw_abi_version_query` | `src/abi.cpp:7-17` | 局部 `version`，读完后一次写出 | 成立 |
| `captraw_module_load` | `src/module_loader.cpp:238-319` | `:242-244` 入口置空 `*out_handle`；仅成功路径 `:314` 写入句柄 | 成立 |
| `captraw_module_unload` | `src/module_loader.cpp:327-337` | `:332-336` 先把 `*handle` 置 NULL，再 `delete` 并关库 | 成立 |
| `captraw_execute_serial` | `src/executor.cpp:22-122` | 不写出参结构体；`:96-97` 在执行前复制两个 view | 成立 |

- 别名回归测试：`tests/kernel_smoke.cpp:467-497`（4 个几何/映射函数原位调用与非法原位调用清零）、`:598-616`（`operator_map_input_roi` 及直接回调的出参与 `output_roi` 同址）、`:1111-1121`（`params_hash` 出参落在输入字节内）、`:1123-1126`（`cache_key_size` 出参指向 `spec.input_key_size`）、`:1128-1134`（`out_written_bytes` 指向 `spec` 字段）、`:1136-1147`（`out_bytes` 与输入键存储重叠）、`:1149-1159`（`out_bytes` 与 id 字符串重叠）。
- 经代码推演确认但测试未直接覆盖的别名：`out_bytes` 与整个 `spec` 结构体存储重叠（`local_spec` 在 `:144` 复制、`:146` 的 `prepare_spec` 与 `:158-167` 的复制/移动都在任何写入之前，安全；见 G4）；`captraw_buffer_alloc` 出参与 allocator 重叠（`:162` 先复制，安全）。
- 结论：**C1 修复对全部出参成立**（同类型合法别名范围内；跨类型强转、不同出参互叠仍不属于契约，README:122-123 已写明）。未发现修复引入的行为回归：各函数的错误码、清零与 `OK` 分支逐分支对照原语义一致。

### 1.2 C2 修复（`captraw_buffer_free` 异常路径）

- `src/buffer.cpp:169-190`：校验 allocator 后保存 `data` 并先清零 `*buffer`，再在 `try` 中调用宿主 `free`；异常被捕获返回 `INTERNAL`，视图保持清零，重试走 `data == nullptr` 返回 `OK` 且不再调用 `free`。
- 测试 `tests/kernel_smoke.cpp:326-344`：`throwing_free_free` 先 `free` 再抛，断言返回 `INTERNAL`、`free_calls == 1`、视图全字段清零、再次释放返回 `OK` 且 `free_calls` 仍为 1。与 `buffer.h:93-103`、`README.md:135-138` 一致。**成立。**

### 1.3 `module_loader.cpp` / `module_loader.h` 复核

| 检查项 | 位置 | 结论 |
|---|---|---|
| 出参清零与参数校验顺序 | `module_loader.cpp:238-251` | 先置 `*out_handle = NULL`，再校验 path/id/out_handle/分隔符；NULL 输入、空路径、裸文件名、NULL identity、NULL/非法 id、NULL out_handle 全部 `INVALID_ARGUMENT`。`module_loader_smoke.cpp:57-102` 覆盖 |
| UTF-8→UTF-16 | `:100-117` | 先 `MultiByteToWideChar(..., nullptr, 0)` 取长度（≤0 → `INVALID_ARGUMENT`），按长度构造 `std::wstring` 后二次转换并校验返回值；`MB_ERR_INVALID_CHARS` 下非法 UTF-8 返回 `INVALID_ARGUMENT`。长度先对 `INT_MAX` 截断校验，无 `int` 溢出 |
| `GetFullPathNameW` 两轮缓冲 | `:119-144` | 初始 260 字符；返回值 `length < capacity` 表示成功（不含 NUL），复制 `length` 个字符；否则 `length` 为含 NUL 的所需长度，`resize(length)` 后第二次调用；两轮后仍空 → `LOAD_FAILED`。每次 `resize` 后重新取 `data()`；`capacity` 转 `DWORD` 前有上限检查。逻辑正确（长路径分支无测试，见 G2） |
| 预检缺失文件码 | `:146-152`、`is_missing_file_error :90-94` | `GetFileAttributesW` 失败时 `FILE_NOT_FOUND`/`PATH_NOT_FOUND`/`BAD_NETPATH`/`BAD_NET_NAME`/`NOT_READY` → `NOT_FOUND`，其余 → `LOAD_FAILED` |
| 搜索 flags 与无回退 | `:154-156`、`:164-165` | `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR` 与 `LOAD_LIBRARY_SEARCH_SYSTEM32` 组合，配合 `GetFullPathNameW` 的绝对路径；失败直接按错误码返回，无 `LoadLibraryW`/旧 flags 回退。与 `README.md:242-252, 280-283` 一致；共享/静态两套实跑通过佐证 flags 组合在当前主机有效 |
| 线程错误模式 | `:160-169` | 仅在 `LoadLibraryExW` 前后保存/恢复；`:166` 在恢复前抓取 `GetLastError()`；仅当 `SetThreadErrorMode` 成功时恢复原模式。畸形非 DLL 文件的挂起已由此修复；残留风险见 **L1** |
| 错误码 | `:170-177`、`:188-199` | `LoadLibraryExW` 失败：缺失类错误 → `NOT_FOUND`，其余 → `LOAD_FAILED`；POSIX `stat` 的 `ENOENT`/`ENOTDIR` → `NOT_FOUND`，其余 `LOAD_FAILED`；`dlopen` 失败统一 `LOAD_FAILED`。与 `README.md:258-264` 一致 |
| 入口解析 | `:206-232` | Windows `GetProcAddress` 空 → `MISSING_ENTRY`；POSIX 先清 `dlerror`、`dlsym` 后检查 `dlerror()` 非 NULL 或 `symbol == NULL` → `MISSING_ENTRY`；`FARPROC`/`dlsym` 结果经 `static_assert` 等宽后 `memcpy` 进函数指针，规避函数指针强转告警。符号名宏 `CAPTRAW_MODULE_QUERY_V1_SYMBOL`（`module_loader.h:18`）与模块导出一致 |
| 失败卸库 RAII | `:68-86`、`:260`、`:313` | `load_native_library` 成功返回句柄后立即构造 guard；其后到 `release()` 之前的所有失败/异常返回都由析构调用 `FreeLibrary`/`dlclose`；`load_native_library` 自身在模块非空后无可能抛出的操作（错误码返回与指针赋值）。未发现泄漏路径 |
| 描述符校验与身份 | `:268-304` | 入口返回 NULL → `INVALID_DESCRIPTOR`；入口抛 C++ 异常 → `INTERNAL`（`:269-273`）；`manifest_validate` 的 `ABI_MISMATCH` → `ABI_MISMATCH`（覆盖 major 不等与 minor 偏新），`INVALID_ARGUMENT`/`INVALID_MODULE` → `INVALID_DESCRIPTOR`；`id` 逐字节 `strcmp`（在 manifest 校验确认 `id` 非空合法之后，无空指针解引用），`version` 三元组全等；`operator_count != 0 && operators == NULL` → `INVALID_DESCRIPTOR`；逐项 `captraw_operator_descriptor_validate` 失败 → `INVALID_OPERATOR`。与 `README.md:253-264` 一致 |
| 句柄分配与异常边界 | `:306-318` | `new (std::nothrow)`；NULL → `ALLOCATION_FAILED`（guard 卸库）；外层 `try/catch(...)` → `INTERNAL`，不跨 C ABI |
| 卸载 | `:327-337` | `NULL` 参数 / `*handle == NULL` 空操作；先置 `*handle = NULL` 再 `delete`（POD，平凡析构）与关库；`close_native_library` 为 `noexcept` 且只调用 `FreeLibrary`/`dlclose`，无 C++ 异常逃逸路径。幂等性由 `module_loader_smoke.cpp:252-256`、`exposure_module_smoke.cpp:1086-1097` 覆盖 |
| 状态文本 | `:339-367` | 11 个枚举值全部显式分支 + `default`，任意值非 NULL；`module_loader_smoke.cpp:45-55` 覆盖 |
| 公开头 C 兼容/不透明性 | `module_loader.h:1-141` | 只用 `<stdint.h>` 间接类型、enum、POD、不透明 `captraw_module_handle` 前置声明；4 个导出函数均 `extern "C"`+`CAPTRAW_KERNEL_NOEXCEPT`+`CAPTRAW_KERNEL_API`；`CAPTRAW_MODULE_EXPORT` 独立于内核导出宏；枚举宽度有 `CAPTRAW_KERNEL_STATIC_ASSERT`。无不透明句柄定义外泄。**通过** |

POSIX 分支（`:183-204`、`:220-230`）仅静态阅读：`stat`/`dlopen(RTLD_NOW | RTLD_LOCAL)`/`dlsym` 用法与 `README.md:238-244, 277-283` 一致，未发现明显编译/逻辑问题；本机未编译，留待 CI/主机验证。

### 1.4 `modules/exposure/exposure_module.cpp` 复核

| 检查项 | 位置 | 结论 |
|---|---|---|
| 仅用公共 ABI、无私有状态 | 全文件；`:7` 只含 `captraw/module_loader.h`；`:222-250` 静态描述符 | 通过；`operator.state == nullptr`，回调只调用 `captraw_roi_map_input`/`captraw_buffer_validate`/`captraw_cancel_requested`；无全局可变状态 |
| 模块 manifest / 入口 | `:235-250`、`:256-259` | id `captraw.modules.exposure`、version 1.0.0、ABI 取 `CAPTRAW_KERNEL_ABI_*`、`backend_mask = CPU`、license/origin 非空；入口导出 `captraw_module_query_v1` 签名为 `noexcept` 无参函数，与加载器契约一致 |
| ROI 映射规范性 | `:89-118` | 局部复制 `output_roi`、halo 恒 `{0,0,0,0}`、经 `captraw_roi_map_input` 得到 `clip(output_roi, input bounds)`，与执行器重算的 `clip(expand(output_roi, halo), bounds)` 恒等（含空 ROI、负坐标、裁剪、不相交）；NULL 出参/入参、非正输入尺寸 → `INVALID_ARGUMENT` 且非 NULL 出参清零（`:97-116`）。别名安全。与 `exposure_module_smoke.cpp:233-280` 一致 |
| 参数与残留 | `:156-168` | 每次调用 `ev` 局部初始化为 `0.0f`；`params_size == 0` 不读 `params`（忽略指针）；否则要求 `params != NULL && params_size == 4`，`memcpy` 复制（不要求对齐全）；`isfinite(ev) && -16 <= ev <= 16` 在写任何像素前校验。无静态/缓存状态，无参数残留。边界含 `±16.0f`、排除相邻值 `nextafter`，测试覆盖 |
| execute 前置校验与错误码 | `:124-176` | request/input/output NULL → `INVALID_ARGUMENT`；`captraw_buffer_validate` 透传（未知格式 `UNSUPPORTED_FORMAT`、畸形 `INVALID_BUFFER`）；有效但非 `RGB32F_LINEAR` → `UNSUPPORTED_FORMAT`；非法 ROI、非零（含负）halo、越界 ROI、`input_roi` 不被 `output_roi` 包含 → `INVALID_ARGUMENT`；空输出/输入 ROI → `OK`；`rect_contains` 守住输入/输出同坐标寻址的前提。与 `README.md:320-327` 基本一致（L2 的短路差异见 §2） |
| 数学 | `:178-217` | `factor = exp2((double)ev)`；每通道 `(float)((double)pixel * factor)`；不裁剪/归一化，HDR 1000 在 +1 EV → 2000 精确；整数 EV 下与 `ldexp` 逐位一致（含 `-0.0` 符号）、非整数 EV 用双精度参考比对；NaN/Inf 输入在 IEEE-754 目标上自然传播（测试未覆盖，见 G1）。与 `README.md:311-315` 一致 |
| stride / 边界寻址 | `:181-218` | `y = origin_y + row` 取自 `input_roi`（已由 `rect_contains`/`inside_bounds` 约束在输出与输入范围内）；输入行用 `input.row_stride_bytes`、输出行用 `output.row_stride_bytes`，均加 `origin_x * 12 + column * 12`。中间/最后一行偏移不超过 `captraw_buffer_validate` 保证的 `(h-1)*stride + row_bytes <= size_bytes`，无越界；支持输入/输出不同填充步幅与带 x/y 偏移 ROI。测试 `padded roi`、`clipped padded roi`、`small input large output`（`exposure_module_smoke.cpp:369-486`）覆盖 |
| 取消 | `:197-200` + `executor.cpp:75, 89, 118` | 行循环开始前每行轮询一次；取消返回 `CANCELLED`，已写行不回滚。执行器入口/映射后/execute 后三次 + 成功执行 `rows` 次 = `rows + 3`；`exposure_module_smoke.cpp:907-1026` 用 `height=4` 验证 `cancel_at` 0（OK/7 次）、1（入口/1 次，输出未动）、3（首行前/3 次，未写任何行）、4（行间/4 次，仅第 0 行已写且其余/填充逐位不变）、7（执行后/7 次，全部写完但返回 `CANCELLED`）、空 ROI 取消优先（`CANCELLED`/1 次）与不取消空 ROI（`OK`/1 次）、取消回调抛异常 → 入口 `CANCELLED` 且输出未动。核对正确 |
| 参数化 ROI/`OK` 短路 | `:170-176` | `execute` 先校验参数再判空 ROI；与执行器顺序不同（L2） |

### 1.5 前次评审事项的当前状态（仅核对，不复述历史）

- 已落实：S1（`executor.cpp:75-94` 与 `README.md:161-168`、`executor.h:29-43` 一致，`kernel_smoke.cpp:886-901, 915-936` 覆盖入口/映射后取消优先于空 ROI）、S2（`buffer.cpp:72-80` 宿主持有未对齐指针 → 先 `free` 再返回 `INVALID_BUFFER`，`buffer.h:81-85`、`README.md:132-135`，`kernel_smoke.cpp:312-324` 覆盖）、S3（`kernel_smoke.cpp:80-86` 的 `enum_from_bits` 取代越界强转——但新测试有新同类点，见 L3）、S4（`abi.h:62-63`、`buffer.h:22-24`、`module.h:18-19`、`module_loader.h:73-75` 的 32 位枚举断言）、S6（`README.md:181-189`、`cache_key.h:35-43`、`buffer.cpp:17-18` 的 `is_iec559` 断言）、S7（`README.md:104-106`、`operator.h:78-80` 列出 map 回调异常 → `INTERNAL`）、S8（`README.md:151-152`、`module.h:39-41` 明确不校验 UTF-8/semver）、S9（`README.md:60-61` 要求开启 C++ 异常）、G1/G2/G4（`README.md:364-368` 已记 manifest 缺依赖/制品哈希、算子缺参数 schema/精度/取消点声明、原位失败破坏输入）。
- 维持原低风险、未变：S5（C++ 链接回调赋给 C 链接函数指针成员，例如 `builtin_brightness.cpp:13,37,136-145`、`exposure_module.cpp:89,120,222-233`、测试桩）；严格 ISO 下类型不同，MSVC 已实际编译通过。C11 头声明仍只有 C++ 编译验证（见 G5）。R2 的 multi-config `ctest` 命令在 `README.md:32-34` 仍是简化写法（`--config`/`-C` 只出现在 `lib-kernel.yml`；MSVC+Ninja 已验证路径无碍，见 G7）。

---

## 2. 问题详情（L1–L4）

### L1 [低｜疑似，未复现] `GetFileAttributesW` 位于线程错误模式窗口之外

- **位置**：`lib/src/module_loader.cpp:146-152`（`GetFileAttributesW`）与 `:160-169`（`SetThreadErrorMode` 只包住 `LoadLibraryExW`）；`lib/README.md:248-252`。
- **为什么**：本次修复使畸形非 DLL 文件在 `LoadLibraryExW` 时不再弹 hard-error 对话框（CTest 实跑通过佐证）。但 `GetFileAttributesW` 在设置 `SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX` 之前执行；当显式路径落在未就绪的可移动介质、断开的网络共享或离线设备上时，文件系统探测本身也可能触发 Windows hard-error 对话框，在无交互桌面/服务会话下同样可能挂起。现有测试路径都是本地文件/本地缺失文件，未触发。
- **状态与严重度**：疑似（Windows 平台行为，本环境无法复现）；低。
- **最小修复建议**：在 `load_native_library` 入口用一个 RAII guard 设置线程错误模式，覆盖 `GetFullPathNameW`/`GetFileAttributesW`/`LoadLibraryExW` 的整个文件系统接触区段并在所有返回路径恢复原模式；若 `SetThreadErrorMode` 失败可直接返回 `LOAD_FAILED` 以保持"不弹框"保证。或至少在 README 把"无对话框"限定为已设置的 `LoadLibraryExW` 调用点。

### L2 [低｜契约边界/文档] 执行器空 ROI 短路时不校验算子参数，与直接 `execute` 不一致

- **位置**：`lib/src/executor.cpp:53-55`（仅检查 `params_size != 0 && params == nullptr`）、`:75-80`、`:89-94`（空输出 ROI / 空映射输入在调用 `execute` 前返回 `OK`）；`lib/modules/exposure/exposure_module.cpp:157-168`（EV 值与 size 校验在 `execute` 内）；`lib/README.md:305-310` vs `:325-326`。
- **证据（按代码推演）**：经 `captraw_execute_serial` 调用、视图/格式/ROI 本身合法且 `output_roi` 为空（或映射输入为空）、无取消时：
  - `params` 非空且 `params_size == 3`（或 `5/8`）→ 执行器不检查 size、短路返回 `OK`，`exposure_execute` 未被调用；
  - `params` 指向 IEEE NaN/±Inf/越界 EV（非空、size=4）→ 同样返回 `OK`；
  - 但 `params == NULL && params_size == 4` → 执行器 `:53-55` 返回 `INVALID_ARGUMENT`（即使 ROI 为空）。
  直接调用 `op.execute(op.state, &request)` 时，实现先校验参数（空输出 ROI 的判定在 `:170-172`），故 `params_size == 3` 或 NaN EV 返回 `INVALID_ARGUMENT`。内置 `captraw.brightness` 具有同样结构（执行器短路不校验 gain）。
- **为什么不是确认 bug**：这与 `README.md:161-168` 的执行器契约（空 ROI 不调用算子）一致；但 `README.md:309-310` 的"错误 size 或 NULL 参数在写任何输出像素前返回 `INVALID_ARGUMENT`"写在模块参数条中，未提醒执行器短路路径，可能让 Core 误以为空 ROI 时坏参数也会被拒；且没有测试钉住这两种路径。
- **最小修复建议**：在 `README.md` 参数条与 `exposure_module_smoke.cpp` 中明确并测试：空 ROI 经执行器短路 → `OK`（不校验 EV/size）；直接 `execute` → 先 `INVALID_ARGUMENT`；空 ROI + `params == NULL && size != 0` → 执行器 `INVALID_ARGUMENT`。若产品希望坏参数恒先报错，则需把参数校验上移到描述符层（目前描述符无 schema，不建议为此改 ABI）。

### L3 [低｜语言细节，S3 同类回归] 新增测试再次用越界 `static_cast` 构造枚举值

- **位置**：`lib/tests/module_loader_smoke.cpp:54`（`static_cast<captraw_module_load_status>(9999)`）；`lib/tests/exposure_module_smoke.cpp:712, 717`（`static_cast<captraw_pixel_format>(999)`）。
- **为什么**：这两处枚举均无固定底层类型，枚举值范围分别只有 0..15 与 0..3；把范围外整数 `static_cast` 成枚举在 C++17 是未定义行为（与上次评审 S3 相同）。`kernel_smoke.cpp` 已通过 `enum_from_bits`（`:80-86`，用于 `:232, 256, 1102, 1108`）规避，但新测试没有沿用。MSVC 实跑通过；Clang `-fsanitize=enum` 一类配置会当场报错。
- **最小修复建议**：把 `enum_from_bits` 放入测试共用小头（或在这两个测试里各复制 6 行模板），替换上述三处 `static_cast`；不改变被测语义。

### L4 [低｜语言细节，严格别名/对象生命周期] `captraw_params_hash` 出参直接按 `uint64_t` 写，测试把 `uint8_t[8]` 强转为 `uint64_t*`

- **位置**：`lib/src/cache_key.cpp:109`（`*out_hash = result;`）；`lib/tests/kernel_smoke.cpp:1111-1118`（`alignas(8) std::uint8_t hash_buffer[8]` 经 `reinterpret_cast<std::uint64_t *>(hash_buffer)` 传入）；`lib/README.md:119`（示例写作 `&u64_inside_bytes`）。
- **为什么**：按 README 示例，合法用法应是字节序列里确实存在一个 `uint64_t` 子对象（或 `memcpy` 写入的字节存储）；而实现 `:109` 经 `uint64_t*` 直接赋值、测试传入的是声明类型为 `uint8_t[8]` 的数组，严格按 C++ 对象模型，向无 `uint64_t` 生命周期的字节数组经 `uint64_t*` 写入属于严格别名/生命周期违规（MSVC/GCC/Clang 实际可运行，UBSan 默认也不报）。实现若改用 `std::memcpy(out_hash, &result, sizeof(result))`，则对任意对齐、可写的 8 字节存储都良定义，README 的别名示例也覆盖 `uint8_t` 字节数组，问题即消失。
- **最小修复建议**：`cache_key.cpp:109` 改为 `std::memcpy(out_hash, &result, sizeof(result));`（`out_hash` 已判非空）；测试可保留字节数组别名用例；README:119 的说明改为"指向字节序列内、可写的 8 字节存储/一个 `uint64_t` 对象"。

---

## 3. 测试盲区与建议（G1–G7）

| ID | 缺口 | 证据 | 建议 |
|---|---|---|---|
| G1 | 曝光模块 README 宣称"NaN/Inf 输入按 IEEE-754 传播"，但 smoke 的输入样本全为有限值；有限大输入 × 大 EV 溢出到 ±Inf 也未测 | `README.md:314-315`；`exposure_module_smoke.cpp:290-296, 302-304` | 在 `test_ev_cases` 输入中加入 `NaN`、`+Inf`、`-Inf`、`FLT_MAX`，断言输出保持 NaN/同号 Inf（`std::isnan`/`std::isinf`），或把 README 措辞收紧为"未额外检查，IEEE-754 平台自然传播（未测试）" |
| G2 | loader 缺少负面夹具：入口返回 NULL / 入口抛异常 / manifest 字段非法 / `operator_count > 0 && operators == NULL` / 算子描述符非法 / 分配失败，对应 `INVALID_DESCRIPTOR`、`INTERNAL`、`INVALID_OPERATOR`、`ALLOCATION_FAILED` 分支无测试；路径侧也未测非法 UTF-8（Windows → `INVALID_ARGUMENT`）、含分隔符的相对路径、超过 260 字符触发 `GetFullPathNameW` 两轮循环、目录路径 | `module_loader.cpp:119-144, 269-304, 306-310`；夹具仅 `tests/module_demo.cpp`、`module_no_entry.cpp`、`module_bad_abi.cpp`（`CMakeLists.txt:88-112`）；`module_loader_smoke.cpp:104-158` | 增加最小夹具 DSO（null 描述符、bad manifest、bad operator、throwing entry）并扩展 loader smoke；路径用例可用临时目录/长文件名构造（Windows 用 `\\?\` 或长目录名） |
| G3 | 曝光 smoke 未测 `params_size == 0` 且 `params != NULL`（README 称忽略指针）、`-0.0f` EV、L2 的短路组合 | `README.md:305-306`；`exposure_module_smoke.cpp:348-366` 只用 NULL/零初始化 options | 各加 1–2 条断言（`params` 指向垃圾字节且 size=0 → 恒等成功；空 ROI + 坏 EV/size → 执行器 `OK`；空 ROI + NULL params 非零 size → `INVALID_ARGUMENT`；直接 execute 坏 EV → `INVALID_ARGUMENT`） |
| G4 | `out_bytes` 与 `spec` 结构体存储本身重叠（README:120-121 声称支持）未直接测试；`captraw_buffer_alloc` 出参与 allocator 重叠未测 | `cache_key.cpp:144-167`；`kernel_smoke.cpp:1136-1159` 只测了 id/输入键重叠；`buffer.cpp:162` | 补两条小用例；当前按代码推演均安全 |
| G5 | 公共头"C11 及以上可包含"仍无 C 编译器验证（CMake 只启用 CXX、CI 也未加 C 作业） | `README.md:21, 108`；`CMakeLists.txt:4`；`lib-kernel.yml:17-33` | 在 `project(... LANGUAGES C CXX)` 下加一个只 `#include "captraw/kernel.h"` 的 C 编译目标，或保留 README 的"未编译验证"限定 |
| G6 | POSIX `dlopen`/`dlsym` 分支、Linux/macOS 构建仍只停留在静态阅读；新增的 `.github/workflows/lib-kernel.yml`（未跟踪）包含 `ubuntu-latest` × shared ON/OFF，但尚未见运行结果，README 也未提及该 workflow | `README.md:8, 356-358`；`module_loader.cpp:183-204, 220-230`；`lib-kernel.yml:19-33` | 推送/运行 workflow；若 Ubuntu 两套通过，把 README 的"POSIX 未验证"更新为 CI 结果并列出 workflow；若未运行，保持现状即可 |
| G7 | README 构建命令仍是 `cmake --build build/kernel` + `ctest --test-dir build/kernel`，未带 `--config/-C`；在默认 VS 生成器（多配置）下会构建 Debug 且 ctest 需 `-C`（此前 R2 残留；Ninja 已验证路径无碍） | `README.md:32-34`；对照 `lib-kernel.yml:29-33` | README 的构建段改为 workflow 同样的 `--config Release` / `-C Release` 写法，或显式注明使用 Ninja 单配置生成器 |

---

## 4. 已核对无问题项（简短）

- **声明/定义与 ABI 面**：公共头 24 个导出函数声明与 `src/` 的 24 个 `CAPTRAW_KERNEL_NOEXCEPT` 定义一一对应（公共头 `CAPTRAW_KERNEL_API` 共 29 处命中 = 24 个声明 + `abi.h` 4 处宏定义 + `module_loader.h:21` 注释 1 处）；头文件仍只依赖 `<stdint.h>` 与 `captraw/*.h`，无 `std::` 类型或平台头暴露（`std::` 仅出现在 `kernel.h:7` 注释）；各头 guard、`extern "C"` 区域、32 位枚举断言齐全；`lib/` 全部 30 个文件 LF、带 SPDX、源码纯 ASCII。
- **C1/C2**：见 §1.1、§1.2，全部成立。`captraw_params_hash` 空输入/未知值/`out_hash == NULL`、`cache_key_serialize` 的 `BUFFER_TOO_SMALL` 不写入与 `out_written_bytes` 归零语义均未变（`cache_key.cpp:88-213`，`kernel_smoke.cpp:939-1159`）。
- **执行器**：校验→入口取消→空输出→映射→取消→空输入→执行→取消的顺序与 `executor.cpp:22-122`、`README.md:161-168` 一致；校验错误优先于取消；"执行后取消"在输出已完整写入时仍返回 `CANCELLED`（`exposure_module_smoke.cpp:988-993` 明确断言输出完整且状态为 `CANCELLED`）；执行器不重排步幅/不转换格式/不回滚的说明仍准确（`executor.h:29-43`、`operator.h:46-52`）。
- **曝光模块错误码**（直接 `execute`/执行器非短路路径）：未知格式 → `UNSUPPORTED_FORMAT`；RGBA 有效视图 → `UNSUPPORTED_FORMAT`；畸形视图（空 data、非正尺寸、reserved≠0、未对齐、步幅不足或非 4 倍数、size 溢出/不足）→ `INVALID_BUFFER`；非法/越界 ROI、非零/负 halo、`input_roi ⊄ output_roi`、坏 EV/size/NULL 参数 → `INVALID_ARGUMENT`；空 ROI/空映射 → `OK` 且不写输出。与 `exposure_module_smoke.cpp:609-884` 的期望一致。
- **模块加载器错误码**：`INVALID_ARGUMENT`（坏参数/裸名/非法 UTF-8）、`NOT_FOUND`、`LOAD_FAILED`、`MISSING_ENTRY`、`ABI_MISMATCH`、`IDENTITY_MISMATCH`（id 或版本任一不符）、`INVALID_DESCRIPTOR`、`INVALID_OPERATOR`、`ALLOCATION_FAILED`、`INTERNAL` 的映射与 `module_loader.h:59-135`、`README.md:253-264` 一致；失败时非 NULL `out_handle` 恒为 NULL（`:242-244` 入口清零，成功前不再写）。
- **并发/生命周期契约**：加载器无全局状态；重复加载得到独立句柄、各持一次 OS 原生引用，首个句柄卸载后第二个句柄及其借用数据仍有效（`module_loader_smoke.cpp:259-294` 验证），最后引用释放后失效、使用后卸载责任在调用者，`README.md:271-283` 已写明；`unload` 不清模块外部的借用指针（无法也不应检测）与文档一致。
- **测试期望值**：抽查 `module_loader_smoke.cpp` 的 91 个成功路径检查点（23 + 14 + 8 + 6 + 30 + 10）与 README:334 报告的 91 一致；`exposure_module_smoke.cpp` 的 HDR 2000（`:324-326`，对应 `input[4] = 1000.0f` 与 `+1 EV`）、取消调用次数（`height+3 = 7`；`cancel_at` 1/3/4/7 的调用数与已写行范围）、输入缓冲区不变与 ROI 外/填充逐位不变校验、小输入大输出映射 ROI `{0,0,4,3}` 等期望值逐项核对正确。
- **CMake/CTest 接线**（静态）：`CMakeLists.txt:10-20` 9 个内核源文件均存在；`:21-51` 别名/包含/标准/共享宏/警告/`${CMAKE_DL_LIBS}` 正确；`:53-75` 两个 SHARED 模块（`PREFIX ""`、`OUTPUT_NAME`、可选链接内核）符合 README:43-53；`:77-150` 三个 smoke 目标与 `add_test` 注册正确，loader smoke 的 4 个参数顺序与 `module_loader_smoke.cpp:298-309` 的 `argc == 5` 对应，exposure smoke 的 1 个参数与 `exposure_module_smoke.cpp:1030-1038` 的 `argc == 2` 对应；夹具依赖 `add_dependencies` 齐全（`:123-127, 145`）；`$<TARGET_FILE:...>` 生成器表达式在 `add_test` 的 `COMMAND` 中有效，路径含空格时由 CMake 引用。CTest 名称与 README:39-41、50-53 一致。
- **CI workflow**（静态）：`.github/workflows/lib-kernel.yml:19-33` 矩阵 `windows-latest`/`ubuntu-latest` × `shared OFF/ON`，配置 `-DBUILD_SHARED_LIBS=${{ matrix.shared }}`、构建 `--config Release --parallel`、测试 `ctest --test-dir build/kernel -C Release --output-on-failure`；Windows 默认多配置生成器与 Linux 单配置均可工作（`-DCMAKE_BUILD_TYPE=Release` 在 Windows 被忽略无碍），未发现接线问题；缺陷仅"尚未看到运行结果、README 未提及"（G6）。
- **README 与实现一致性**：除 L2/L4 的措辞细化与 G5/G6/G7 的记录项外，逐条核对未发现新的不一致；未实现项清单（`README.md:356-368`）仍与实际相符且已补记 G1/G2/G4 架构缺口。

---

## 5. 验证状态

- 本次仅新增 `docs/KERNEL-ABI-REREVIEW.md`；`lib/`、`docs/KERNEL-ABI-REVIEW.md` 及其他既有文档/测试未改动；未 commit/push。复审期间 `lib/` 文件 mtime 未变（最新为 2026-12-20 08:29:38 的 `lib/README.md`）。
- 本环境无 `cl`/`clang++`/`g++`/`cmake`/`ctest`；**本复审未编译、未链接、未运行任何测试**。MSVC 14.44 的静态/共享构建与 CTest 3/3、91 checks、1904 checks 均来自 lead 的实跑报告（`docs/KERNEL-ABI-REVIEW.md` §8 与任务说明）；其中 91 checks 与本次静态成功路径计数一致，1904 checks 未在本次独立复核。
- 静态检查结果：`lib/` 30 个文件全部 LF、带 GPL-3.0-or-later SPDX；公共头无 `std::` 类型泄漏；导出符号声明/定义 24/24 配对；`lib/` 中 `CHECK(` 文本匹配数分别为 `kernel_smoke.cpp` 268（含宏定义行与 lambda 内 2 处）、`module_loader_smoke.cpp` 72（含宏定义行）、`exposure_module_smoke.cpp` 109（含宏定义行；另有 `check_pixel_value`/`expect_storage_equal`/逐 float 循环中的 `g_checks` 自增，动态总数以实跑报告为准）。
- 后续建议的实机验证：运行 `.github/workflows/lib-kernel.yml`（Ubuntu 两套）；补 §3 的 G1–G5 用例与夹具后在 Windows 重跑两套 CTest；如需对齐 CI 与 README，更新 `README.md:8, 32-34, 356-358`。

## 6. 是否可接受

**可以接受**为当前阶段的候选 ABI 骨架：未发现新的确认功能性 bug；C1/C2 修复完整、别名与异常契约和测试一致；模块加载器与曝光模块的核心实现经静态逐行核对未发现越界、状态残留、错误码错配或异常逃逸。建议不把 L1–L4 当作阻断项，但在冻结 ABI 1.0 / 接入 Core 之前：处理 L4 的 `memcpy` 写回与 L3 的测试强转、补 L2 的文档与测试、补 G1/G2 的负面/边界用例并跑通 POSIX CI，同时把 G5/G7 的构建说明补全。
