# DCP 元数据导入切片独立复审（wp6-dcp-import-review）

> 状态：2026-12-20 的只读复审与建议。仅新增本文档；未修改代码、测试、既有 docs 或固定 ART 解压树。临时编译产物、验证脚本与探针均位于系统临时目录，完成后删除。
>
> 复审对象：`lib/include/captraw/dcp_metadata.hpp`、`lib/src/dcp_metadata.cpp`、`lib/tests/dcp_metadata_smoke.cpp`、`lib/README.md:262-355`、`lib/CMakeLists.txt:53-69,169-178`、`docs/ART-IMPORTS.md` / `ART-IMPORTS.json`；对照固定 ART 根 `C:\Users\He0xD\AppData\Local\Temp\captraw-art-r5\ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b\`（只读）。
>
> 独立核对结果：上游 `src/engine/dcp.cc` SHA-256 `163a5fe6…76c7806f`、`src/engine/dcp.h` `2e7a260c…d19dd3ae33`，与清单一致且 `art-imports.mjs validate --upstream-root` 通过；在临时目录用 MSVC x64（14.44 工具集）直接编译当前 `dcp_metadata.cpp` 与 smoke，自生成用例 **1575 checks / 0 failures**，追加 ART `data/dcpprofiles` 目录扫描后 **160 passed / 0 failed、1736 checks / 0 failures**。另编译独立探针做随机结构化对照（600 个均被接受，**50 个 `will_interpolate` 差异全部集中在 0xFFFF 光源哨兵**；非哨兵差异 0）。本次没有运行 CMake/CTest、POSIX 或 sanitizer 构建。

## 结论

**总体可接受为本切片，但需修复下面 1 个已确认的 P2 语义 bug 并补回归测试后再冻结。** 未发现 P0/P1 级越界、整数溢出、所有权或错误状态泄漏问题；160 个真实随包 DCP 的通过是实际编译后二进制扫描的结果，不只是规则模拟。切片边界、Adobe 默认曲线缺失、DNG 内嵌提取缺失在公共头、`lib/README.md` 与 `docs/ART-IMPORTS.md` 中均已明确说明，不应当作“完整 DCP/ART 兼容已完成”。

## 1. 确认 bug（唯一确认的代码错误）

### P2：`CalibrationIlluminant2 = 0xFFFF` 未按 ART 的 `short(-1)` 哨兵处理，`will_interpolate` 可为假阳性

**严重度：P2（低；仅元数据启发式，但静默偏离声称镜像的 ART 构造逻辑）。**

- **位置**：`lib/src/dcp_metadata.cpp:251-254`（`has_hue_sat_2` 用 `calibration_illuminant_2.has_value()`）、`:266-278`（颜色矩阵与两套表的 `will_interpolate` 分支仅判断 `has_value()`）；相关存储位于 `:448-455`，温度在 `:609-612`，头文件承诺见 `lib/include/captraw/dcp_metadata.hpp:209-214`，文档承诺见 `lib/README.md:311,336-340`。
- **ART 语义**：上游 `src/engine/dcp.cc:955-962` 把标签 50779 读入 `short light_source_2`；`dcp.h:152-153` 声明 `short light_source_1/2`。在目标平台（MSVC x64 等二补码）上，SHORT 值 `65535` 赋给 `short` 得到 `-1`，与标签缺失的哨兵相同。于是 `dcp.cc:1078-1106` 的 `if (light_source_2 != -1)` 整块不执行：`has_color_matrix_2` 保持 `false`，`deltas_2` 不读取（即使 `50939` 标签存在）；`dcp.cc:1182-1190` 的 ColorMatrix 分支被跳过。`getIlluminants()` 同样报告 `light_source_2 = -1`、`temperature_2 = 0.0`。
- **新实现**：标签存在就令 `optional` 有值；温度和 raw uint16 字段本身没有错（`65535 → 0.0` 与 ART 一致），但 `computeWillInterpolate` 把“有标签”当成“第二光源生效”，未排除 `65535`，与注释和 README 的“按 ART 构造器逻辑”不符。
- **可复现用例 A（矩阵路径）**：自产最小 DCP 含 `ColorMatrix1`（SRATIONAL×9 单位阵）、`ColorMatrix2`（SRATIONAL×9 对角 2）、`CalibrationIlluminant2`（SHORT×1 = 65535），无 ForwardMatrix。实际编译探针输出 `status=0 ok=1 will=1 illum2=65535 t2=0`；ART 应为 `will_interpolate=false`。同一探针对 50779 = `0`、`32768`、`65534` 得 `will=1`，与 ART（对应非 -1 的 short）一致；只有 `65535` 错。
- **可复现用例 B（HueSatMap 路径）**：最小 DCP 加 `ProfileHueSatMapDims (1,2,1)`、`ProfileHueSatMapData1`/`Data2` 各 6 个 FLOAT，再加 50779=65535（无 ForwardMatrix）。探针输出 `status=0 ok=1 will=1`；ART 因 `light_source_2 == -1` 不读取 `deltas_2`，颜色分支整个跳过，应为 `false`。实测 600 个随机结构化配置中全部 50 个差异都满足 `illuminant_2 == 65535`，其余组合（含 65534、0、32768）一致。
- **修复建议（未实施）**：计算有效第二光源，例如 `const bool second_active = metadata.calibration_illuminant_2.has_value() && *metadata.calibration_illuminant_2 != 0xFFFFu;`，用它同时替换 `:251-254` 与 `:266-278` 两处 `has_value()` 判断；或者在解析层明确提供 ART 的“有效存在”标志，同时保留 raw `optional`。保持其他未知值（如 0、32768、65534）仍视作生效，以维持 ART 语义。
- **应补测试**：smoke 目前只测 `illuminantTemperature(65535)==0.0`（`dcp_metadata_smoke.cpp:894`），从未测 65535 与 ColorMatrix2 / Data2 的 `will_interpolate`。加入 65535、65534、32768 与无/有矩阵、无/有双表、无/有 ForwardMatrix 的组合，明确期望 ART 结果（65535 为 false，其余未知值按 ART 非 -1 规则）；同时覆盖 `getIlluminants` 对应字段的文档口径。

## 2. 已确认正确的字段、语义与边界

- **标签集合**：`dcp_metadata.cpp:64-82` 的 19 个标签与 ART `DCPProfile` 构造器读取集合 + 元数据标签一致：50708、50721、50722、50778、50779、50936、50937、50938、50939、50940、50941、50942、50964、50965、50981、50982、51107、51108、51109；`kTagInfos`（`99-119`）与槽位匹配完整。独立对照 160 个随包 DCP 全部可解析。
- **温度表**：`illuminantTemperature()`（`963-1028`）逐分支与上游 `calibrationIlluminantToTemperature()`（`dcp.cc:183-269`）一致：A/Tungsten=2850，ISO Studio Tungsten=3200，D50=5000，D55/Daylight/FineWeather/Flash/B=5500，D65/C/Cloudy=6500，D75/Shade=7500，DaylightFluorescent=6400，Daywhite=5050，CoolWhite/Fluorescent=4150，White=3525，WarmWhite=2925，未知/0/255→0.0。测试 `dcp_metadata_smoke.cpp:880-906` 覆盖全部枚举与若干未知值。
- **矩阵与有理数**：SRATIONAL×9、行主序 `values[row*3+col]`；分子/分母按有符号 32 位读取并经 double 相除（`readRational` 771-786、`readMatrix` 788-805），与 ART `toDouble` 的可用结果一致；零分母被拒，ART 则回退 0.0，这属于下述有意严格。负数分子/分母、`INT_MIN` 分子等不会溢出为未定义运算（转 double 后相除）。大/小端探针与 smoke 全字段测试均通过。
- **表**：HueSat dims/data1/data2/encoding 与 Look dims/data/encoding 的标签号、每个表项顺序 `{hue_shift, sat_scale, val_scale}`、dims 顺序 `{h, s, v}`、`3*h*s*v` 数据计数、`srgb_gamma = encoding 存在且值 != 0` 均与 ART `toDouble` / `getCount` / 编码布尔逻辑一致；dims 的 64 位乘积检查（`readDims` 830-850）无溢出。`data2` 的存储与 `will_interpolate` 的有效判定分开，文档已说明；除 65535 哨兵外，随机对照无差异。
- **ToneCurve / identity**：FLOAT 成对读入，保持点顺序，检查有限、`[0,1]`、x 严格递增（`readToneCurve` 894-952）；`is_identity` 与 ART 的 `curve_is_linear`（任意点 `x != y` 则 false，否则 `has_tone_curve=false`）一致，只是新结构保留数据并显式给 `is_identity`，文档已说明（README `279-282,309`）。测试覆盖恒等、两点、NaN/Inf、无序/越界/奇数/过短；恒等判定未把 `-0.0 == 0.0` 弄错。
- **ProfileEmbedPolicy**：LONG×1，0..3 映射 `AllowCopying / EmbedIfUsed / NeverEmbed / NoRestrictions`（头 `64-71`，源 `423-437`）；缺省为 `nullopt`，不把标签值当许可（头/README 明说）；`>3` 拒绝且测试覆盖 4 与 `0xFFFFFFFF`。与 ART 上游不读取本字段相比，这是新增元数据，不是渲染语义。
- **ASCII / NUL**：ASCII 类型、count≥1、尾字节必须是 NUL，输出截至首个 NUL 的字节并自行拥有 `std::string`（`readAscii` 712-741）；空字符串和嵌入 NUL 测试通过；大端小端内联/外置值读取正确。ART 只接受 ASCII（早期补丁才放宽 BYTE）；新实现拒绝无尾 NUL 属有意严格，详见下节。
- **边界与整数**：TIFF 头至少 8 字节、只接受 `II`/`MM`、magic `42`/`0x4352`；IFD0 偏移 `[8, size-2]`，条目数 1..1000，目录包含全部 12 字节条目和 4 字节 next-IFD 指针；全部偏移运算在 64 位中完成（`dcp_metadata.cpp:289-386`）；值偏移检查 `start > size || value_size > size - start`（`684-710`），32 位 `count×type_size` 用 64 位计算，`h*s*v` 与 `*3` 都有上限；每次读取都在已验证区间内。静态逐函数检查未发现越界读/写、未验证指针解引用或未定义移位；smoke 的每个前缀截断与偏移越界用例通过。
- **未知标签与重复**：未知标签只读 12 字节目录条目，type/count/value offset 完全不参与校验，重复未知标签允许；已知标签重复才返回 `DuplicateTag`（`370-385`）。这比先前 CaptRAW 严格补丁更宽松地对待未知/私有标签，符合“不因无关私有标签拒绝有效 DCP”的目标，且文档明确（README `283-285,329-332`）。
- **API、所有权、异常**：`parseDcpMetadata` 只读调用方缓冲，返回结构中的 `std::string`/`std::vector`/`optional` 全部拥有数据，不保留输入视图（头 `217-238`，源 `615-616,644-654`）；无全局可变状态，线程安全；错误时 `metadata` 默认初始化、`error` 非空，成功时 `error` 为空。除内存分配失败（`bad_alloc`，极端输入下 `vector::reserve` 的 `length_error` 见风险节）外，解析路径的显式失败都经 `fail/reject` 设置非 Ok 状态，未发现 `rejected()` 返回 `Ok` 的静默路径。`art-imports` 清单与源码头已核验通过。

## 3. 有意严格与 ART 兼容差异（不是 bug，但需知道会拒谁）

下列输入 ART 往往不会拒绝，新模块按 README `319-340` 与头 `228-238` 的“严格结构校验”拒绝。它们主要是畸形/不可依赖数据，不应混称为新实现的误拒；但迁移旧 ART 生成物时属于真实行为差异。

| 情形 | ART 行为 | 新实现 |
|---|---|---|
| 已知标签错误 TIFF 类型或固定 count 不符（含标称数量错误） | `toInt/toDouble` 多数静默返回 0，或直接按原始字节读 | `InvalidTagType`/`InvalidTagCount`（`requireType/requireCount` 656-678 及各 `read*`）；smoke 对全部 19 个标签逐个坏类型、零 count、固定 count 做测试 |
| 已知标签重复 | `tags_[id]` 后写覆盖前写 | `DuplicateTag`（`379-384`） |
| 矩阵 / 基线有理数分母为 0 | 返回 0.0，继续 | `InvalidTagValue`（`771-786`） |
| ASCII 字段末字节不是 NUL | `t.value` 额外补 `'\0'`，仍返回文本 | 拒收（`728-733`） |
| 表/曲线 NaN、Inf；dims 为 0 / s<2 / v<1 / 乘积超 10,000,000；数据长度不等于 `3·h·s·v`；只有 dims 或数据/编码缺配对 | 多按空表 / 0 值读，或越界读风险（旧严格补丁才加检查） | `InvalidTagValue` / `InvalidTagCount` / `TagValueOutOfBounds` 等（`483-572,807-952`） |
| 缺 4 字节 next-IFD 指针或目录/值区不足完整范围 | 原 ART 无目录边界检查，可继续读 | `InvalidIfd`/`TagValueOutOfBounds`（`330-358,695-706`）；符合 TIFF 目录布局，但比旧 ART / 旧 CaptRAW 严格补丁多要求这 4 字节 |
| `50722` 或 `50939` 在第二光源未生效时存在但内容坏 | 第二光源缺失时构造器不读 `50722`，`50939` 也在 `light_source_2 != -1` 内才读 | 只要标签出现就按统一类型/数量/数值规则验证（除 65535 哨兵 bug 外） |
| magic 既非 `42` 也非 `0x4352` | 原 ART 不检查 magic，只按 IFD 偏移读 | `InvalidHeader`；160 个随包样本全是 `0x4352` 且均通过 |

在现有 160 个随包样本与自产合法夹具中，未发现“合法的普通 DCP”被上述规则误拒：实际编译的 160/160 随包样本全通过；但样本外的第三方 DCP（特别是依赖 ART 脏数据兜底的旧文件）可能落入表中严格拒绝。

## 4. 有意的语义边界与下游注意点（均已明确文档化）

- **不提取 DNG 内嵌 DCP、不做文件 / 路径缓存 / 相机名匹配 / `DCPStore` 选择**：头 `228-234`、README `272-278`。直接用 DNG 字节调用时只是把其 IFD0 当 TIFF/DCP 解析，不处理 SubIFD、嵌入 ICC 优先级或 Adobe DNG 语义；不能当 DNG 嵌入 DCP 提取器使用。
- **不注入 Adobe Camera Raw 默认曲线**：头 `206`、源码 `574-576`、README `279-282`。当 `50940` 缺失且 `50942 ProfileCopyright` 含 `Adobe Systems` 时，ART 会构造内置默认曲线并令 `has_tone_curve=true`；本切片只保留实际 `50940`，此时 `tone_curve` 为 `nullopt`。这是明确记录的最小切片取舍；下游若直接按 `tone_curve` 是否存在推导 ART 行为，会对这类配置产生偏差。
- **恒等曲线**：`tone_curve` 存在且 `is_identity=true` 时，ART `getHasToneCurve()` 为 false（非 Adobe 版权情形）；下游要模拟 ART 应使用 `has_value() && !is_identity`。文档 `279-282,309` 已写明。
- **`data2` / `color_matrix_2` 是原始标签存在，不是 ART 的有效分支**：`color_matrix_2` 缺失时 ART 在 50779 生效下回退到矩阵 1；`Data2` 在无第二光源时存储但不参与 `will_interpolate`。README `301-311,336-340` 已说明；除 65535 哨兵外实测与 ART 一致。
- **原始光源号类型**：`calibration_illuminant_1/2` 为 `optional<uint16_t>`，而 ART `Illuminants::light_source_*` 为 `short`；例如 32768 在 ART 中会呈现为负数，新结构保存 32768。温度映射对两者同为 0.0，文档已标为 raw SHORT。若下游要逐位复刻 `getIlluminants()` 的旧数值，需要显式有符号转换。
- **编码值宽松**：51107/51108 任意 uint32 被保存，只有 `== 0` / `!= 0` 生成 `srgb_gamma`，与 ART 的 `find && toInt(...)` 布尔语义一致；README `336` 明说保留非 0/1。非 0/1 的规范合法性不在本模块验证范围。
- **`will_interpolate` 只是构造启发式**：不等于真实像素插值，也不是“将会发生插值”的保证（README `277-278`）；真实 `apply`/step2、HSV 表求值、基线曝光应用与像素 oracle 均未包含。此点无隐藏承诺。

## 5. 漏过的畸形与残余风险

- **未知/私有标签故意完全跳过**（`370-375`，README `283-285`）：任意坏 type/count/offset、重复未知 ID 都会被接受；这是避免非 DCP 标签误伤的设计。只有未来下游真的消费某私有标签时才需要单独校验。未知标签不参与 `validateProfile` 类检查是明确设计。
- **已知标签只做结构 / 有限性，不做全部语义合法性**：奇异、全零、极大矩阵与 ForwardMatrix，极大但有限的 BaselineExposureOffset，单调性不足或缺少 `(0,0)/(1,1)` 端点的 tone curve，非 UTF-8 字节串（只要尾部 NUL），彼此重叠但都在缓冲内的值偏移，都会被接受。这些与 README “严格规则”一致，不是越界；若下游负责显影，不能把这层结构验证当作数值安全证明。
- **资源上限**：total input 大小无上界；`readToneCurve`（`894-952`）允许最多由缓冲大小决定的点数，`points.reserve(entry.count/2)`（`913-914`）每 8 字节 FLOAT 数据保存 16 字节 `DcpCurvePoint`，约 2× 内存放大；表数据上限 10,000,000 点（`readDims` 833-849、`readHsbData` 874-889）可占用约 120 MB。README 的 “`std::bad_alloc` 是唯一可能抛出的异常”对 32 位环境下超 `vector::max_size()` 的 `reserve` 可能还有 `std::length_error` 的理论例外（目标 x64 下不构成现实问题）。若模块用于不可信 DCP，建议调用方先限制输入大小，并考虑给 tone curve 点数设硬上限；当前文档只记录了 `bad_alloc`，没有输入大小上限建议。
- **未做 sanitizer / 任意字节 fuzz**：README `548-553` 自己已披露；本次也只做了逐函数边界审阅、smoke、160 样本与 600 例结构化随机对照。未发现可复现越界或崩溃，但这不是 ASAN/UBSAN 证明。

## 6. 测试、导入清单与文档核对

- **实际执行**：临时目录 MSVC x64 `/std:c++17 /EHsc /O2 /W4 /permissive-` 编译 `lib/src/dcp_metadata.cpp` + `lib/tests/dcp_metadata_smoke.cpp` 无警告；运行 1575 checks / 0 failures；追加 `data/dcpprofiles` 实跑 160 files / 160 passed / 0 failed，总计 1736 checks / 0 failures。`node scripts/art-imports.mjs validate --upstream-root <ART root>` 通过，两上游源文件哈希与 `docs/ART-IMPORTS.json:20-31` 一致；`ART-IMPORTS.md:93-94` 登记值一致。源码版权头（RawTherapee / Oliver Duis / GPL-3.0-or-later + CaptRAW SPDX 与固定 commit 来源说明）完整。
- **测试优点**：手工自包含 TIFF/DCP builder 同时覆盖 LE/BE、内联与外置值、全部 19 标签、未知坏标签与重复未知标签、全字段组合、必需标签缺失、全前缀截断、坏类型/零 count/错误表 count、ASCII NUL、零分母、NaN/Inf、dims 边界与依赖、全部光源枚举与多组 `will_interpolate` 分支。没有发现会无条件通过的 `CHECK`；`checkOk`/`checkRejected` 同时检查 `ok()`、status 与 error 非空/空，错误路径能失败。
- **主要盲区**：① 上述 65535 哨兵无测试，是确认 bug 能逃逸的直接原因；② “无 50940 但版权含 `Adobe Systems` 不注入默认曲线”这一明确取舍没有 pin 测试（当前 `ProfileCopyright` 只测试普通字符串）；③ LookTable 编码非 0 的 `srgb_gamma=true` 未覆盖，HueSat 非 0/1 编码原样保存未覆盖；④ 真实 DCP 扫描（`dcp_metadata_smoke.cpp:1553-1680`）只断言 `result.ok() && error.empty()`，不核对名称、矩阵、灯源、表/曲线或哈希清单，且无目录参数时打印 skipped 后直接返回，CTest 默认只跑 1575 个合成检查，不证明 160 样本的元数据值；⑤ `dcp_metadata_smoke.cpp:1185-1197` 的“值末尾边界偏移”解析结果被 `(void)` 丢弃，只验证不崩溃，不断言状态，属于弱断言（注释已承认）；⑥ 大端错误用例只覆盖 magic，其余坏值/越界用例都在小端 fixture 上；⑦ 无 fuzz/sanitizer 与多平台 32 位构建。
- **文档**：README 对严格拒绝、真实样本数量/大小、未实现 DNG/默认曲线/渲染、单测数字与本次独立复核基本吻合；唯一不准确是 `lib/README.md:311,336-340` 及头 `209-214` 在 65535 哨兵上的完整镜像措辞，应随 bug 修复同步补一句“`50779=0xFFFF` 按 ART short 哨兵视作未生效”。

## 7. 建议处理顺序与边界

1. **先修 P2 哨兵**：改 `computeWillInterpolate` 的两处 `has_value()` 为“有效第二光源”并在 smoke 增补 65535/65534/32768/0 组合；同步 README/头注释。该修复只改元数据启发式，不动 160 样本结果，可保持当前解析结构与 API。
2. **补文档与测试盲区**：把 Adobe 默认曲线不注入、Look 编码非零、真实扫描的元数据断言（至少名称/灯源/矩阵/temperature/will 的冻结快照）补上；扫描若缺目录应以 CI 明确标记 skip，而不是看起来像通过。
3. **本切片验收边界**：可接受为“独立 DCP 元数据解析器”，但 DNG 内嵌提取、Adobe 默认曲线、文件/缓存/路径选择、`apply`/step2 与像素 ART oracle 仍需独立任务；不能把当前 160/160 元数据通过写成完整 DCP 兼容。导入清单/版权已合规，不需要为本切片再改许可结构。
