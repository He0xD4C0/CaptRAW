# `render.error` / `render.superseded` 与聚合 `RenderEventV2` Codec 复审（`wp2-rpc-render-event-review`，tree-052443e3cb82dfae）

- 日期：2026-12-20；只读复审，仅新增本报告，未改源码/测试/CMake/README/CI，未 commit/push。
- 范围：`core/rpc/include/captraw/rpc/terminal_codec.hpp` 与 `src/terminal_codec.cpp` 的 `RenderErrorV2` / `RenderSupersededV2` / `RenderEventV2` 类型、`decodeRenderErrorV2` / `decodeRenderSupersededV2` / `decodeRenderEventV2` / `encodeRenderErrorV2` / `encodeRenderSupersededV2` 及相关 helper（`hasNonTrimmedContent`、`readSafeInteger`、`checkOnlyKeys`、`readIntegerField`、`parseStreamKind`、`kindWire`、`isNonBlankString`）；`core/rpc/tests/render_event_test.cpp`；`core/rpc/README.md` 的 `render.error`/`render.superseded` 与边界章节；`docs/PROTOCOL-V2.md` 终态/顺序段；`packages/contracts/render-v2.ts` 的 `RenderErrorEventV2`/`RenderSupersededEventV2` 与 `parseRenderEventV2` 对应分支；`tests/unit/render-v2.test.mjs` 相关用例。**未重审 `render.terminal` 分支**（见 [TERMINAL-CODEC-REVIEW](TERMINAL-CODEC-REVIEW.md)），只核对了新增代码未改动其公共 helper 语义。未审 `.github/workflows/*`。
- 快照（写入本报告前）：`terminal_codec.hpp` SHA-256 前缀 `1862AAA4440EB65F`（12191 B，14:47:46，219 行）、`terminal_codec.cpp` `2C0E333B9D952113`（40910 B，14:48:03，1018 行）、`render_event_test.cpp` `A2F1152AD15B4432`（23977 B，14:48:55，574 行）、`core/rpc/README.md` `B43C2416F8FB6F06`（73848 B，14:56:33，766 行）、`render-v2.ts` `900262D1CDAAC458`（640 行）、`render-v2.test.mjs` `38A3100C98E49863`（841 行）、`docs/PROTOCOL-V2.md` `3D6AB79ACA4F5F45`（363 行）。复审期间 root 在并行修订 README/协议文档；本报告的 README 行号对应上述 14:56:33 的 766 行快照，若后续行号漂移以引文为准。
- 方法：逐行静态比对 TS/PROTOCOL-V2/C++；在 `%TEMP%\captraw-render-event-review` 独立目录用 MSVC 14.44（`vcvars64.bat`、Debug `/MDd`、`/std:c++17 /EHsc /utf-8`）+ CMake + Ninja 构建 `core/rpc` 的 `captraw_rpc` 与 `captraw_rpc_render_event_test` 并实跑；临时 C++ 探针 + Node 26.13.1 驱动 TS `parseRenderEventV2` 做差分（228 条 JSON 文本用例：接受性、变体类型、错误路径、编码往返；另 214 条 25 个 JS trim 码点用例）；手构 `nlohmann::json` 探针（NaN/±Inf/int64 极值/uint64 最大值/`2^53` double/`-0.0`/非法 UTF-8/NUL）；`nlohmann::json::parse` 对重复键/尾随垃圾/second value/尾随逗号/`NaN` 字面量/`1e309` 的 token 边界探针。构建与探针目录已在本报告完成后清理；未跑 Clang/ASan/UBSan/fuzz。
- 结论：**协议合法输入上的接受/拒绝、错误路径（除多项未知键时选哪个键名外）、`std::variant` 分派、编码往返与 TS/PROTOCOL-V2 一致；未发现功能性 bug、溢出/UB、类型转换错误、`raw` 注入或编码字段/换行注入，可接受为 v2 终态纯值编解码扩展。** 发现 4 项 P3 文档/测试缺口（不阻塞）：README 导言仍称不含 error/superseded 编解码；README 声称测试覆盖 NaN/Inf 但测试未包含；测试盲区（多项未知键选键、完整 trim 集合、error 最大合法 generation、无 TS 差分）；头文件/章节对“非法编程输入一律 `std::invalid_argument`”的表述未排除手构非法 UTF-8（实际由 `dump()` 抛 nlohmann `type_error`，README 总边界已披露）。

## P3 文档 / 测试缺口

### P3-1（低 / 文档自相矛盾）README 导言“不包含”仍写 `render.error` / `render.superseded` 与非 terminal 事件形态的编解码

- 位置：`core/rpc/README.md:51-58`（尤其 `:53-55`：“…`render.error` / `render.superseded` 事件与 非 terminal 事件形态的编解码、`render.terminal` 的事件投递/超时…”）对比 `:7-8`、`:67`、`:707-717`（称“现同时提供三种 v2 Core→Shell 终态事件的严格编解码”）。
- 影响：仅文档。实际 `terminal_codec.hpp/.cpp` 已实现并导出 error/superseded 编解码，独立测试 650 checks 通过；“不包含”应只保留**事件发射/投递/自动分发**，不再说编解码。
- 期望：把 `:53-55` 改为“`render.error` / `render.superseded` 的自动发射/投递/重试策略（编解码已提供，见后文）…”；或删去该列表项中的“编解码”。同时确认同段 `:57-58` 的“编解码不接入 dispatcher”仍准确（是，dispatcher 无 error/superseded 自动发射）。

### P3-2（低 / 文档声称与测试不符）README 称 650 checks 覆盖 NaN/Inf 路径，`render_event_test.cpp` 实际无 NaN/Inf 用例

- 位置：`core/rpc/README.md:717`（“全部缺字段/null/错类型/空白 ID/未知键…/越界/`supersededBy<=generation`/枚举大小写/NaN/Inf 路径”）与 `:713`（“拒绝 0/负/小数/NaN/Inf/`2^53`/字符串”）；`core/rpc/tests/render_event_test.cpp` 全文无 `quiet_NaN`/`infinity`/`numeric_limits` 使用，仅 `:11` `#include <limits>`（未使用），非法值列表为 `nullptr/0/-1/1.5/9007199254740992LL/"..."` 等。
- 实测（临时探针，手构 `nlohmann::json`）：`generation = quiet_NaN()/±infinity()`、`retryable = NaN` 均被拒，路径 `render.error.generation` / `render.error.retryable`；`generation = uint64_max / int64_min / int64_max / 9007199254740992.0` 被拒；`9007199254740991.0` 接受；`supersededBy = int64_max` 报 `render.superseded.supersededBy`。即**实现正确，只有测试与 README 描述不符**。
- 期望：在 `render_event_test.cpp` 增加手构 NaN/±Inf（至少 error `generation`/`retryable` 与 superseded `supersededBy`）回归，或把 `:713/:717` 的 NaN/Inf 描述移到其它测试的覆盖说明并注明“仅内存构造可产生、未单测”。

### P3-3（低 / 测试盲区 + 未在新增章节说明的选键差异）多项未知键诊断选键、完整 JS trim 集合、error 最大合法 generation、缺少独立 oracle

- 位置：`core/rpc/tests/render_event_test.cpp:190-196,345-352,450-458`（每次只注入一个未知键；`value = errorEvent(); value[key] = true;`）；`:198-203,235-240,354-359`（空白 ID 只覆盖 `""`、ASCII 空白、`\xE3\x80\x80` U+3000）；`:208-213,262-271`（error `generation` 只测 `8.0`/`1e2`，最大合法值 `2^53-1` 只在 superseded `supersededBy` 上覆盖）；测试期望全部是手写 C++ 字面量，未调用 TS/Node，无独立差分 oracle。
- 实测差分（228 条，C++ `decodeRenderEventV2` vs Node `parseRenderEventV2`，比较接受性/类型/错误路径）：仅 2 条“不一致”，均为**多项未知键同时存在时报出的键名不同**，两边都拒绝且错误码均为 `invalid_request/id:null`：
  - `{"event":"render.superseded","sessionId":"s","generation":41,"jobId":"j","kind":"fit","supersededBy":42,"retryable":false,"code":"c","message":"m"}`：TS 报 `render.superseded.retryable`（自有键插入序第一个），C++ 报 `render.superseded.code`（nlohmann `std::map` 字典序第一个）。
  - `{...error 合法字段...,"zz":1,"aa":2}`：TS 报 `render.error.zz`，C++ 报 `render.error.aa`。
  - 这是既有通用差异，`core/rpc/README.md:479` 已在 terminal 对照表记录（“均拒绝，仅报出的键名可能不同”），但新增章节 `:713`/`:715`（“校验顺序…与 TS 一致/根/事件路径一致”）未重申；README `:717` 的“未知键”覆盖描述未注明单位置选键。
- trim：探针对全部 25 个 JS 空白码点（U+0009–000D、0020、00A0、1680、2000–200A、2028、2029、202F、205F、3000、FEFF）逐个作为 error 的 `sessionId`/`jobId`/`code`/`message` 与 superseded 的 `sessionId`/`jobId` 的唯一内容，以及组合、首尾包裹内容，214 条用例 0 不一致；U+200B/U+180E/U+0085/U+202A/U+2060/U+00AD/NUL 视为内容接受。实现正确，仅测试覆盖窄（`:199,:236,:355,:375` 只测 U+3000 一个非 ASCII 空白）。
- 期望：新增说明或测试：(a) 同时含多个未知键的预期诊断键（明确 nlohmann 字典序，或改为与 TS 插入序一致——仅诊断变化，非必须）；(b) 25 个 trim 码点与组合的逐项断言；(c) error `generation = 9007199254740991` 接受；(d) 可选地把本轮 228+214 条差分脚本的要点固化为跨语言回归（仅靠 C++ 手写字面量无法发现未来与 TS 的语义漂移）。

### P3-4（低 / 仅手构非法 UTF-8 的注释与章节表述）编码器“任何协议非法编程输入抛 `std::invalid_argument`”未排除 `dump()` 的 nlohmann 异常

- 位置：`core/rpc/include/captraw/rpc/terminal_codec.hpp:193-197`（“any protocol-invalid programmer input throws std::invalid_argument”）、`:209-214`（error/superseded 编码器注释）；`core/rpc/README.md:716`（新增章节只写“非法编程输入抛 `std::invalid_argument`…分配失败按 `bad_alloc` 传播”，未提 UTF-8），以及更早的通用 API 表述 `README.md:161-163`（“只有编码器对非法编程输入抛 `std::invalid_argument`”）；已披露处：`README.md:751-752`（不校验手构字符串 UTF-8，由 nlohmann `dump()` 拒绝）、`:756-758`；原有 terminal 编码器同样行为（`:469-470`、[TERMINAL-CODEC-REVIEW](TERMINAL-CODEC-REVIEW.md) P3-2 段）。
- 最小复现（实测）：`RenderErrorV2 e; e.sessionId="s"; e.generation=1; e.jobId="j"; e.code=std::string("\xFF",1); e.message="m";`
  - `decodeRenderErrorV2(Json{{"event","render.error"},{"sessionId","s"},{"generation",1},{"jobId","j"},{"code",std::string("\xFF",1)},{"message","m"}})` → **接受**（返回 `RenderErrorV2`，`raw` 保存原值）。superseded 的 `jobId="\x80"` 同理。
  - `encodeRenderErrorV2(e)` → 抛 `nlohmann::json::type_error.316`（“invalid UTF-8 byte at index 0: 0xFF”），**不是** `std::invalid_argument`，也不是 `bad_alloc`；`encodeRenderSupersededV2` 同理。
- 影响：仅调用方手构含非法 UTF-8 字节的 `nlohmann::json`/结构体可触发；合法 JSON 文本/合法 UTF-8 输入不受影响，`raw` 被忽略时也不触发。这仍是“解码接受的入参在编码时以意外异常类型失败”的唯一路径（除 OOM）。
- 期望：最低成本是把头文件 `:193-197`、`:209-214` 与 README `:161-163`、`:716` 改为“解码器可表达的协议非法值抛 `std::invalid_argument` 前缀路径；手构非法 UTF-8 字符串由 nlohmann `dump()` 抛 `nlohmann::json::type_error`（非协议合法输入）”；若要强保证异常类型，可在 `dump()` 处捕获 `nlohmann::json::type_error` 转成带 `encode*: ` 前缀的 `std::invalid_argument`（或先做 UTF-8 校验）。不改也可接受，但注释需与实现一致。

## 宽松差异 / 非缺陷说明（已实测）

- 重复键：`nlohmann::json::parse` 与 JS `JSON.parse` 同为后者生效（`{"generation":0,"generation":8}` → 8；`{"event":"render.bogus","event":"render.error"}` → error）；重复键最后值非法时两者都以最终值校验。
- 尾随垃圾、第二 JSON 值、尾随逗号、`NaN`/`Infinity` 字面量：两边解析层均拒绝（诊断文本不同，不影响 C++ codec；`render_event_test.cpp` 不测解析层，属既有 `json_codec` 测试范围）。
- `1e309`：JS `JSON.parse` 得 `Infinity`，随后 `parseRenderEventV2` 以 `invalid_request` 拒绝字段；C++ nlohmann 在解析阶段抛 `out_of_range.406`，本层映射 `parse_error`。两者最终都拒绝，`README.md:756-758` 已记录。
- 列出的未知键（error 的 `lease`/`leases`/`pixels`/`fullWidth`/`trace`/`raw`/`elapsedMs` 等；superseded 的 `retryable`/`code`/`message`/`fullWidth`/`trace`/`raw` 等）全部在未知键阶段被拒，路径 `render.<event>.<key>`；`event` 检查先于未知键（与 TS 分派先于 `onlyKeys` 一致）。

## 已核实通过项

- **error 校验顺序与 TS 一致**：`decodeRenderErrorV2` (`terminal_codec.cpp:813-881`)：非对象根 → `render.error`；`event` 必须严格等于字符串 `"render.error"`（缺失/null/数字/其它事件 → `render.error.event`）→ `checkOnlyKeys`（允许 `event,sessionId,generation,jobId,kind,code,message,retryable`，未知键先于必填，路径 `render.error.<key>`）→ `sessionId`（非空字符串）→ `generation`（正安全整数）→ `jobId`（非空）→ 可选 `kind`（出现必须是字符串 `fit`/`detail`，显式 `null` 拒）→ `code` → `message` → 可选 `retryable`（必须 `is_boolean()`，显式 `null` 拒）。与 `render-v2.ts:526-541` 的 `onlyKeys → nonEmptyString(sessionId) → positiveGeneration → nonEmptyString(jobId) → kind? → code → message → retryable?` 逐项一致；对照 TS 类型 `:442-451`。
- **superseded 校验顺序与 TS 一致**：`decodeRenderSupersededV2` (`:883-941`)：根/`event` → `checkOnlyKeys`（`event,sessionId,generation,jobId,kind,supersededBy`）→ `sessionId` → `generation` → `jobId` → 必填 `kind` → `supersededBy`（`readIntegerField` 最低 1）→ `supersededBy <= generation` 拒（`render.superseded.supersededBy`）。与 `render-v2.ts:542-552` 逐项一致；对照类型 `:453-460`。
- **根/事件路径与聚合分派**：专用 error/superseded 解码器非对象根分别报 `render.error` / `render.superseded`，缺失/错 `event` 报 `<root>.event`——这是与通用 TS `parseRenderEventV2`（非对象/未知事件报 `render.event`、`render.event.event`）的**有意且已记录**的差异，与既有专用 terminal 解码器一致（`README.md:478,714`；`terminal_codec.cpp:634-646` 注释与实现）。通用 `decodeRenderEventV2` (`:943-976`)：非对象根 → `render.event`；缺失/非字符串/未知字符串 `event` → `render.event.event`（含 `""`、大小写/空白变体）；三种已知事件调专用解码器并原样保留子路径（`render.terminal...`/`render.error...`/`render.superseded...`）；探针与 TS 在全部根/事件/字段路径上一致。错误恒为 `CodecError{CodecErrorCode::InvalidRequest, id:null, "<path>: <reason>"}`（探针 `code:"invalid_request",id_null:true`；测试 `expect*ErrorPath` 断言）。
- **JS trim / 字符串保留**：`hasNonTrimmedContent` (`:80-116`) 的空白集合枚举、`parseStreamKind`/`kindWire`（严格小写 `fit`/`detail`，未知串无匹配）与 TS `nonEmptyString`/`trim()` 一致；214 条探针 0 差异（见 P3-3）。`code`/`message`/`sessionId`/`jobId` 不裁剪，含首尾/内部空格、制表符、换行、中文、引号、反斜线、U+2028/U+2029、emoji、NUL（编码为 `\u0000`）均接受并原样保存/往返（测试 `:139-161,301-318`；探针）。
- **安全整数/整值浮点/边界**：`readSafeInteger` (`:126-166`) 对 unsigned/signed/float 三分支：`2^53`及以上、负数、0（generation/supersededBy 最低 1）、小数、NaN/±Inf、int64/uint64 极值均拒，`[1,2^53-1]` 内整值浮点（`8.0`,`1e2`,`9007199254740991.0`）接受；转 `int64_t` 前已完成范围检查。`-0.0` 作为 generation 被拒（`< 1`）。TS `Number.isSafeInteger` 语义一致（探针见 P3-2 列表；测试 `:208-213,262-271,320-328,364-369`）。
- **`supersededBy > generation`**：两者都先由同一 `readIntegerField` 校验成 `int64_t ∈ [1,2^53-1]` 后再比较 (`:930-937`)，无窄化/溢出/隐式转换；等值/更小/1 vs 41 被拒，边界 `generation=2^53-2,supersededBy=2^53-1` 接受（测试 `:301-318,403-409`），`supersededBy=2^53`/`generation=2^53` 先在范围检查拒绝；与 TS 比较顺序一致。
- **类型/显式 null/可选**：error `kind`/`retryable` 省略为 `nullopt`、显式 `null` 拒绝；`retryable` 只接受 JSON bool（`0/1/"true"/null/数组/对象` 拒）；`kind` 拒 `null/FIT/Detail/region/""/数字/布尔/数组/对象`。superseded `kind` 必填且同样严格。缺失必填字段路径均正确（测试 `:176-272,331-410`）。
- **编码器**：`errorToJson` (`:579-594`) 与 `supersededToJson` (`:596-605`) 从类型字段重建：error 输出 `event`(常量)、`sessionId`、`generation`、`jobId`、可选 `kind`（`kindWire`）、`code`、`message`、可选 `retryable`；superseded 输出 `event`(常量)、`sessionId`、`generation`、`jobId`、`kind`、`supersededBy`。`raw` 完全忽略（测试 `:168-172,310-317` 把 `raw` 改为含 `bogus/extra/retryable:true` 的对象，输出不含额外键且等于期望 JSON）。`std::optional<bool>` 的 `if (event.retryable)` 按 engaged 判定，`retryable=false` 保留并输出 `"retryable":false`（探针输出实测）；`kind/retryable` 未设置时省略。`dump()` 输出 nlohmann 字典序紧凑单行、无尾换行、字符串转义防字段/换行注入（测试 `:125-137,151-160,289-299,307-318`；探针）。编码前用同一专用解码器复验 (`:1000-1016`)：非法枚举强转（`static_cast<StreamKind>(99)` → `kindWire` 空串 → 拒）、空/纯空白 ID、负/0/越界 generation、`supersededBy<=generation` 等均抛 `std::invalid_argument`，消息以 `encodeRenderErrorV2: render.error.<path>: ` / `encodeRenderSupersededV2: render.superseded.<path>: ` 开头（测试 `:493-562` 断言前缀；探针实测错误枚举消息）。无 catch，`bad_alloc` 按值传播（代码检查）。合法输入不会进入失败分支；唯一例外为 P3-4 的手构非法 UTF-8。
- **`std::variant` 层级**：`CodecResult<T> = std::variant<T, CodecError>`（`json_codec.hpp:102`）；`decodeRenderEventV2` 返回 `CodecResult<RenderEventV2>`，成功时 `std::get<RenderErrorV2/SupersededV2/TerminalV2>(decoded)` 构造 `RenderEventV2{...}` 并置于外层 variant 的第一分支；测试 `:425-448` 用 `std::holds_alternative<RenderEventV2>` 与 `std::get_if<RenderEventV2>` 再判内部三选一，`get_if<RenderErrorV2>(event)` 取到正确子分支与字段；错误时返回 `CodecError` 分支。无层级/替代项错误；`get<T>` 仅在 `get_if<CodecError> == nullptr` 后调用，安全。
- **测试计数与实跑**：独立临时构建（仅 `captraw_rpc` + `captraw_rpc_render_event_test`）实跑 `captraw_rpc_render_event: 650 checks, 0 failures`；`node --test tests/unit/render-v2.test.mjs` 27 tests / 27 pass / 0 fail。`README.md:19,21,86,128,148,707` 的 **650 checks** 与实跑一致。测试结构：error 合法/编码往返/可选/raw（`:108-174`）、error 非法（`:176-272`）、superseded 合法/编码/边界/整值浮点（`:274-329`）、superseded 非法（`:331-410`）、聚合分派/跨编码器往返（`:412-491`）、编码器非法编程入参（`:493-562`）。期望值是手写字面量/手算边界，不以实现输出为 oracle，但未与 TS 自动差分（P3-3）。
- **README 其余描述核对**：`:711-715` 的字段/顺序/根/路径/`CodecResult<RenderEventV2>` 描述与实现一致；`:716` 的紧凑单行、忽略 `raw`、复验、`invalid_argument` 前缀、`bad_alloc` 与实现一致（UTF-8 例外见 P3-4）；`:717` 的“未接入 `CoreControlPlane` 的失败/被取代事件发射（当前仅由调用者编码）”准确——`core/rpc/src` 中 `RenderErrorV2`/`RenderSupersededV2` 及新编解码函数只出现在 `terminal_codec.cpp`，`core_control_plane.cpp`/`terminal_bridge.cpp` 无引用，仍只有 `publishTerminal` 的 `render.terminal` 路径；`:562-563`、`:750-751` 同样准确。`:53-55` 的过时“不包含”见 P3-1。
- **PROTOCOL-V2 与 TS 类型**：`docs/PROTOCOL-V2.md:264-283` 终态/顺序：error `kind?`、非空 `code`/`message`、可选布尔 `retryable`、禁 `lease`/`leases`；superseded 必填 `kind`、`supersededBy` 正安全整数且 `> generation`、禁 `lease`/`leases`；每流 generation 严格递增、被取代旧 generation 只能以 `render.superseded` 结束且先于新终态、error/superseded 仅匹配当前水位时清忙碌态——这些是 Core 调度/Shell 水位语义，不要求纯值 codec 自行强制；codec 只验证单事件形状，未声称实现顺序/发射（README 已明示未接入）。`render-v2.ts:442-460,526-552` 与 PROTOCOL 无冲突；TS 单测 `:637-689` 对应用例本轮 27/27 通过（error 最小/完整/retryable false/true、缺字段、空/纯空白/null/数字 code/message、非法/`null` kind、非法 `retryable` 含 `null`、`lease`/`leases`；superseded 缺六字段、`supersededBy` 7/6/0/-1/1.5/NaN/`2^53`/字符串 `'8'`、kind 非法/空/null、`lease`/`leases`；未知事件与根值）。
- **公共 helper 未被破坏**：新增函数未改 `hasNonTrimmedContent`/`readSafeInteger`/`checkOnlyKeys`/`readIntegerField`/`parseStreamKind`/`kindWire`/`isNonBlankString` 的既有实现；`decodeRenderEventV2` 的 terminal 分支直接调用未改的 `decodeRenderTerminalV2` 并保留其路径/行为（本轮测试 `:459-461,484-490` 覆盖最小 terminal 及坏 `leases` 路径；terminal 完整 4712 checks 由 root 报告通过，本轮未重复全审/未单独重建 terminal 测试目标）。

## 建议处理顺序

1. **P3-1**：修正 `core/rpc/README.md:53-55` 的过时“不包含”（最小、最易误导读者）。
2. **P3-2**：补 NaN/±Inf/极值手构用例，或同步修正 README `:717`（不要让文档宣称未写的测试）。
3. **P3-4**：把头文件/README `:716` 的 `invalid_argument` 表述限定到“解码器可表达的协议非法值”，注明手构非法 UTF-8 由 `dump()` 抛 nlohmann `type_error`（或 catch+转换）。
4. **P3-3**：有余力时补多项未知键选键、完整 trim 集合、error 最大合法 generation，以及把本轮 TS 差分用例固化为可选跨语言回归；不阻塞接入。

## 验证边界

- 仅 MSVC 14.44 x64 Debug（`/MDd`）构建 `captraw_rpc` 与 `captraw_rpc_render_event_test`；未重跑 `core/` 根工程 13/13、独立 `core/rpc` 12/12 或其它测试目标（引用 root 报告），未跑 Release、GCC/Clang、ASan/UBSan、fuzz。
- 差分 oracle 为 Node 26.13.1 直接加载源 `packages/contracts/render-v2.ts` 的 `parseRenderEventV2`（27 个 TS 单测亦直接 import 源 `.ts`，不经 `dist`）；C++ 侧差分入口为通用 `decodeRenderEventV2` + 两个专用编码器。专用 error/superseded 解码器与通用解码器对合法事件共享同一字段逻辑；其专属根路径由 `render_event_test.cpp` 断言与本轮探针单独核对。
- 手构非法 UTF-8、NaN/±Inf、int64/uint64 极值只能经内存构造（合法 JSON 文本不可能产生），属边界而非传输输入差异；文本解析层边界（nlohmann vs `JSON.parse`）见上“宽松差异 / 非缺陷说明”与 README `:756-758`。


## Lead 后续处理（2026-12-20）

结论通过、无功能性 bug；4 项 P3 处理：P3-1 `core/rpc/README.md` 的“不包含”旧句已改写，明确三种终态编解码/通用解码已实现，只不含自动生成/分发/投递。P3-2 已补 NaN/±Inf、int64 最小值、uint64 最大值、retryable NaN/Inf、error 最大安全 generation 编码往返等用例；render_event 650→705 checks，根 core 仍 13/13，checks 17003。P3-3 新增章节明确多个未知键并存时 TS 插入序/C++ 字典序选键差异；未加入 25 个 trim 码点全量逐项用例（现有 ASCII/U+3000 覆盖 + 复审 214 条探针一致）。P3-4 头注释与 README 已注明手构非法 UTF-8 由 nlohmann dump() 抛 type_error.316、非 invalid_argument（未改代码转换）。root MSVC 13/13、17003/0；Clang-cl 23.1.7 也 13/13、17003/0、0 warnings（删除 terminal_bridge_test 未使用辅助函数）。
