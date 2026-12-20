# RPC JSON Codec 独立复审（`wp2-rpc-json-review`，tree-052443e3cb82dfae）

- 日期：2026-12-20；只读复审，未改源码/测试/CMake/README，未 commit/push。
- 范围：`core/rpc/{include,src,tests}`、`core/rpc/README.md`、`docs/PROTOCOL-V2.md`、`packages/contracts/render-v2.ts` 与 `tests/unit/render-v2.test.mjs` 相关段、vendored nlohmann 3.12.0。
- 方法：逐行比对 TS/文档；在 `%TEMP%` 独立目录用 MSVC 14.44 `/std:c++17 /W4 /permissive- /utf-8` 直接编译运行 `json_codec_test.cpp`（0 warnings，`3603 checks, 0 failures`）及一个临时探针（已删除）。未重跑 `core/` 根 CTest 5/5，也未做 fuzz/ASan。
- 结论：**字段语义基本与 TS 一致，但边界/错误路径发现 2 个确认缺陷 + 1 个宽松差异，接线前必须修 F1、应修 F2**；3603 checks 全过并未覆盖这些路径。

## 确认问题

### F1（P1 / 高）恶意非法 UTF-8 或非 ASCII 尾随垃圾会让 `encodeError(error)` 抛异常，错误信封无法生成

- 位置：`core/rpc/src/json_codec.cpp:33-36`（`parseFailure`）、`:641-650`（`decodeRequestLine` 直接拼接 `error.what()`）、`:719-733`（`encodeError` 把 `message` 放入 JSON 后 `dump()`）。
- 根因：nlohmann `parse_error::what()` 的 `last read: '...'` 会原样嵌入输入字节，且对多字节字符常只截到首字节（如尾随 NBSP `C2 A0` 只剩 `C2`）。该字符串进入 `CodecError.message` 后不是合法 UTF-8，`encodeError(error)` 的 `dump()` 抛 `nlohmann::json::type_error`（316 invalid UTF-8 byte）。
- 最小复现（实测）：
  - `decodeRequestLine(std::string(1, '\xFF'))` → `parse_error`，`message` 含裸 `0xFF`；`encodeError(error)` 抛 `[json.exception.type_error.316] invalid UTF-8 byte ... 0xFF`。
  - 合法 `frame.ack` 行后追加尾随 NBSP（`\xC2\xA0`）、U+3000、BOM、U+2028、中文或任意非法字节：`decodeRequestLine` 返回 `parse_error`，`message` 末尾 `last read: '1}}\xC2'` 等；`encodeError(error)` 同样抛 `type_error.316`。非法字节出现在 `id`/`adjustments`/字符串内亦如此。ASCII 语法错误（尾逗号、`x`、`overflow 1e309`、raw LF）可正常编码，说明触发条件是诊断文本含非法/截断 UTF-8。
- 影响：README `:296-300` 规定传输层失败时把 `CodecError` 交给 `encodeError(error)` 写回；头文件 `:226-231` 与 README `:107-109` 声称编码器只对非法编程输入抛 `std::invalid_argument`。现在攻击者一行输入即可在正常错误路径触发异常；若传输循环未捕获 `nlohmann::json::exception`（非 `std::invalid_argument`），进程/连接中断，且客户端收不到 `parse_error` 信封。
- 期望/建议：`CodecError.message` 生成时即保证合法 UTF-8（如把 `what()` 中非可打印 ASCII/非法字节转义为 `\xNN` 或 `<U+00XX>`，或只用异常 id/行列号构造稳定诊断，不回显原始 token 字节）；`encodeError` 对任意已返回的 `CodecError` 必须返回单行合法 JSON。补测：非法字节、截断多字节、尾随 NBSP/U+3000/BOM、`encodeError(decodeRequestLine(bad))` 往返。

### F2（P2 / 中）尾随 NUL 被接受，且 NUL 之后的垃圾/第二个 JSON 被静默忽略

- 位置：`core/rpc/src/json_codec.cpp:647` 依赖 `nlohmann::json::parse`；vendored `json.hpp:8615-8619` 把 `'\0'` 与 EOF 一样当作 `end_of_input`。
- 复现（实测）：`goodAckLine + std::string(1, '\0')` → 成功，`id="a"`；`goodAckLine + '\0' + "garbage"`、`goodAckLine + '\0' + goodAckLine`（第二个 JSON 值）、`goodAckLine + '\0' + " \t{}"` 全部返回成功。前导 NUL、token 之间 NUL、字符串内裸 NUL 仍为 `parse_error`（部分靠副作用拒绝）。
- 期望：任何裸 NUL 都应是 `parse_error`、`id:null`（合法 JSON 文本不可能含裸 NUL；`\u0000` 转义才合法）。当前行为违反 `json_codec.hpp:217-223` 与 README `:170`“恰好一个完整 JSON 值，尾随垃圾/第二值拒绝”，也与 `JSON.parse` 不一致；若上层按 NUL 分帧/记录日志即形成解析差异。
- 建议：解析前扫描原始行，发现 `'\0'` 直接 `parse_error`（最简且覆盖所有位置）；或在解析后严格校验剩余字节全为 JSON 空白。补测：尾随 NUL、NUL+垃圾、NUL+第二值、NUL 分隔 token。

### F3（P3 / 低）行首 UTF-8 BOM 被接受，TS `JSON.parse` 会拒绝

- 位置：`json_codec.cpp:647`；vendored `json.hpp:8517-8528`、`:8543` 在位置 0 自动跳过 `EF BB BF`。
- 复现（实测）：`"\xEF\xBB\xBF" + goodAckLine` 与 BOM+空格+行均成功；`" \xEF\xBB\xBF" + line`、尾随 BOM 均 `parse_error`。
- 说明：BOM 不是 JSON 空白，TS/JS `JSON.parse("\uFEFF{...}")` 抛 SyntaxError；README `:170/:287` 声称仅首尾 JSON 空白可接受，未记录此扩展。属 C++ 更宽松的输入差异，不直接导致安全缺陷。
- 建议：若要求严格一致，行首为 BOM 时拒绝；若要保留 nlohmann 便利，在 README 明确并为行首 BOM 补测试。

### R1（P2 风险 / 测试缺口）深层嵌套触发栈溢出，进程级崩溃而非 `CodecError`

- 实测（探针，默认主线程栈）：`render.intent` 的 `adjustments.a` 嵌套数组深度 8000 → 成功；8500、10000 → 进程退出码 `-1073741571`（`0xC00000FD` STATUS_STACK_OVERFLOW），无任何输出（崩溃发生在 `decodeRequestLine` 返回前，未细分 DOM 构建/拷贝/析构层）。阈值依栈大小而变。
- README `:356-362` 已诚实声明未做深嵌套/大输入压力测试且不限制行长；但接入真实传输前应在边界加单行字节上限/嵌套深度限制，并补压力与崩溃回归测试（至少不要只依赖 nlohmann 解析栈）。

## 已核对一致 / 非缺陷

- 必填/可选/未知键/显式 `null` 拒绝、字段顺序与路径前缀：intent、view、layers、ack、结果均与 TS 一致；fit 仅 `kind`，detail 五键且 `x/y` 非负、`width/height` 正。
- 安全整数：`7.0`/`1e0`/`1e3`/`9007199254740991.0` 接受；`1.5`、`2^53`、`2^53+1`、`1e16`、`1e308`、`-0`（generation）、`0.0` width 拒绝；`x:-0`/`x:0.0`/`x:1e-400`/`x:-1e-400` 接受，`width:-0.0/1e-400` 拒绝，符合 JS `Number.isSafeInteger`。
- `adjustments`：仅要求对象，`null`/数组/原始值拒绝；嵌套数组/对象、未知键、`hdrEnabled`、空键、点号键、转义、UTF-8、负数、uint64/int64 边界与指数形式全部保留（超出 double 的 `1e309` 除外，见下）；key 按 nlohmann 排序但不丢键。
- `layers` 保留省略/`false`/`true` 三态，缺省与 `false` 同为“不请求”；未知键/`null`/非布尔拒绝；`outputPreview`/`displayColorSpace`/`priority` 枚举严格（大小写/空白不归一）；`effectivePriority` fit→interactive、detail→detail，显式值覆盖。
- JS `trim()` 空白集合 20 个码点逐一探针全部 MATCH：`0009-000D/0020/00A0/1680/2000-200A/2028/2029/202F/205F/3000/FEFF` 仅空白拒绝；`0085/180E/200B/2060` 视为内容接受；带前后空白但含内容的值原样保留（含 `U+3000`+NBSP 包裹）。
- `decodeRenderIntentResultV2`：`artProfile` 为任意字符串（空串、纯空白、NBSP、U+200B、NUL、前后空白均接受且保留），`null`/数字/缺失拒绝；`lensStatus`/`geometry` 仅对象，嵌套未知键保留，`null`/数组/字符串拒绝；顶层额外键拒绝。`FrameAckResultV2` 恰好 `leaseId` 非空 + `acknowledged` 布尔。
- 重复键：与 `JSON.parse` 一致后者生效（含 `id`/`method`/`sessionId`/`generation`/`adjustments`）；重复未知键仍拒绝。
- 行封装：尾随垃圾/第二值/注释/单引号/尾逗号/非法转义/裸控制字符/截断均 `parse_error`、`id:null`；合法 id 在信封/params 错误时回显，缺失/非法 id 与解析失败为 `null`；未知方法字符串→`unknown_method` 并回显合法 id；`method` 含换行/引号时 `encodeError(error)` 正确转义为单行；错误/应答编码注入不产生额外字段或换行。

## 文档措辞与低优先级差异（P3，非安全缺陷）

- 数值型 id 非逐字节回显：`id: 1e3`/`1.0` 解码为 nlohmann float，编码输出 `"id":1000.0`/`1.0`（数值相等、合法 JSON；JS `JSON.stringify` 为 `1000`/`1`）。`json_codec.hpp:83,188`“echoed verbatim”与 README `:172,257` 应为“值保留/语义等价”。
- README `:281` 称 `1e309` 两边都拒绝仅错误码不同：对 `generation/id/view` 成立；但若 `1e309` 在**不透明 `adjustments`/`lensStatus`/`geometry`** 内，TS `JSON.parse` 得 `Infinity` 且 `parse*` 只查外层对象，会**接受**，C++ 则整行 `parse_error`（更严格，fail-closed）。README `:293,363-364` 对孤立代理项/非法 UTF-8 在透明字段同理：TS 可能接受并保留，C++ 拒绝。建议限定“在会被校验的数值/文本字段中”并说明不透明区行为差异。
- 手工构造 nlohmann 值传给编码器时：非法 UTF-8 抛 `nlohmann::json::type_error`（非 `std::invalid_argument`）；NaN 被 nlohmann 默认序列化为 `null`（探针实测）而非抛错。正常 JSON 解析路径不会产生此类值，仅影响 README `:228-231,107-109` 的编码器异常承诺，建议注明。

## 测试质量评价

- 优点：断言以字面期望/独立 JSON 解析结果为准，未把实现输出当 oracle；覆盖文档示例、字段顺序/路径前缀、整数边界、trim 集合、layers 三态、注入转义、截断前缀不抛异常（`json_codec_test.cpp:1789-1817`），总 3603 checks 已复现。
- 缺口（导致 F1/F2/F3 漏检）：语法/尾随垃圾用例（`:1333-1365`）没有裸 NUL、行首 BOM、非 ASCII 尾随垃圾或非法/截断 UTF-8；`encodeError(error)` 从未针对“解析失败产生的 `CodecError`”做端到端编码断言；未测深嵌套/大行。建议把 `encodeError` 对每个恶意/畸形输入均产出可解析单行信封列为统一回归断言。

## README / 计数 / 依赖核对

- `captraw_rpc_json_codec: 3603 checks, 0 failures` 本地复现；7152=2308+150+393+698+3603、4844=3603+150+393+698 与 `core/CMakeLists.txt` 5 项注册均算术一致。本轮未重跑 `core/` 根 5/5 与其它 3 个套件的实际计数（沿用 lead 已确认结果）；独立 `core/rpc` CMake/summary 未重跑，采用同源同 flags 的 `cl` 直接构建。
- vendor 核对一致：`json.hpp` 953436 字节，SHA-256 `AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63`；`LICENSE.MIT` SHA-256 `46A65CFFD1EA955132D95A8DD921640714A8D6B537D2E4E482D31145AE95B603`（与 VERSION.md 记录一致）；头文件 `version 3.12.0`、`Copyright 2013-2025 Niels Lohmann`、SPDX MIT；远程 URL 溯源未联网复验。
- 未验证项声明总体诚实（仅 MSVC、无 sanitizer/fuzz/压力、无真实传输/协调器/Electron、无限长）；需修正的过度声明为 F1/F2/F3 涉及的“整行规则/错误路径/原样回显”措辞。

## 结论与修复优先级

1. **接线前必须修**：F1（错误诊断 UTF-8 清理 + `encodeError(decode error)` 回归测试）。
2. **应修**：F2（裸 NUL 一律 `parse_error`，覆盖行内任意位置）；R1 在传输层加行长/嵌套上限并压测。
3. **建议**：F3 按严格一致拒绝行首 BOM 或文档化；修正 README 关于 `1e309`/代理项在不透明区及“原样回显”的措辞；补相应测试。
4. 通过项：除上述外，RPC 请求/结果字段校验、JS trim、安全整数、优先级推导与应答编码语义可接受，无需改实现。


## Lead 后续处理（P1/P2/P3 修复，2026-12-20）

F1 已修：`decodeRequestLine` 不再把 nlohmann `what()` 拼入 CodecError.message（parse_error 固定 `request: invalid JSON`），并在进入 nlohmann 前校验整行 UTF-8，畸形字节返回可编码的 parse_error 信封 id:null。F2 已修：裸 NUL（含 NUL+garbage/NUL+第二值）在解析前拒绝为 parse_error，不再被当成输入结束。F3 已修：行首 UTF-8 BOM（含仅 BOM）拒绝为 parse_error；合法无 BOM 输入不受影响。R1 风险：`exceedsJsonNesting` 在 nlohmann 递归前按字符串外括号计数，嵌套深度上限 256，超过即 parse_error；400/10000 深数组回归无崩溃。P3 说明性条目（数值 id 1e3 输出为等值 1000.0、opaque 字段中超出 double/孤立代理项整行 parse_error 更严格、手构 nlohmann 非法值）本次未改代码，README 已注明 nlohmann 差异与深嵌套上限。新增 `tests/json_codec_hardening_test.cpp` 34 checks；root MSVC core **7/7**（codec3603、dispatcher73、hardening34、memory2308、watermarks150、lease393、intent698，合计 **7259 checks**）0 failures。未重跑 ASan/Clang/fuzz。


## Round 17 后续（2026-12-20）

hardening 后又补 2 个 4 字节 overlong/越界 UTF-8 用例（34→40 checks）；root 与并行 terminal-codec 工作后最终 core **8/8 CTest**：memory2308、watermarks150、lease393、intent698、json_codec3603、dispatcher97、hardening40、terminal_codec4712，合计 **12001 checks/0**。dispatcher-review 复核确认 F1/F2/F3/R1 已解除；其 P2-1（AcceptedIntentResponse 校验在 submitIntent 之后）已修并由 root 加非法对象/NaN/UTF-8 context 回归，详见 CORE-RPC-DISPATCHER-REVIEW.md。
