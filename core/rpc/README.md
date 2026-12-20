<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 CaptRAW Contributors -->

# CaptRAW Core v2 JSON Lines 编解码、终态/租约编解码与进程内请求分发层（`core/rpc/`）

> 状态：2026-12-20 候选原型（未提交）。纯内存 C++17，单线程；做 JSON Lines 请求解帧、
> v2 参数/结果形状校验、应答编码、`render.terminal` / `render.error` /
> `render.superseded` / `FrameLeaseV2` 的 JSON 编解码与严格校验，以及
> `CoreRpcDispatcher` 到 `IntentCoordinator` 的进程内分发；
> `CoreControlPlane` 把会话、JSONL 请求、`TerminalEventBridge` 和租约读取组合成进程内
> 闭环，`JsonlLineReader`/`writeJsonlLine` 提供有界流式行封装，`CoreJsonlConnection`
> 把行读取、请求分发和响应/事件写回组合为可分步推进的连接；`captraw_rpc_stdio_probe`
> 是真实 OS stdin/stdout 进程探针（只验证 framing/控制面，**不是**有渲染器的产品 Core）。
> **未交付**有真实渲染器的产品 Core 进程、业务管道/套接字服务、调度、像素、文件，不做
> 事件投递或超时。
> 已在 Windows x64 / MSVC 14.44 BuildTools（`vcvars64.bat`）+ CMake 4.5.2 + Ninja
> 上验证：`core/` 根工程 CTest **14/14** 通过（`captraw_rpc_json_codec` **3603 checks**、
> `captraw_rpc_core_dispatcher` **97 checks**、`captraw_rpc_json_hardening` **40 checks**、
> `captraw_rpc_terminal_codec` **4712 checks**、`captraw_rpc_terminal_bridge` **4059 checks**、
> `captraw_rpc_core_control_plane` **90 checks**、`captraw_rpc_jsonl_transport` **99 checks**、
> `captraw_rpc_render_event` **705 checks**、`captraw_rpc_core_jsonl_connection` **65 checks**，
> 原 4 项 2308 + 150 + 393 + 698，合计 **17019 checks / 0 failures**，另加 `captraw_rpc_stdio_probe`
> 真实子进程 smoke 不计 check 数（14 项）；独立 `core/rpc` 工程预计 CTest **13/13**（checks 仍
> 3603 + 97 + 40 + 4712 + 4059 + 90 + 99 + 705 + 65 + 150 + 393 + 698 = 14711，按算术；
> 本轮 root 只重跑 `core/` 根工程，未单独复跑）；`/W4 /permissive-
> /utf-8` 下 0 warnings。

## 定位

本目录把 [`docs/PROTOCOL-V2.md`](../../docs/PROTOCOL-V2.md) 与
[`packages/contracts/render-v2.ts`](../../packages/contracts/render-v2.ts) 中
`render.intent` / `frame.ack` / `render.terminal` / `FrameLeaseV2` 的 JSON 线格式映射到
C++，供后续 Core RPC 调度使用：

1. **行封装**：解析一行 `{ "id", "method", "params" }`；`method` 只接受
   `render.intent` 与 `frame.ack`；`params` 必须是 JSON 对象；一行必须是恰好一个
   完整 JSON 值，尾随垃圾或第二个值不会被吞掉。
2. **请求体校验/解码**：`RenderIntentV2`、`FrameAckV2`，规则对照 `parseRenderIntentV2` /
   `parseFrameAckV2`（必填、可选、`null`、未知字段、安全整数、枚举、坐标、`layers`、
   `adjustments` 不透明快照）。
3. **终态/租约编解码**：`render.terminal` 事件与 `FrameLeaseV2` 租约的严格解码和紧凑
   编码（[`terminal_codec.hpp`](include/captraw/rpc/terminal_codec.hpp)；见下文
   “render.terminal / FrameLeaseV2 编解码层”）。
4. **结果校验/编码**：`RenderIntentResultV2`（可选 `lensStatus` / `geometry` 为不透明
   对象）、`FrameAckResultV2`；紧凑单行 UTF-8 输出（无回车换行、无多余空白、无结尾
   `\n`），字符串由 nlohmann 转义，调用方文本不能注入字段。
5. **错误信封**：`encodeError(id, code, message)`，`id` 可为字符串、安全整数或
   `null`（请求缺少/带有非法 `id` 或无法解析时）。
6. **进程内分发**：`CoreRpcDispatcher::handleLine` / `handleDecoded` 把解码后的
   `render.intent` 交给 `IntentCoordinator::submitIntent`、把 `frame.ack` 交给
   `ackFrame`，并把协调器结果编码为 `RenderIntentResultV2` /
   `FrameAckResultV2` 或 `error` 信封（见下文“进程内分发层”）。

**不包含**：独立 Core 进程、OS stdin/stdout/管道/套接字绑定、自动重试或超时（库内有界
行封装与 `CoreJsonlConnection` 需宿主调用）；自动打开/关闭会话（调用方先通过
`dispatcher.coordinator().openSession` 管理）；真实渲染、像素编码、缓存文件、
`captraw://lease/<leaseId>`；`render.error` / `render.superseded` 事件的自动生成、投递
或 RPC 分发（编解码与 `decodeRenderEventV2` 已实现，见后文）；`render.terminal` 的事件
投递/超时/`submitTerminal` 的 JSON 自动分发；`shouldPublish` 事件发射；Shell、Electron、
`native/`。codec 本身只报告协议形状；`FrameAckV2` 形状合法但不对应现役租约时 dispatcher
返回 `acknowledged:false`，不是 RPC 错误。终态/租约编解码不接入 dispatcher，也不改变
`render.intent` / `frame.ack` 的现有分发行为。

## 文件

| 路径 | 作用 |
|---|---|
| `CMakeLists.txt` | 独立/子目录两用 CMake；静态库 `captraw_rpc`（别名 `captraw::rpc`，链接 `captraw_protocol`）、CTest `captraw_rpc_json_codec` / `captraw_rpc_core_dispatcher` / `captraw_rpc_json_hardening` / `captraw_rpc_terminal_codec` / `captraw_rpc_terminal_bridge` / `captraw_rpc_core_control_plane` / `captraw_rpc_jsonl_transport` / `captraw_rpc_render_event` / `captraw_rpc_core_jsonl_connection` / `captraw_rpc_stdio_probe`，另建探针可执行 `captraw_rpc_stdio_probe` |
| `include/captraw/rpc/json_codec.hpp` | 公共 API：枚举、`RenderIntentV2` / `RenderIntentResultV2` / `FrameAckV2` / `FrameAckResultV2`、`CodecResult<T>`、`CodecError`、`decode*`、`decodeRequestLine`、`encode*`、`toWire` |
| `include/captraw/rpc/jsonl_transport.hpp` | 有界 JSONL 行封装：`kDefaultMaxJsonLineBytes`（16 MiB）、`JsonlReadStatus`、`JsonlReadResult`、`JsonlLineReader`（LF 定界/CRLF 保留 CR/超长排空/EOF 尾行拒绝）、`writeJsonlLine` |
| `include/captraw/rpc/terminal_codec.hpp` | `render.terminal` / `FrameLeaseV2` / `render.error` / `render.superseded` 公共 API：新枚举与 `toWire`、`FrameLeaseV2` / `RenderTerminalV2` / `RenderErrorV2` / `RenderSupersededV2` / `RenderEventV2`、直方图/曲线/`trace` 类型、各 `decode*`/`encode*` 及 `decodeRenderEventV2` 聚合解码 |
| `include/captraw/rpc/terminal_bridge.hpp` | `TerminalEventBridge`、`TerminalLeaseLayout`、`TerminalEventMetadata`、`TerminalBridgeResult`：提交前预校验并接 `IntentCoordinator::submitTerminal` → `RenderTerminalV2`/JSON |
| `include/captraw/rpc/core_control_plane.hpp` | `CoreControlPlane`：会话 open/close、JSON 请求行 `handleLine`、`publishTerminal`、`expireLease`/`readLease`/`metrics`，持有 `IntentCoordinator` 与 dispatcher |
| `include/captraw/rpc/core_jsonl_connection.hpp` | `CoreJsonlConnection`、`JsonlConnectionStatus`、`JsonlStepResult`：可单步 `serveNextLine(accepted?)` + `writeEvent(eventLine)` 的流连接 |
| `include/captraw/rpc/core_dispatcher.hpp` | `CoreRpcDispatcher` 与可选 `AcceptedIntentResponse`：进程内 decode → `IntentCoordinator` → encode |
| `src/json_codec.cpp` | 实现：严格 JSON 解析、字段校验、安全整数/JS trim 判定、编码 |
| `src/jsonl_transport.cpp` | 实现：逐字节有界读行、超长 drain、EOF/IO 状态、单行写入拒绝裸 LF/CR |
| `src/terminal_codec.cpp` | 实现：terminal/lease 字段校验（与 TS `validateFrameLease` / terminal 分支同序）、JS trim/安全整数/有限非负数、直方图/曲线/`trace` 校验、紧凑编码（重建对象后用同一解码器复验） |
| `src/terminal_bridge.cpp` | 实现：布局数量/候选事件预编码、`submitTerminal`、Published 后以真实 `leaseId` 组装事件、错误不抛且不部分改变状态 |
| `src/core_control_plane.cpp` | 实现：聚合会话与请求分发、桥接发布与租约只读/超时 wrapper |
| `src/core_jsonl_connection.cpp` | 实现：单行读取→分发→写响应；超长→固定 parse_error 信封；截断/IO/EOF 不写不派发 |
| `src/core_dispatcher.cpp` | 进程内分发：intent Accepted/Stale/错误、ack 结果与错误映射 |
| `tests/json_codec_test.cpp` | CHECK 风格（无 gtest）对照测试，3603 checks |
| `tests/core_dispatcher_test.cpp` | 分发层 CHECK 测试，97 checks（会话需调用方先 open；terminal 由 coordinator 直接建租约） |
| `tests/json_codec_hardening_test.cpp` | 畸形 UTF-8/尾随 NUL/行首 BOM/深嵌套及错误信封可编码回归，40 checks |
| `tests/terminal_codec_test.cpp` | terminal/lease CHECK 对照测试（PROTOCOL-V2 四附件示例、全部枚举/兼容表、坏形状/边界、编码/转义/往返/非法编程入参），4712 checks |
| `tests/terminal_bridge_test.cpp` | 桥接 CHECK 测试：最小 fit、四附件、可选字段三态、76 个 `InvalidInput` 用例预校验不改状态/不耗 ID、协调器拒绝、取代/关闭/流隔离，4059 checks |
| `tests/core_control_plane_test.cpp` | 进程内闭环 CHECK 测试：真实 JSONL 行 intent/ack、上下文、publishTerminal eventLine、读租约字节、过期/关闭/错误不改状态，90 checks |
| `tests/jsonl_transport_test.cpp` | 有界读写/恢复、failbit-only IoError 与流上控制面闭环 CHECK 测试，99 checks |
| `tests/render_event_test.cpp` | `render.error`/`render.superseded`/聚合事件解码与编码 CHECK 测试：合法/可选/未知键/路径/边界/NaN/Inf/非法编程入参，705 checks |
| `tests/core_jsonl_connection_test.cpp` | 分步连接 CHECK 测试：intent/event/ack 写入、合法超长行拒绝与恢复、failbit-only IoError、截断/IO/EOF、写失败不回滚，65 checks |
| `tests/stdio_probe_check.cmake` + `tests/data/stdio_probe_input.jsonl` | 真正启动 `captraw_rpc_stdio_probe` 的 CTest 脚本：喂入 2 行 JSONL，断言退出码 0、stderr 空、必要响应片段、恰好 2 个 LF 且无 CR |
| `tools/core_stdio_probe.cpp` | 真实进程探针：`--session <id>`，绑定 OS stdin/stdout 到 `CoreJsonlConnection`；Windows 二进制 stdio；无渲染器/无终态事件/非产品 Core |
| `tools/core_terminal_probe.cpp` | 终态租约诊断宿主（`BUILD_TESTING`，目标 `captraw_rpc_terminal_probe`，无 CTest 注册）：`--session <id> --lease-dir <dir>`；对每个真实接受的 `render.intent` 调 `CoreControlPlane::publishTerminal` 发出合成 2×2 RGBA8 终态，写 `<leaseId>.bin` 后写事件行；真实 `frame.ack` acknowledged true 时删除文件；非渲染器/无产品像素 |
| `tests/test_support.hpp` | 极简 `CAPTRAW_CHECK` 计数宏 |
| `third_party/nlohmann/json.hpp` | 固定的 nlohmann/json v3.12.0 单头文件（MIT，未修改） |
| `third_party/nlohmann/LICENSE.MIT` | 上游 MIT 许可证原文 |
| `third_party/nlohmann/VERSION.md` | 版本、来源 URL、大小、SHA-256、许可证说明 |
| `README.md` | 本文 |

## 第三方依赖：nlohmann/json v3.12.0（MIT）

- 来源：<https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp>；
  另从 `raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp`
  交叉核对，两处 SHA-256 相同：
  `AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63`。
- 大小 953436 字节，文件头自带 `version 3.12.0` 与 `SPDX-License-Identifier: MIT`；
  许可证见 [`third_party/nlohmann/LICENSE.MIT`](third_party/nlohmann/LICENSE.MIT)，
  记录见 [`third_party/nlohmann/VERSION.md`](third_party/nlohmann/VERSION.md)。
- 只在 `captraw_rpc` 的 `SYSTEM PUBLIC` include 路径下以 `-external:I ... -external:W0`
  引入；不改 `native/`（它仍用 `find_package(nlohmann_json REQUIRED)`）。JSON 解析与
  转义由该库完成，本层不手写 JSON parser。

## 构建与测试（Windows MSVC 已验证）

要求 CMake ≥ 3.20、C++17、异常开启（MSVC 默认 `/EHsc`）；不调用 `find_package`、
不下载依赖。MSVC 编译选项 `/W4 /permissive- /utf-8`，其它编译器
`-Wall -Wextra -Wpedantic`；不启用 `/WX`。构建目录放在仓库树外（如 `%TEMP%` 下）并在
验证后清理。

在已执行 `vcvars64.bat` 的 x64 开发者环境中，从仓库根目录执行：

```sh
cmake -S core -B <独立构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <独立构建目录>
ctest --test-dir <独立构建目录> --output-on-failure -V
```

`core/CMakeLists.txt` 在 `protocol` 之后 `add_subdirectory(rpc)`，共注册 14 个 CTest：
`captraw_core_memory_smoke`（2308）、`captraw_protocol_stream_watermarks`（150）、
`captraw_protocol_lease_table`（393）、`captraw_protocol_intent_coordinator`（698）、
`captraw_rpc_json_codec`（3603）、`captraw_rpc_core_dispatcher`（97）、
`captraw_rpc_json_hardening`（40）、`captraw_rpc_terminal_codec`（4712）、
`captraw_rpc_terminal_bridge`（4059）、`captraw_rpc_core_control_plane`（90）、
`captraw_rpc_jsonl_transport`（99）、`captraw_rpc_render_event`（705）、
`captraw_rpc_core_jsonl_connection`（65）、`captraw_rpc_stdio_probe`（真实 OS 子进程
smoke，无 CAPTRAW_CHECK 计数）。

也可以独立配置 `core/rpc`（`if(NOT TARGET captraw_protocol)` 时会自动加入
`../protocol` 子目录），注册 13 个 CTest（无 memory smoke）：

```sh
cmake -S core/rpc -B <独立构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <独立构建目录>
ctest --test-dir <独立构建目录> --output-on-failure -V
```

### 2026-12-20 验证记录

- `core/` 根工程（`%TEMP%` 独立目录，`Release`）：构建成功，0 warnings；CTest **14/14**
  通过，0 failures；`captraw_core_memory_smoke` 2308、`captraw_protocol_stream_watermarks`
  150、`captraw_protocol_lease_table` 393、`captraw_protocol_intent_coordinator` 698、
  `captraw_rpc_json_codec` 3603、`captraw_rpc_core_dispatcher` 97、
  `captraw_rpc_json_hardening` 40、`captraw_rpc_terminal_codec` 4712、
  `captraw_rpc_terminal_bridge` 4059、`captraw_rpc_core_control_plane` 90、
  `captraw_rpc_jsonl_transport` 99、`captraw_rpc_render_event` 705、
  `captraw_rpc_core_jsonl_connection` 65 checks；合计 **17019 checks**。第 14 项
  `captraw_rpc_stdio_probe` 由 CTest 脚本真实启动子进程、喂入 2 行 fixture、断言退出码/
  stderr/响应片段/无 CR/2 个 LF，无 CAPTRAW_CHECK 计数。hardening 40 = 原 34 + 2 个
  overlong UTF-8 用例（+6）；dispatcher 97 为并行复审更新后的实测值。
- 独立 `core/rpc` 工程：预计 CTest **13/13**（14711 checks）；本轮 root 只重跑 `core/`
  根工程 14/14，未单独复跑独立工程。
- Clang-cl 23.1.7（MSVC 兼容模式）独立 `%TEMP%` Release 构建并 `ctest -V`：同样 **14/14**
  （含真实 stdio 探针）通过、**17019 checks / 0 failures**、0 warnings（删除
  `terminal_bridge_test.cpp` 中未使用的测试辅助函数后消除唯一的 unused-function 诊断）；
  未做 ASan 本轮复验。
- Linux：WSL2 Ubuntu x86_64（kernel `6.18.58.1-microsoft-standard-WSL2`）GCC 15.2.0
  （Ubuntu 15.2.0-16ubuntu1）、CMake 4.2.3、Ninja 1.13.2，在独立 `/tmp` 源外目录以
  `-G Ninja -DCMAKE_BUILD_TYPE=Release` 配置、`cmake --build --parallel 1` 构建、`ctest -V`：
  **14/14** 通过（含真实 stdio 探针）、**17019 checks / 0 failures**、0 warnings。WSL 中默认
  并行编译曾因内存限制杀死 `cc1plus`（环境资源，不是代码错误），单 job 构建成功；同时修复
   GCC `warn_unused_result`：`terminal_codec_test.cpp` 的 `parsesAsJson` 不再 `(void)` 丢弃
  `json::parse` 返回值。Core 库为静态/可执行，不涉及 `BUILD_SHARED_LIBS` 共享配置；ASan 见下条。
- Linux ASan+UBSan 组合构建（GCC 15，`-fsanitize=address,undefined -fno-omit-frame-pointer`）：
  **13/14 通过、无 sanitizer 报告**；唯一失败是 `captraw_core_memory_smoke` 故意请求
  `SIZE_MAX-1` 字节来验证 `AllocationFailed`，ASan 分配器在该请求处直接终止（不是源码
  bug）；普通/Linux Release 构建中该项通过。未把 ASan 声称为 14/14；完整记录见
  [LINUX-VERIFICATION](../../docs/LINUX-VERIFICATION.md)。
- 已验证环境：Windows x64 MSVC 14.44 + CMake 4.5.2 + Ninja、Clang-cl 23.1.7、
  WSL2 Ubuntu GCC 15.2.0 + CMake 4.2.3 + Ninja；构建目录与该轮临时日志已清理。
- CI：`.github/workflows/core-rpc.yml` 在 `core/**` 或该 workflow 的 push/PR/手工触发上，于
  `windows-latest` 与 `ubuntu-latest` 执行 `cmake -S core -B build/core -DCMAKE_BUILD_TYPE=Release`、
  `cmake --build ... --config Release --parallel`、`ctest --test-dir ... -C Release --output-on-failure`。
  本地已实跑 Windows MSVC/Clang 与 WSL Ubuntu GCC；GitHub Actions 上的该 workflow 仍未实际运行。

## 公共 API 摘要

头文件 `captraw/rpc/json_codec.hpp`，命名空间 `captraw::rpc`。错误一律以返回值表达，
不向调用方抛业务异常；编码器对协议非法的编程输入抛 `std::invalid_argument`；手构
字符串含非法 UTF-8 时 nlohmann `dump()` 可能抛 `nlohmann::json::type_error`（不转换）；
分配失败按 `std::bad_alloc` 传播。

```cpp
using CodecResult<T> = std::variant<T, CodecError>; // 恰好一个 T 或 CodecError

struct CodecError {
    CodecErrorCode code;   // ParseError / InvalidRequest / UnknownMethod
    std::string message;   // 英文诊断 "<path>: <reason>"，仅 code 稳定
    nlohmann::json id;     // 可回显的请求 id；未知/非法/直接 decode* 时为 null
};

CodecResult<RenderIntentV2> decodeRenderIntentV2(const nlohmann::json& params);
CodecResult<FrameAckV2> decodeFrameAckV2(const nlohmann::json& params);
CodecResult<RenderIntentResultV2> decodeRenderIntentResultV2(const nlohmann::json& result);
CodecResult<FrameAckResultV2> decodeFrameAckResultV2(const nlohmann::json& result);
CodecResult<DecodedRequestV2> decodeRequestLine(std::string_view line);

std::string encodeResult(const nlohmann::json& id, const nlohmann::json& result);
std::string encodeError(const nlohmann::json& id, std::string_view code, std::string_view message);
std::string encodeError(const nlohmann::json& id, CodecErrorCode code, std::string_view message);
std::string encodeError(const CodecError& error);
std::string encodeFrameAckResult(const nlohmann::json& id, std::string_view leaseId, bool acknowledged);
std::string encodeFrameAckResult(const nlohmann::json& id, const FrameAckResultV2& result);
std::string encodeRenderIntentResult(const nlohmann::json& id, const RenderIntentResultV2& result);

bool isValidRequestId(const nlohmann::json& value) noexcept;
std::string_view toWire(/* enum 与 protocol::StreamKind、RequestMethod */) noexcept;
constexpr RenderPriorityV2 defaultPriorityV2(protocol::StreamKind kind) noexcept; // fit->interactive, detail->detail
```

### 解码结果类型

- `RenderIntentV2`：`sessionId`、`generation`（`int64_t`）、`adjustments`
  （`nlohmann::json`，完整对象快照）、`artProfile?`、`view { kind, x, y, width, height }`、
  `displayColorSpace`、`outputPreview?`、`layers?`（每键 `std::optional<bool>`，区分
  省略与显式 `false`）、`maskId?`、`priority?`、`raw`（整个 `params` 的原始 JSON
  副本，调试/回传用）。`view.kind` 复用 `captraw::protocol::StreamKind`（`Fit`/`Detail`），
  可直接交给 `IntentCoordinator::submitIntent`。
  - `kind()` 返回 `view.kind`（导出的视图种类）。
  - `priority` 只保存显式值；`effectivePriority()` 返回显式值或推导默认值
    （`fit → Interactive`，`detail → Detail`）。`defaultPriorityV2(kind)` 是同一推导的
    自由函数；非法强转枚举值回退为 `Interactive`。
  - `view.kind == Fit` 时 `x/y/width/height` 无意义且固定为 0；`Detail` 时有效。
- `FrameAckV2`：`leaseId`、`sessionId`、`generation`、`raw`。
- `RenderIntentResultV2`：`sessionId`、`generation`、`artProfile`（可为空串）、
  `lensStatus?`、`geometry?`（均为 `std::optional<nlohmann::json>`，只要求是对象）。
- `FrameAckResultV2`：`leaseId`、`acknowledged`。
- `DecodedRequestV2`：`id`（已验证并原样保留的 JSON）、`payload`
  （`std::variant<RenderIntentV2, FrameAckV2>`）；`method()` 由 `payload` 推出，
  `RequestMethod::RenderIntent` / `FrameAck`，`toWire` 为 `"render.intent"` / `"frame.ack"`。

### 终态与租约 API（`terminal_codec.hpp`，命名空间 `captraw::rpc`）

```cpp
inline constexpr std::size_t kHistogramChannelsV2 = 3; // 每通道 256 箱
inline constexpr std::size_t kHistogramBinsV2 = 256;

enum class FrameEncodingV2 { Rgba8, Rgba16floatLe }; // "rgba8" / "rgba16float-le"
enum class FrameColorSpaceV2 { Srgb, DisplayP3, DisplayP3Linear, Rec709Linear };
// protocol::StreamKind (fit/detail)、protocol::LeaseRole (base/mask/luminance/linear) 复用 protocol/common.hpp
std::string_view toWire(FrameEncodingV2) noexcept;   // 同类重载还有 FrameColorSpaceV2、protocol::LeaseRole
constexpr std::uint32_t frameBytesPerPixel(FrameEncodingV2) noexcept; // 4 / 8；越界强转得 0
bool isFrameColorSpaceCompatible(FrameEncodingV2, FrameColorSpaceV2) noexcept;

using HistogramV2 = std::vector<std::vector<std::int64_t>>;  // [3][256] 非负安全整数计数
using CurveHistogramV2 = std::optional<std::vector<double>>; // 内层 nullopt = 显式 JSON null
using PreviewTraceV2 = std::map<std::string, double>;        // 指标名 -> 有限非负 JS number

struct FrameLeaseV2 {
    std::string leaseId, sessionId;
    std::int64_t generation, x, y, width, height, rowBytes;
    protocol::StreamKind kind; protocol::LeaseRole role;
    FrameEncodingV2 encoding; FrameColorSpaceV2 colorSpace;
    std::optional<std::string> maskId;
    std::optional<OutputPreviewColorSpaceV2> outputProfile;
    std::optional<HistogramV2> histogram;
    nlohmann::json raw; // 解码时的整个对象；编码忽略
};

struct RenderTerminalV2 {
    std::string sessionId, jobId;
    std::int64_t generation, fullWidth, fullHeight;
    protocol::StreamKind kind;
    std::vector<FrameLeaseV2> leases;
    std::optional<double> elapsedMs;
    std::optional<CurveHistogramV2> curveHistogram; // 外层 nullopt = 省略；内层 nullopt = null
    std::optional<PreviewTraceV2> trace;
    nlohmann::json raw; // 解码时的整个对象；编码忽略
};

CodecResult<FrameLeaseV2> decodeFrameLeaseV2(const nlohmann::json& value);
CodecResult<RenderTerminalV2> decodeRenderTerminalV2(const nlohmann::json& value);
CodecResult<RenderTerminalV2> decodeRenderTerminalEvent(const nlohmann::json& value); // 别名
std::string encodeFrameLeaseV2(const FrameLeaseV2& lease);
std::string encodeRenderTerminalV2(const RenderTerminalV2& event);
std::string encodeRenderTerminalEvent(const RenderTerminalV2& event); // 别名
```

- 两个结构都有 `nlohmann::json raw`：解码时保存整个输入对象；编码只读类型化字段、忽略
  `raw` 并重建对象。
- 可选字段用 `std::optional` 表示省略；显式 `null` 除 `curveHistogram` 外一律拒绝。
  `RenderTerminalV2::curveHistogram` 是 `std::optional<CurveHistogramV2>`：外层 `nullopt`
  = 字段省略；外层 engaged 且内层 `nullopt` = 显式 `null`；内层 vector = 数组（空数组合法）。
  `elapsedMs`、`curveHistogram` 样本、`trace` 指标按 JS Number 存为 `double`，所以 JSON
  整数 `30` 往返后为 `30.0`（数值等价，不是字节等价）。
- 解码失败统一返回 `CodecError{InvalidRequest, "<路径>: <英文原因>", id=null}`，不抛业务
  异常；编码器重建 JSON 后调用同一解码器复验，非法编程入参抛 `std::invalid_argument`
  （消息前缀 `encodeFrameLeaseV2: ` / `encodeRenderTerminalV2: `，随后是解码器路径诊断）。

## 字段校验表

“非空字符串”均指 **JS `String.prototype.trim()` 后仍非空**（见下文与 TS 对照）；
值本身从不 trim/归一化，原样保存。可选字段只能省略，显式 `null` 一律拒绝。除
`adjustments` 外，对象出现任何未列出的键（含拼错键、v1 旧键、像素/字段夹带）都拒绝。

### 行封装 `{ "id", "method", "params" }`

| 字段 | 规则 | 违反时 |
|---|---|---|
| 整行 | 恰好一个完整 JSON 值；语法错误、空行/纯空白、尾随垃圾、第二个 JSON 值、注释、单引号、尾逗号 | `parse_error`，`id:null` |
| 根 | 必须是 JSON 对象 | `invalid_request`，`id:null` |
| `id` | 必填；JSON 字符串（任意字符串，含空串）或安全整数 `[-(2^53-1), 2^53-1]`（整数值浮点如 `1.0`、`1e3` 也接受）；分数、`null`、布尔、数组、对象、越界数字拒绝 | `invalid_request`，诊断 `request.id`，错误 `id:null` |
| 键集合 | 只允许 `id`、`method`、`params`（`jsonrpc` 等额外键拒绝） | `invalid_request`，回显合法 `id` |
| `method` | 必填、字符串；只接受 `render.intent`、`frame.ack`；缺失/非字符串 → `invalid_request`；其他字符串（含空串、大小写/带空格变体）→ `unknown_method` | 回显合法 `id` |
| `params` | 必填、JSON 对象 | `invalid_request`，回显合法 `id` |
| `params` 内容 | 按 `method` 交给 `RenderIntentV2` / `FrameAckV2` 校验 | `invalid_request`，回显合法 `id` |

校验顺序固定：解析 → 根对象 → `id` 存在且合法 → 信封键集合 → `method`
存在/类型/是否已知 → `params` 存在且为对象 → 请求体字段（未知键优先于必填字段）。
因此未知方法即使 `params` 缺失/非对象也报 `unknown_method`。

### `RenderIntentV2`（`params`，路径根 `render.intent`）

| 字段 | 必填 | 规则 |
|---|---|---|
| `sessionId` | 是 | 非空字符串（JS trim 后非空）；原样保存 |
| `generation` | 是 | 正安全整数 `1 .. 2^53-1`；拒绝 `0`、负数、小数、`2^53`、越界/溢出的整数或浮点、字符串、`null`、布尔等；JSON 整数值浮点（`7.0`、`1e3`）按 JS Number 语义接受 |
| `adjustments` | 是 | JSON 对象（非 `null`/数组/基本值）；不透明完整快照，任意键/嵌套/数组/数字原样保存在 `nlohmann::json` 中，未知键不剥离；`hdrEnabled` 等不在本层解释 |
| `artProfile` | 否 | 非空字符串 |
| `view` | 是 | JSON 对象，只允许 `kind` 或 `kind,x,y,width,height`，见下表 |
| `displayColorSpace` | 是 | 枚举：`srgb`、`display-p3`、`display-p3-linear`、`rec709-linear` |
| `outputPreview` | 否 | 枚举：`srgb`、`adobe-rgb`、`prophoto-rgb`、`display-p3`、`rec2020` |
| `layers` | 否 | JSON 对象，只允许 `mask`、`luminance`、`sampling`；每键若出现必须是布尔（`null`/数字/字符串拒绝）；缺失与 `false` 都表示不请求该层，但解码结果用 `std::optional<bool>` 保留区别；`sampling` 只切换取样模式 |
| `maskId` | 否 | 非空字符串 |
| `priority` | 否 | 枚举：`interactive`、`detail`、`background`；省略时用 `effectivePriority()` 推导（`fit → interactive`，`detail → detail`） |

`view`（路径根 `render.intent.view`）：

| `kind` | 允许的键 | 约束 |
|---|---|---|
| `fit` | 仅 `kind` | 带 `x/y/width/height` 或任何其他键都拒绝（如 `render.intent.view.x`） |
| `detail` | `kind,x,y,width,height`（五个都必填） | `x`、`y`：非负安全整数 `0 .. 2^53-1`；`width`、`height`：正安全整数 `1 .. 2^53-1`；`0`、负数、小数、`NaN`/`Infinity`（仅内存构造可产生）、`2^53`、字符串、`null` 拒绝；只做局部校验，不检查是否超出原图边界（由 Core 按完整画布校验/裁剪） |
| 其他/缺失/非字符串 | — | `render.intent.view.kind` 拒绝 |

字段校验顺序与 TS `parseRenderIntentV2` 一致：未知键 → `sessionId` → `generation` →
`adjustments` → `artProfile` → `view` → `displayColorSpace` → `outputPreview` →
`layers` → `maskId` → `priority`。

### `FrameAckV2`（`params`，路径根 `frame.ack`）

| 字段 | 必填 | 规则 |
|---|---|---|
| `leaseId` | 是 | 非空字符串（JS trim 后非空），原样保存 |
| `sessionId` | 是 | 非空字符串（JS trim 后非空），原样保存 |
| `generation` | 是 | 正安全整数 `1 .. 2^53-1` |

只允许恰好这三个键：缺字段、空/空白 ID、非法 `generation`、任何额外/旧字段
（如 `revision`、`frameId`、`pixels`、`data`、`bytes`、`base64`、`url`、`extra`）
均返回 `invalid_request`。**形状合法的 ack 即使 `leaseId`/`sessionId`/`generation`
不对应任何现役租约也解码成功**——租约查找与 `acknowledged:false` 属于
`IntentCoordinator::ackFrame`，不是编解码错误。

### `RenderIntentResultV2`（`result`，路径根 `render.intent.result`）

| 字段 | 必填 | 规则 |
|---|---|---|
| `sessionId` | 是 | 非空字符串（JS trim 后非空） |
| `generation` | 是 | 正安全整数 |
| `artProfile` | 是 | 任意字符串（**允许空串/纯空白**，按 v1 原值保留；与其它 ID 不同） |
| `lensStatus` | 否 | 若出现必须是 JSON 对象；内部 v1 字段不校验、不重写，原样保留 |
| `geometry` | 否 | 同上 |

只允许这五个键（`lease`、`leases`、`pixels`、`extra` 等拒绝）。
`encodeRenderIntentResult` 在编码前重复校验这些约束，`nullopt` 的可选字段不输出；
`lensStatus`/`geometry` 原样嵌入。

### `FrameAckResultV2`（`result`，路径根 `frame.ack.result`）

只允许 `leaseId`（非空字符串，JS trim 后非空）与 `acknowledged`（布尔），两个都必填。
编码函数 `encodeFrameAckResult(id, leaseId, acknowledged)` 校验 `id`、`leaseId` 后输出
`{"id":...,"result":{"leaseId":...,"acknowledged":true|false}}`。

## 错误码与错误信封

| `CodecErrorCode` | 线字符串 | 触发条件 |
|---|---|---|
| `ParseError` | `parse_error` | 行不是恰好一个完整合法 JSON 值（语法错误、空/纯空白、尾随垃圾、第二个 JSON 值、数字字面量超出 IEEE-754 double 导致 nlohmann 解析溢出如 `1e309`） |
| `InvalidRequest` | `invalid_request` | JSON 合法但信封/参数/结果形状非法；或直接 `decode*` 失败 |
| `UnknownMethod` | `unknown_method` | `method` 是合法字符串但不是 `render.intent`/`frame.ack` |

- 这三个是**编解码层**稳定错误码；请求体（`render.intent` / `frame.ack`）校验失败统一为
  `invalid_request`，`message` 以 TS 同名路径开头（如 `render.intent.view.x: ...`）。
  业务层错误（`stale_generation`、`lease_not_found`、`lease_expired`、
  `lease_io_error` 等）不在本层产生；调用方用 `encodeError(id, std::string_view code,
  std::string_view message)` 传入任意非空 `code`（仅码值稳定，`message` 为诊断文本）。
- 错误信封格式：`{"id":<id>,"error":{"code":<code>,"message":<message>}}`。`id` 回显规则：
  - 信封与 `id` 合法：原样回显（字符串/安全整数，经 JSON 再转义，原值不改）。
  - `id` 缺失或类型/范围非法：错误中的 `id` 为 `null`（`CodecError.id` 亦为 null）。
  - `parse_error`/根非对象：尚无可用 `id`，为 `null`。
  - `DecodedRequestV2` 成功时 `id` 即原值（`nlohmann::json`，整数/字符串原型保留）。
- `encodeError` 的 `id` 允许字符串、安全整数或 `null`；`code`/`message` 必须是非空
  （JS trim 后非空）字符串，否则抛 `std::invalid_argument`。`encodeError(const
  CodecError&)` 使用该错误的 `id`/枚举码/诊断消息。
- 成功信封：`encodeResult(id, result)` 输出 `{"id":...,"result":...}`（`id` 必须是
  字符串或安全整数，不可是 `null`）；`encodeFrameAckResult`、`encodeRenderIntentResult`
  在此基础上校验 `result`。

编码输出：nlohmann `dump()` 的紧凑形式（无缩进、无空格、无尾随 `\n`），信封按
`id` 在前构建；除该顺序外对象成员顺序不构成线契约（`nlohmann::json` 对象按 key 排序，
见下）。字符串中的引号、反斜线、控制字符（含 `\n`/`\r`/`\t`）统一转义，输出必为单行；
非 ASCII 文本按 UTF-8 原样输出。

## render.terminal / FrameLeaseV2 编解码层（`terminal_codec.hpp`）

头文件 `captraw/rpc/terminal_codec.hpp`，实现 `src/terminal_codec.cpp`。纯内存值编解码，
不读写文件、不发放/回收租约、不调用 `IntentCoordinator`、不投递事件、不设超时。规则以
`packages/contracts/render-v2.ts` 的 `validateFrameLease` / `validateHistogram` /
`validateTrace` / `validateCurveHistogram` 与 `parseRenderEventV2` 的 terminal 分支为准
（已逐条核对，与 PROTOCOL-V2 一致，未发现文档/TS 冲突）。

### 解码路径根与别名

- `decodeFrameLeaseV2(value)`：独立租约，路径根 `frame.lease`（与 TS `parseFrameLeaseV2` 一致）。
- `decodeRenderTerminalV2(value)` / `decodeRenderTerminalEvent(value)`：同一实现的别名；
  路径根 `render.terminal`，内嵌租约 `render.terminal.leases[i]`，直方图
  `render.terminal.leases[i].histogram[c][b]`，`trace` 指标 `render.terminal.trace.<key>`。
- `decodeRenderErrorV2` / `decodeRenderSupersededV2` 分别以 `render.error` / `render.superseded` 为根；通用 `decodeRenderEventV2` 以 `render.event` 为根并按 `event` 分派到三种专用解码器。`render.error` / `render.superseded` 的字段与编码见本文后续章节。
- 解码器接受 `nlohmann::json` 值；文本解析/行封装仍由调用方或 `decodeRequestLine` 负责。

### `render.terminal` 字段

| 字段 | 必填 | 规则（违反 → `invalid_request`，路径为 `render.terminal.<字段>` / 子路径） |
|---|---|---|
| `event` | 是 | 必须为字符串 `"render.terminal"`（大小写/空白变体、缺失、null 均拒绝，路径 `.event`）；在未知键检查之前判定 |
| `sessionId` | 是 | JS trim 后非空的字符串；原样保存；必须与每个 lease 的 `sessionId` 相同（否则 `leases[i].sessionId`） |
| `generation` | 是 | 正安全整数 `1..2^53-1`（整数值浮点如 `7.0`/`1e3` 接受；`0`/`-0`、负数、小数、`2^53`、越界整数、NaN/±Inf、字符串/null/布尔拒绝）；与每个 lease 一致（否则 `leases[i].generation`） |
| `jobId` | 是 | JS trim 后非空的字符串；原样保存 |
| `kind` | 是 | 仅 `fit` / `detail`；与每个 lease 一致（否则 `leases[i].kind`） |
| `fullWidth`、`fullHeight` | 是 | 正安全整数；只做局部校验，不做原图边界/裁切计算 |
| `leases` | 是 | 非空 JSON 数组；每项是 `FrameLeaseV2`；**恰好一个 `role=base`**；`mask`/`luminance`/`linear` 各至多一个；顺序不强制，解码后保留原顺序 |
| `elapsedMs` | 否 | 有限非负 number（任意 JSON 数值类型按 double 判定；`-0` 接受，负值、NaN、±Inf、字符串、null、布尔、容器拒绝） |
| `curveHistogram` | 否 | `null`、或有限非负 number 的 JSON 数组（无长度上限，空数组合法）；成员非法报 `.curveHistogram[i]`；省略与 `null` 在结构中可区分 |
| `trace` | 否 | JSON 对象，每个值必须是有限非负 number；键名开放（空键、含点号/引号/换行/Unicode 键均可），空对象合法；非法值报 `render.terminal.trace.<key>`；显式 `null`/数组/标量拒绝 |

只允许上表 11 个键；`lease`（单数）、`pixels`、`data`、`bytes`、`url`、`revision`、`extra`
等任何额外键 → `render.terminal.<key>`。字段校验顺序同 TS：对象 → `event` → 未知键 →
`sessionId` → `generation` → `jobId` → `kind` → `fullWidth` → `fullHeight` → `leases`
（逐项：租约自身校验 → 与事件身份一致 → base/重复角色）→ `elapsedMs` →
`curveHistogram` → `trace`。数组形状（非数组/空）报 `render.terminal.leases`；非对象
根报 `render.terminal`；缺 base 报 `render.terminal.leases`；多 base 或重复
mask/luminance/linear 报对应 `render.terminal.leases[i].role`。

### `FrameLeaseV2` 字段

| 字段 | 必填 | 规则（独立解码路径根 `frame.lease`；终态内为 `render.terminal.leases[i]`） |
|---|---|---|
| `leaseId`、`sessionId` | 是 | JS trim 后非空的字符串；原样保存 |
| `generation` | 是 | 正安全整数 `1..2^53-1` |
| `kind` | 是 | `fit` / `detail` |
| `role` | 是 | `base` / `mask` / `luminance` / `linear`；未知/大小写变体拒绝 |
| `x`、`y` | 是 | 非负安全整数 `0..2^53-1`（`-0`/`0.0` 接受，负值/小数/越界拒绝） |
| `width`、`height` | 是 | 正安全整数 `1..2^53-1` |
| `encoding` | 是 | `rgba8`（4 字节/像素）或 `rgba16float-le`（8 字节/像素）；`png` 等拒绝 |
| `colorSpace` | 是 | `srgb` / `display-p3` / `display-p3-linear` / `rec709-linear`，且必须与 `encoding` 兼容：`rgba8 → srgb`；`rgba16float-le → display-p3 / display-p3-linear / rec709-linear`；不兼容报 `.colorSpace` |
| `rowBytes` | 是 | 正安全整数；必须 `== width × 每像素字节数`（紧密排列）；`width × bpp` 或 `rowBytes × height` 超出安全整数范围分别报 `.width` / `.height`（使用整数除法规避溢出，不产生 UB） |
| `maskId` | 否 | 仅 `role=mask` 允许（其他角色携带 → `.maskId`，即使为空也先报角色错）；必须是 JS trim 后非空字符串；显式 `null` 拒绝 |
| `outputProfile` | 否 | 仅 `role=linear` 允许；枚举 `srgb` / `adobe-rgb` / `prophoto-rgb` / `display-p3` / `rec2020`；其他角色/null/非法枚举拒绝（`.outputProfile`） |
| `histogram` | 否 | 恰好 3 个通道（R、G、B）的数组，每通道恰好 256 个分箱；每个计数是非负安全整数 `0..2^53-1`（整数值浮点/`-0` 接受，负数/小数/`2^53`/NaN/Inf/非数字拒绝）；通道数/分箱数/计数错误分别报 `.histogram` / `.histogram[c]` / `.histogram[c][b]`；任何角色均可带（与 TS 一致） |

只允许上表 15 个键；额外键（含 `pixels`、`pixelData`、`data`、`bytes`、`buffer`、
`base64`、`url`、`imageUrl`、`extra`）→ `<leasePath>.<key>`。租约校验顺序同 TS：
对象 → 未知键 → `leaseId` → `sessionId` → `generation` → `kind` → `role` → `x` → `y` →
`width` → `height` → `encoding` → `colorSpace` → 编码/色彩兼容 → `rowBytes` →
`width × bpp` 安全 → 紧密 rowBytes → `rowBytes × height` 安全 → `maskId`（角色→非空）→
`outputProfile`（角色→枚举）→ `histogram`。终态内先做完整租约校验，再比对其
`sessionId`/`generation`/`kind` 与事件一致，最后做 base 唯一性/其他角色去重。

### 编码约定

- 输出紧凑单行 UTF-8 JSON：无缩进、无结构空白、无结尾 `\n`；键名严格为契约名，成员顺序
  是 nlohmann 的字典序（如 `curveHistogram, elapsedMs, event, …`），不属于线契约，比较时
  按解析后的 JSON/结构断言。字符串（含引号、反斜线、换行、回车、制表符、Unicode）全部
  由 `nlohmann::json::dump()` 转义，调用方文本不能注入字段或换行。
- 编码对象由类型化字段重建，`raw` 被忽略：`FrameLeaseV2` 输出 `leaseId, sessionId,
  generation, kind, role, x, y, width, height, rowBytes, encoding, colorSpace`，有值时才输出
  `maskId`/`outputProfile`/`histogram`；`RenderTerminalV2` 固定输出 `event, sessionId,
  generation, jobId, kind, fullWidth, fullHeight, leases`，可选字段仅在 engaged 时输出。
- 可选字段：`nullopt` 省略；`curveHistogram` 外层 engaged、内层 `nullopt` 输出
  `"curveHistogram":null`；内层空 vector 输出 `[]`；`trace` 的 engaged 空 map 输出 `{}`。
  因而解码→编码→再解码保留省略/`null`/`[]`/`{}` 的区别，且再次编码得到同一字符串。
- 编码前用同一解码器复验重建出的 JSON：非法枚举强转（越界值映射为空字符串线值后触发
  校验）、缺 base/多 base/重复角色、事件-租约身份不一致、横向/纵向溢出、`rowBytes`
  不匹配、`maskId`/`outputProfile` 误用、直方图形状/计数、`elapsedMs`/`curveHistogram`/
  `trace` 的 NaN/±Inf/负数，均抛 `std::invalid_argument` 并附带 `render.terminal...` 或
  `frame.lease...` 路径。空/纯空白 ID、负几何、超安全整数等同样抛出。
- 整数原样输出为 JSON 整数；`elapsedMs`/曲线样本/`trace` 指标按 double 输出（如 `30.0`）。
  字符串不裁剪、不归一化（前后空白原样保留）；无效 UTF-8 的手构 C++ 字符串与现有编码器
  一样由 nlohmann 在 `dump()` 阶段拒绝（抛 nlohmann 异常），不属于协议合法输入。

### 与 TS / PROTOCOL-V2 的对照

| 规则 | TS / 文档 | C++ 实现 |
|---|---|---|
| 字段集合、必填/可选、`null`、枚举、兼容表、安全整数、溢出、role 规则、直方图、`elapsedMs`、`curveHistogram`、`trace` | `validateFrameLease` 等函数与 terminal 分支 | 逐条一致（已对照）；无额外放宽 |
| 路径与诊断 | 路径 `frame.lease.*`、`render.terminal.*` / `render.terminal.leases[i].*`；中文诊断 | 相同路径前缀；英文诊断；直接解码器 `id` 恒为 null |
| 专用 terminal 解码器的根路径 | 通用 `parseRenderEventV2` 在根/非对象/未知事件时路径为 `render.event`，选中 terminal 后才用 `render.terminal` | `decodeRenderTerminalV2` 只接受 terminal，因此非对象报 `render.terminal`，缺失/非 `"render.terminal"` 的 `event` 报 `render.terminal.event`（而非 `render.event.event`）；其余字段路径相同 |
| 未知键诊断选择 | `onlyKeys` 按对象自有键插入顺序取第一个未知键 | nlohmann 对象按键字典序迭代，取第一个未知键；均拒绝，仅报出的键名可能不同 |
| 非空字符串 | `value.trim().length > 0` | 与 `json_codec` 相同的 ECMAScript `trim()` 空白集合（U+0009–000D、U+0020、U+00A0、U+1680、U+2000–200A、U+2028、U+2029、U+202F、U+205F、U+3000、U+FEFF）；U+200B 视为内容；不裁剪保存值 |
| 数字 | JS `Number`；`Number.isSafeInteger`、`Number.isFinite`、`< 0` | 整数值浮点（`7.0`/`1e3`）接受；`2^53`、越界整数/浮点、NaN/±Inf 拒绝；`-0` 对 `x`/`y`/`elapsedMs`/曲线/trace/计数按 JS 语义接受；手构 nlohmann NaN/Inf 也拒绝 |
| 整数/浮点表示 | 单一 Number 类型 | 结构中整数用 `int64_t`，非整数指标用 `double`；JSON 整数 `30` 编码为 `30.0`，数值比较/再解码等价 |
| `trace` | 开放键的有限非负 number 记录 | `std::map<std::string,double>`（键按字典序）；`raw` 保留原始对象（含 nlohmann 数值类型） |
| `raw` | TS 原样返回同一对象引用 | 解码结构保存完整对象拷贝；编码忽略 `raw` 并重建 |
| 文本解析边界 | TS 一般由 `JSON.parse` 产生值 | 本层只消费 nlohmann 值；`nlohmann::json::parse` 对尾随垃圾/第二值/注释/单引号/尾逗号/`NaN` 字面量报错，重复键后者生效（与 `JSON.parse` 同）；请求行的 UTF-8/NUL/BOM/深度限制与错误码见 `decodeRequestLine`（不在本头文件） |

未发现 TS 与 PROTOCOL-V2 在 terminal/租约校验上的冲突：`maskId` 仅 mask、`outputProfile`
仅 linear、`rgba8` 仅 `srgb`、`curveHistogram` 可 `null`、`trace` 空对象合法、直方图
3×256 非负安全整数、`elapsedMs` 有限非负均为 TS 实际规则。唯一行为层差异是上表的
专用 terminal 解码器根/事件错误路径与英文诊断/键顺序。

## 与 PROTOCOL-V2 / `render-v2.ts` 的对照与差异

| 规则 | TS / 文档 | C++ 实现 |
|---|---|---|
| 校验顺序与路径 | `parseRenderIntentV2` / `parseFrameAckV2` / `parseRenderIntentResultV2` / `parseFrameAckResultV2`，路径 `render.intent.*`、`frame.ack.*`、`render.intent.result.*`、`frame.ack.result.*` | 相同顺序、相同路径前缀；诊断文本为英文 ASCII（TS 为中文），仅 `code`/路径稳定 |
| 非空字符串 | `typeof === 'string' && value.trim().length > 0` | 实现 ECMAScript `trim()` 的空白集合：U+0009–U+000D、U+0020、U+00A0、U+1680、U+2000–U+200A、U+2028、U+2029、U+202F、U+205F、U+3000、U+FEFF；含至少一个其它码点才通过；不裁剪保存值。U+200B 不是 JS 空白，按内容接受。JSON 输入保证 UTF-8 合法 |
| `sessionId`/`maskId`/`leaseId` 与 `IntentCoordinator` | TS 用 Unicode `trim()`；`IntentCoordinator` 只拒 ASCII 六种空白（见 [`core/protocol/README.md`](../protocol/README.md)） | 编解码层先按 TS 规则拒绝所有 Unicode 空白-only 字符串；因 ASCII 空白 ⊆ JS 空白，**codec 接受的标识必能通过协调器**，而如 U+3000-only 会在此层 `invalid_request` 被拒，不会到达协调器。两侧都按原始字节保存，不归一化 |
| 安全整数 | `typeof === 'number' && Number.isSafeInteger && > 0`（generation）；非负/正变体用于坐标 | 对 `number_integer`/`number_unsigned`/`number_float` 分别判断，最终要求整数值的精确 double 落在 `[min, 2^53-1]` 后才转 `int64_t`；`7.0`/`1e3` 等整数值浮点接受，分数、`2^53`、超出 `int64`/`uint64` 的整数、`NaN`/`±Infinity`（仅手构 JSON 值可产生）拒绝；无 float→int 溢出 UB |
| 超大/极小数字字面量 | JS `JSON.parse("1e309")` 得到 `Infinity`，随后 TS 以 `invalid_request` 拒绝 | nlohmann 在解析时对超出 double 的字面量（如 `1e309`、`1e400`）抛 `parse_error`，本层映射为 `parse_error` + `id:null`。两者都拒绝请求，仅错误码不同；可表示的越界值（如 `1e308`、`2^64`）仍为 `invalid_request` 并回显 `id`。`NaN`/`Infinity`/注释/单引号/尾逗号等非 JSON 文本是 `parse_error` |
| 未知字段 | `onlyKeys`：除 `adjustments` 外任何未列出键拒绝（intent、view、layers、ack、结果） | 相同；诊断取第一个（按 key 排序）未知字段 |
| `adjustments` 不透明 | 返回同一对象引用，所有键（含未知键）原样保留 | 保存 `nlohmann::json` 深拷贝对象；所有键/值/嵌套结构完整保留；`raw` 另存整个 `params`。对象成员在 nlohmann 中按键排序（`std::map`），重复键按最后出现者生效（同 JS `JSON.parse`）；整数的 int/uint 区分可能比 JS double 更精确，但本层不解释、不丢值。对象键顺序不属于线契约 |
| `layers` | 可选布尔键；缺失与 `false` 均不请求 | `std::optional<bool>` 逐键保留省略/`false`/`true`；语义同文档 |
| `priority` | 省略时 `fit → interactive`、`detail → detail` | `priority` 只存显式值；`effectivePriority()` 返回显式或默认；`defaultPriorityV2` 导出 |
| `frame.ack` | 形状非法 → `invalid_request`；形状合法但非现役 → RPC 成功、`acknowledged:false` | 相同；codec 不查租约 |
| 行封装 | 文档：一行一个完整 JSON 对象，`{id,method,params}`；成功 `{id,result}`、失败 `{id,error:{code,message}}`；TS 不含信封解析 | 本层新增实现：严格只允许 `id/method/params` 三键；`id` 允许字符串或安全整数（参考 v1 的数值 `id` 与 v2 示例的字符串 `id`），缺失/非法时错误 `id` 为 `null`；未知方法码为 `unknown_method`。输入不含行终止 `\n`（由传输层剥离）；首尾仅 JSON 空白（含 CRLF 的 `\r`）被接受 |
| 成功编码 | TS 只有类型与 `parse*`；示例 `{"id":"ack-42","result":{...}}` | 本层提供 `encodeFrameAckResult` / `encodeRenderIntentResult` / `encodeResult`，紧凑单行；字段顺序不保证与示例一致，按解析后的 JSON 比较 |
| `RenderIntentResultV2` | `artProfile` 允许空串；`lensStatus`/`geometry` 仅要求对象 | 相同；`decodeRenderIntentResultV2` 与 `encodeRenderIntentResult` 都已实现 |
| 非 JSON 错误 | TS 的 `is*` 返回布尔、`parse*` 抛 `ProtocolValidationError` | C++ 返回 `CodecResult<T>`（`std::variant<T, CodecError>`）；无 `is*` 包装（`std::holds_alternative<T>` 即可判断） |

未发现 TS 与 PROTOCOL-V2 在上述校验语义上的冲突；已知解析层差异是 nlohmann 对非法
UTF-8 文本、孤立代理项转义与超出 double 范围的数字字面量在解析阶段报 `parse_error`：
JS `JSON.parse` 对孤立代理项可保留代理项后由 TS 视字段接受，对 `1e309` 先产生
`Infinity` 再由 TS 拒绝；本 C++ 传输边界统一更严格拒绝这些输入（fail-closed）。

## 进程内分发层（`CoreRpcDispatcher`）

头文件 `captraw/rpc/core_dispatcher.hpp`。`CoreRpcDispatcher` 持有外部的
`IntentCoordinator&`，提供 `handleLine(std::string_view)` 与
`handleDecoded(const DecodedRequestV2&, const AcceptedIntentResponse* = nullptr)`；
两者返回一条紧凑 JSON 应答字符串（无结尾 `\n`），不读 stdin、不写 stdout、不建线程。

- 解码/形状错误：把 codec 的 `CodecError` 交给 `encodeError(error)` 返回 error 信封
  （`id` 为合法原值或 null）；未知方法为 `unknown_method`。
- `render.intent`：调用
  `coordinator.submitIntent(intent.sessionId, intent.kind(), intent.generation)`。
  - `Accepted` → `RenderIntentResultV2`。结果中的 `sessionId`/`generation` 来自请求；
    调用方可用 `AcceptedIntentResponse` 提供渲染器产出的 `artProfile`（可选
    `lensStatus`/`geometry` 对象，必须为合法 UTF-8 且递归数值全部有限）。若未提供，
    返回**分发占位结果**：
    `artProfile` 回显请求的 `artProfile`（省略时为空串），不带可选对象；这不是渲染
    已完成的证明。调度优先级/完整快照由上层读取 `intent.effectivePriority()` 与
    `intent.adjustments`。
    候选成功应答在 `submitIntent` **之前**校验并预编码；上下文不是对象、含 NaN/Inf
    或非法 UTF-8 时返回 `internal_error` 信封且**不调用协调器**（不推进水位、不取消
    旧租约、不抛异常）；预编码成功后才提交 intent，Accepted 直接返回该预编码结果。
  - `Stale` → `error{code:"stale_generation", message:"render.intent.generation: ..."}`；
    不生成结果，不改水位。
  - 会话未打开/非法参数 → `invalid_request`；协调器分配失败 → `internal_error`
    （后两者为本实现扩展码；codec 已先验形状）。
- `frame.ack`：调用 `coordinator.ackFrame(FrameAck{...})`；无论
  `Acknowledged`、`IdentityMismatch`、tombstone 分类还是 `UnknownLease`，只要形状
  通过 codec，都返回 `{"leaseId":...,"acknowledged":<bool>}`（false 不是 RPC 错误）；
  `InvalidLeaseId/InvalidSessionId/InvalidGeneration` 若出现按 `invalid_request` 处理。
- 会话生命周期不由 dispatcher 自动管理：调用方先
  `dispatcher.coordinator().openSession(sessionId)` / `closeSession(...)`；dispatcher
  只路由 `render.intent` 与 `frame.ack`。`render.terminal` / `FrameLeaseV2` 的 JSON
  编解码已由 `terminal_codec.hpp` 提供，但 dispatcher 不发射/投递事件、不自动调用
  `submitTerminal`；真实像素渲染、传输循环和 Shell 仍是下一步。

## 下一步接入（本切片未实现）

1. 独立 Core 进程、OS stdin/stdout/管道/套接字绑定与阻塞/异步运行循环尚未交付；库层已有
   有界 `JsonlLineReader`/`writeJsonlLine` 与 `CoreControlPlane::handleLine`，可交给宿主
   循环使用。dispatcher/transport 自身不做超时。
2. 由 Core 会话/调度层负责打开/关闭会话，并把 accepted intent 交给真实渲染器；渲染器
   通过 `AcceptedIntentResponse` 提供 `artProfile/lensStatus/geometry`，之后用
   `TerminalEventBridge`/`CoreControlPlane::publishTerminal` 调用 `submitTerminal` 并按
   `TerminalResult.leases` 与调用者提供的区域/编码/色彩/直方图组装 `RenderTerminalV2`；
   目前没有真实渲染器、自动调度或 `submitTerminal` 的 JSON RPC 自动分发。
3. 真实事件投递/传输与超时、租约过期计时器、Shell/Electron 与 `native/` 接入均未在本
   目录实现；`render.error` / `render.superseded` 编解码已实现，但 `CoreControlPlane`
   尚未定义失败/被取代事件的自动发射策略（当前只能由调用者编码）。

## 测试覆盖（`tests/json_codec_test.cpp`，3603 checks）

- 常量与 `toWire`：协议 major、安全整数/`kMaxGeneration`、全部枚举线值、默认优先级。
- 意图：最小 fit、仅必填字段、全部可选字段的 detail、PROTOCOL-V2 两个完整意图示例；
  所有 `displayColorSpace` / `outputPreview` / `priority` 有效值；`kind()` 与
  `effectivePriority()`（fit/detail × 省略/三个显式值）；`layers` 各键省略/false/true
  组合；`adjustments` 非 object 拒绝与深度不透明保留（未知键、嵌套对象/数组、整数、
  uint64、浮点、负值、空键、点号键、引号/反斜线/换行转义、中文 UTF-8，dump 往返）。
- 意图非法：非对象根；未知顶层键（含 `exposure` 与未知键优先于缺必填）；必填缺失/
  `null`/错类型；空串与 14 种纯空白（ASCII、NBSP、全角空格、BOM、行/段分隔符、
  U+2000–200A、U+1680/202F/205F）；U+200B 与首尾带空白但有内容的原样保留；
  `artProfile`/`maskId` 同规则；`view` 非对象/未知 kind/缺字段/fit 带区域或其它键/
  detail 缺 x/y/width/height/负 x/y/零或负宽高/分数/NaN/Inf/`2^53`/字符串/null 等；
  `generation` 的 `0`、`-0`、负数、小数、`2^53`、越界整数（uint64/int64 边界）、
  `1e16`、`1e308`、字符串/null/布尔/数组/对象、手构 NaN/±Inf/±DBL_MAX。
- 行封装：PROTOCOL-V2 的 fit/detail 请求行、`frame.ack` 请求与两个应答示例逐字符串
  核对；无效 JSON（空、截断、单引号、裸键、尾逗号、`NaN`/`Infinity`、注释、字符串内
  原始换行）；11 种尾随垃圾/第二 JSON 值；前后空白与 CRLF 容错；非对象根；`id`
  缺失/`null`/布尔/小数/`2^53`/±越界/对象/数组 → `id:null`；合法 `id`（字符串、空串、
  数字 0/±1、±MAX_SAFE、`1.0`、`1e3`、带引号/中文转义）原样回显；额外信封键
  （`jsonrpc`/`extra`/`param`/`ID`/`result`）回显 id；`method` 缺失/非字符串 →
  `invalid_request`，6 种未知方法 → `unknown_method`；`params` 缺失或 6 种非对象；
  请求体错误（generation 0、未知键、空 leaseId、`pixels`）回显 id；三个完整行的全部
  截断前缀（含空前缀与完整行）调用 `decodeRequestLine` 不抛异常。
- `frame.ack`：有效、缺字段、`null`、错类型、空/空白 ID（含 Unicode 空白）、
  `generation` 边界（1、MAX_SAFE、`7.0`、`1e3` 接受；0、负数、1.5、`2^53`、`1e16`、
  uint64 溢出、字符串/null 拒绝）、旧/额外字段（`revision`、`frameId`、`pixels`、
  `data`、`bytes`、`base64`、`url`、`extra`）、形状合法但未知/不匹配租约仍成功。
- 结果与编码：`FrameAckResultV2` 解码合法/非法；ack 结果编码逐字符串精确断言
  （true/false、字符串/数字 id、类型化重载）、无换行/无空格、仅契约键、解析后往返；
  `RenderIntentResultV2` 文档完整示例、最小空 `artProfile`、不透明 `lensStatus`/
  `geometry` 保留与编码往返、字段缺失/类型/空白/未知键/`null`/数组/数字；编码对非法
  id/sessionId/generation/非对象可选字段抛 `std::invalid_argument`；非法 `id`/空
  `leaseId`/空 code 或 message 同样抛错。
- 错误信封：`encodeError` 基本/枚举/`CodecError` 重载、字符串/整数/空串/`null` id、
  紧凑单行；id、code、message 同时夹带引号、括号、换行、`\r`、`\t`、反斜线的注入
  用例解析后仅 `id`+`error{code,message}` 两键且原文本完整往返；UTF-8 中文消息保留。
- `encodeResult`：精确结构、解析往返、非法 id 抛错。

## 进程内分发测试覆盖（`tests/core_dispatcher_test.cpp`，97 checks）

- 非法 JSON → `parse_error` 且 id null；未知方法 → `unknown_method`；坏 intent/ack
  形状 → `invalid_request` 且 id 回显；这些错误不改会话/租约 metrics。
- 打开会话后 `render.intent` fit/detail 接受：回显请求 id、sessionId/generation，默认
  回显请求的 `artProfile`、无 lensStatus/geometry；用 `AcceptedIntentResponse` 覆盖
  artProfile 并携带不透明 `lensStatus`/`geometry`；同代/旧代返回 `stale_generation`
  不改水位；fit 与 detail 各自独立；未打开会话返回 `invalid_request`。
- `AcceptedIntentResponse` 的 `lensStatus` 为数组、`geometry` 含 NaN、`artProfile` 含
  非法 UTF-8 时 `handleDecoded` 返回 `internal_error`、不抛异常，旧水位/旧 live 租约
  /metrics 保持不变；随后用合法 context 接受新 generation 才取消旧代并返回 `Rendered`。
- 直接由协调器 `submitTerminal` 建立多附件 live 租约后，经 `frame.ack` JSON 行首次
  ack 为 true 并释放 payload/read NotFound；重复 ack、未知 lease、错误 generation
  均为 `acknowledged:false` 且保持其它 live 租约；接受更高 generation 后旧代 live 租约
  被取消，迟到 ack 返回 false；会话关闭后剩余租约被回收、迟到 ack 为 false；最终
  liveCount/liveBytes 归零。
- 这些测试经过实际 JSON 行编解码 + `IntentCoordinator`，但 terminal 由测试直接调用
  协调器建立，未经过 dispatcher 投递 `render.terminal`（其 JSON 编解码由独立的
  `terminal_codec` 测试覆盖，未接入 dispatcher），也没有真实像素/渲染。

## 畸形输入加固回归（`tests/json_codec_hardening_test.cpp`，40 checks）

- 解析前置检查拒绝非法 UTF-8（单独 `0xFF`、合法 JSON 后的截断 `0xC2`、代理项字节
  等），因此 `CodecError.message` 不再包含 nlohmann 异常文本中的非法字节，
  `encodeError(decodeRequestLine(bad))` 始终产生可被 `json::parse` 读取的
  `parse_error` 信封（id null）。
- 合法 ack JSON 后尾随裸 NUL（单独、`NUL+garbage`、`NUL+第二个 JSON 值`）均为
  `parse_error`，不再被 nlohmann 当作输入结束而静默接受。
- 行首 UTF-8 BOM（或仅 BOM）为 `parse_error`；合法无 BOM ack 仍解码成功。
- 结构嵌套深度上限 **256**（字符串与转义内的括号不计）：400 层数组和 10000 层数组
  均在任何 nlohmann 递归解析前转为 `parse_error`，避免栈溢出；256 上限是 CaptRAW
  传输安全约定，比 JS `JSON.parse` 更严格，正常协议对象远浅于该值。
- 2 个 overlong UTF-8 用例（原 34 → 40 checks）同样在解析前置检查中被拒绝为 `parse_error`。
- 修复前复审曾确认：`error.what()` 原样进入 message 会让 encodeError 再抛异常、尾随
  NUL 被接受、BOM 被跳过、深嵌套可致栈溢出。对应仓库根 [RPC-JSON-CODEC-REVIEW.md](../../docs/RPC-JSON-CODEC-REVIEW.md) 的 F1/F2/F3/R1；本次修复后 root 实跑
  core **8/8、12001 checks**。

## 终态/租约编解码测试覆盖（`tests/terminal_codec_test.cpp`，4712 checks）

- PROTOCOL-V2 四附件 terminal 示例逐字符串嵌入测试并核对（`base` 浮点 P3 + `mask` 带
  `maskId` + `luminance` + `linear` 带 `outputProfile`、`elapsedMs`/`curveHistogram`/
  `trace`）：解码全字段、每个内嵌租约也可独立解码、编码紧凑单行、解析后 JSON 结构等价、
  再次编码字节相同、键集合恰为契约字段、别名结果一致。
- 最小 base fit terminal 的精确紧凑编码字符串、省略可选字段、四附件可选组合（
  base+mask/luminance/linear 各子集、无 `maskId` 的 mask、无 `outputProfile` 的 linear、
  各角色携带 `histogram`）、base 不在首位时的顺序保留、带首尾空白/U+200B 的 ID 原样保留。
- 全部枚举与合法组合：`frameBytesPerPixel`、全部 `toWire`、`rgba8+srgb`、
  `rgba16float-le+display-p3/display-p3-linear/rec709-linear`、五个 `outputProfile`、
  `fit/detail`、四种 role；所有不合法枚举值/大小写/空白变体/类型/不兼容组合被拒且路径正确。
- 坏形状：非对象根、未知顶层/租约键（`pixels`/`data`/`bytes`/`buffer`/`base64`/`url`/
  `lease`/`extra` 等）、缺必填、显式 `null`、错类型、空/纯空白 ID（25 个 JS trim 单码点
  空白 + 空串 + 组合）、`generation`/坐标/尺寸/`rowBytes` 的 `0`、负、小数、NaN/±Inf、
  `2^53`、越界整数与字符串、`fullWidth/fullHeight` 边界、`leases` 非数组/空/坏元素、
  `maskId` 仅 mask 且非空、`outputProfile` 仅 linear 且枚举、未知 role、重复 base/mask/
  luminance/linear、缺 base、事件与租约的 `sessionId`/`generation`/`kind` 不一致及所有
  role 索引路径。
- 溢出边界：`width × bytesPerPixel` 与 `rowBytes × height` 恰在 `2^53` 处拒绝（包括
  `rowBytes` 本身合法的情形），最大合法宽/行字节数（`2^51-1` 宽 rgba8、`2^50-1` 宽
  rgba16float-le）接受；校验顺序（几何先于编码、租约自身先于身份/重复角色、未知键先于
  缺字段）。
- 直方图：全零/循环模式/3×256 最大计数；通道数 0/2/4、每通道 255/256/257 箱、非数组
  通道、负/小数/NaN/±Inf/`2^53`/字符串/null/布尔/容器/uint64 越界计数；错误路径
  `.histogram` / `.histogram[c]` / `.histogram[c][b]`；整数值浮点与 `-0` 计数接受。
- `elapsedMs`：`0`、`-0`、小数、`1e-300`、`1e308`、`MAX_SAFE`、uint64 最大值接受且
  往返保持 double；负值/NaN/±Inf/字符串/null/布尔/容器拒绝；省略与 `0` 区分。
- `curveHistogram`：显式 `null`、省略、`[]` 三态可区分且编码往返一致；数值/负数/NaN/
  Inf/非数字成员/非数组拒绝并报索引路径；5000 项长数组无长度限制验证；`trace`：空对象、
  标准 7 个指标、空键/含点号/含引号换行 Unicode 键、整数值指标、uint64/极小值；负值/
  NaN/±Inf/字符串/null/布尔/容器与非对象 `trace` 拒绝，路径 `render.terminal.trace.<key>`。
- 文本边界（用 `nlohmann::json::parse` 验证）：重复键后者生效（generation/leaseId/
  trace 指标/role）、首尾空白容错、尾随垃圾/第二值/截断/注释/单引号/尾逗号/`NaN` 字面量
  解析失败。
- 编码：紧凑无换行/无结构空白、精确键集合、字段值、转义注入（引号/反斜线/换行/回车/
  制表符/中文/伪事件片段）后仍单行且解析仅含契约键并完整往返、`trace` 特殊键转义、
  `raw` 被忽略、手构结构体（含 `null`/空数组/空对象/最大计数直方图）编码往返。
- 非法编程入参全部抛 `std::invalid_argument`（消息含解码器路径）：空/纯空白 ID、越界/
  非枚举强转（`StreamKind`/`LeaseRole`/`FrameEncodingV2`/`FrameColorSpaceV2`/
  `OutputPreviewColorSpaceV2`）、缺/多 base、重复附件、身份不一致、`maskId`/
  `outputProfile` 误用、几何/行字节溢出与不匹配、直方图形状/计数、`elapsedMs`/
  `curveHistogram`/`trace` 负值/NaN/±Inf；合法的 `-0`、`null`、空数组/对象、最大计数
  直方图不误抛，独立 `encodeFrameLeaseV2` 同样覆盖。
- 3×256 满尺寸直方图（含 `MAX_SAFE` 计数）做 3 轮编码/解码/再编码 sanity（不作性能基准）。

## 终态桥接层（`TerminalEventBridge`，`tests/terminal_bridge_test.cpp`，4059 checks）

头文件 `captraw/rpc/terminal_bridge.hpp`，实现 `src/terminal_bridge.cpp`。`TerminalEventBridge::publish(coordinator, submission, layouts, metadata)` 静态无状态地把 `IntentCoordinator::submitTerminal` 的租约结果与调用者准备的租约布局连接起来：

- `TerminalLeaseLayout` 按 `TerminalSubmission.attachments` 顺序给出 `x/y/width/height/rowBytes/encoding/colorSpace` 与可选 `histogram`/`outputProfile`；role/maskId 来自 attachment，leaseId/sessionId/generation/kind 来自协调器结果或 submission。
- `TerminalEventMetadata`：`jobId`、`fullWidth`、`fullHeight`、可选 `elapsedMs`、`curveHistogram`（沿用三态）与 `trace`。
- `TerminalBridgeStatus`：`Published`、`InvalidInput`、`CoordinatorRejected`、`InternalError`；`TerminalBridgeResult` 含 `coordinatorStatus?`、`event?`、`eventLine?`、`error` 与 `published()/invalidInput()/coordinatorRejected()`。
- 流程：先检查 layouts 数量；用占位 `leaseId` 按附件顺序构造候选 `RenderTerminalV2` 并调用 `encodeRenderTerminalV2` 完整预校验（对象走同一 decoder），校验失败返回 `InvalidInput`/`InternalError` 且**不调用协调器、不消耗 ID/水位/旧租约**；通过后才 `submitTerminal(std::move(submission))`（payload 不复制）。非 `Published` 返回 `CoordinatorRejected` + `coordinatorStatus`，无 event。`Published` 时按实际 `IssuedLease` 顺序替换占位 leaseId 并编码最终事件，event 与 compact `eventLine` 同时返回；event 的 `raw` 不填充。协调器返回的 lease 数量不符（正常调度下不可达）→ `InternalError`，`coordinatorStatus=Published`，无 event/eventLine；实际 leaseId 已填入后的最终编码异常 → `InternalError`，`coordinatorStatus=Published`，保留带真实 leaseId 的 typed event 但无 eventLine。两个异常路径均不抛 `invalid_argument`。bridge 不自动 open session，不投递事件/写文件/传输。
- 测试：最小 base fit、四附件 happy path（histogram/maskId/outputProfile/elapsedMs/curveHistogram/trace）、可选字段三态、几何安全上限、**76 个 `InvalidInput` 非法输入**（数量不匹配、几何/rowBytes/溢出、枚举/兼容表、角色/身份/mask/outputProfile、直方图、非法 UTF-8、NaN/Inf；未知字段/额外键由强类型 API 之后的 codec 测试覆盖）均校验失败且旧 live 租约/水位/指标/ID 连续不变；协调器拒绝（SessionNotOpen、UnacceptedGeneration、StaleGeneration、DuplicateTerminal、EmptyPayload）无事件且状态不变；已发布后 `readLease` 字节与事件 leaseId/role/maskId 一致，ack/取代 fit/detail 隔离。`InternalError` 的三个分支（预校验分配失败、lease 数量不符、最终编码失败）未做故障注入。

## 进程内控制面闭环（`CoreControlPlane`，`tests/core_control_plane_test.cpp`，90 checks）

头文件 `captraw/rpc/core_control_plane.hpp`，实现 `src/core_control_plane.cpp`。它持有一个 `IntentCoordinator` 和引用该协调器的 `CoreRpcDispatcher`，在进程内组合会话、JSONL 请求、终态桥接与租约读取；不复制/不允许拷贝或移动（dispatcher 引用成员）。

- 生命周期：`openSession(sessionId)`、`closeSession(sessionId, reason)`、`isSessionOpen(sessionId)`、`coordinator()` 只读/可写访问；会话开关仍是宿主调用（不是 v2 JSON RPC）。
- 请求：`handleLine(line, accepted = nullptr)` 用 `decodeRequestLine` 解析，错误走 `encodeError`，成功交 `CoreRpcDispatcher::handleDecoded(request, accepted)`；`accepted` 只用于 Accepted intent 的结果上下文（占位/预校验语义同 dispatcher，非法上下文 `internal_error` 且不改状态）。
- 终态：`publishTerminal(submission, layouts, metadata)` 直接调用 `TerminalEventBridge::publish(coordinator_, ...)`；Published 返回含实际 `leaseId` 的 `event`/`eventLine`。
- 读取/超时：`readLease`、`expireLease`、`metrics` 委托协调器；不实现计时器、传输、渲染线程或事件投递。
- 测试：完整闭环 `openSession → render.intent fit/detail JSON行 → publishTerminal → decode event/readLease 字节 → frame.ack JSON行 → 重复ack/过期 → 新 generation → closeSession`；上下文覆盖/替换、坏 JSON/未知方法、未开会话/旧代、坏布局/数量不匹配预校验不改 metrics/水位、协调器 `DuplicateTerminal` 拒绝、`expireLease`/过期读/晚 ack、关闭后拒绝。共 90 checks。

## `render.error` / `render.superseded` 与通用事件解码（`tests/render_event_test.cpp`，705 checks）

`terminal_codec.hpp` 现同时提供三种 v2 Core→Shell 终态事件的严格编解码；与 `render.terminal` 一样为纯值层，不生成业务事件或投递。

- `RenderErrorV2`：`event="render.error"`、必填非空 `sessionId`、正安全整数 `generation`、必填非空 `jobId`、可选 `kind`（出现则仅 `fit`/`detail`）、必填非空 `code`/`message`、可选严格布尔 `retryable`；`raw` 保留整对象但编码忽略。`kind/retryable` 省略为 `nullopt`，显式 `null` 拒绝。
- `RenderSupersededV2`：`event="render.superseded"`、必填非空 `sessionId`、正安全整数 `generation`、必填非空 `jobId`、必填 `kind`（`fit`/`detail`）、必填正安全整数 `supersededBy` 且必须严格大于 `generation`；无 `code/message/retryable`。
- 校验顺序：事件值 → `checkOnlyKeys`（未知键立即拒绝，路径 `render.error.<key>` / `render.superseded.<key>`）→ `sessionId` → `generation` → `jobId` → 可选/必填 `kind` → `code`/`message`/`retryable`（error）或 `supersededBy` 及比较（superseded）。禁止 `lease`/`leases`、`pixels`、`fullWidth`、`retryable`（superseded）等键。字符串非空判定沿用 JS `trim()` 语义；`generation`/`supersededBy` 接受范围内整值浮点（如 `1.0`），拒绝 0/负/小数/NaN/Inf/`2^53`/字符串。
- 多个未知键同时存在时：TS 按对象插入顺序报第一个，C++ nlohmann 对象按键字典序报第一个；两者均拒绝，仅诊断键名可能不同。如果手构字符串含非法 UTF-8，编码器的 `dump()` 会抛 `nlohmann::json::type_error`（非 `invalid_argument`），见边界说明。
- 专用 `decodeRenderErrorV2`（根 `render.error`）、`decodeRenderSupersededV2`（根 `render.superseded`）路径以对应事件为根；缺失或错误的 `event` 报 `<root>.event`；解码器对坏输入不抛，返回 `CodecError{InvalidRequest, id:null, 英文路径前缀}`。
- 通用 `decodeRenderEventV2(const nlohmann::json&)` 返回 `CodecResult<RenderEventV2>`，`RenderEventV2 = std::variant<RenderTerminalV2, RenderErrorV2, RenderSupersededV2>`：非对象根报 `render.event`；缺失/非字符串/未知 `event` 报 `render.event.event`；识别三种事件后交专用 decoder，保留其子路径（如 `render.error.code`、`render.superseded.supersededBy`、`render.terminal...`），与 TS `parseRenderEventV2` 的根/事件路径一致。
- `encodeRenderErrorV2` / `encodeRenderSupersededV2`：紧凑单行（无尾换行），从类型字段重建（忽略 `raw`）后用同一解码器复验；非法编程输入抛 `std::invalid_argument`，消息前缀 `encodeRenderErrorV2: ` / `encodeRenderSupersededV2: ` 后接 decoder 路径诊断；手构非法 UTF-8 字符串由 `dump()` 抛 `nlohmann::json::type_error`；分配失败按 `bad_alloc` 传播。
- 测试 705 checks：最小/完整 error（kind fit/detail、retryable true/false、代码消息保留空白/中文/引号/反斜线/换行转义）、superseded（边界 `2^53-2`→`2^53-1`、整值浮点、最大安全 generation 的 error 编码往返）、编码往返/键集合/raw 忽略；全部缺字段/null/错类型/空白 ID/未知键（含 lease/leases 等）/越界/`supersededBy<=generation`/枚举大小写/NaN/Inf（手构浮点）/int64 最小值/uint64 最大值路径；聚合 decoder 分派、根/事件/子路径错误；编码器非法枚举强转、空串、越界比较抛错。未接入 `CoreControlPlane` 的失败/被取代事件发射（当前仅由调用者编码）。

## 分步 JSONL 连接（`core_jsonl_connection.hpp`，`tests/core_jsonl_connection_test.cpp`，65 checks）

头文件 `captraw/rpc/core_jsonl_connection.hpp`，实现 `src/core_jsonl_connection.cpp`。`CoreJsonlConnection(CoreControlPlane&, std::istream&, std::ostream&, maxLineBytes=16MiB)` 持有调用方的流和 plane，不可拷贝/移动；`plane()/input()/output()` 暴露引用。

- `JsonlStepResult serveNextLine(const AcceptedIntentResponse* accepted = nullptr)`：每次最多消费一行、最多写一行响应。
  - 完整 `Line`：调用 `plane.handleLine(line, accepted)`；写响应成功 → `ResponseWritten`，写失败 → `WriteFailed`（不重试）。
  - `TooLong`：reader 已排空本行到 LF/EOF；连接写固定 `parse_error` 信封 `{"id":null,"error":{"code":"parse_error","message":"request line exceeds maximum length"}}` → `TooLongRejected`；写失败 → `WriteFailed`。下一条 LF 后的完整行可继续处理。
  - `Unterminated` / `IoError` / `Eof`：不写任何内容、不调用 dispatcher，原样返回对应状态；`step.lineBytes` 保留 reader 的字节数（`Eof` 为 0）。`IoError` 包括 `bad()` 或 `fail()` 但非 `eof()`（例如调用方预置 failbit）；正常 EOF（`eofbit|failbit`）不当作 IO 错误。
  - 空行是完整 `Line`：交 `handleLine` 返回 `parse_error` 响应。CRLF 的 CR 保留给 codec。`accepted` 仅原样传给 `handleLine`（Accepted intent 上下文语义同 control plane）。
  - **写响应失败不回滚**：若请求已被分发/接受，状态可能已推进；连接只报告 `WriteFailed`，调用方需用业务状态恢复/重试策略。`WriteFailed` 不粘滞，但失败写入可能已写出部分字节（包括 payload 写完但 LF 写失败）；宿主应停止驱动连接并视为输出流损坏。若流设置了 exception mask，写失败可能抛 `ios_base::failure` 而不是返回 false。
- `bool writeEvent(std::string_view eventLine)`：把已编码事件（如 `TerminalBridgeResult::eventLine`）经 `writeJsonlLine` 写一行；含裸 LF/CR 返回 false 且不写，流失败返回 false。不解析 JSON、不自动发布/登记终态。
- 测试 65 checks：同一连接按序完成 `render.intent`（带 `AcceptedIntentResponse` 上下文）→ `publishTerminal` 后 `writeEvent` → `frame.ack`，输出 3 行可解析（intent 响应、`render.terminal` 事件、ack 响应）；EOF 不再写；空行 `parse_error` 响应；一条语法有效的 intent 行（尾部补空白超过 512 上限）→ `TooLongRejected`、水位不推进，随后恢复处理下一完整请求；截断尾片段 `Unterminated` 后 `Eof`；`bad()` 输入与 failbit-only 输入 `IoError`（清除后同一流可继续读到并处理原请求）；坏输出流 `WriteFailed`（并确认已接受状态推进）；`writeEvent` 拒换行/坏流；不测真实进程/OS 管道。

## 有界 JSONL 行封装（`jsonl_transport.hpp`，`tests/jsonl_transport_test.cpp`，99 checks）

头文件 `captraw/rpc/jsonl_transport.hpp`，实现 `src/jsonl_transport.cpp`。纯流式字节封装，不解析 JSON、不做系统 I/O、不自动应答：

- `kDefaultMaxJsonLineBytes = 16 MiB`（终止 LF 不计入）。行长上限是传输安全约定，不是协议 schema 限制；可由构造参数配置。
- `JsonlLineReader(maxLineBytes)`：`readLine(std::istream&)` 返回 `JsonlReadResult{status, line, lineBytes}`。`status`：`Line`（完整 LF 行，去掉 LF，保留 CR；空行也以 `Line` + 空串返回，交 codec 判 `parse_error`）、`TooLong`（超过上限，丢弃到本行 LF 或 EOF，`line` 空、`lineBytes` 为丢弃前字节数；下一个 LF 后字节是下一行，可恢复）、`Unterminated`（EOF 前有非空尾片段但无 LF，`line` 空，不投递）、`IoError`（流 `bad()`，或 `fail()` 且未 `eof()`，例如预置 failbit；不再静默当作 Eof）、`Eof`（干净结束）。`Line` 的 `lineBytes == line.size()`；其它状态 `line` 为空（可能保留已分配容量到结果析构）。NUL/UTF-8 字节原样保留给 codec。
- `writeJsonlLine(std::ostream&, std::string_view)`：payload 含裸 LF 或 CR 立即返回 false 且不写任何字节；否则写 payload + LF；不 flush；流失败返回 false（可能已写出部分 payload 或缺少 LF，不重试）。调用者负责对每帧响应/事件写一行。
- 测试：默认 16 MiB 常量；恰好最大行长接受、+1 触发 TooLong 且后一行恢复；EOF 尾片段（含超限）拒绝；空行、CRLF 保留 CR、嵌入 NUL；failbit-only 流返回 `IoError` 且不吞 pending 字节（清除后仍能读出）；写正常/含 LF/CR 拒绝/坏流；并把 `CoreControlPlane` 的 intent 响应、parse_error、Published `eventLine`、ack 响应通过 `std::istringstream/std::ostringstream` 走完整行封装；一条语法有效的超长 intent 行不推进水位（99 checks，不含真实操作系统管道/Core 进程）。

## OS stdio 探针（`tools/core_stdio_probe.cpp`，CTest `captraw_rpc_stdio_probe`）

可执行目标 `captraw_rpc_stdio_probe` 是**真实进程绑定探针**，不是产品 Core：

- 用法：`captraw_rpc_stdio_probe --session <non-empty-session-id>`；`--help`/`-h` 退出 0；缺参数/重复 `--session` 退出 2。启动即 `CoreControlPlane::openSession(session)`，打不开退出 1，然后 `CoreJsonlConnection(plane, std::cin, std::cout)` 循环 `serveNextLine()`：`ResponseWritten`/`TooLongRejected` flush 后继续，`Eof` 返回 0，`Unterminated`/`IoError`/`WriteFailed` 写 stderr 后返回 1。
- Windows 下 `_setmode(stdin/stdout, _O_BINARY)`，避免 CRT 把 LF 翻成 CRLF 或把输入 CRLF 折叠；Linux/POSIX 无额外设置。响应只写 compact JSONL + LF。
- **没有渲染器**：accepted `render.intent` 只有 dispatcher 占位结果，不发出 `render.terminal`/`render.error`/`render.superseded`，没有 `frame.ack` 可用的租约（除非未来的真实发布器接入）。不能当成 Shell 可用的产品 Core。
- CTest `captraw_rpc_stdio_probe` 用 `tests/stdio_probe_check.cmake` 真正启动该可执行文件、重定向 `tests/data/stdio_probe_input.jsonl` 到 stdin，断言退出码 0、stderr 空、两个响应片段（`probe-intent` 占位 accepted 结果与 `probe-bad` `unknown_method`）、输出恰好 2 个 LF 且无 CR。Windows MSVC 已实跑通过；不依赖模拟流。

## 终态租约诊断探针（`tools/core_terminal_probe.cpp`，`captraw_rpc_terminal_probe`）

该目标仅在 `BUILD_TESTING` 下构建，是**测试/诊断宿主，不是渲染器、不是产品 Core，也未注册为 CTest**：

- 用法：`captraw_rpc_terminal_probe --session <non-empty-id> --lease-dir <directory>`；`--help`/`-h` 退出 0；缺/重复/未知参数退出 2；`openSession` 失败退出 1。Windows 下 stdin/stdout 设 `_O_BINARY`。
- 循环用 `JsonlLineReader` 读完整 LF 行；先 `decodeRequestLine` 识别 `render.intent`/`frame.ack`，再调真实的 `CoreControlPlane::handleLine` 并写出响应行（顺序与真实 dispatch 一致；`TooLong` 写固定 `parse_error` 行并继续）。
- 仅当 `render.intent` 解析成功且响应含 `result`（无 `error`）时，用该意图的 session/kind/generation 构造单一 base `TerminalSubmission`（固定 16 字节 RGBA8：4 像素 `(10,20,30,255)` … `(100,110,120,255)`），布局 2×2、`rowBytes=8`、`rgba8/srgb`，经真实 `CoreControlPlane::publishTerminal`（`TerminalEventBridge` → `IntentCoordinator::submitTerminal`）分配真实 leaseId；**先**把 payload 写为 `<lease-dir>/<leaseId>.bin`，**后**写出 `publishTerminal` 的 `eventLine` + LF。写文件/发布/输出失败清理已建文件并退出 1。
- `frame.ack` 经真实 `handleLine` 应答；若响应 result `acknowledged:true`，删除对应 `<lease-dir>/<leaseId>.bin`（重复/未知 ack 为 false，不删除）；干净 EOF/错误时清理本进程创建的租约文件。租约 id 仅允许作为单文件名（拒绝空、`.`/`..`、`/`、`\\`、`:`、控制字符）。不验证 Shell 已复制像素，不阻止清理后读取失败；无渲染、无图像解码、无真实产品租约缓存/像素管线。
- 2026-12-20 本机用真实 Shell 源码 `RenderV2Engine + RenderV2LeaseConsumer` 驱动该探针验收：3 个真实终态事件（fit gen1、detail gen1、fit gen2）的租约文件均被 Shell 读到固定 16 字节，消费者完成前文件存在、完成后 ack 令文件删除；随后重复 ack `acknowledged:false`；第三条手动 ack `acknowledged:true` 后删除并重复 ack false；退出 0、stderr 空、租约目录无残留。详见 [docs/PROTOCOL-V2.md](../../docs/PROTOCOL-V2.md) 与 `desktop-core` lease/engine 源码。

## 未验证 / 边界

- 已在 Windows x64 MSVC 14.44 `/W4 /permissive- /utf-8`、Clang-cl 23.1.7（MSVC 兼容模式）
  与 WSL2 Ubuntu x86_64 GCC 15.2.0 实跑；未做 ASan/UBSan、fuzz 或大输入压力测试；已拒绝
  400/10000 深嵌套，限制 256；未做性能基准。`.github/workflows/core-rpc.yml` 配置了
  Windows/Ubuntu CI，但未在 GitHub Actions 运行；WSL 环境内存有限，CI/本地并发构建需按内存
  调整并行度（本地单 job 已通过）。
- 有 `std::istream`/`std::ostream` 边界的有界 JSONL 行封装、分步 `CoreJsonlConnection`
  与真实 OS stdin/stdout 的 `captraw_rpc_stdio_probe` 探针；`captraw_rpc_terminal_probe`
  另能经真实发布路径写出合成终态/租约文件，但**无带渲染器的产品 Core
  进程、业务管道/套接字服务、像素渲染或调度**；`core_stdio_probe` 不发射终态事件，
  `core_terminal_probe` 只发固定合成字节。`CoreControlPlane`
  在进程内串起控制面，仍**无事件投递、无超时/调度、无 `submitTerminal` 的 JSON RPC 自动
  分发**（由宿主调用 `publishTerminal` 并用 `writeEvent` 写出）；无 Shell/Electron 集成；
  `native/` 与 `lib/` 未改动也未构建。
- `terminal_codec` 已覆盖 `render.terminal` / `render.error` / `render.superseded` 与通用
  `decodeRenderEventV2`，但 `CoreControlPlane` 尚不自动发射 error/superseded 事件；编码器
  不校验手构字符串的 UTF-8 合法性（由 nlohmann `dump()` 拒绝，同现有 `json_codec` 编码器），
  不限制单值大小/直方图之外数组长度（`curveHistogram` 按 TS 无上限）。
- 行输入须用 `JsonlLineReader`（或等价有界实现）产生不含 `\n` 的 payload；默认单行上限
  16 MiB，可配置；不做请求超时/取消。
- `NLOHMANN_JSON` 解析器对非法 UTF-8、孤立代理项转义、超出 double 范围数字在解析阶段
  即报错（映射为 `parse_error`）。与 JS `JSON.parse` 的差异：TS 可能接受孤立代理项字段，
  C++ 传输边界拒绝；`1e309` 在 JS 先成 Infinity 再被 TS 拒绝。合法 JSON 数据不受影响。

## 许可证

- 本目录自写源码/测试/CMake/文档：GPL-3.0-or-later，Copyright (C) 2026 CaptRAW
  Contributors；各文件带 SPDX 头。
- `third_party/nlohmann/json.hpp` 与 `LICENSE.MIT`：MIT，Copyright (c) 2013-2025
  Niels Lohmann，来自固定上游 v3.12.0（未修改；详见
  [`third_party/nlohmann/VERSION.md`](third_party/nlohmann/VERSION.md)）。
