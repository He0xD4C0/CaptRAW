# CaptRAW 内核候选静态评审（KERNEL-ABI-REVIEW）

> 评审日期：2026-12-20。评审对象：`lib/` 候选骨架（未提交、未接入现有构建）。基线：2026-12-20 的 `lib/` 文件内容，下文行号均以此为准。
> 评审方式：**只做静态阅读**。逐行阅读了 `AGENTS.md`、`.agents/MEMORY.md`、`docs/ARCHITECTURE.md` 以及 `lib/` 下全部 22 个文件（`README.md`、`CMakeLists.txt`、10 个公共头、`src/internal.hpp`、8 个 `.cpp`、`tests/kernel_smoke.cpp`），并用 grep/Select-String 做了声明计数与编码检查。评审机为 Windows，`cl`、`clang++`、`g++`、`cmake`、`ctest` 均不在 PATH；**未编译、未链接、未运行、未做 ABI 布局实测**。下文所有"应通过/预计"都是静态推演，不是实测结果。
> 写入范围：只新增本文件；`lib/` 与其他既有文件未改；未 commit/push。

## 0. 结论摘要

- **声明/定义一致性**：公共头中的 20 个导出函数与 8 个 `.cpp` 中的 20 个定义逐对一致（参数、返回类型、`CAPTRAW_KERNEL_API`、`CAPTRAW_KERNEL_NOEXCEPT`、`extern "C"`）。每个 `.cpp` 都先包含自身公共头，签名不一致会被编译器当场拦截。静态审查**未发现确认的语法错、类型错、数组/初始化列表字段错位或函数指针元数不匹配**。
- **确认 bug**：2 个。
  - **C1（中高）**：带出参的矩形/映射/键接口先把出参清零、再读入参；调用方按常见 C 习惯让出参与入参是同一对象时读到自己刚写入的零，结果错误，且契约从未禁止别名。
  - **C2（中低）**：`captraw_buffer_free` 的宿主 `free` 回调抛异常时视图不清零，留下"悬空可重试 / 已丢失泄漏"的二义状态，与"释放并清零视图"的文档不符。
- **样例算术**：smoke 的 FNV 向量、cache key 偏移/长度（N=18、M=4、总长 90）、brightness 各用例期望值、取消回调调用次数（5/1/4/5）逐项手算全部正确；按源码推演 `captraw_kernel_smoke` 应通过（静态推演，未运行）。
- **测试盲区**：别名、原位执行、带填充步幅的 execute、取消后的部分写入内容、`map_input_roi`/分配器抛异常、若干溢出分支未覆盖（见第 4 节 R1）。
- **README**：对未实现项（动态加载、GPU、并行、图计划、原子提交/暂存、BufferStore/热温冷、持久缓存、RGBA 执行、性能数据、ART 适配、无全局可变状态/无线程）标注诚实、与源码相符；但相对 `docs/ARCHITECTURE.md` 有两处缺口未写进已知限制（manifest 字段集、算子参数 schema/精度，见第 5 节 G1/G2）。
- **编译风险**：默认 CMake 配置下未发现会阻断编译的源码问题。最可能的现实风险依次为：MSVC 共享库导出宏（本机无法实测）、`-fno-exceptions` 构建在 try/catch 处失败、严格 ISO 下函数指针语言链接转换、enum 宽度假设（见 3.2 P1–P4）。

### 问题总览（按严重度）

| ID | 级别 | 类型 | 位置 | 摘要 |
|---|---|---|---|---|
| C1 | 中高 | 确认 bug | `lib/src/buffer.cpp:177-179, 220-221, 270-272, 290-292`；`lib/src/operator.cpp:35-44` | 出参先清零，与入参别名时结果错误（同类见 `cache_key.cpp:92-94, 114-116, 134-136`、`buffer.cpp:89-91`） |
| C2 | 中低 | 确认 bug | `lib/src/buffer.cpp:163-170` | `free` 回调抛异常时视图不清零，悬空/泄漏二义 |
| S1 | 中低 | 契约歧义 | `lib/src/executor.cpp:75-80, 89-94`；`lib/include/captraw/executor.h:29-38`；`lib/README.md:110-114` | 空 ROI/空映射 + 已请求取消 → `CANCELLED`，头文件写"returns OK" |
| S2 | 低 | 文档/契约 | `lib/src/buffer.cpp:139-147`；`lib/include/captraw/buffer.h:71-75`；`lib/README.md:88-89` | 宿主分配器返回未对齐指针时返回 `INVALID_BUFFER`，未在返回码文档列出 |
| S3 | 低 | 语言细节 | `lib/tests/kernel_smoke.cpp:177, 198, 918, 924`；`lib/src/internal.hpp:92-100`；`lib/README.md:72` | 越界整数 `static_cast` 到无固定底层类型的 enum 属 C++ UB |
| S4 | 低 | ABI 风险 | `lib/include/captraw/buffer.h:51`；`operator.h:60-62`；`cache_key.h:28-30` | 结构体/调用约定隐含 enum 为 4 字节，无 `static_assert` |
| S5 | 低 | 可移植性 | `lib/src/builtin_brightness.cpp:13, 37, 136-145`；`lib/tests/kernel_smoke.cpp:36, 48, 58-59, 125-130, 137-146, 598-599, 613-614` | C++ 链接的函数赋给 C 链接函数指针，严格 ISO 下类型不同 |
| S6 | 低 | 文档/假设 | `lib/include/captraw/cache_key.h:14-20, 33-40`；`lib/src/cache_key.cpp:101-106`；`lib/README.md:127-131`；`lib/src/buffer.cpp:14-16` | `params_hash` 原始字节的规范序列化前提未写明；未断言 IEEE-754 |
| S7 | 低 | 文档 | `lib/README.md:75-77`；`lib/src/operator.cpp:56-61` | `map_input_roi` 回调异常映射为 `INTERNAL`，README 的异常清单未列 |
| S8 | 低 | 校验缺口 | `lib/include/captraw/module.h:21-25`；`lib/src/module.cpp:14-17` | `license`/`origin` 只查非空不查 UTF-8；`version` 不校验 |
| S9 | 低 | 构建要求 | `lib/src/operator.cpp:56`；`lib/src/executor.cpp:15, 109`；`lib/src/buffer.cpp:120, 141, 164`；`lib/README.md:22-36` | 无条件使用 try/catch，要求开启 C++ 异常，README 未写 |
| R1–R5 | 建议 | 测试/CMake/文档/架构 | 第 4、5、6 节 | 测试盲区、multi-config ctest、C 头编译检查、manifest/schema 缺口等 |

---

## 1. 确认 bug

### C1 [中高｜确认 bug] 带出参的几何/映射接口先清零出参再读入参，出参与入参别名时结果错误

**位置**
- `lib/src/buffer.cpp:177-179`（`captraw_rect_intersect` 入口清零 `*out_roi`）→ 随后 `:183-186` 读 `*a`/`*b`；`:220-221`（`captraw_rect_expand_halo`）→ `:225-231` 校验并判空 `*roi`；`:270-272`（`captraw_rect_clip_to_bounds`）→ `:277-281`；`:290-292`（`captraw_roi_map_input`）→ `:296-298`。
- `lib/src/operator.cpp:35-44`（`captraw_operator_map_input_roi` 先把 `*out_halo`/`*out_input_roi` 清零，再校验并读取 `output_roi`；`:86-87` 才写结果）。
- 同类但触发条件更人为：`lib/src/cache_key.cpp:92-94`（`captraw_params_hash` 先清零 `*out_hash`，若它落在 `data` 内会改掉待哈希字节）；`:114-116`、`:134-136`（先清零输出再读 `spec`，若 `out_*` 指向 `spec` 的字段）；`lib/src/buffer.cpp:89-91`（`captraw_buffer_alloc` 先清零 `*out_buffer` 再读 `allocator`）。

**为什么是 bug**：头文件（`buffer.h:90-95, 97-103, 105-111, 113-123`、`operator.h:75-84`）和 `README.md:90-95, 103-105` 都只规定了参数类型与结果，**没有任何"输出不得与输入重叠"的限制**。以下自然写法按现行契约为合法调用，却给出错误结果：

- `captraw_rect_intersect(&r, &b, &r)`：`r` 先变成 `{0,0,0,0}`，与 `b` 求交恒为空，返回 `OK` + `{0,0,0,0}`；契约结果是原 `r ∩ b`。
- `captraw_rect_expand_halo(&r, &h, &r)`：`r` 先变空，走 `:229-231` 空矩形分支，返回 `OK` + `{0,0,0,0}`；契约结果是原 `r` 的外扩。
- `captraw_rect_clip_to_bounds(&r, w, h, &r)`：同上，返回 `OK` + 空矩形。
- `captraw_roi_map_input(&r, &h, w, h, &r)`：`out_input_roi` 与 `output_roi` 为同一对象，先清零 `output_roi`，映射结果恒为空。
- `captraw_operator_map_input_roi(op, &roi, w, h, &halo, &roi)`：`out_input_roi` 与 `output_roi` 为同一对象时，回调收到的是已清零的 ROI（`out_halo` 与 `output_roi` 别名同理）。

**最小修复建议**：所有输入先读入局部变量（或先在局部结果变量里计算），校验与计算全部完成后再一次性写 `*out_*`；错误路径也应在读完输入之后再清零输出。若决定不修实现，则必须在每个相关头文件注释和 `README.md` 明写"输出参数不得与任何输入参数或输出缓冲区重叠"，把它升级为显式调用约束。补一条别名用例（R1-T1）。注意跨类型强制转换造成的别名（如把 `captraw_rect *` 强转为 `captraw_halo *`）不属于契约内的合法调用，可不处理。

### C2 [中低｜确认 bug/契约缺口] `captraw_buffer_free` 的 `free` 回调抛异常时视图不清零

**位置**：`lib/src/buffer.cpp:163-170`（`try { allocator->free(...) } catch (...) { return CAPTRAW_ERR_INTERNAL; }` 在 `*buffer = captraw_buffer_view{}` 之前返回）；对照 `buffer.h:83-88`、`README.md:75-77, 88-89`。

**为什么是问题**：文档承诺 `captraw_buffer_free`"通过同一分配器释放并清零视图"，且 README 明确说分配器回调异常返回 `CAPTRAW_ERR_INTERNAL`（即支持会抛 C++ 异常的宿主回调）。当 `free` 抛出时：
- 若回调在抛出前已经释放了内存，视图仍持有该指针，调用方重试 `captraw_buffer_free` 就是 double free；
- 若回调在释放前抛出，视图仍持有指针，调用方按"失败不改变视图"重试可能成功，但契约没有写；按"失败即清零"处理则泄漏。
两种语义都不可从现有文档推出。零尺寸/空视图路径 `:159-162` 没有这个问题；`captraw_buffer_alloc` 的清理路径 `:141-145` 因 `*out_buffer` 在入口已清零，也没有悬空问题。

**最小修复建议**：在 `captraw_buffer_free` 中先保存 `data`，**先把 `*buffer` 零化再调用 `allocator->free`**（这样无论回调是否抛出都不会留下可重试的悬空指针）；同时把"free 回调抛异常时视图仍被清零，内存是否已释放由回调负责"写进 `buffer.h`/README。并补一条会抛异常的 free 回调用例。

---

## 2. 疑似问题与契约歧义

### S1 [中低｜契约歧义] 空 ROI/空输入映射 + 已请求取消时返回 `CANCELLED`，与"空 ROI 返回 OK"的字面表述不一致

**位置**：`lib/src/executor.cpp:75-80`（先做取消检查，再判空输出 ROI 并返回 `OK`）、`:89-94`（先取消检查，再判空输入 ROI）；`lib/include/captraw/executor.h:29-38`（"If the clipped output ROI or mapped input ROI is empty, returns OK without calling execute"）；`lib/README.md:110-114`。
**为什么**：若 `opts->cancel` 已请求取消，而裁剪后的输出 ROI（或映射后的输入 ROI）为空，实现返回 `CAPTRAW_ERR_CANCELLED` 而不是 `OK`；其余校验失败（无效参数、无效 allocator、`params_size != 0 && params == nullptr`）也会先返回错误。头文件与 README 的 "returns OK" 都没有限定"校验与首次取消检查通过之后"。另外 `README.md:112` 的顺序把"取消检查"列在"输入 ROI 为空时直接成功"之前，读起来与代码一致，但 `executor.h` 的表述不是。测试没有覆盖 `cancel + 空 ROI` 组合。
**最小修复建议**：推荐只改文档：在 `executor.h` 与 README 写明"在所有参数校验与入口取消检查通过后，若裁剪输出 ROI 或映射输入 ROI 为空，返回 `OK` 且不调用 `execute`；入口取消检查优先，可返回 `CANCELLED`"。若产品语义希望空 ROI 恒为 `OK`，则把 `executor.cpp:78-80` 的判空移到 `:75` 的取消检查之前（输入 ROI 空的分支同理），并补测试钉住语义。

### S2 [低｜文档/契约] 宿主分配器返回未对齐指针时 `captraw_buffer_alloc` 返回 `INVALID_BUFFER`

**位置**：`lib/src/buffer.cpp:119-147`（分配后构造视图，`:139` 调 `captraw_buffer_validate`，`:146` 失败时返回该状态）；`lib/include/captraw/buffer.h:71-75`（只列 `INVALID_ARGUMENT`、`UNSUPPORTED_FORMAT`、`ALLOCATION_FAILED`）；`lib/include/captraw/allocator.h:12-15`（要求分配器返回基本类型对齐的存储）；`lib/README.md:88-89`。
**为什么**：`allocator->allocate` 返回非 NULL 但不足 4 字节对齐的指针时，`validate` 返回 `INVALID_BUFFER`，函数先 `free` 再把这个状态返回。逻辑上说得通（分配器违约），但 `buffer_alloc` 的返回码文档没有这个值，调用方可能把它当"输入视图畸形"。测试也未覆盖。
**最小修复建议**：在 `buffer.h` 与 README 的 `captraw_buffer_alloc` 返回码中补上"分配器返回的指针不满足对齐要求时返回 `INVALID_BUFFER` 并已释放"；或统一视为分配失败返回 `ALLOCATION_FAILED`。并在 `captraw_buffer_alloc` 的测试里加一个返回 `misaligned + 1` 的桩。

### S3 [低｜语言细节] 越界整数 `static_cast` 到无固定底层类型的 enum 是 C++ UB，"任意枚举值"的处理依赖这一写法

**位置**：`lib/tests/kernel_smoke.cpp:177`（`static_cast<captraw_status>(9999)`）、`:198`、`:918`（`static_cast<captraw_pixel_format>(99)`）、`:924`（`static_cast<captraw_backend>(99)`）；`lib/include/captraw/abi.h:39-52`、`buffer.h:16-20`、`module.h:12-16`；`lib/src/internal.hpp:92-100`；`lib/README.md:72`。
**为什么**：C++17 中转到无固定底层类型的枚举时，值超出枚举值范围是未定义行为（`captraw_status` 的范围是 0..15，`captraw_pixel_format` 是 0..3，`captraw_backend` 是 0..3）。实现里的 `status_is_known`/`normalize_callback_status` 及 `captraw_status_message` 的"未知值归一"显然是为 C/FFI 模块传入任意整数值设计的，但 C++ 测试和 C++ 调用方用 `static_cast` 构造这种值本身是 UB（C 语言里枚举兼容整数，没有这个问题；从 C 模块或字节级 FFI 传入则没问题）。主流编译器不会利用它，属于语言律师级问题。
**最小修复建议**：在注释中说明"未知枚举值只应来自 C/FFI 模块或经 `int32_t` 往返"，测试可改为通过 `int32_t` 中转后 `memcpy` 成枚举，或调用接受整数的内部实现验证归一；如果希望强度量避免争议，可把回调/结构体中的状态、格式、后端字段改为 `int32_t`/`uint32_t`（在主流 ABI 上布局不变，但会破坏源码可读性，需权衡）。

### S4 [低｜ABI 风险] enum 宽度是隐式 ABI 假设，没有 `static_assert`

**位置**：`lib/include/captraw/buffer.h:51`（`captraw_buffer_view.format` 是 enum 字段）；`operator.h:60-62`（`backend`、`input_format`、`output_format`）；`cache_key.h:28-30`；`lib/src/buffer.cpp:14-16` 只断言了 `sizeof(float) == 4`；`lib/README.md:70-79`。
**为什么**：README 称"参数/返回只使用固定宽度整数、枚举、POD 结构"，并称结构体布局属于 ABI、无 `struct_size`。但 enum 的底层类型由实现选择：在 `-fshort-enums`（部分 ARM 工具链默认）等配置下，`captraw_pixel_format` 等会变成 1 字节，`captraw_buffer_view`/`captraw_operator_descriptor`/`captraw_cache_key_spec` 的字段偏移与大小随之改变，跨编译选项的模块与内核会静默 ABI 错位；头文件也没有 `sizeof(enum)==4` 的静态断言。MSVC、GCC/Clang 常见 x86-64/arm64 默认都是 `int`，所以默认配置下不是问题。
**最小修复建议**：在 `abi.h` 或各头文件补 `static_assert(sizeof(captraw_status) == 4, ...)` 等（C 端用 `_Static_assert` 或只在 C++ 侧断言），并在 README 写明"支持的 ABI 假定 enum 为 32 位，禁止 `-fshort-enums`"；更彻底的做法是 ABI 结构体与回调签名一律用 `uint32_t`/`int32_t`。

### S5 [低｜可移植性] C++ 链接的回调函数赋给 C 链接的函数指针类型，严格 ISO C++ 下类型不同

**位置**：`lib/src/builtin_brightness.cpp:13, 37`（匿名命名空间中的 C++ 链接函数）→ `:136-145` 赋给 `captraw_operator_descriptor` 的 `map_input_roi`/`execute`（`operator.h:38-52` 的 typedef 声明在 `extern "C"` 块内）；`lib/tests/kernel_smoke.cpp:36, 48, 58-59`（赋给 `captraw_allocator` 成员）、`:80-95, 97-116, 118-123, 125-130, 137-146`（赋给操作符/取消回调）、`:598-599, 613-614`。
**为什么**：标准规定不同语言链接的函数类型是不同类型，C++ 函数指针到 C 语言链接函数指针没有标准转换；MSVC、GCC、Clang 实际都按同一调用约定接受（常见写法），不会报错，但严格符合性工具或未来编译器可能给出诊断。
**最小修复建议**：如追求严格合规，把作为 C 回调传入的内部函数声明为 `extern "C"`（匿名命名空间内允许），测试里的桩函数同理；或用宏封装。当前不构成现实编译阻断。

### S6 [低｜文档/假设] `captraw_params_hash` 对"原始字节"做 FNV-1a 的跨平台规范性前提未写明；未断言 IEEE-754

**位置**：`lib/include/captraw/cache_key.h:14-20, 33-40`；`lib/src/cache_key.cpp:101-106`；`lib/README.md:127-131`；`lib/include/captraw/buffer.h:13-15`（"32-bit IEEE floats"）；`lib/src/buffer.cpp:14-16`（只 `static_assert(sizeof(float)==4)`）。
**为什么**：FNV-1a 本身对给定字节序列确定、跨进程稳定（算法与测试向量都正确），但若调用方把内存中的 C 结构体（含 padding、未初始化字节、本机端序 float）直接哈希，不同编译器/架构/初始化方式会得到不同的 `params_hash`，进而让"跨平台缓存键"不成立。`README.md:127-131` 只说了"参数原始字节"和"非加密"。另外"32 位 IEEE float"只靠 `sizeof(float)==4` 断言，未断言 `std::numeric_limits<float>::is_iec559`。
**最小修复建议**：在 `cache_key.h` 与 README 明确："`params_hash` 的输入必须是已规范序列化的参数字节（固定端序、无 padding，例如 `captraw_brightness_params.gain` 的 4 字节小端 IEEE-754 位模式）；不得直接对含 padding 的内存结构体取哈希"；在 `buffer.cpp` 补 `static_assert(std::numeric_limits<float>::is_iec559, ...)`，并把常用参数类型的规范编码写进 README 的键格式节。`captraw_cache_key_spec.params_hash` 由调用方直传、无人校验其来源，这一点文档已隐含，可顺手加一句"内核不校验其计算方式"。

### S7 [低｜文档] `map_input_roi` 回调抛异常的映射未在 README 异常清单中列出

**位置**：`lib/README.md:75-77`（只列"算子执行异常 → INTERNAL、取消回调异常 → 已取消、分配器回调异常 → INTERNAL"）；`lib/src/operator.cpp:56-61`（`map_input_roi` 回调异常映射为 `CAPTRAW_ERR_INTERNAL`）。
**为什么**：实现是正确且合理的，文档只写了"算子执行异常"；`operator.h:75-84` 的注释也没提异常。
**最小修复建议**：README 改成"算子映射/执行回调异常 → `CAPTRAW_ERR_INTERNAL`"，并在 `operator.h` 的 `captraw_operator_map_input_roi` 注释中补一句。

### S8 [低｜校验缺口] manifest 的 `license`/`origin` 只校验非空，不校验 UTF-8；`version` 不校验

**位置**：`lib/include/captraw/module.h:21-25`（文档要求 UTF-8 NUL 结尾）；`lib/src/module.cpp:14-17`（只判 `nullptr` 与首字节 `'\0'`）。
**为什么**：README:96-101 说字符串是 UTF-8，但非 UTF-8 字节序列会通过校验；`version` 注释说是 semver，但 `{0,0,0}` 或任意数值都接受（`abi_version` 除外）。对当前"只做结构校验、不加载代码"的定位来说影响很小，但文档措辞容易让调用方以为已经校验。
**最小修复建议**：要么在文档中改为"不校验 UTF-8 与 semver 语义"，要么补最小 UTF-8 合法性/版本非零校验；建议前者（保持职责最小）。

### S9 [低｜构建要求] 库源码无条件使用 try/catch 与测试里的 throw，要求开启 C++ 异常；README 未写

**位置**：`lib/src/operator.cpp:56-61`；`lib/src/executor.cpp:15-19, 109-113`；`lib/src/buffer.cpp:120-125, 141-145, 164-168`；`lib/tests/kernel_smoke.cpp:129, 145, 616, 715-716`。
**为什么**：如果宿主用 `-fno-exceptions`（或 MSVC 关闭异常）编译内核源码，这些 `try/catch` 直接无法编译，测试里的 `throw` 也不行。CMake 默认（GCC/Clang 默认开启异常；MSVC 下 CMake 默认带 `/EHsc`）没问题，但一个宣称"异常不跨 C ABI"的库，使用者可能合理尝试 `-fno-exceptions`。
**最小修复建议**：在 README 的构建要求里写明"需要开启 C++ 异常（MSVC `/EHsc` 或等价）"；若要支持 `-fno-exceptions`，用 `__cpp_exceptions`/`_HAS_EXCEPTIONS` 条件编译把 try/catch 降级为不捕获（但这样 C++ 回调抛异常会 terminate，需要 DR 说明），测试里的 throw 也需条件化。

---

## 3. 声明/定义一致性与编译风险

### 3.1 逐文件核对明细

| 文件 | 核对内容 | 结论 |
|---|---|---|
| `lib/include/captraw/abi.h` + `lib/src/abi.cpp` | guard `CAPTRAW_ABI_H`（3-4）；API/NOEXCEPT 宏 8-25；status 枚举 39-52；2 个声明 55-61 对 2 个定义 `abi.cpp:7-16, 18-48`；switch 覆盖全部枚举值 + default | 一致；无 C++ 专属语法 |
| `lib/include/captraw/allocator.h` + `lib/src/allocator.cpp` | guard；回调 typedef 16-17；结构体 19-23；声明 26-27 对定义 `allocator.cpp:7-14` | 一致 |
| `lib/include/captraw/cancel.h` + `lib/src/executor.cpp` | guard；typedef 14；token 结构体 16-19；声明 23-24 对定义 `executor.cpp:10-20`（try/catch 15-19） | 一致（定义在 `executor.cpp`，README:64 有说明） |
| `lib/include/captraw/buffer.h` + `lib/src/buffer.cpp` | guard；pixel format 枚举 16-20；rect 26-31；halo 34-39；view 45-53；8 个声明 56-57, 68-69, 76-81, 86-88, 92-95, 100-103, 107-111, 118-123 对 8 个定义 `buffer.cpp:22-33, 35-81, 83-150, 152-171, 173-213, 215-263, 265-282, 284-304` | 签名全部一致；仅 `sizeof(float)==4` 断言（16） |
| `lib/include/captraw/module.h` + `lib/src/module.cpp` | guard；backend 枚举 12-16；flag 宏 18-19；manifest 26-33；声明 39-40 对定义 `module.cpp:9-30` | 一致 |
| `lib/include/captraw/operator.h` + `lib/src/operator.cpp` | guard；request 21-31；map/execute 回调 typedef 38-52；descriptor 57-66；声明 72-73, 78-84 对定义 `operator.cpp:9-26, 28-89` | 一致 |
| `lib/include/captraw/builtin.h` + `lib/src/builtin_brightness.cpp` | guard；params 21-23；声明 26-27 对定义 `builtin_brightness.cpp:151-154`；静态描述符 136-145 的字段顺序对 `operator.h:57-66`（id, version, backend, input_format, output_format, map, execute, state） | 字段顺序一致；回调赋值见 S5 |
| `lib/include/captraw/executor.h` + `lib/src/executor.cpp` | guard；options 21-27；声明 39-43 对定义 `executor.cpp:22-122`；默认值 `executor.cpp:50` 的字段顺序对 `executor.h:21-27`；request 装配 `executor.cpp:96-107` 对 `operator.h:21-31` | 一致 |
| `lib/include/captraw/cache_key.h` + `lib/src/cache_key.cpp` | guard；spec 21-31；3 个声明 37-40, 45-47, 60-64 对定义 `cache_key.cpp:88-109, 111-127, 129-191` | 一致 |
| `lib/include/captraw/kernel.h` | guard `CAPTRAW_KERNEL_H`；聚合 9 个公共头（8-16），无声明 | 一致；`builtin.h` 在 `operator.h` 之后，顺序无碍 |
| `lib/src/internal.hpp` | 私有 guard `CAPTRAW_SRC_INTERNAL_HPP`；只含公共头 + `<cstddef>/<cstdint>/<limits>`；`captraw_internal` 内联工具 16-130 | 无外部可见符号；`inline` 避免 ODR |
| `lib/tests/kernel_smoke.cpp` | 只含 `captraw/kernel.h` + 标准头；回调签名 36, 48, 80-95, 97-116, 118-123, 125-130, 137-146 与头文件 typedef 一致；descriptor 初始化 592-599 字段齐全；7 个测试函数 + `main` 930-941（失败返回 1） | 类型/签名一致；越界枚举转换见 S3 |
| `lib/CMakeLists.txt` | 8 个源文件（10-19）均存在；alias 20；include 目录 22-24；`cxx_std_17` 25-31；共享库宏 35-40；警告 42-47；测试 49-59 | 注册正确（见 4.3 的注意事项） |
| `lib/README.md` | 192 行；与代码/头文件交叉核对缓存键表、返回码、执行顺序、已知限制 | 大部分吻合；差异见 S1/S2/S6/S7 与第 5 节 |

补充核对：

- **include guard**：全部唯一且配对（`CAPTRAW_ABI_H`、`CAPTRAW_ALLOCATOR_H`、`CAPTRAW_CANCEL_H`、`CAPTRAW_BUFFER_H`、`CAPTRAW_MODULE_H`、`CAPTRAW_OPERATOR_H`、`CAPTRAW_BUILTIN_H`、`CAPTRAW_EXECUTOR_H`、`CAPTRAW_CACHE_KEY_H`、`CAPTRAW_KERNEL_H`、`CAPTRAW_SRC_INTERNAL_HPP`），`extern "C"` 区域均有配对的 `#ifdef __cplusplus`。
- **导出符号**：头文件中 `CAPTRAW_KERNEL_API` 出现 24 次 = 20 个函数声明 + 4 处宏定义（`abi.h:10, 12, 15, 17`）；`src/` 中 `CAPTRAW_KERNEL_NOEXCEPT {` 恰好 20 处，与 20 个声明一一对应。无遗漏或多余的导出定义。
- **C 兼容性（仅静态阅读）**：公共头只用 `<stdint.h>`（含 `UINT32_C` 和固定宽度整数）、enum/struct/函数指针/`extern "C"` 保护，无 C++ 关键字、引用、默认参数、重载、模板；按 C 语法应可包含。但 CMake `project(... LANGUAGES CXX)`（`CMakeLists.txt:4`）只启用 C++，**没有用 C 编译器验证过**这一定言（R2）。
- **初始化与数组**：`kBrightnessOperator`（`builtin_brightness.cpp:136-145`）、`kMagic`（`cache_key.cpp:15-20`）、`source[18]`（`kernel_smoke.cpp:447-449`）、`float pixel[3]`（`builtin_brightness.cpp:125`）元素数与初始化器数量一致；`captraw_execute_request request = {}`（`executor.cpp:98`）后逐字段赋值；`ParsedSpec parsed = {}`（`cache_key.cpp:120, 140`）后各字段都赋值；无未初始化读取点。
- **整数类型/有符号性**：`kernel_smoke.cpp:506, 528, 648, 652` 的嵌套循环索引做了 `static_cast<std::size_t>`；`cache_key.cpp` 的 `offset` 为 `uint64_t`，在 64 位平台与 `size_t` 同宽；`buffer.cpp:67` 的溢出守卫用 `uint64_t` 运算。按 `-Wall -Wextra -Wpedantic` 与 MSVC `/W4 /permissive-` 逐行推演，未见确定会触发的警告点（未使用参数在回调里都用 `(void)` 处理，如 `builtin_brightness.cpp:20, 40`、`kernel_smoke.cpp:87, 104-107, 120-121, 127-128, 144`）。
- **文件格式**：用脚本检查 `lib/` 全部 22 个文件——行尾均为 LF（0 个 CRLF），22 个文件均带 `SPDX-License-Identifier: GPL-3.0-or-later`；除 `README.md` 为中文外，其余 21 个文件均为纯 ASCII（无编码/宽字符问题，MSVC 不需要 `/utf-8` 也能编）。

### 3.2 若在真实编译器下最可能先报什么（优先级）

**静态审查结论：没有发现确定会阻断编译的错误（P0 为空）**。以下按"若出问题最可能先冒出来"的顺序：

- **P0（确定编译错误）**：未发现。声明/定义逐对一致，且每个 `.cpp` 首个 include 就是自身公共头，编译器会强制核对。未发现语法错、类型不匹配、字段错位、数组越界初始化、函数指针元数错误、缺失 include（`<cmath>`/`<cstring>`/`<cstdint>`/`<limits>` 等均已包含）。
- **P1（平台相关，本机不可验）**：MSVC 下 `-DBUILD_SHARED_LIBS=ON` 的 `__declspec(dllexport/dllimport)` 接线。CMake 用 `PRIVATE CAPTRAW_KERNEL_BUILD=1 CAPTRAW_KERNEL_SHARED=1` 与 `INTERFACE CAPTRAW_KERNEL_SHARED=1`（`CMakeLists.txt:35-40`），8 个源文件都能拿到 `CAPTRAW_KERNEL_BUILD`，测试目标会拿到 `dllimport`；按源码应有正确导出。若出现链接问题，最可能是外部消费者未定义 `CAPTRAW_KERNEL_SHARED`（静态）或自行定义了它却不在 CMake 目标里（`INTERFACE` 变量不会传播到安装后的头文件——当前也没有安装规则）。首次在 Windows 实机跑共享库构建时优先看这里（LNK2019/LNK4217/C4273 一类）。
- **P2（非默认编译配置）**：`-fno-exceptions` / MSVC 关闭异常时，`operator.cpp:56`、`executor.cpp:15, 109`、`buffer.cpp:120, 141, 164` 的 try/catch 与测试里的 `throw` 会直接报错（S9）。默认 CMake 配置（GCC/Clang 默认开启异常；CMake 给 MSVC 默认带 `/EHsc`）不触发。
- **P3（严格符合性）**：函数指针语言链接转换（S5）。MSVC/GCC/Clang 通常静默接受；只有开启极端严格诊断或换编译器时才可能出现诊断，不是现实阻断。
- **P4（警告级）**：未发现确定的警告触发点。`/WX` 与 `-Werror` 都未开启（`CMakeLists.txt:42-47`），即使有警告也不阻断。

**综合预计**：在默认 `cmake -S lib -B build/kernel -DCMAKE_BUILD_TYPE=Release` + 任一主流 C++17 编译器下，静态推演结果为 0 error；smoke 预计全部 CHECK 通过。以上均需在有工具链的主机上实测确认，尤其 MSVC 导出宏与结构体布局。

---

## 4. 测试与 CMake 审阅

### 4.1 smoke 期望值核算（逐项手算）

- **FNV-1a 64**（`kernel_smoke.cpp:756-769`）：空输入 = 偏移基 `0xCBF29CE484222325`；`"a"` = `0xAF63DC4C8601EC8C`；`"foobar"` = `0x85944171F73967E8`——均与 FNV 官方测试向量一致。`nullptr,1` 返回 `INVALID_ARGUMENT` 且 `hash==0`（`:765-767`）对应 `cache_key.cpp:92-100`。`out_hash==nullptr`（`:768-769`）对应 `:95-97`。
- **cache key 布局**（`kernel_smoke.cpp:771-854`）：`id_length = strlen("captraw.brightness") = 18`，`expected_size = 68 + 18 + 4 = 90`（`:786-790`）。实现写入顺序（`cache_key.cpp:153-185`）：magic 0-3 → format version@4 → ABI major@8 → id_len@12 → id@16..33 → operator version 1/2/3 @34/38/42 → params_hash@46..53 → key_len@54 → input_key@58..61 → ROI x@62、y@66（`-2` 编码为 `0xFFFFFFFE`，`:837-840` 正确）、width@70、height@74 → input_format@78 → output_format@82 → backend@86 → 末偏移 90。与 `README.md:136-150` 的表（N=18, M=4）逐格吻合；测试最终 `offset == expected_size`（`:854`）成立。字节序全部由显式移位写出（`cache_key.cpp:30-49`），不依赖宿主端序；ROI 负值经 `static_cast<uint32_t>` 取模，C++ 对无符号转换有定义。
- **brightness 数值**（`kernel_smoke.cpp:447-537`）：所有输入都是 2 的幂（0.125/0.25/0.5/1/2 等），乘 1.0f/2.0f/0.5f 精确，`memcmp` 与 `==` 比较没有舍入误判。
  - 恒等（`:474-478`）：gain=1.0f，18 个 float 原位逐像素乘 1.0 位模式不变（`-0.0` 等边界值不在样本里），`memcmp==0` 成立。
  - gain=2.0 全图（`:480-494`）：输出 `input[i]*2.0f` 与代码 `pixel[k] *= gain` 同一运算；输入缓冲区未被写（`:494`）。
  - gain=0.5、ROI `{1,0,2,2}`（`:496-515`）：裁剪/映射后为 `{1,0,2,2}`，写入列 1、2 的两行（下标 3-8、12-17）；期望式 `(x >= 1 && y < 2)` 中 `y<2` 恒真，等价于 `x>=1`，结果正确。
  - gain=2.0、ROI `{2,1,5,5}`（`:517-537`）：裁剪为 `{2,1,1,1}`，只写像素 (2,1)（下标 15-17）；期望式 `(x == 2 && y == 1)` 正确。
  - 空 ROI（`:539-550`）、非法 ROI（`:552-555`）、坏 params（`:561-578`，null+size=1、size=3、gain=-1、gain=NaN 均 `INVALID_ARGUMENT`）：与 `executor.cpp:53-55`、`builtin_brightness.cpp:75-87` 一致。
  - Vulkan/坏 descriptor（`:580-590`）：`descriptor_validate` 对 Vulkan 返回 OK（`operator.cpp:18-20` 只查已知），执行返回 `UNSUPPORTED_BACKEND`（`executor.cpp:34-36`）；execute 为空 → `INVALID_OPERATOR`。
  - 坏映射（`:592-609`）：`test_bad_map` 返回 `{0,0,1,1}`，而规范映射为 `{0,0,2,2}`/`{0,0,3,2}`，`operator.cpp:82-84` 判 `INVALID_OPERATOR`，入口清零使 `:607` 成立。
  - 抛异常（`:611-624`）：`execute` 抛 → `executor.cpp:111-112` 返回 `INTERNAL`；该桩在写入前就抛，`throw_untouched` 是恒真断言，只验证了状态码与"未开始写"。
  - 小输入大输出（`:626-661`）：零 halo 映射裁剪为 `{0,0,2,2}`，写左上 2x2（行步幅 48、输入步幅 24）；期望式 `(x < 2 && y < 2)` 与下标换算 `(y*4+x)*3+ch`、`(y*2+x)*3+ch` 正确。不相交 ROI `{2,2,2,2}`（`:663-674`）：映射输入为空 → `OK` 不执行，输出保持 -4。
  - RGBA/空指针（`:676-694`）：格式不匹配返回 `UNSUPPORTED_FORMAT`；三处空指针返回 `INVALID_ARGUMENT`。
- **取消语义**（`kernel_smoke.cpp:697-753`）与实现检查点（`executor.cpp:75, 89, 118` + `builtin_brightness.cpp:115-117` 每行一次）核对：
  - 无取消：调用序 = 入口(1)、映射后(2)、row0(3)、row1(4)、execute 后(5) → `state.calls == 5`（`:724-726`）✓。
  - `cancel_at=1`：入口即取消，返回 `CANCELLED`，输出未动（`:728-740`）✓。
  - `cancel_at=4`：row1 轮询时取消，算子返回 `CANCELLED`，执行器在 `:114-116` 直接返回，**总调用 4 次**（`:742-746`）✓；但测试没有断言此时 row0 已被写入（按代码 row0 已写、row1 未写）。
  - `cancel_at=5`：execute 完整结束，`executor.cpp:118-120` 事后检查返回 `CANCELLED`（`:748-752`）✓；输出其实已全部写好，测试同样没有断言。
  - `captraw_cancel_requested`：null token / null 回调 → 0；抛异常回调 → 1（`:712-716`）✓（`executor.cpp:12-19`）。
  - 读 `:742-746` 与 `:748-752` 本身不依赖上一次输出内容，状态码与调用次数与实现严格一致，按源码推演全部通过。
- **其余**：ABI/状态文本（`:165-188`）、buffer 验证/分配/填充步幅/未对齐（`:190-302`）、ROI/halo 裁剪与溢出（`:304-374`，含 `{2,3,4,5}+{1,2,3,4} → {1,1,8,11}`、`{INT_MAX-1,0,1,1}` 右扩溢出、负 halo、空 ROI、`map` 的 `{6,6,4,4}/{0,0,6,6}`、越界→空、input_width=0、null 输出）、manifest（`:376-429`，含 major+1/minor+1 不匹配、patch=99 通过、非法 mask/空字段）逐项手算均与实现一致。
- 结论：**样例期望值全部算对，未发现错误期望或会在实现上失败的断言**（仅静态推演；S3 的枚举转换属语言细节，不影响主流编译器实际行为）。

### 4.2 覆盖盲区与建议（R1）

| 编号 | 缺口 | 位置/证据 | 建议 |
|---|---|---|---|
| R1-T1 | 别名调用完全未测（C1 因此漏网） | `kernel_smoke.cpp:304-374` 所有出参都用独立的 `out`/`mapped` | 对 4 个矩形/映射函数与 `operator_map_input_roi` 各加一条 `out == in` 的用例 |
| R1-T2 | 原位执行（输入/输出同一视图）未测，尽管 `builtin.h:19-20`、`README.md:123` 声称支持 | `kernel_smoke.cpp:431-695` 全部是 `input` 与 `output` 两个不同 vector | 增加 `captraw_execute_serial(op, &view, &view, &opts)`（gain≠1）并检查像素 |
| R1-T3 | 带填充步幅的 execute 未测：`validate` 测过 stride 28/64（`:285-301`），但 execute 全用紧凑步幅（36/24/48） | `kernel_smoke.cpp:452-457, 632-637, 705-710` | 增加 2x2 视图、`row_stride=32`、行尾填充哨兵值的执行用例，验证 `brightness_execute` 的 `y*stride` 寻址与不踩填充 |
| R1-T4 | 取消后的输出内容未断言 | `kernel_smoke.cpp:742-752` | `cancel_at=4` 断言 row0 已改、row1 保持；`cancel_at=5` 断言输出已完整但返回 `CANCELLED`，钉住"不回滚且事后取消优先"的契约 |
| R1-T5 | 异常矩阵不完整：README:75-77 宣称 map/execute/cancel/allocator 四类回调异常都有映射，实际只测了 execute 抛（`:611-624`）与 cancel 抛（`:715-716`） | `kernel_smoke.cpp:125-146` 只有两个抛异常的桩 | 增加 `map_input_roi` 抛 → `INVALID_OPERATOR` 前返回 `INTERNAL`、`allocate` 抛/返回 NULL、`free` 抛（配合 C2 修复后断言视图清零）、执行中 cancel 回调抛 → `CANCELLED` |
| R1-T6 | `captraw_buffer_alloc` 对未对齐返回指针（S2）、`opts->allocator` 无效、`params_size==0 && params!=nullptr`、`cancel` 结构体非空但回调为空参与执行 | `kernel_smoke.cpp:200-302, 557-578, 697-753` | 各加一两条用例 |
| R1-T7 | 边界分支：`expand_halo` 的 `left < INT32_MIN` 下溢（只测了右/上溢）、`validate` 的 `stride×(height-1)` 乘法溢出分支（`buffer.cpp:66-71`，只测了 alloc 的总量溢出）、id 长度 127/128、`abi_version.major=0`、直接 `captraw_operator_descriptor_validate(nullptr)` | `kernel_smoke.cpp:332-336, 246-252, 376-429` | 补最小边界用例 |
| R1-T8 | 取消用例与检查点强耦合：`state.calls == 5/1/4/5` 依赖"入口、映射后、每行一次、execute 后"五处检查；未来加列级轮询或调整检查点就会破坏测试 | `kernel_smoke.cpp:726, 733, 746, 752` | 保留一个精确计数用例作为契约锚点，其余改为按"返回值 + 输出内容"断言 |
| R1-T9 | "异常后输出不变"（`:616-624`）里桩在写之前就抛，断言恒真，不能验证回滚（README 也明确不回滚） | `kernel_smoke.cpp:125-130, 615-624` | 若要验证"失败后可能有部分写入，调用方必须丢弃"，用一个先写一部分再返回错误的桩，断言输出已被部分修改且状态码为错误——把"不回滚"变成被测试的事实 |

### 4.3 CMake / CTest（只看源码）

- 正确项：`cmake_minimum_required(VERSION 3.20)`（`CMakeLists.txt:3`）与 README 一致；`include(CTest)`（:6）在 `add_library` 之前、默认 `BUILD_TESTING=ON`；`add_library(captraw_kernel ...)` 的 8 个源文件都存在（:10-19）；别名 `captraw::kernel`（:20）；`target_include_directories` 用 `BUILD_INTERFACE`（:22-24）；`cxx_std_17` + `CXX_STANDARD 17` + `CXX_EXTENSIONS OFF`（:25-31）；共享库宏接线（:35-40）正确；`if(BUILD_TESTING)` 下建 smoke 目标、链接库、设 C++17 与警告、`add_test(NAME captraw_kernel_smoke COMMAND captraw_kernel_smoke)`（:49-59）——`COMMAND` 用目标名会被 CMake 解析为可执行文件路径，注册正确；测试失败以退出码 1 被 CTest 捕获（`kernel_smoke.cpp:940`）。
- 注意/建议（R2）：
  1. **多配置生成器**：README:27-29 的三条命令在 Visual Studio 生成器下 `-DCMAKE_BUILD_TYPE` 被忽略，`cmake --build` 默认 Debug，`ctest --test-dir build/kernel` 不带 `-C` 会报 "Test not available without configuration"。README 面向 MSVC+Ninja 时 Ninja 是单配置没问题，但 Windows 上默认生成器常是 VS；建议命令写成 `cmake --build build/kernel --config Release` 与 `ctest --test-dir build/kernel -C Release --output-on-failure`，或显式加 `-G Ninja`。
  2. **C 头包含声明未验证**：README:17, 79 声称公共头可按 C 语法包含，但 `project(... LANGUAGES CXX)`（:4）没启用 C，也没有 C 编译检查。建议加 `LANGUAGES C CXX` 和一个只 `#include "captraw/kernel.h"` 的 C 编译目标（或 `try_compile`）。
  3. **安装/导出/版本**：没有 `install()`、导出目标、`INSTALL_INTERFACE`、`SOVERSION`/`OUTPUT_NAME`；`project(... VERSION 0.1.0)` 与"ABI 1.0.0"是两个概念（README 只提了 ABI 1.0.0，建议一句话说明库版本 0.1.0 ≠ ABI 版本）。未来拆成 `captraw-libs` 作为被 Core 消费的包时需要补。
  4. 无 `-Werror`/`/WX`、无 sanitizer 选项、无 CTest 标签/超时；对当前 smoke 无碍，可选项。

---

## 5. 与目标架构的缺口核对（README 诚实度）

**已如实标注/属实的项**（对照 `docs/ARCHITECTURE.md`）：

- 动态模块加载器未实现、只有设计说明（`README.md:160-173`；无 `dlopen`/`LoadLibraryW`/查询入口符号），且写明只在受信目录按锁文件/manifest 解析、校验 SHA-256、`captraw_module_manifest_validate` 先验 ABI、不在库内自动回退——与 `ARCHITECTURE.md:44-45` 一致（`:167-173`）。
- Vulkan/GPU、并行执行、图/计划调度、原子输出提交/暂存分配、BufferStore/热温冷缓存、持久键存储、RGBA 算子执行、性能数据、ART 适配均列为未实现（`README.md:184-187`）；"库内没有全局可变状态，也不创建线程"（`:16`）属实：`kBrightnessOperator`（`builtin_brightness.cpp:136`）与 `kMagic` 都是 const 静态数据，没有可变全局/静态局部。
- 结构体无 `struct_size`、布局变化需提升 ABI 主版本（`README.md:78-79`）已写；内部无 C++ 类型/异常/容器跨 ABI（各公共头只有 POD、枚举、函数指针、`const char*`）。
- 缓存键字段对应 `ARCHITECTURE.md:46` 的"算子版本 + 参数摘要 + 输入内容键 + 区域 + 精度 + 后端"：版本、参数哈希、输入键、ROI、格式（隐含 32F 精度）、后端均在键内（`cache_key.cpp:157-185`）；输入 ROI 不单列、由映射导出（`README.md:152`）是合理简化。
- 失败/取消不回滚、部分写入由 Core 丢弃（`README.md:115-117`、`executor.h:36-38`、`operator.h:48-49`）与 `ARCHITECTURE.md:37, 66`"不提交部分结果"的职责划分（Core 负责）一致，契约清楚。

**README 尚未点出的缺口（建议补记或后续实现，R3）**：

- **G1 manifest 字段集小于架构要求**：`ARCHITECTURE.md:45` 要求模块 manifest 至少含 `id`、模块版本、ABI 版本、后端列表、**依赖、许可证、来源与产物哈希**；当前 `captraw_module_manifest`（`module.h:26-33`）只有 `id`、`version`、`abi_version`、`backend_mask`、`license`、`origin`，缺依赖列表与产物哈希（`origin` 只是来源说明而非内容哈希）。README 的加载设计第 1 步提到"校验制品 SHA-256 与来源清单"，但没说这些是 manifest 结构之外由锁文件提供还是将来扩字段。由于布局变化需升 ABI 主版本，建议在 ABI 冻结前决定并写进 README 的已知限制。
- **G2 算子描述符缺参数 schema / 精度声明 / 取消点描述**：`ARCHITECTURE.md:46` 要求算子声明"参数 schema、输出矩形到输入矩形/halo 的映射、精度、取消点及后端实现"；`captraw_operator_descriptor`（`operator.h:57-66`）只有 id、version、backend、输入/输出格式、map/execute 回调与 state。参数校验硬编码在 `brightness_execute`（`builtin_brightness.cpp:75-87`），没有 schema；精度只由 `RGB32F_LINEAR` 隐含；取消点只靠回调内轮询 `request->cancel` 的约定，没有声明。README 的"已知限制"未逐条列出这三项。
- **G3 模块查询入口与算子表布局未定**：`README.md:168` 只写"拟为 `captraw_module_query_v1`"，没有返回结构、表长度/版本、描述符 ABI 校验约定；实现加载器时同样需要类似 `struct_size`/入口版本的双层版本检查（manifest 的 `abi_version` 只能证明 manifest 本身，不能证明算子表布局）。
- **G4 原位失败破坏输入**：不回滚契约对"调用方提供临时输出"是清楚的；若调用方对活缓冲区原位执行（`builtin.h:20` 允许相同视图），失败/取消时原输入也已被部分覆盖。建议在 README/`builtin.h` 明确"原位执行仅适用于结果可丢弃或可重算的缓冲区；需要保留原像素时调用方必须先复制或使用暂存输出"。
- **G5 无参数 schema 版本/参数哈希版本关联**：键格式版本 1 隐含 FNV-1a 与当前编码（`cache_key.h:16`、`cache_key.cpp:21`），未来换摘要算法应同时升键格式版本——README:130-131 提了"后续键格式版本中换用加密摘要"，可再点明 `captraw_params_hash` 的算法也受该版本约束。

**命名与契约清晰度**：公共函数统一 `captraw_` 前缀、宏 `CAPTRAW_` 前缀；`CAPTRAW_OK` 与 `CAPTRAW_ERR_*` 命名略不对称但无歧义；`cancel.h` 的实现放在 `executor.cpp` 已在 README:64 说明；target `captraw_kernel` / 别名 `captraw::kernel` 与 README:13 一致。回滚与部分写入契约在 README、`executor.h`、`operator.h` 三处一致且明确（除 G4 的原位提示与 C2 的异常态）。`README.md:78` "当前没有 struct_size" 属准确描述。文档中"当前"一词均带 2026-12-20 候选骨架语境，未出现无版本/日期限定的模糊"当前工作区"表述。

---

## 6. 建议与修复顺序

1. **先修 C1**（别名）：把 4 个矩形/映射函数、`captraw_operator_map_input_roi`（以及顺手 `params_hash`/`cache_key_size`/`cache_key_serialize`/`buffer_alloc` 的同类模式）改为"输入读入局部变量 → 计算 → 最后一次性写出参"；或至少在头文件与 README 明写禁止别名。加 R1-T1 用例。
2. **修 C2**（free 抛异常）：先把 `*buffer` 清零保存 `data`，再调用 `free`；文档写明异常时视图已清零。
3. **补齐文档与静态断言**：S1（空 ROI 与取消的优先顺序）、S2（`INVALID_BUFFER` 返回条件）、S6（`params_hash` 规范编码 + IEEE-754 断言）、S7（map 回调异常）、S8（不校验 UTF-8/semver 的说明）、S9（要求开启异常）；S4 的 enum 宽度断言与 `-fshort-enums` 禁用说明；R4（可加 `sizeof`/`offsetof` 静态断言固化 ABI 布局）。
4. **补测试**：R1-T2（原位）、T3（填充步幅执行）、T4（取消后输出内容）、T5（异常矩阵，含 C2 修复后的 free 抛异常）、T6/T7（次要边界）、T8/T9（降低耦合、把不回滚变成显式断言）。
5. **CMake/打包小修（R2/R5）**：R2 的 multi-config `-C` 命令、C 语言头编译检查、安装/导出与版本说明；S5 若追求严格合规再把内部回调声明为 `extern "C"`。
6. **架构文档同步**：在 `README.md` 的已知限制里补 G1（manifest 缺依赖/产物哈希）、G2（无参数 schema/精度声明/取消点声明）、G3（查询入口与表布局未定）、G4（原位失败会破坏输入）四句；或在 ABI 冻结前补字段。

**建议编号**：R1 = 测试补强（4.2 节 T1–T9）；R2 = CMake/CTest 与打包（4.3 节）；R3 = README 已知限制与架构缺口补记（第 5 节 G1–G4）；R4 = 用 `static_assert`（`sizeof`、`offsetof`、enum 宽度、`is_iec559`）固化 ABI 布局假设，并在 C 与 C++ 两侧各编译一次头文件；R5 = 配置与平台验证矩阵——MSVC 共享库 `dllexport/dllimport`、`extern "C"` 回调签名（若采用）、`-fno-exceptions` 的处理或文档声明、GCC/Clang `-Wall -Wextra -Wpedantic` 与 ASan/UBSan 实跑。

---

## 7. 验证状态

- 只读静态审查；未运行任何编译器、链接器、CMake、CTest 或测试二进制；未生成构建产物。
- 评审机工具链检查：`cl`、`clang++`、`g++`、`cmake`、`ctest` 均不在 PATH（与 `lib/README.md:38-40` 的记录一致）。
- 文件格式检查（脚本）：`lib/` 22 个文件全部 LF、无 CRLF、全部带 SPDX 头；除 `README.md` 外均为纯 ASCII。
- smoke 中 `CHECK` 宏调用经 grep 计数为 219 处匹配，其中 1 处是宏定义行（`kernel_smoke.cpp:19`），约 218 次实际检查调用（含 `:892-893` 的 lambda 内 2 次）。
- 本次只新增 `docs/KERNEL-ABI-REVIEW.md`；`lib/`、`docs/ARCHITECTURE.md` 及其他既有文件未改动；未 commit/push。
- 建议在有工具链的主机执行的最小验证矩阵：Windows MSVC + Ninja（静态库与 `BUILD_SHARED_LIBS=ON`）、Linux GCC/Clang（`-Wall -Wextra -Wpedantic`，可加 ASan/UBSan）、C 头编译检查、以及本文建议的别名/原位/填充步幅用例；这些都不能由本静态评审替代。

## 8. 后续实际验证（2026-12-20，lead）

> 以下为原静态审查之后实际完成的构建/测试结果，不改变上文第 0–7 节的静态审查结论与验证边界。

- **工具链与配置**：Windows x64 上使用 MSVC 14.44 BuildTools（`vcvars64.bat`）+ CMake + Ninja 原生构建 `lib/`；`BUILD_SHARED_LIBS=OFF`（静态库）与 `BUILD_SHARED_LIBS=ON`（共享库）两种配置均构建成功。
- **CTest**：两套配置各 **2/2 通过**——`captraw_kernel_smoke`（kernel smoke）与 `captraw_module_loader_smoke`（module loader smoke，**91 checks / 0 failures**）。`module_loader_smoke` 覆盖示例 DSO 加载、manifest/ABI/身份/算子描述符校验与坏夹具；`kernel_smoke` 已纳入 C1 别名与 C2 异常清理等回归。
- **C1/C2 修复**：C1（出参与入参别名）与 C2（`captraw_buffer_free` 的 `free` 回调抛异常时视图未清零）已由后续 `kernel-abi` 修复，并在上述静态/共享构建和 CTest 中编译验证。
- **Windows 加载器修复**：在 CTest 无交互环境下，`LoadLibraryExW` 对非 DLL 文件（`tests/module_demo.cpp` 等）曾触发 Windows hard-error 对话框使 `module_loader_smoke` 挂起；`lib/src/module_loader.cpp` 的 Windows 路径已在调用前后使用 `SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, ...)` 并恢复原模式，修复后两套 CTest 均通过。
- **仍未验证**：POSIX `dlopen`/`dlsym` 与 macOS/Linux 构建、GCC/Clang 严格警告与 sanitizer、其他编译器或链接配置、C 头编译检查、独立 ABI 布局实测，以及非 Windows 原生运行；本次通过仅限 Windows x64/MSVC 14.44。详见 `lib/README.md` 的验证状态与已知限制。
