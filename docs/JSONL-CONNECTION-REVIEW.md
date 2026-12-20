# 有界 JSONL 帧封装与分步连接独立复审（`wp2-rpc-jsonl-connection-review`，tree-052443e3cb82dfae）

- 日期：2026-12-20；只读复审，仅新增本报告；未改源码/测试/CMake/README，未 commit/push。任务看板 `team_task_list` 为空，未创建/认领任务；按 lead 消息中的 tree `tree-052443e3cb82dfae` 与任务名汇报。
- 范围：`core/rpc/{include/captraw/rpc/jsonl_transport.hpp, src/jsonl_transport.cpp, tests/jsonl_transport_test.cpp, include/captraw/rpc/core_jsonl_connection.hpp, src/core_jsonl_connection.cpp, tests/core_jsonl_connection_test.cpp}`；核对 `core_control_plane.hpp/.cpp`、`core_dispatcher.hpp/.cpp`、`json_codec.cpp` 的 `decodeRequestLine`/`encodeError` 与错误字符串、`core/rpc/README.md` 的“分步 JSONL 连接”“有界 JSONL 行封装”及计数/验证记录、`docs/PROTOCOL-V2.md:31` 消息 framing 段。未审 `.github/workflows/core-rpc.yml`（并行新增，不在范围）；未审渲染器/真实进程/OS 管道。
- 快照（SHA-256 前 16 位）：`jsonl_transport.hpp` `96E880E95C174852`、`jsonl_transport.cpp` `F286F1293C249C80`、`jsonl_transport_test.cpp` `8581DB5C829390A5`、`core_jsonl_connection.hpp` `97FEBA9BDC6CDD75`、`core_jsonl_connection.cpp` `EF628BCEC4D16160`、`core_jsonl_connection_test.cpp` `429960142136FBA8`、`docs/PROTOCOL-V2.md` `3D6AB79ACA4F5F45`。复审期间 `core/rpc/README.md` 于 15:02:34 被并行更新（`29296DBF8FE6151A`：render_event 650→705、总计数 17003/14695、新增 Clang-cl 与 CI 说明）；本报告针对更新后的 README，JSONL/连接源码与测试哈希在复审全程未变。
- 方法：逐行静态核对头文件/实现/测试/文档与既有复审结论；`%TEMP%\captraw-jsonl-review-20261220` 独立目录用 MSVC 14.44（`vcvars64.bat`）+ CMake 4.5.2 + Ninja `Release` 重建 `core/rpc` 并实跑 `captraw_rpc_jsonl_transport_test`、`captraw_rpc_core_jsonl_connection_test`；另写 3 个临时探针链接该构建的 `captraw_rpc.lib`/`captraw_protocol.lib`，用自定义 `std::streambuf`（读到第 N 字节后抛异常、输出容量上限、仅 LF 失败）与预设 `failbit/eofbit/badbit`、`exceptions()` 掩码覆盖流状态/部分写/部分读边界。构建目录、探针、批处理与可执行文件已在写报告后清理。
- 结论：**行帧边界、超长排空/恢复、CRLF/NUL/非法 UTF-8 透传、写侧 LF/CR 拒绝、连接状态机、错误信封与写失败不回滚均与文档一致，未发现丢行/重行/串行或换行注入路径。** 功能/契约面仅确认 1 个低优先输入流分类问题（`failbit`-only 流被当作干净 `Eof`，会静默留下未读数据），其余为低优先文档/测试缺口，不阻塞后续接入。

## 确认问题

### P3-1（低 / 输入流状态分类）：`failbit`-only（非 `bad()`、非真 EOF）的输入流被 `readLine` 读作 `Eof`，待处理请求被静默跳过，连接报告干净结束

- 位置：`core/rpc/src/jsonl_transport.cpp:37-47`（`39-40` 只查 `input.bad()`，`43-47` 其余落到 `Unterminated`/`Eof`）；契约文字 `core/rpc/include/captraw/rpc/jsonl_transport.hpp:29-30`（`IoError // Stream bad() after read failure`、`Eof // Clean end of stream with no pending bytes`）、`core_jsonl_connection.hpp:26-27`（`IoError` = input stream bad state；`Eof` = clean end of input）、`core_jsonl_connection.cpp:39-47`；README `core/rpc/README.md:732,743`。
- 最小复现（实测）：
  ```cpp
  std::istringstream in(intentLine("e1", "s", 1) + "\n"); // 158 字节合法 intent + LF = 流中 159 字节
  in.setstate(std::ios::failbit);                         // good()==0, bad()==0, eof()==0
  // CoreJsonlConnection(plane, in, out).serveNextLine()
  //   -> status=Eof, lineBytes=0, out 为空, 协调器未推进; 之后 in.rdbuf()->in_avail()==159
  in.clear(); // 再调用则由 Line 正常解码/响应该请求
  // reader 单独复现：istringstream("abc\n") + setstate(failbit)
  //   -> readLine 返回 Eof, lineBytes=0, line 空; in_avail()==4; clear() 后再读得 Line "abc"
  ```
  探针另测 `setstate(eofbit)` 且仍有未读数据时同样返回 `Eof`（`eofbit` 的 iostream 粘性语义，需调用方负责，不单独计缺陷）。
- 影响：低。正常 `std::istream` 在真实 EOF 时置 `eofbit|failbit`（返回 `Eof` 正确），OS/streambuf 读失败置 `badbit`（返回 `IoError` 正确，即使已读部分字节）；只有调用方把同一流先用于格式化读取失败、定位失败或手工 `setstate(failbit)` 时才触发。一旦触发，上层会把仍有待处理请求的连接误判为干净关闭。合法输入/传输正常路径不可达。
- 期望：二选一并补回归：
  1. 实现上把“非 `bad()` 的失败且非 EOF”归为 `IoError`，例如 EOF 分支先判 `input.bad() || (input.fail() && !input.eof())`；或
  2. 若坚持只按 `bad()` 判 IO 错，则在头文件/README 明确前置条件“每次调用前 `input.good()`；仅 `bad()` 映射 `IoError`，`failbit`-only 会被当作 `Eof`”，并加测试固定该语义。

## P3 文档 / 约定缺口（非功能性缺陷）

1. **写响应部分失败与 `WriteFailed` 不粘滞（sticky）未写明**（`jsonl_transport.cpp:58-63`、`core_jsonl_connection.cpp:21-24,32-34`；头文件 `jsonl_transport.hpp:63-65`、`core_jsonl_connection.hpp:28,67-68`；README:730-735,744）
   - 探针（输出容量 3，payload `"abcdef"`）：`writeJsonlLine` 返回 `false`，流 `bad()==true`，但 `"abc"` 已写出；仅 LF 写入失败的流：payload `"abc"` 已写出、LF 未写出、返回 `false`、`bad()==true`；此后继续写均返回 `false` 且不再追加字节。即拒绝 LF/CR 的“零字节”承诺成立，但**底层写失败无法回滚，失败流上可能留下无 LF 的半行**（含 payload 完整只缺 LF 的情形）。头文件只说“returns false if the stream enters a failed state”，README 说“流失败返回 false”，建议明确“写失败后输出流不可复用；可能已写出部分 payload，调用方必须丢弃该输出并停止写入”。
   - 连接不保存失败状态：坏输出流上连续调用 `serveNextLine`，第 1 次 `WriteFailed`（`lineBytes=158`，协调器已推进 gen1），第 2 次仍消费下一条并推进 gen2 再返回 `WriteFailed`（`lineBytes=158`），第 3 次空行返回 `WriteFailed`（`lineBytes=0`，不派发）；`failing.clear()` 后第 4 次正常 `ResponseWritten` 并写出回应。头文件/README 已写“写失败不回滚/只报告/不重试/调用方恢复”，但应补一句“连接不会锁存失败；宿主循环必须在收到 `WriteFailed` 时立即停止驱动该连接，且不应清状态重试已失败/可能半写的输出流”。测试 `core_jsonl_connection_test.cpp:234-241` 仅在坏流上调用一次 `serveNextLine` 与一次 `writeEvent`，未覆盖后续调用。
   - 调用方启用流异常掩码时返回约定不成立：`out.exceptions(std::ios::badbit)` 下容量 3 的部分写探针从 `writeJsonlLine` 抛 `std::ios_base::failure`（已写出 `"abc"`）；`in.exceptions(failbit|badbit)` 下对 `"abc"`（无 LF）调用 `readLine` 直接抛 `ios_base::failure` 而非返回 `Unterminated/IoError`。属标准 iostream 行为，但头文件未提；建议注明“未捕获流异常；调用方设置的 `exceptions()` 会使两层抛出 `std::ios_base::failure`（`serveNextLine` 也不保证强异常安全）”。

2. **`line.clear()` 保留容量；`lineBytes` 注释未涵盖 `TooLong`-at-EOF 与部分读后的 `IoError`**（`jsonl_transport.cpp:17-19,31,37-46`；`jsonl_transport.hpp:33-41`；`core_jsonl_connection.hpp:31-36`；README:732,743）
   - 探针：`max=1024`、1025 字节行以 LF 结束 → `TooLong`、`line.empty()==true`、`line.capacity()==1188`（MSVC）；`max=100`、101 字节 → `TooLong`、capacity `105`。`clear()` 不释放已分配缓冲，非 `Line` 结果在析构前仍持有多达约 `maxLineBytes`（默认 16 MiB，实现增长系数可能略超）的容量；直接持有 `JsonlReadResult` 的调用方会保留该内存。连接内 `const JsonlReadResult read` 为 `serveNextLine` 局部量，返回时释放，**未发现跨请求保留或泄漏**（相邻请求各自新建结果，超长内容/容量不串入下一次结果）。头文件只承诺“`line` 为空”，未提容量；若在意峰值占用可注明“需要立即释放时对结果 `line` 做 `std::string{}.swap(line)`”。
   - `lineBytes` 实测语义：`Line` 等于 `line.size()`；`TooLong` 为读到 LF 前（或 EOF 前）的全部载荷字节数，含超限部分与 CR、不含 LF（`max=8` 的 9 字节行 → 9，且到 EOF 无 LF 时同为 9）；`Unterminated` 为尾片段字节数（3、8）；`IoError` 若发生在读到若干字节之后，`lineBytes` 为失败前已读字节数（读到 3 字节后抛 → 3；9 字节 > max=8 后抛 → 9；立即 `bad()` → 0）；`Eof` 为 0。`jsonl_transport.hpp:38-40` 只写“before LF (or before EOF for Unterminated/Eof)”，漏了 `TooLong`-at-EOF 与部分读 `IoError`；连接头注释“0 for clean Eof / immediate IoError”隐含部分 `IoError` 非 0，建议头文件与 README 统一为“本次调用从输入观察到的载荷字节数（不含 LF，失败/截断/超限前已消费的都计入）”。

3. **协议文档未记录传输安全上限与超长应答策略；README 内部对“独立工程通过”表述不一致**
   - `docs/PROTOCOL-V2.md:31` 只规定“一行一个完整 JSON 对象，以 `\n` 结束”，未提默认 16 MiB 行长上限、超长行回 `parse_error`（`id:null`，message `request line exceeds maximum length`）、EOF 尾片段不做应答，以及 CRLF 的 CR 由 codec 当 JSON 尾随空白接受。README/头文件明确这些是传输安全约定而非 schema 限制，未与 PROTOCOL-V2 冲突；超长行不解析、不回显猜测的 `id` 并用固定信封是安全且合理的（请求从未被可靠解出，无 `id` 可回显；继续应答可保持双向流同步，而不是静默丢弃）。建议在将来定义 OS 传输/进程协议时把该上限、超长错误信封与截断尾片段语义写入 PROTOCOL-V2 或引用该头文件，避免各实现各自为政。
   - `core/rpc/README.md:21-22` 写“独立 `core/rpc` 工程 CTest **12/12** 通过（… = 14695 checks，按算术，root 本轮只重跑 `core/` 根工程）”，而 `:152-153` 写“预计 CTest **12/12**（14695 checks）；本轮 root 只重跑 `core/` 根工程 13/13，未单独复跑独立工程”。两处矛盾，应把前一处改为“预计/按计数推算”或实际复跑后记录。计数本身核对无误：3603+97+40+4712+4059+90+92+705+56+150+393+698 = 14695；加 memory smoke 2308 = 17003；其中本轮独立实跑本报告两个目标为 **92 checks / 0 failures** 与 **56 checks / 0 failures**。README `:749`“仅 Windows x64 / MSVC…未用 GCC/Clang”与新增 `:154-156` 的 Clang-cl 23.1.7 记录（以及 `:158-162` CI 说明）属并行更新范围，本轮未复验，提示 root 顺带消歧。
   -（范围外观察：`docs/REPO-SPLIT.md:166` 已写 17003，但同文件 `:192` 仍写“16948 checks”却已列 `render_event 705`，两处不一致，供 root 参考。）

4. **`writeEvent` 的“不校验”边界可再明确；只拒 LF/CR 而非其他分隔符**（`core_jsonl_connection.cpp:53-55`、`core_jsonl_connection.hpp:72-76`、`jsonl_transport.hpp:63-66`、README:735,744）
   - 探针：`c.writeEvent("")` 返回 true，输出仅 `\n`；随后 `writeEvent("{}")` 输出 `{}\n`。空串成为一行空行（未解析、未拒绝），与 `writeJsonlLine("")` 的纯帧语义一致；建议注明“空串/非 JSON/空事件都会原样成行，连接不做 JSON 或事件形态校验，调用方负责只传 `eventLine` 这类已编码单行对象”。
   - 写侧只拒绝原始 `0x0A/0x0D`；探针确认含 NUL、`0xFF 0xFE` 非法 UTF-8、U+2028（`E2 80 A8`）、U+2029（`E2 80 A9`）的 payload 被原样写出并追加 LF（payload 9 字节 → 输出 10 字节）。这符合“LF 是唯一帧分隔符、JSON 字符串内 U+2028/2029 合法”的契约，不会造成 LF 分帧注入；但在把文本再交给 JS/正则/终端等按行终止符处理的消费者前应知其非 ASCII 行分隔符仍存在。NUL/非法 UTF-8 在请求方向由 `decodeRequestLine` 的 UTF-8/NUL 前置检查转 `parse_error`；写侧不校验，文档已说“纯帧层，不解析 JSON”，建议 README 写侧一句同步“仅拒绝裸 LF/CR；NUL/非法 UTF-8/U+2028/U+2029 原样透传”。

## 已核实通过项（含探针证据）

### 1. `JsonlLineReader` 边界与流状态

| 用例 | 实测（MSVC Release） |
|---|---|
| `max=0`，输入 `"\n"` | `Line`、`line=""`、`lineBytes=0`，流仍 good；随后 `Eof` |
| `max=0`，输入 `"x\n"` / `"x"` EOF | 均 `TooLong`、`line` 空、`lineBytes=1`（后者流 `eof|fail`，再读 `Eof`） |
| `max=1`，`"a\n"` / `"ab"` EOF | `Line "a"`、bytes=1；`TooLong`、bytes=2，再读 `Eof` |
| `max=8`，`"12345678\n"`（恰好上限） | `Line`、`lineBytes=8`；`"123456789\n"`（+1）→ `TooLong`、`line` 空、`lineBytes=9`，下一条 `"next\n"` → `Line "next"`、bytes=4（恢复正确，超长内容未残留） |
| `max=8`，无 LF 到 EOF：8 字节 / 9 字节 | 8 字节 → `Unterminated`、`lineBytes=8`；9 字节 → `TooLong`、`lineBytes=9`；两者后续调用均 `Eof`、0 字节 |
| `max=8`，`"abc"` EOF | `Unterminated`、`lineBytes=3`、`line` 空；流 `eof|fail`、非 bad；再读 `Eof` |
| 正常 LF 行后 | 读到 LF 即停，流仍 `good()`、无 `eofbit`；下一条继续正常读；最后一条后下一次读才 `Eof` |
| `max=SIZE_MAX`，`"abc\n"` | 正常 `Line "abc"`、bytes=3、`maxLineBytes()==SIZE_MAX`；`line.size()` 始终受 `maxLineBytes_` 约束，`seen`/`size` 仅在实际上限内增长，未发现 `size_t`/`streamsize` 溢出或越界路径；`writeJsonlLine` 在 `streamsize` 转换前检查 `line.size() > streamsize max` |
| NUL/非法 UTF-8 透传 | 输入字节 `61 00 FF FE 0A` → `Line`、`line.size()==4`、逐字节原样（`61 00 FF FE`）、`lineBytes=4`，留给 codec 判 `parse_error` |
| CRLF | `"a\r\n"` → `Line "a\r"`（末尾 `0x0D` 保留）、`lineBytes=2`；`"\r\n"` → `Line "\r"`、bytes=1（测试覆盖后者）；由 codec 当尾随 JSON 空白处理 |
| 流 `bad()`：预设 `badbit`、`badbit|eofbit` | `IoError`、`lineBytes=0`、`line` 空 |
| 部分读后失败（`underflow` 在第 4 字节抛异常） | `"abc"` → 流 `badbit`（无 eof）、`IoError`、`line` 清空、`lineBytes=3`；9 字节 > max=8 后失败 → `IoError`、`lineBytes=9`（`bad()` 优先于 `TooLong/Unterminated`） |
| 普通 `streambuf` EOF（非读失败） | `"abc"` → `Unterminated`、bytes=3（无误判 `IoError`） |
| `failbit`-only 流 | 见 P3-1：`Eof`、`lineBytes=0`，未读数据仍留在流中 |

判定顺序：遇到 LF 先返回（`Line`/`TooLong`）；EOF 后 `bad()` → `IoError`，其次 `exceeded` → `TooLong`，其次 `seen!=0` → `Unterminated`，否则 `Eof`。超长触发后立即 `clear()` 并停止追加，仅继续计数/排空到 LF 或 EOF；每条路径返回前（非 `Line`）均清空 `line`，未发现旧行内容泄漏到下一结果。`lineBytes`/`line` 对应关系与 README 一致（除上述容量与注释补全）。

### 2. `writeJsonlLine` 与响应/事件字符串的单行性

- 拒绝：payload 含裸 LF 或裸 CR → 返回 `false`，**写调用前**拦截，输出流已有内容 `"pre"` 保持 `"pre"`、流仍 `good()`，未追加任何字节（测试 `jsonl_transport_test.cpp:139-141`，探针复验）。
- 空 payload：默认构造 `std::string_view{}`（`data()==nullptr`）与 `std::string_view("",0)` 在 MSVC 均安全写出单独 `\n`（探针输出 `"\n\n"`）；未观察到空指针访问问题。
- 预设 `badbit`/`failbit`/`eofbit` 的输出流：均返回 `false`、写入 0 字节（探针分别验证 `str().size()==0`）；`badbit` 保持。预设 `failbit` 时也不会写 LF。
- 写入失败仅返回 `false`，不 flush、不重试、不回滚已写字节（见 P3 文档缺口 1）。
- 响应/事件字符串来源核查：`CoreControlPlane::handleLine` 各路径最终都返回 `nlohmann::json::dump()`/`encodeError` 的紧凑单行结果（`json_codec.cpp:809-867`），控制字符（含 `\n`/`\r`/`\t`/NUL）由 nlohmann 转义；`decodeRequestLine` 前置 `isValidUtf8` + NUL + BOM + 嵌套深度 256 检查，未知方法诊断把已校验 UTF-8 的 `method` 插入 message 后仍由 `dump()` 转义（`json_codec.cpp:728-807,817-832`）。`AcceptedIntentResponse::artProfile` 含非法 UTF-8 时 `handleIntent` 预编码抛异常并被捕获为 ASCII `internal_error` 信封（探针：连接返回 `ResponseWritten`、单行 `{"id":"ctx","error":{"code":"internal_error","message":"render.intent: invalid accepted response context (must be valid UTF-8 JSON objects with finite numbers)"}}`、水位不推进）。因此经 `handleLine` 返回的响应不会带裸 LF/CR/非法 UTF-8，正常路径 `writeJsonlLine` 不会因 LF/CR 拒绝而误报 `WriteFailed`；`writeEvent` 自身不校验，只对入参做 LF/CR 拒绝与 ostream 状态检查，文档已明示。
- 无隐式 flush（实现只调用 `write`/`put`）；`\r` 不允许，故不存在响应带 CR 导致 `std::getline` 残留问题。

### 3. `CoreJsonlConnection` 状态机与 `lineBytes`

| 分支 | 实测/测试证据 |
|---|---|
| `Line` → `handleLine(line, accepted)` → 写响应成功 | `ResponseWritten`，`lineBytes==line.size()`；正常 intent 响应、事件、ack 顺序与内容由 `core_jsonl_connection_test.cpp:100-164` 覆盖（3 行输出，eventLine 可 `decodeRenderTerminalV2`，ack 后 `readLease` 为 `NotFound`、`liveCount==0`） |
| `Line` 的响应写失败 | `WriteFailed`；不重试；协调器/水位可能已推进（测试 `:234-241`：`failing` 预设 badbit，`shouldPublish("session-w", Fit, 2)==true`；README:734 与头注释一致） |
| `TooLong` | 不调用 `handleLine`，写固定信封 `{"id":null,"error":{"code":"parse_error","message":"request line exceeds maximum length"}}` + LF（含 LF 91 字节，ASCII 英文）→ `TooLongRejected`；写失败 → `WriteFailed`（探针 `failbit` 输出 + 9 字节超长行：`WriteFailed`、`lineBytes=9`、0 字节写出） |
| `TooLong` 到 LF / 到 EOF | 到 LF：`lineBytes` 为超限行全部载荷字节（测试 600@512、探针 201/300/201@200）；之后 LF 后字节归下一条。到 EOF：`TooLongRejected`、`lineBytes=9`（max=8）、`added` 无关、`shouldPublish` 仍 false；下一次 `Eof`、输出不再变化 |
| 连续多条超长 | 探针 `max=200`：输入 `201×'x'\n`、`300×'y'\n`、`201×'z'\n`、合法 intent(158 字节)`\n` → 依次 `TooLongRejected`（bytes 201/300/201，各写 91 字节固定信封），然后 `ResponseWritten`（bytes 158，写 70 字节，`id:"ok"`，`shouldPublish(...,Fit,1)==true`），再 `Eof`；4 行输出无粘连/串行/丢失（测试原仅覆盖 600@512 + 一条后续请求） |
| 超长时是否误分配/保留旧行 | `TooLong` 分支不接触 `handleLine`、不构造解码请求、不调用协调器；reader 的 `line` 清空，连接不保存行缓存，仅传 `lineBytes`；探针边界 `max=len-1` 时合法 intent 行被 `TooLongRejected`、`shouldPublish` false（水位未推进），`max=len` 时同字节行 `ResponseWritten`、水位推进（`shouldPublish` true）。`metrics().added` 是租约登记计数，不用于证明水位未推进（见测试缺口） |
| `Unterminated` / `IoError` / `Eof` | 不写、不调用 dispatcher；`Unterminated`：`"{\"id\":"`（6 字节）→ `Unterminated`、bytes=6、输出空，再读 `Eof`；立即 `bad()` 输入 → `IoError`、输出空；空输入 → `Eof`、bytes=0、输出空；重复调用保持 `Eof` 且不写（测试 `:197-217`、探针复验） |
| 空行 | `"\n"` → `Line ""`（bytes 0）交 `handleLine` → `parse_error`、`id:null`、`ResponseWritten`，写一行响应；之后下一条合法 intent 照常接受（测试 `:219-232`） |
| CRLF 请求 | 探针：合法 intent + `"\r\n"` → `ResponseWritten`、`lineBytes==intent.size()+1`（含 CR 159）、输出单行不含 CR、`id` 正确回显、`shouldPublish` true；随后 `Eof`（连接测试未直接覆盖 CRLF，仅 reader/codec 单独覆盖） |
| 非法 UTF-8 行 | 探针：`"\xFF\n"` → `Line`（bytes 1）→ `handleLine` 前置 UTF-8 校验失败 → `ResponseWritten`，输出 `{"id":null,"error":{"code":"parse_error","message":"request: invalid JSON"}}`（不是 `IoError`，仍保持应答与帧同步） |
| `accepted` 转发 | 仅 `Line` 分支原样传给 `handleLine`；测试 `:108-119` 以 `AcceptedIntentResponse{"Connection Rendered"}` 得到响应 `result.artProfile=="Connection Rendered"`；`TooLong`/空行/错误行不触及该上下文；非法 UTF-8 上下文映射为 `internal_error` 且不推进水位（探针） |
| `writeEvent` | 正常 eventLine 写出并可解析/解码（测试 `:121-152`）；含 LF 的 `eventLine+"\nextra"` 返回 false 且未追加（后续 3 行输出计数/解析验证）；空串 → 仅写 `\n`（探针：输出 `\n{}\n`）；坏流返回 false；不登记/不发布事件、不校验 JSON（文档一致） |
| EOF 后再次调用 | 返回 `Eof`、`lineBytes=0`、输出字节不变（测试 `:159-163`、`:207-208`；探针多次调用一致） |
| `TooLong` 写失败分支 | 见上，状态为 `WriteFailed`，不误报 `TooLongRejected` |
| 构造/引用生命周期 | 类只持 `CoreControlPlane&`、`std::istream&`、`std::ostream&` 与按值 `JsonlLineReader`；拷贝/移动均删除；成员析构顺序无所有权释放问题；调用方需保证三引用对象活过连接（标准 C++ 引用语义，README 已说“持有调用方的流和 plane”）。建议文档顺带说明输入/输出应为相互独立的流对象（同一 `std::stringstream`/`std::iostream` 共用 rdstate 时，读侧 EOF 的 `eof|fail` 会让写侧也失败） |

连接分支对 `lineBytes` 的传递核实：`result.lineBytes = read.lineBytes` 在 `switch` 前赋值，所有状态保留原值；`ResponseWritten` 时等于该行载荷字节数（空行 0，CRLF 含 CR），`Unterminated`/`TooLong`/部分 `IoError` 同 reader 语义，`Eof` 与立即 `IoError` 为 0。

### 4. `docs/PROTOCOL-V2.md:31` 对照

- 第 31 行“UTF-8 JSON Lines：一行一个完整 JSON 对象，以 `\n` 结束”、请求 `{id,method,params}` / 成功 `{id,result}` / 失败 `{id,error:{code,message}}` / 事件带 `event` 对象，与本层：LF 唯一帧定界、reader 逐字节透明保留 UTF-8、codec 严格校验一个完整 JSON 值、`encodeResult`/`encodeFrameAckResult`/`encodeRenderIntentResult`/`encodeError` 紧凑单行、事件 `eventLine` 由 `TerminalEventBridge` 的 nlohmann 编码生成——一致。文档未规定行长上限/超长应答/截断策略（见 P3-3），不构成冲突；`\r\n` 输入被接受是因为 CR 是合法 JSON 尾随空白，不改变 LF 定界契约。

## 测试质量与缺口（P3，不阻塞）

- **计数核对**：源码中 `CAPTRAW_CHECK` 词法出现数 `jsonl_transport_test.cpp`=84、`core_jsonl_connection_test.cpp`=56；实跑分别 **92** 与 **56** checks / 0 failures。92 = 84 + 8：`jsonl_transport_test.cpp:229-233` 的 `while (std::getline(lines, framed))` 循环体含 2 个 `CAPTRAW_CHECK`，对 5 行响应执行 5 次（10 次 vs 静态 2 次）。README:738/725 的“92 checks”“56 checks”准确；`render_event` 650→705、总 17003/14695 的算术正确（705 与 Clang-cl/CI 内容本轮未复验）。
- **已有覆盖是真实行为断言，不是 oracle 自证**：reader 用字面输入与预期状态/行内容/lineBytes；writer 用输出串精确比较 `"one\n\ntwo\n"`；控制面流测试用真实 `CoreControlPlane` 并逐行解析输出 5 个响应（intent 回显、两个 `parse_error`、`render.terminal` 经 `decodeRenderTerminalV2`、ack `acknowledged:true`），并检查水位/租约回收；连接测试按序验证 intent（含上下文）→ `publishTerminal` 事件 → ack 3 行与状态推进，超长恢复、截断、IO bad、写失败不回滚。相邻行无丢/重复/串行在单超长+单恢复与 5 行流测试中确实成立；本轮探针补验了多条连续超长与 CRLF 场景也正确。
- **reader 缺口**：未覆盖 `max=0`/`max=1`（最小边界）；未覆盖 EOF-at-exact-max 的 `Unterminated` 与 `TooLong`-at-EOF 后再次调用（`jsonl_transport_test.cpp:117-122` 仅读一次 `"abcd"`@max3，不验证后续 `Eof`）；未覆盖部分读后 `badbit` 的 `IoError`（lineBytes>0）与 `badbit|eofbit` 优先级；未覆盖 `failbit`-only 流（当前会暴露 P3-1）；未断言正常读后/EOF 后流状态与 `line` 容量保持（容量语义见文档缺口 2）。本轮探针均已验证实现行为如上。
- **writer 缺口**：`jsonl_transport_test.cpp:143-145` 只断言坏流返回 false，未断言未写出任何字节/流状态；未覆盖 `failbit`-only/`eofbit` 输出、容量受限部分写、仅 LF 失败、异常掩码、含 NUL/U+2028/U+2029/非法 UTF-8 payload 的透传帧（探针结果见上）。拒 LF/CR 的“输出未变”已由 `:139-141` 覆盖。
- **connection 缺口**：未测 CRLF 请求端到端、精确 `max`/`max-1` 边界、多条连续超长后恢复、`TooLong` 到 EOF 后的 `Eof`、非法 UTF-8/NUL 行走连接、`TooLong` 分支写失败、部分写/坏流后的后续调用（当前行为见文档缺口 1）、`writeEvent("")`、`IoError` 部分读后 `lineBytes`。现有 `:183`、`jsonl_transport_test.cpp:261` 用 `plane.metrics().added == 0` 辅助说明“未派发/未接受”具有误导性：`LeaseMetrics::added` 是成功登记租约数（`core/protocol/include/captraw/protocol/lease_table.hpp:111-116`、`core/protocol/README.md:223`），未调用 `publishTerminal`/`add` 时恒为 0，且测试用 600 个 `'x'` 本就不是合法 JSON，即使误当 `Line` 派发也只会得到 `parse_error` 而不改变 `added`。建议改为构造“填充到超长的合法形状 intent”并断言超长前后 `shouldPublish`/水位未推进且后续新 generation 请求可被接受，或直接断言协调器水位不变。
- **README 验证记录**：`core/rpc/README.md:141-161` 新增 Clang-cl/CI 说明，`:15-22,150` 总数更新为 17003/14695；JSONL/连接两节 `:725-745` 与测试/实现核对一致（除上述“预计/通过”矛盾与补充建议）；不测真实进程/OS 管道/性能/ASan 的声明与范围相符。

## 建议处理顺序

1. 视 API 严格度处理 **P3-1**：最小改动是把 `failbit`-only 归入 `IoError` 并在 `jsonl_transport_test.cpp` / `core_jsonl_connection_test.cpp` 各加一个回归；若不改实现，则把头文件/README 的前置条件写死。
2. 修订 README `:21-22` 与 `:152-153` 的表述矛盾；在头文件/README 补写失败可能半行、`WriteFailed` 不粘滞、`exceptions()` 抛出、`line.clear()` 保留容量、`lineBytes` 对 `TooLong`-at-EOF/部分 `IoError` 的口径及 `writeEvent("")`/U+2028/U+2029 透传说明。
3. 按上面缺口补测试（优先：`failbit`-only、部分读 `IoError`、`max=0/1`、多条连续超长、`TooLong`-at-EOF、CRLF 连接、精确边界，以及替换弱 `metrics().added` 断言）；并在接入真实 OS 传输前把行长上限/超长应答写入协议层文档。

## 清理记录

- 临时构建目录 `%TEMP%\captraw-jsonl-review-20261220`、探针源码/对象/可执行文件、批处理文件与预处理输出已删除；仓库内仅新增本报告 `docs/JSONL-CONNECTION-REVIEW.md`（untracked），未改动其他文件。


## Lead 后续处理（2026-12-20）

结论通过、无丢行/重行/注入。确认的 P3-1 已修：`JsonlLineReader::readLine` 在 `bad()` 后新增 `fail() && !eof()` → `IoError`，不再把 host 预置 failbit-only 当 Eof；`jsonl_transport_test` 加 failbit-only 读前 IoError→clear 后读到原行（92→99 checks），`core_jsonl_connection_test` 加 failbit-only 连接先 IoError 不派发、clear 后处理原请求（56→65 checks）。修正 README 的独立工程“预计/未复跑”表述、Clang/CI 边界、WriteFailed 可能半写/不粘滞/异常掩码、line 清空保留容量、IoError 定义、写失败注意；两处弱断言改为构造“语法合法但尾部空白超长”的 intent 行并断言 `shouldPublish` 仍 false。MSVC 与 Clang-cl 23.1.7 最终均 **13/13、17019 checks/0、0 warnings**（render_event 705、jsonl 99、connection 65）。未补 max=0/部分读 IoError/部分写/异常掩码用例与 `docs/PROTOCOL-V2.md` 具体上限（仅 README 文档化）。
