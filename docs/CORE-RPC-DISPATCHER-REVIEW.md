# Core RPC Dispatcher 与 Codec 加固独立复审（`wp2-rpc-dispatcher-review`，tree-052443e3cb82dfae）

- 日期：2026-12-20；只读复审，仅新增本报告；未改源码/测试/CMake/README，未 commit/push。
- 范围：`core/rpc/{include,src,tests}`、`core/rpc/README.md`、`core/rpc/CMakeLists.txt`、`core/protocol/include/captraw/protocol/intent_coordinator.hpp`、`docs/RPC-JSON-CODEC-REVIEW.md`、`docs/PROTOCOL-V2.md` 的 intent/ack/结果段、`packages/contracts/render-v2.ts` 的结果解析函数。
- 方法：逐行阅读；在 `%TEMP%\captraw-rpc-review-probe`（已清理）用 vcvars64 + `cl /std:c++17 /EHsc /O2 /utf-8 /W4 /permissive-` 编译 `captraw_rpc` + `captraw_protocol` 源码与 3 个临时探针；另用 CMake/Ninja 在 `%TEMP%` 重建 `core/` 根工程并实跑 CTest 与各测试二进制。未跑 ASan/UBSan/Clang/fuzz。
- 并发改动说明：复审期间 `core/rpc/src/json_codec.cpp` 与 `tests/json_codec_hardening_test.cpp` 于 **14:03:52** 被并行修改（补齐 4 字节 overlong 预检 `length == 4 && codePoint < 0x10000`，新增 2 个畸形用例）。本文结论以修改后的快照为准，并已用该快照重新构建/运行（`json_codec.cpp` SHA-256 前缀 `E7D799D240BE2E8D`、33328 字节；hardening test `84C6B355A6432E31`；README `5113D897C0348ADD`，14:04:30 时 README 未更新计数）。未审 terminal 代码；构建时 `core/rpc/CMakeLists.txt` 尚不含 terminal 目标。

## 结论

**通过，可接受为 v2 控制面分发原型。** 未发现新的 P1；F1/F2/F3/R1 在修改后的快照中均已实际解除，`CoreRpcDispatcher` 的状态映射、错误信封、占位结果文档与测试端到端路径均成立。发现 1 个 **P2（仅 `handleDecoded` 直接调用者可达）** 的契约/异常安全缺口，以及若干 P3 文档/计数/测试缺口。

## 确认问题

### P2-1（中低）`handleDecoded` 的 `AcceptedIntentResponse` 在协调器已提交后才由编码器校验；非法上下文抛未文档化异常且状态已推进

- 位置：`core/rpc/src/core_dispatcher.cpp:37-53`（先 `submitIntent`，Accepted 后才 `encodeRenderIntentResult`）；`core/rpc/src/json_codec.cpp:418-445`（`renderIntentResultBody` 校验/抛错）、`:437-438` 与 `:859-866`（`dump()` 校验 UTF-8）；`core/rpc/include/captraw/rpc/core_dispatcher.hpp:19-28`（只写"must be JSON objects"，未提 UTF-8/异常/状态）；`core/rpc/README.md:117-118,270-272,316-320`。
- 复现（探针，最新快照）：
  1. 打开会话 `s`，`decodeRequestLine` 得到 generation 7 的合法 fit intent；`AcceptedIntentResponse ctx; ctx.lensStatus = nlohmann::json::array({1});` → `handleDecoded(req, &ctx)` 抛 `std::invalid_argument: encodeRenderIntentResult: lensStatus must be a JSON object`；随后 `coordinator.shouldPublish("s", Fit, 7) == true`（水位已推进，旧代租约也已被取消）。
  2. `ctx.artProfile = std::string("bad\xFF", 4)` → 抛 `nlohmann::json::type_error`（`[json.exception.type_error.316] invalid UTF-8 byte at index 3: 0xFF`），**不是** README 承诺的 `std::invalid_argument`；水位同样已推进。`geometry` 内嵌非法 UTF-8（如 `"\xC2"`）同样抛 `type_error.316`。
  3. `ctx.geometry = {{"rotation", NaN}}` → 静默成功并输出 `"geometry":{"rotation":null}`（nlohmann 默认；既有 P3 风险，经此入口暴露）。
- 影响：`handleLine`（不传上下文）与合法上下文不受影响；仅直接调用 `handleDecoded` 且渲染器上下文违约时触发。异常从分发器逃逸时请求已被接受，调用方无法从异常判断是否需要补偿；异常类型也与 README 的"只有 `std::invalid_argument`"不符。
- 期望/建议：在 `submitIntent` **之前**校验上下文（`lensStatus`/`geometry` 存在时 `is_object()`；对 `artProfile` 及上下文递归检查 UTF-8，或先用 `nlohmann::json::dump` 试编码并捕获为非异常结果），失败返回 `invalid_request`（或至少不推进状态）；退而求其次在头文件/README 明确：上下文必须为合法 UTF-8 的 JSON 对象，否则抛 `std::invalid_argument` 或 `nlohmann::json::type_error`，且水位可能已推进。补测：非对象/`null`、非法 UTF-8 `artProfile`/嵌套字段、`Stale` 时上下文被忽略（探针确认当前确被忽略）。

### P3-1 README 与复审后续记录的计数已过时（并发修改后）

- 修改后实际重跑：root `core/` **7/7 CTest**、0 warnings；`memory 2308 / watermarks 150 / lease 393 / intent 698 / json_codec 3603 / dispatcher 73 / hardening **40**`，合计 **7265 checks**，0 failures。独立 `core/rpc` 算术为 3603+73+40+150+393+698 = **4957**（本轮未重跑独立工程 6/6）。
- 仍写旧值的位置：`core/rpc/README.md:11-13,56,95,110,401,415`（34 / 7259 / 4951）与 `docs/RPC-JSON-CODEC-REVIEW.md:77`（34 / 7259）。README 若在写完 34 后又未同步，交付前需统一为 40 / 7265 / 4957。

### P3-2 README 文件表的 CMakeLists 说明漏列 hardening 测试

- `core/rpc/README.md:49` 写 "CTest `captraw_rpc_json_codec` 与 `captraw_rpc_core_dispatcher`"，实际 `core/rpc/CMakeLists.txt` 注册了 3 个 CTest（含 `captraw_rpc_json_hardening`）；正文 `:56,94-95` 已列 3 个。仅表格行过时。

### P3-3 上轮 P3 措辞/编码器异常承诺仍未完全收紧（非阻塞）

- 数值 id 的"原样回显"：`README.md:266,365` 与 `core/rpc/include/captraw/rpc/json_codec.hpp:83,188` 仍用 "verbatim/原样"；`id: 1e3` 解码为浮点后输出 `1000.0`，只是数值等价。
- `encodeError(id, code, message)` / `encodeResult` 等对调用方手传的非法 UTF-8 文本会抛 `nlohmann::json::type_error.316`，而 `README.md:117-118,270-272` 只提 `std::invalid_argument`。分发器自身消息为 ASCII 字面量或来自 nlohmann 校验过的字符串，**经分发器路径不触发**；`json_codec.cpp:166-167` 对非法字节按"有内容"处理也会放行到 `dump()` 才抛。建议在 README 注明"字符串须为合法 UTF-8，否则抛 `nlohmann::json::type_error`"。

### P3-4 低风险健壮性/测试缺口

- `core_dispatcher.cpp:83-96` 的 `default:` 把任何非 `Invalid*` 状态编码为 `acknowledged: result.acknowledged`；当前枚举下正确，未来新增错误状态会静默降级为结果。建议显式列出 `Acknowledged/AlreadyAcknowledged/Expired/Released/UnknownLease/IdentityMismatch`。
- `core_dispatcher.cpp:26-32` 的 `handleDecoded` 只对 codec 产物成立：手构 `DecodedRequestV2` 用非法 `id`（如数组）会经编码器抛 `std::invalid_argument`，且水位已推进；`std::get<FrameAckV2>` 仅在 `payload.valueless_by_exception()` 时抛 `std::bad_variant_access`（codec 产物与默认构造均不可达）。头文件 `:61-66` 已有"decoded by core/rpc's codec"前提，可在 README 补一句异常/状态语义。
- 异常仅 `decodeRequestLine` 内捕获 `nlohmann::json::exception` 转固定 `parse_error`；分配失败 `std::bad_alloc` 向外传播，符合 README。所有 decode 错误路径的 `message` 已不再含 `what()` 或原始 token；未知键/未知方法的合法非 ASCII、转义 NUL/换行经 `encodeError` 仍输出合法单行 JSON（探针确认）。

## 已核实 / 可接受

- **F1（已解除）**：`json_codec.cpp:727-747` 先做整行 UTF-8 预检，`catch` 后固定 `parseFailure("invalid JSON")`（`:33-36`），不再拼接 `what()`；全文件仅 `:39` 注释与 `:744` catch 涉及异常，无其他 `what()`。探针覆盖非法/截断/代理项/overlong 2·3·4 字节/超范围 4 字节（`F4 90 80 80`）均在 nlohmann 之前（或由 nlohmann）转为 `parse_error`、`id:null`，`encodeError` 可正常输出。`isValidUtf8`（`:41-89`）现完整：2 字节 `C0/C1`、3 字节 `<0x800`、4 字节 `<0x10000`、`F5-F7`、代理项、`>0x10FFFF`、续字节/截断均拒绝；合法 2/3/4 字节（emoji）原样通过。
- **F2（已解除）**：`:731` 在解析前拒绝整行任意裸 NUL；尾随 NUL、NUL+垃圾、NUL+第二值、NUL 分隔符均 `parse_error`；`\u0000` 转义在字符串内仍合法（探针：ack `leaseId="l\u0000x"` 解码并以 `\u0000` 回显）。
- **F3（已解除）**：仅行首 BOM（含仅 BOM）拒绝；UTF-8 空格后 BOM、尾随 BOM 由 nlohmann 报 `parse_error`；字符串内合法 BOM 字符（U+FEFF）仍允许（探针：`leaseId`/`adjustments` 内 BOM 成功）。
- **R1（已解除）**：`:93-123` 字符串外括号计数，转义（`\\`、`\"`、`\uXXXX`）处理正确；实测总结构深度 **256 接受**（root+params+adjustments+253 层数组/对象）、**257 拒绝**；字符串内 300–400 个 `[`/`]`（含 `\"`、`\\` 前导）不计数且成功；400/10000 层数组 `parse_error` 且可编码。256 是含信封的总深度（请求体内最多再嵌 253 层），README `:410-412` 可补此口径但不算错误。
- **Dispatcher 映射**：`handleLine` 解码错误→`encodeError(error)`（id 原值或 null）；未知方法→`unknown_method`；`handleDecoded` 中手构的 `InvalidKind/InvalidGeneration/InvalidSessionId`→`invalid_request`，`Stale`→`stale_generation`，`SessionNotOpen`→`invalid_request`，`AllocationFailed`→`internal_error`（代码审查；分配失败未实触发）；`handleAck` 手构 `InvalidLeaseId/InvalidSessionId/InvalidGeneration`→`invalid_request`（`:79-93`，探针确认三条），其余→`{leaseId, acknowledged}`。
- **状态不变式（探针实测）**：已有会话 + 已接受 gen 5 + 1 个 live 租约（liveBytes=3）时，依次发送 stale intent(gen5)、未开会话 intent、解析错误、未知方法、坏 ack 形状、手构非法 ack，`shouldPublish(fit,5)=true`、`liveCount=1`、`liveBytes=3`、`added=1` 全程不变；随后合法 ack→true、重复 ack→false、live=0/liveBytes=0。测试与探针均确认重复/未知/身份不匹配/旧代取消后迟到 ack/关会话后 ack 均为 `acknowledged:false`，旧代租约被取消且不影响新代。
- **id**：空串 id 回显 `""`、`9007199254740991` 原值回显成功；非法 id 在 codec 层拒绝并回显 null（既有 3603 用例 + 探针）。
- **占位 Accepted 结果**：`core_dispatcher.hpp:45-51,19-28` 与 `README.md:316-320,330-333` 明确写了"分发占位结果、不是像素已渲染的证明、无真实渲染/事件/整行 I/O"；`Accepted` 仅表示协调器接受，`render.intent` 成功应答本身就不含像素/租约，故当前返回协议成功并不构成"渲染失败仍报成功"的已实现缺陷——**但目前没有任何接口让渲染器在提交后报告渲染失败**（`render.error` 事件属后续切片，README 已列为未实现）；接入渲染器时应在发出成功应答前完成其上下文校验（见 P2-1）。
- **测试端到端质量**：`core_dispatcher_test.cpp:79-105,107-163,185-264` 用真实 JSON 字符串经 `decodeRequestLine`/`handleLine` → `IntentCoordinator` → 解析应答 JSON 并按字面量断言，未把实现输出当 oracle；覆盖 decode 错误信封、accepted（fit/detail、artProfile 回显、上下文覆盖 lensStatus/geometry 透传）、stale（同代/旧代/水位不变）、会话未开、detail/fit 独立、ack 首次 true + 释放、重复/未知/错代/旧代取消后迟到 ack/关会话后 false、liveCount/liveBytes 归零。terminal 由测试直接调用协调器建立，已在 README 声明，不冒充 `render.terminal` JSON 编解码。
- **测试缺口（低优先）**：dispatcher 未测 P2-1 的非法上下文/异常与状态推进、未测 `Stale` 忽略 `accepted` 指针、未测 `InvalidKind/InvalidGeneration/InvalidSessionId`/ack `Invalid*`（需手构 `DecodedRequestV2`）映射（本轮探针已确认实现正确）、未测 `liveBytes` 在 stale/not-open 路径不变（探针确认）、分配失败→`internal_error` 无回归；"decode errors don't change state" 仅在空协调器上断言 `openSessionCount/added/liveCount`。hardening 现 40 checks；新增了 4 字节 overlong 与超范围 4 字节的拒绝用例，但仍缺正向边界用例：合法 4 字节 UTF-8/emoji 仍接受、256 层接受 / 257 层拒绝、字符串内 BOM 与 `\u0000` 仍接受、带非法字节的未知键/未知方法消息可编码（本轮探针全部通过，建议补成回归）。

## README / 链接 / 计数核对

- 本地链接 7 处（PROTOCOL-V2、render-v2.ts、nlohmann LICENSE/VERSION、protocol README、RPC-JSON-CODEC-REVIEW）全部存在；代码围栏 6 个成对；中文正文读取无乱码。
- 计数：实跑 root `core/` **7/7**、`0 warnings`、合计 **7265 checks / 0 failures**（见 P3-1；README 旧值 7259 对应修改前 34 checks 的 hardening）。独立 `core/rpc` 6/6 沿用 root 记录，本轮未重跑。
- "下一步接入（本切片未实现）" `README.md:335-344` 与 `:332-333` 所列传输、真实渲染、事件/终态、Shell/Electron 确未实现，表述与代码一致，无"分发层未实现"之类过时句。
- `docs/RPC-JSON-CODEC-REVIEW.md:75-77` 的修复陈述（F1/F2/F3/R1、固定消息、UTF-8 预检、256 上限）与代码一致；仅计数 34/7259 因后续并发补丁过时。

## 要修项（按优先级）

1. **P2-1**：`handleDecoded` 的 `AcceptedIntentResponse` 在 `submitIntent` 前校验（对象 + 合法 UTF-8），或明确文档化异常类型/状态已推进并补回归；同时收紧 README"仅 `std::invalid_argument`"的编码器异常承诺。
2. **P3-1/P3-2**：同步 README 与复审后续记录为 hardening **40**、合计 **7265**（独立 **4957**）；修正 `README.md:49` 漏列 hardening CTest。
3. **P3-3/P3-4**：修正"原样回显/verbatim"措辞；`handleAck` 显式穷举状态；补正向边界与异常/状态不变回归。


## Lead 后续处理（2026-12-20）

P2-1 已修：`handleIntent` 在 submitIntent 之前构造候选 RenderIntentResultV2 并校验 `AcceptedIntentResponse` 的 lensStatus/geometry 必须为对象、递归数字必须有限，然后调用 `encodeRenderIntentResult` 预编码（捕获异常），失败返回 `internal_error` 信封且不改水位/租约；只有预编码成功才提交 intent，Accepted 时直接返回预编码字符串（移动无抛）。补测试 `testInvalidAcceptedContextDoesNotChangeState`：数组/NaN/非法 UTF-8 context 均不改旧水位/旧 live 租约、不抛，随后合法 context Accepted 才取新旧代租约。回归还加 2 个 overlong/out-of-range 4字节 UTF-8 用例（hardening 34→40 checks）。root MSVC core 当前 **8/8 CTest**（含并行 terminal codec 的 4712 checks）、**12001 checks**；此前 P3 计数/文件表/说明文字由 terminal agent 与 root 同步到 README（hardening40、dispatcher97、terminal4712、core 12001；独立 rpc 9693）。仍未重跑 Clang/ASan/fuzz。
