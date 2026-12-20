<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 CaptRAW Contributors -->

# CaptRAW Core v2 控制面状态机原型（`core/protocol/`）

> 状态：2026-12-20 候选原型。纯 C++17、仅标准库、单线程、无 I/O 的纯内存状态机原型。
> 已在 Windows x64 上用 MSVC 14.44 BuildTools（`vcvars64.bat`）+ CMake/Ninja 原生构建验证：
> 独立 `core/protocol` 工程 CTest **4/4** 通过（stream watermarks 150 checks、lease table
> 393 checks、intent coordinator 698 checks、job scheduler 137 checks，均 0 failures）；
> `core/` 根工程 CTest **22/22**、总 **17,863 checks**（MSVC 14.44 与 WSL GCC 15 均
> 0 warnings；另含 memory smoke 2603 checks 与 rpc 子目录）。
> 尚未接入 `native/`、Electron、真实 Core 进程或 Shell，也未实现 JSON/RPC 编解码、
> 传输、计时器或线程。本文所述均为原型契约，不代表完整 Core 或 v2 运行时已实现。

## 定位

本目录是 Shell–Core v2 控制面状态机的可编译原型，规则来源以
[docs/PROTOCOL-V2.md](../../docs/PROTOCOL-V2.md)（下称 PROTOCOL-V2）为准，
对应的 TypeScript 契约与校验形状见
[`packages/contracts/render-v2.ts`](../../packages/contracts/render-v2.ts)
与 [`tests/unit/render-v2.test.mjs`](../../tests/unit/render-v2.test.mjs)。

1. `StreamWatermarkTable`：按 `(sessionId, kind)` 维护已接受意图的 generation 水位，
   并回答 `shouldPublish(sessionId, kind, generation)`（独立流，同一次编辑的 fit 与
   detail 可同时发布；只有恰好等于该流水位的 generation 可发布）。
2. `LeaseTable`：登记、读取、回收多附件帧租约缓冲，实现首次有效 ack 立即释放、
   过期/会话回收/按代取消、清空与累计计数；`addBatch` 为多附件终态提供全有或全无登记。
3. `IntentCoordinator`：把会话开门/关闭、`render.intent` 接受/取代、`render.terminal`
   多附件发布、`frame.ack`、显式超时回收串成一个状态机；内部持有并复用上面两张表，
   不复制其存储或水位算法。
4. `JobScheduler`：纯调度状态机，维护每流 latest-wins、优先级队列与固定并发槽位；
   高级作业请求安全取消低优先级运行作业，直到取消 ack 才释放槽位；不执行渲染。

**不包含**：JSON 解析或 `render.intent` / `render.terminal` / `frame.ack` 的完整 JSON 形状校验；
渲染或像素编码；`captraw://lease/<leaseId>` 传输、缓存文件与磁盘 I/O；超时计时器/调度线程；
`render.error` / `render.superseded` 事件的生成或投递；导出、ART、GPU；Shell 侧多消费者
引用计数；进程间通信或锁。不是通用框架，也不是完整 Core 进程。

## 文件

| 路径 | 作用 |
|---|---|
| `CMakeLists.txt` | 独立 CMake 工程（`project(captraw_protocol)`）、静态库 `captraw_protocol`（别名 `captraw::protocol`）与 4 个 CTest 注册 |
| `include/captraw/protocol/common.hpp` | generation 上界 `kMaxGeneration = 2^53 - 1`、`StreamKind`、`LeaseRole` 与校验辅助 |
| `include/captraw/protocol/stream_watermarks.hpp` | `IntentAcceptStatus` 与 `StreamWatermarkTable` API |
| `include/captraw/protocol/lease_table.hpp` | `LeaseAddStatus`、`LeaseSpec`、`LeaseAddResult`、`LeaseBatchAddResult`、`LeaseReadStatus`、`LeaseView`、`LeaseMetrics` 与 `LeaseTable` API |
| `include/captraw/protocol/intent_coordinator.hpp` | 会话/意图/终态/确认/回收结果枚举与 `IntentCoordinator` 公共 API |
| `include/captraw/protocol/job_scheduler.hpp` | `JobPriority`、`CancelReason`、`RenderJob`、提交/获取/完成/取消 ack 结果与 `JobScheduler` 公共 API |
| `src/stream_watermarks.cpp` | 水位表实现 |
| `src/lease_table.cpp` | 租约表实现（含原子 `addBatch`） |
| `src/intent_coordinator.cpp` | 协调器实现 |
| `src/job_scheduler.cpp` | 优先级/并发槽位/抢占请求/会话关闭调度状态机实现 |
| `tests/test_support.hpp` | 无 gtest 的极简 `CAPTRAW_CHECK` 计数与汇总宏 |
| `tests/stream_watermarks_test.cpp` | 水位表独立测试（150 checks） |
| `tests/lease_table_test.cpp` | 租约表独立测试（393 checks，含 `addBatch` 用例） |
| `tests/intent_coordinator_test.cpp` | 协调器独立测试（698 checks） |
| `tests/job_scheduler_test.cpp` | 调度器独立测试（137 checks，含优先级、抢占、latest-wins ack 等待与关闭重开） |

## 构建与测试（Windows MSVC 已验证）

要求 CMake ≥ 3.20、支持 C++17 的编译器与开启 C++ 异常（MSVC 默认 `/EHsc`）；不调用
`find_package`、不下载依赖。`include(CTest)` 默认 `BUILD_TESTING=ON`，`core/protocol`
独立工程注册 4 个 CTest：`captraw_protocol_stream_watermarks`、
`captraw_protocol_lease_table`、`captraw_protocol_intent_coordinator`、
`captraw_protocol_job_scheduler`。

在已执行 `vcvars64.bat` 的 x64 开发者环境（本机为 VS 2022 BuildTools 的 MSVC 14.44 +
CMake/Ninja）中，从 CaptRAW 仓库根目录执行（`<独立构建目录>` 建议放在仓库树外或
`%TEMP%` 下，验证后清理）：

```sh
cmake -S core/protocol -B <独立构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <独立构建目录>
ctest --test-dir <独立构建目录> --output-on-failure
```

`core/CMakeLists.txt` 通过 `add_subdirectory(protocol)` 将协议库与 4 个测试并入 `core/`
根工程；从 `core/` 根配置同时构建 memory/rpc，共注册 15 个 CTest：

```sh
cmake -S core -B <独立构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <独立构建目录>
ctest --test-dir <独立构建目录> --output-on-failure
```

MSVC 下编译选项为 `/W4 /permissive-`，其它编译器为 `-Wall -Wextra -Wpedantic`；不启用
`/WX` 或 `-Werror`。构建目录不属于交付物。

### 2026-12-20 验证记录

- 独立 `core/protocol` 工程构建成功，CTest **3/3** 通过（均 0 failures）：
  - `captraw_protocol_stream_watermarks`：150 checks；
  - `captraw_protocol_lease_table`：393 checks；
  - `captraw_protocol_intent_coordinator`：698 checks。
- `core/` 根工程构建成功，CTest **4/4** 通过：`captraw_core_memory_smoke` 2308 checks +
  上述 150 + 393 + 698 = **3549 checks，0 failures**。
- 验证环境仅 Windows x64 / MSVC 14.44 BuildTools + CMake/Ninja；构建目录与临时日志已清理。

## StreamWatermarkTable

头文件 `captraw/protocol/stream_watermarks.hpp`，实现在 `src/stream_watermarks.cpp`。

- **标识与范围**：`sessionId` 为非空标识（至少含一个不属于 ASCII 空白的字节；按原始
  字节精确匹配，不 trim、不归一化、不校验 UTF-8）。内部为 `map<sessionId, {fit, detail}>`，
  每个槽以 `int64_t` 保存水位，`0` 表示该流尚未有水位。合法 generation 为
  `1 .. kMaxGeneration`（`2^53 - 1 = 9007199254740991`）；`0`、负数、超出上界及
  `int64` 极值均拒绝。
- **`acceptIntent(sessionId, kind, generation)`** 校验顺序固定为
  **sessionId → kind → generation**：
  - sessionId 无效 → `InvalidSessionId`；kind 不是 `Fit`/`Detail`（含越界强转）→
    `InvalidKind`；generation 不在合法范围 → `InvalidGeneration`；
  - 校验通过后，该 `(sessionId, kind)` 已有水位且 `generation <= 水位` → `Stale`，
    **不修改任何状态**（不降低/覆盖水位）；
  - 该流尚无水位，或 `generation > 水位` → `Accepted`，水位更新为 `generation`；
  - 标准容器分配失败由 `try`/`catch` 捕获并返回 `AllocationFailed`（表不变），不向
    调用方抛异常。
- **`shouldPublish(sessionId, kind, generation)`**（`noexcept`）：仅当该
  `(sessionId, kind)` 流存在且水位**恰好等于** `generation` 时返回 `true`；未知会话、
  该会话缺失的流、落后于水位、高于水位且从未在该流接受的 generation，以及任何非法
  参数（空/全 ASCII 空白 sessionId、非法 kind、非法 generation）一律返回 `false`，
  不抛异常。
- **`watermark(sessionId, kind, outGeneration)`**（`noexcept`）：流存在时写出当前水位并
  返回 `true`；未知会话/流或非法参数返回 `false`，且**不修改** `outGeneration`。
- **`resetSession(sessionId)`**：删除该会话的 fit 与 detail 两条水位（整条会话记录），
  返回被删除的水位条数（0、1 或 2）；未知、空或仅 ASCII 空白的 sessionId 返回 0。
  重置后该会话下一次合法 generation 重新作为首候选接受。
- **`clear()`** 删除全部会话与水位；`sessionCount()` 返回当前有记录的会话数，
  `streamCount()` 返回现存的 `(sessionId, kind)` 水位数。
- fit 与 detail 完全独立：同一会话可有 fit=7、detail=8 同时发布；同一次编辑可把相同
  generation 同时提交给 fit 与 detail 并都被接受；之后 detail 单独推进不改变 fit 水位，
  不同会话同名 generation 互不影响。本表不记录重复终态（协调器另用 per-stream
  `terminalDelivered`），也不负责调度/事件投递。

## LeaseTable

头文件 `captraw/protocol/lease_table.hpp`，实现在 `src/lease_table.cpp`。

### 记录、校验与 ID

- 每条租约保存：`leaseId`（唯一）、`sessionId`、`generation`、`kind`、`role`
  （`Base`/`Mask`/`Luminance`/`Linear`）、可选 `maskId`、`std::vector<uint8_t>` payload
  与状态。`bytes` 等于 `payload.size()`。
- `add(LeaseSpec)` 校验顺序固定为 **sessionId → generation → kind → role → maskId
  → payload 非空 → 字节计数上溢**：
  - sessionId 为空/仅 ASCII 空白 → `InvalidSessionId`；generation 不在
    `1 .. kMaxGeneration` → `InvalidGeneration`；kind/role 为越界强转 → `InvalidKind`/
    `InvalidRole`；
  - `maskId` 有值时必须是 `role == Mask` 且非空、非纯 ASCII 空白，否则 `InvalidMaskId`
    （`Mask` 不带 `maskId` 合法；其它角色携带一律拒绝）；
  - payload 为空 → `EmptyPayload`（零字节策略：合法租约至少 1 字节，`data` 非空）；
  - 加入后 `liveBytes` 超出 `uint64_t` → `SizeOverflow`。
  - 任何失败返回对应状态、`leaseId` 为空、`bytes == 0`，表、ID 序号与全部 metrics
    完全不变（不消耗 ID）。
- 成功时分配本表生命周期内单调递增且永不复用的 `"lease-<n>"`（从 `"lease-1"` 起，即使
  经过 ack/expire/releaseSession/cancelGeneration/clear 也不复用），payload 被移入表；
  返回 `{Ok, leaseId, bytes}`，并更新 `added`、`liveCount`、`liveBytes` 与对应峰值。
- 本表只负责租约登记与回收，不复制 `render.terminal` 级的附件基数规则（恰好一个
  `base`、其余角色至多一个）或几何/编码/色彩/直方图/路径字段校验；这些由事件解析器
  与协调器负责（见下）。因此同一 `(sessionId, kind, generation, role)` 可经 `add`
  登记多条租约（ID 不同）。
- **`addBatch(std::vector<LeaseSpec> specs)`** 为一次多附件终态登记租约，全有或全无：
  - 空批返回 `Ok`、`leases` 为空，不改变状态。
  - 按输入顺序逐条使用与 `add` 相同的校验顺序，并以
    `liveBytes + pendingBytes` 检查累计字节上溢；某条校验失败时立即返回该条状态、
    `failedIndex` 为该条下标、`leases` 为空；表、ID、metrics 与已消费/未消费的 payload
    均不产生副作用，后续 spec 不再校验。
  - `failedIndex` **仅在校验失败（`Invalid*` 或累计 `SizeOverflow`）时有意义**；若在
    准备/提交阶段发生 `AllocationFailed`（容器分配失败或回滚），`failedIndex` 未指定，
    调用方**不得依赖**其值，只应看 `status == AllocationFailed`、`leases` 为空且表未变。
    提交过程中已插入的节点会被擦除，`nextLeaseNumber_` 不推进，不留下 live 租约或部分计数。
  - 全部成功时按输入顺序分配连续 ID（例如 `lease-4`、`lease-5`），`leases` 逐项返回
    `{Ok, leaseId, bytes}`，`added`、`liveCount`、`liveBytes` 与峰值按整批更新。
- 失败与分配异常由 `LeaseTable` 捕获为状态返回，不跨越 API 抛出；`add`/`addBatch` 的
  业务失败不修改表状态。

### 读取、状态与 tombstone

- `read(leaseId)`（`noexcept`）返回 `LeaseReadResult{status, view}`，不复制 payload：
  - `Ok`：`LeaseView` 含 `leaseId`、`sessionId`、`generation`、`kind`、`role`、可选
    `maskId`、`data`（指向表内 payload）与 `bytes`；视图在**该租约被释放或表销毁前**
    有效，添加或读取其它租约不会使其失效。
  - `InvalidLeaseId`：`leaseId` 为空或仅 ASCII 空白（畸形参数；RPC 层应更早以
    `invalid_request` 拒绝）。
  - `NotFound`：未知 `leaseId`，或租约已 ack / 被 `releaseSession` /
    `cancelGeneration` / `clear` 回收。对应传输错误 `lease_not_found`。
  - `Expired`：租约已被 `expire()` 显式回收。对应传输错误 `lease_expired`。
  - 任何失败状态下 `view` 全空：`data == nullptr`、`bytes == 0`、字符串视图为空、
    `generation == 0`、`maskId` 无值；不暴露已释放字节或部分字节。
- 内部状态：`Live`、`Acked`、`Expired`、`ReleasedBySession`、`CancelledByGeneration`、
  `Cleared`。回收后的条目以 **tombstone** 形式留在表内（payload 已释放，仅保留状态与
  元数据用于区分失败类别和保持 `Expired` 可观察）；原型的 tombstone 不回收，历史租约
  越多内存占用越大，不是生产级有界缓存。`read` 对非 live 租约**不暴露原身份元数据**。

### ack、过期与回收

- **`ack(leaseId)`**（`noexcept`）：对 `Live` 租约的首次有效 ack 立即释放 payload
  （空 vector 交换）、状态转 `Acked`、`liveCount--`/`liveBytes -= bytes`、
  `acks++`/`released++`，返回 `true`；此后再 `read` 为 `NotFound`，重复 ack 不会二次
  释放。其它情况均返回 `false` 且不改变任何 live 租约：
  - 已 ack 的 `leaseId` → `doubleAck++`；
  - 从未签发的 `leaseId`，或空/仅 ASCII 空白参数 → `unknownAck++`（注意：直接调用
    `LeaseTable::ack` 对非法字符串也计 `unknownAck`；协调器 `ackFrame` 会先做字段校验）；
  - 已被 `expire` / `releaseSession` / `cancelGeneration` / `clear` 回收的 `leaseId`
    → `staleAck++`。
- **多消费者规则**：Core 只把 Shell 当作单一租约所有者，本表不做消费者引用计数。
  Shell 必须先复制字节到自有存储，或等全部消费者完成后再对每个 `leaseId` 发一次
  `frame.ack`；禁止第一个消费者完成就 ack，或在 GPU 工作未完成时 ack。
- **`expire(leaseId)`**（`noexcept`）：显式超时钩子（原型没有计时器；真实 Core 的
  超时策略负责在超时后调用）。仅对 `Live` 租约释放 payload、转 `Expired`、
  `liveCount--`/`liveBytes -= bytes`、`expired++`/`released++`，返回 `true`；未知、
  非法、已过期或其它非 live 状态返回 `false` 且不改变状态/metrics。过期后 `read`
  返回 `Expired`，迟到 ack 返回 `false` 并计入 `staleAck`；再次 `expire` 返回 `false`。
- **`releaseSession(sessionId)`**（`noexcept`）：回收该会话全部 `Live` 租约（跨 kind、
  跨 generation），转 `ReleasedBySession`，返回回收条数；非法/未知会话返回 0 且不改
  任何状态。其它会话不受影响。对应 `releasedBySession`/`released` 累加。
- **`cancelGeneration(sessionId, kind, generation)`**（`noexcept`）：仅回收
  `(sessionId, kind, generation)` 三者全部精确匹配的 `Live` 租约，转
  `CancelledByGeneration`，返回回收条数；其它 generation（更旧或更新）、其它 kind、
  其它会话的租约全部保留。非法参数返回 0 且不改变状态。累加 `cancelledByGeneration`/
  `released`。用于接受同流更新 generation 时取消旧代租约。
- **`clear()`**（`noexcept`）：回收全部 `Live` 租约并返回条数，`liveCount` 与
  `liveBytes` 归零，累加 `cleared`/`released`；tombstone、`nextLeaseNumber_`、峰值与
  所有累计/metrics 保留（迟到 ack 仍能区分 `doubleAck`/`staleAck`，不误记为未知）。
- **`metrics()`** 返回累计快照（非线协议字段）：

| 字段 | 含义 |
|---|---|
| `liveCount` / `liveBytes` | 当前 live 租约数 / 当前 live payload 总字节（全部回收后归零） |
| `peakLiveCount` / `peakLiveBytes` | 历史同时存活租约数 / 字节数峰值（各自取最大；释放后保留） |
| `added` | 成功 `add`/`addBatch` 登记的租约数 |
| `acks` | 成功首次 ack 次数（对应被 ack 回收的 payload 数） |
| `doubleAck` / `unknownAck` / `staleAck` | 三类失败 ack 次数（见上） |
| `released` | 累计回收的 payload 总数 |
| `expired` | 经 `expire()` 回收数 |
| `releasedBySession` | `releaseSession` 累计回收数 |
| `cancelledByGeneration` | `cancelGeneration` 累计回收数 |
| `cleared` | `clear` 累计回收数 |

不变量：`released == acks + expired + releasedBySession + cancelledByGeneration + cleared`；
`peakLiveCount >= liveCount`，`peakLiveBytes >= liveBytes`；全部失败 ack 总数等于
`doubleAck + unknownAck + staleAck`。

## IntentCoordinator

头文件 `captraw/protocol/intent_coordinator.hpp`，实现在 `src/intent_coordinator.cpp`。
它组合三部分状态：打开会话表（每个会话两条流的 `terminalDelivered[fit|detail]`）、
`StreamWatermarkTable` 与 `LeaseTable`。业务失败以枚举返回（含分配失败映射到
`AllocationFailed`）；单线程、无锁、无异常跨界（具体分配失败路径未做故障注入实测）。

### 会话：openSession / closeSession

- **`openSession(sessionId)`**：校验非空且非纯 ASCII 空白；新会话注册并返回 `Opened`；
  已打开返回 `AlreadyOpen`；非法返回 `InvalidSessionId`；容器分配失败返回
  `AllocationFailed`（不新增会话）。`isSessionOpen` / `openSessionCount` 查询当前打开会话。
- **`closeSession(sessionId, reason = Explicit)`**（`noexcept`）：`reason` 仅信息性参数
  （`Explicit`/`Disconnected`/`Shutdown`），不影响状态机。未知/已关闭/空会话返回
  `{closed=false, releasedLeases=0, removedWatermarks=0}` 且不改变状态。已知打开会话：
  `closed=true`；先 `LeaseTable::releaseSession(sessionId)` 回收该会话全部 live 租约
  （各 kind、各 generation，返回回收数），再 `StreamWatermarkTable::resetSession`
  删除 fit/detail 两条水位（返回 0..2），最后移除会话 runtime（`terminalDelivered`
  等）。关闭后旧租约仅剩 tombstone，旧水位不存在；再次 `openSession(sessionId)` 会
  以全新生命周期从零水位/未交付开始（见“会话 epoch 边界”）。

### 意图：submitIntent

校验顺序固定为 **sessionId → kind → generation → 会话打开 → 水位接受**；返回
`IntentSubmitResult{status, previousWatermark, resultingWatermark, cancelledLeases}`。
`previousWatermark` 仅在接受成功且该流原有旧水位时设置；错误时两个水位字段均为空。

| 状态 | 条件 | 状态变化 |
|---|---|---|
| `Accepted` | 会话打开，且该流无旧水位或 `generation > 旧水位` | 水位推进为 `generation`；该流 `terminalDelivered[kind]=false`；若原有旧水位则对旧水位调用 `LeaseTable::cancelGeneration(sessionId, kind, 旧水位)` 并返回 `cancelledLeases`；`resultingWatermark=generation`，有旧水位时 `previousWatermark=旧水位` |
| `Stale` | 会话打开且该流已有水位，候选 `generation <= 旧水位` | **不改变任何状态**：水位不降、不取消租约、**不重置 `terminalDelivered`**、`cancelledLeases=0`；`resultingWatermark=旧水位`，`previousWatermark` 为空 |
| `SessionNotOpen` | 合法字段但会话未打开/已关闭 | 无 |
| `InvalidSessionId` / `InvalidKind` / `InvalidGeneration` | 对应字段非法（空/ASCII 空白、越界强转、非 `1..2^53-1`） | 无；按上述顺序先报 |
| `AllocationFailed` | 水位表接受时标准容器分配失败 | 无 |

- `Accepted` 只取消**当前会话、当前 kind、旧水位 generation** 的 live 租约；
  新 generation 的租约、其它 kind、其它会话以及更旧/更新的其它 generation 均不受影响。
  同一次编辑可分别以相同 generation 提交 fit 与 detail，两条流各自接受，互不取消。
- 同代或旧代重复提交同一流必为 `Stale`；即使该流已交付过 terminal，也不重置
  `terminalDelivered`，因此随后同代终态仍会被判 `DuplicateTerminal`。
- 被接受的新 generation 把该流 `terminalDelivered` 置为 `false`（可交付新终态），
  旧水位代尚未交付的 terminal 之后会走 `StaleGeneration` 或拒绝路径。

### 终态发布：submitTerminal

输入 `TerminalSubmission{sessionId, kind, generation, attachments}`，其中每个
`LeaseAttachment{role, maskId?, payload}`。校验顺序固定为：

1. `sessionId` 非空且非纯 ASCII 空白 → 否则 `InvalidSessionId`；
2. `kind` 合法 → 否则 `InvalidKind`；
3. `generation` 合法 → 否则 `InvalidGeneration`；
4. 会话处于打开状态 → 否则 `SessionNotOpen`；
5. 该 `(sessionId, kind)` 存在水位 → 否则 `UnacceptedGeneration`；
6. `generation < 水位` → `StaleGeneration`；`generation > 水位` → `UnacceptedGeneration`；
7. 该流当前 generation 已交付过终态 → `DuplicateTerminal`；
8. `attachments` 为空 → `EmptyAttachments`；
9. 按输入顺序逐个附件校验：`role` 非法 → `InvalidRole`；`maskId` 有值但为空/纯
   ASCII 空白或出现在 `role != Mask` → `InvalidMaskId`；`payload` 为空 →
   `EmptyPayload`；同时统计四种角色数量；
10. `Base` 数量为 0 → `MissingBaseLease`；大于 1 → `DuplicateBaseLease`；
    `Mask`/`Luminance`/`Linear` 任一数量大于 1 → `DuplicateRole`；
11. 构造 `LeaseSpec` 并调用 `LeaseTable::addBatch`（全有或全无）；`SizeOverflow` 或
    `AllocationFailed` 映射为 `AllocationFailed`，其余 `LeaseAddStatus` 映射为对应
    `TerminalStatus`。

规则与结果：

- 附件必须**恰好一个 `role=Base`**；`Mask`、`Luminance`、`Linear` 各至多一个；
  `maskId` 仅允许出现在 `Mask` 上且存在时非空、非纯 ASCII 空白（`Mask` 可不带
  `maskId`）；payload 必须非空。角色顺序任意，返回的 `leases` 保持输入顺序。
- `Published` 时：`leases` 每项为 `{leaseId, role, maskId, bytes}`，payload 已移入
  `LeaseTable` 并由其保管；`terminalDelivered[kind]=true`；返回后每个 `leaseId` 可经
  `readLease` 读取、再分别 ack。`leases` 只在 `Published` 时非空。
- 任何失败都不改变水位、`terminalDelivered`、live 租约、ID 序列或 metrics；payload
  随局部对象析构丢弃，不留下半批租约或 live payload。`addBatch` 失败后原状态可直接
  接受后续合法提交（若失败原因不是会话/水位/已交付等状态性拒绝）；`DuplicateTerminal`
  在旧 lease 已 ack/过期后仍会拒绝同代第二次终态，不会为同代再建租约。
- 本层**不解析/存储** `jobId`、`fullWidth/fullHeight`、`x/y/width/height/rowBytes`、
  `encoding/colorSpace/outputProfile/histogram`、`elapsedMs`、`curveHistogram`、`trace`
  等；这些由未来 JSON/RPC 适配层按 `parseRenderEventV2`/`parseFrameLeaseV2` 校验后，
  只把 `sessionId/generation/kind/role/maskId/payload` 身份交给协调器。

### frame.ack 与 tombstone 分类

`FrameAck{leaseId, sessionId, generation}` 的校验顺序固定为
**leaseId → sessionId → generation**。`leaseId`/`sessionId` 为空或仅 ASCII 空白返回
`InvalidLeaseId`/`InvalidSessionId`；generation 非法返回 `InvalidGeneration`。这些
`Invalid*` 在访问 `LeaseTable` 之前返回，不改变任何 live 租约、tombstone 或 metrics；
在 RPC 层应映射为 `invalid_request`。

校验通过后：

| `AckStatus` | 条件 | 行为 |
|---|---|---|
| `Acknowledged` | `leaseId` 对应 live 租约，且 `sessionId` 与 `generation` 都匹配 | 调用 `LeaseTable::ack`；首次成功释放 payload、`acks++`/`released++`；`acknowledged=true` |
| `IdentityMismatch` | live 租约，但 `sessionId` 或 `generation` 不匹配 | 不调用 `ack`；租约保持 live、字节与 metrics 不变；`acknowledged=false` |
| `AlreadyAcknowledged` | 已 ack 的 tombstone；或 live ack 未成功 | 经 `LeaseTable::ack` 计 `doubleAck`（tombstone 路径）；不释放任何字节；`acknowledged=false` |
| `Expired` | 已 `expireLease` 回收的 tombstone | 为保持记账调用 `ack` 计 `staleAck`；`acknowledged=false` |
| `Released` | 被 `closeSession`/`releaseSession`/取消/`clear` 回收但从未 ack 的 tombstone | 经 `NotFound` 路径调用 `ack` 计 `staleAck` 并分类；`acknowledged=false` |
| `UnknownLease` | 从未签发的合法 `leaseId` | 经 `ack` 计 `unknownAck`；`acknowledged=false` |
| `Invalid*` | 字段形状非法（见上） | 不访问表、不改 metrics；RPC 映射 `invalid_request` |

- **tombstone 身份盲区**：`LeaseTable::read` 对非 live 租约不暴露原 `sessionId`/
  `generation` 身份，因此对已 ack、已过期、已释放或已取消的租约带**错误**身份 ack 时，
  返回的是对应的 tombstone 类别（`AlreadyAcknowledged`/`Expired`/`Released`），而不是
  `IdentityMismatch`；`acknowledged` 始终为 `false`，且不触及任何 live 租约。只有对
  **live** 租约才会判 `IdentityMismatch`。这与合同只要求非现役/失败 ack 返回
  `acknowledged:false` 相容；`Acknowledged` 仅对应首次身份匹配的 live ack。
- 任何失败 ack 都不释放字节、不会二次释放，也不会改变其它 live 租约；`LeaseMetrics`
  仅按上表更新对应失败分类计数。

### expireLease、readLease 与查询

- **`expireLease(leaseId, sessionId, generation)`**（`noexcept`）：显式超时钩子，无计时器。
  校验顺序 **leaseId → sessionId → generation**（非法返回对应 `Invalid*`）；随后：
  - `read` 为 `NotFound`（未知/已 ack/已释放/已取消/已清空）→ `NotFound`；
  - `read` 为 `Expired` → `AlreadyExpired`（tombstone 不再比较身份）；
  - `read` 为 `Ok`（live）：先比较 `sessionId` 与 `generation`，不匹配 →
    `IdentityMismatch`（租约仍 live，不回收、不改 metrics）；匹配则调用
    `LeaseTable::expire`，成功返回 `Expired`（`expired++`/`released++`、live 计数减少），
    否则 `AlreadyExpired`。
- **`readLease(leaseId)`**：直接转发 `LeaseTable::read`；`Ok` 返回视图，`NotFound`/
  `Expired`/`InvalidLeaseId` 语义同租约表。
- **`shouldPublish` / `watermark`**：直接转发 `StreamWatermarkTable`。注意
  `IntentCoordinator::shouldPublish` 只比较 `(sessionId, kind)` 水位，不检查会话是否
  打开或该代是否已交付；它与 `submitTerminal` 的“会话打开 + 水位相等 + 未交付”检查
  是不同职责（与 `render-v2.ts::shouldPublish` 一致）。
- **`metrics()`**：返回底层 `LeaseTable` 的累计指标；协调器没有额外的 terminal/intent
  计数器（会话开闭次数需由调用方另计）。

## JobScheduler

`include/captraw/protocol/job_scheduler.hpp` / `src/job_scheduler.cpp` 实现纯内存
预览作业调度状态机（`JobScheduler(maxRunning=1)`，0 归一为 1）：

- **作业与优先级**：`JobPriority::Interactive/Detail/Background`；显式 priority 缺省
  按 `fit → Interactive`、`detail → Detail`；导出不在本状态机内。
- **会话**：`openSession` 校验标识符/已打开；`closeSession` 移除队列中的本会话作业并
  为尚未取消的运行作业请求 `SessionClosed`，已请求取消的不重复；已打开会话可重开，
  旧运行 jobId 的 ack 不影响新会话流水位。
- **latest-wins**：`submit(sessionId,kind,generation,priority?)` 校验顺序
  sessionId→kind→generation→priority→会话打开→流水位（`<=` 为 Stale，不改状态）。
  接受后替换同流排队中的旧作业（`replacedQueued`，不产生取消），并对同流运行中的旧
  作业请求 `Superseded`；新作业排队，只有旧作业 `acknowledgeCancel` 或完成后才可
  被 `acquireNext` 启动（同流不同时运行两代）。fit 与 detail 两流互不取代。
- **执行与安全取消**：最多 `maxRunning` 个 Running；`acquireNext` 取最高优先级、同优先级
  最早提交且该流无运行作业的排队项。`completeJob` 正常完成；`acknowledgeCancel` 只接受
  已请求取消的运行作业。取消请求本身不释放槽位，直到取消 ack 或正常完成；完成可先于
  ack 竞争，随后 ack 返回 NotFound。
- **抢占**：提交时若该流无运行作业、槽位已满，且存在优先级数值更低（更差）且尚未请求
  取消的运行作业，则选其中最差优先级、最早提交者请求 `Preempted`；本次提交最多请求
  一个受害者，已有取消中的作业不会重复请求。被抢占作业只由 ack/complete 释放槽位。
- **失败原子性/错误**：大多数结果枚举映射明确状态；`submit` 尽量在修改 map 前构造返回
  副本并以 `AllocationFailed` 报告分配失败（未做注入测试）；无效/未知 jobId 的
  complete/ack 返回 NotFound，未启动或无需取消的作业 ack 返回 InvalidState。
- 接线（Round56–57，Round65 默认并发）：`CoreRpcDispatcher` 可选接收 `JobScheduler*`；`CoreControlPlane`
  同时持有两者（`CoreControlPlane(maxRunningJobs = 2)` 默认 2 槽位允许 fit 与 detail 并行，0 由调度器归一为 1；需要严格单槽位抢占/串行语义时显式传 1），`openSession/closeSession` 双写。`render.intent` 通过预检后先对调度器
  做完整快照，再将有效 `RenderPriorityV2` 映射为 `JobPriority` 排入调度器；协调器接受则
  返回预编码响应，拒绝（含分配失败）则用 `JobScheduler::swap` 恢复整个快照。当调度器返回同流 `Superseded` 取消时，提交协调器前预编码 `render.superseded`（`jobId="core-job-"+旧调度 id`，`supersededBy` 为新代）并预留事件队列容量；协调器接受后入队，拒绝则丢弃且无事件；`Preempted` 不生成该事件。事件由 `CoreControlPlane::takeRenderEvents()` 取出；Round58 的 `CoreJsonlConnection::flushRenderEvents()` 将待取事件按紧凑 JSON+LF 写出；Round64 `serveNextLineAndFlushEvents(accepted, eventsWritten?)` 一步完成读行/响应/事件排空（响应写失败则不 flush，事件写失败返回 WriteFailed；旧 `serveNextLine()` 单行契约保持）。Round78 `flushRenderEvents()` 写失败仅丢弃该失败行（可能已部分写出不重试），后续未写事件保留于 `deferredEvents_`（`deferredRenderEventCount()`），流修复后的下次 flush 先按序补发旧尾部再写新取事件。Round59 `captraw_rpc_stdio_probe --simulate-start` 在真实 stdio 上验证两行响应后一行 `render.superseded`（默认诊断模式仍不启动作业）；Round75 `--simulate-fail` 对每个启动作业 failRenderJob 后产出两条响应交错的 `render.error`；Round76 `--simulate-terminal` 通过 completeRenderJob 发布合成 2x2 RGBA base 租约并输出两条响应交错的 `render.terminal`（三模拟flag互斥，退出2；探针不 ack）；Round80 `stdio_probe_terminal_ack_input.jsonl` 在 `--simulate-terminal` 下对确定性 `LeaseTable` 生成的两代 `lease-1`/`lease-2` 按脚本发送 `frame.ack`，两次真实响应 `acknowledged:true`（6 行 LF）；Round84 `failRenderJob` 同样受 `kRenderEventCapacity` 限制：满队列时在编码/`completeJob` 前返回 `JobFailureStatus::QueueFull`（不改变 Running 作业，不取消、不丢事件）；排空后可由调用者重试。Round77 `CoreRpcDispatcher::kRenderEventCapacity=1024` 为待取事件队列硬上限，若同流 Superseded 事件将超限则回滚调度器快照且不提交协调器，返回 `internal_error: render.intent: render event queue full`，`takeRenderEvents()`/`flushRenderEvents()` 排空后同代可重试；`pendingRenderEventCount()` 可观测；新增
  `captraw_rpc_scheduler_wiring` **206 checks** 验证优先级/不取代 stale/树与关闭重开/
  协调器拒绝回滚、`render.superseded` 与 `failRenderJob`/`render.error` 事件语义；Core CTest 22/22、总 17,863。Round60 `CoreRpcDispatcher::failJob`（控制面 `failRenderJob`）先校验 Running 作业、用 `JobScheduler::job/isRunning` 预取字段并编码 `RenderErrorV2`、预留队列，再 `completeJob` 并压入事件（`jobId=core-job-<id>`，可带 `retryable`）；空 code/message→InvalidArgument、不存在→NotFound、非运行→InvalidState，失败不改调度器/队列。Round61 `CoreControlPlane::completeRenderJob` 对 Running 作业校验 session/kind/generation 与 `metadata.jobId==core-job-<id>`，经 TerminalEventBridge 发布；仅 Published 后 completeJob，InvalidJobState/InvalidInput/CoordinatorRejected 保留运行作业（InternalError 可能已发布租约但未完成，调用者可稍后完成）。新增 `captraw_rpc_job_terminal` **54 checks**。
- 边界：**已接 Core RPC/CoreControlPlane 的接受与会话镜像、失败/成功终态辅助入口**，仍未接真实 renderer 自动执行、
  acquire/complete/ack 自动消费、IntentCoordinator 取消租约与 BufferStore、Electron/Shell
  事件消费（`render.error` 仅由宿主显式 failRenderJob 触发，不自动产生）；`render.superseded`/`render.error` 由 Core 队列生成并可由 JSONL 连接显式 flush，`jobId` 映射为原型约定 `core-job-<数值 id>`；
  `closeSession` 先关调度器后关协调器；若调度器会话打开且 `closeSession` 返回 `!closed`（分配失败），控制面直接返回空结果且不关闭协调器，两方保持可重试（未做分配失败注入测试，仅覆盖正常/幂等/外部单侧关闭）；不保证
  pthread/线程安全、不实现计时器/公平老化。`job_scheduler_test.cpp` **137 checks**；
  MSVC 与 WSL GCC 根 CTest 均 22/22。

## 与 PROTOCOL-V2 / render-v2.ts 的对照

| 规则/类型 | PROTOCOL-V2 / TypeScript 契约 | C++ 原型 |
|---|---|---|
| 流标识 | 水位按 `(sessionId, kind)` 键；`streamKeyV2(sessionId, kind)` 生成规范键 | `StreamWatermarkTable` 以 `std::map<std::string, {fit, detail}>` 隐式表示流键；语义相同 |
| `kind` | `"fit"` / `"detail"` | `StreamKind::Fit = 0`、`StreamKind::Detail = 1`（内部数组索引，不是线编码）；非法强转拒绝 |
| `role` | `"base"` / `"mask"` / `"luminance"` / `"linear"` | `LeaseRole::Base/Mask/Luminance/Linear = 0..3`；非法强转拒绝 |
| `generation` | 正安全整数 `1..2^53-1` | `int64_t`；`isValidGeneration` 检查 `> 0 && <= kMaxGeneration` |
| 接受水位 | 仅严格大于该流水位才接受；同代/旧代 stale 且不改水位 | `StreamWatermarkTable::acceptIntent` 校验顺序 sessionId→kind→generation；`<=` 返回 `Stale`，不降水位 |
| 发布判定 | `shouldPublish(watermarks, frame)` 仅当该 `(sessionId,kind)` 水位恰等于 generation；非法输入/水位抛 `ProtocolValidationError` | `shouldPublish(sessionId, kind, generation)` 语义相同；任何非法参数直接返回 `false`（不抛异常）；`watermark` 对应读取 |
| 多附件终态 | `render.terminal.leases` 至少一个 `base`，`mask`/`luminance`/`linear` 至多一个；`maskId` 仅 mask 可用且非空 | `TerminalSubmission.attachments` 校验同一规则；`addBatch` 全有或全无；`Published` 按输入顺序返回 `IssuedLease{leaseId, role, maskId, bytes}` |
| 租约存储 | Core 写缓存文件，Shell 经 `captraw://lease/<leaseId>`/适配器读取，多消费者后一次 ack | `LeaseTable` 内存 vector 保存 payload；`LeaseView` 非拥有视图；无文件/URL/消费者引用计数 |
| `frame.ack` | `FrameAckV2{leaseId,sessionId,generation}`；`FrameAckResultV2.acknowledged`；非法形状 RPC `invalid_request`；重复/未知/已回收 `acknowledged:false` | `ackFrame` 校验顺序 leaseId→sessionId→generation；`Acknowledged` 才 `acknowledged=true`；其余格式合法状态均为 false；`Invalid*` 留待 RPC 映射 `invalid_request` |
| 读取错误码 | `lease_not_found` / `lease_expired` / `lease_io_error` | `LeaseReadStatus::NotFound` / `Expired` / `InvalidLeaseId`；`lease_io_error` 属于未来文件传输，内存原型不产生 |
| 终态事件 | `render.terminal`/`render.error`/`render.superseded` 事件与顺序 | 只实现成功终态的 `submitTerminal` 与 `frame.ack`；不生成/投递 `render.error`/`render.superseded`，无事件发射器或调度器 |
| 取消/关闭 | 接受新代取代旧代；关闭会话/作业回收全部缓冲与租约 | `submitIntent Accepted` 调 `cancelGeneration(sessionId,kind,旧水位)`；`closeSession` 调 `releaseSession` + `resetSession`；无调度/抢占/真实计时器 |

### 关键边界与有意取舍

- **tombstone 身份盲区**：见上文 `ackFrame`/`expireLease`。对已回收租约的错身份 ack
  只能按 tombstone 状态归类（`AlreadyAcknowledged`/`Expired`/`Released`），无法返回
  `IdentityMismatch`；`acknowledged=false` 且不影响现役租约。这是 `read` 不暴露
  tombstone 原身份的已知边界。
- **会话 epoch / 同 ID 重开**：线协议只有 `sessionId`，没有会话实例/epoch。关闭后以
  同一 `sessionId` 重开，协调器从零水位、零 terminal 状态开始；若重开后 Shell/Core
  恰好重新接受与旧生命周期相同的 `(kind, generation)`，旧生命周期的迟到
  `render.terminal` 无法与新生命周期区分，会被当作当前终态接受并发布新租约（旧租约
  仍为 released tombstone，旧租约 ack 返回 `Released`，不会误放新租约）。PROTOCOL-V2
  要求 Core 重启/会话重建时使用新 `sessionId`（或双方一起重置水位并避免复用旧
  generation）；协调器自身无法消除此限制。若重开后接受的是更高 generation，旧代
  terminal 为 `StaleGeneration`；尚未接受过该流的 session 则为 `UnacceptedGeneration`。
- **C++ 与 TS 的错误表达**：TS 的 `parse*`/`shouldPublish` 对畸形输入或非法水位集合抛
  `ProtocolValidationError`；C++ 原型以枚举或 `false` 表达，不跨边界抛业务异常。
  `stale_generation`、`invalid_request`、`lease_not_found`、`lease_expired` 等线协议
  错误码映射由未来 JSON/RPC 适配层完成。
- **ASCII 空白差异**：C++ 空标识判定只覆盖 ASCII 的六种空白（空格、`\t`、`\n`、`\r`、
  `\f`、`\v`），且按原始字节精确比较、不 Unicode 归一化；TS 的 `String.trim()` 覆盖
  Unicode 空白，因此仅由 Unicode 空白组成的 ID 在 TS 侧为空白而 C++ 可能视为非空。
  ID 的 UTF-8 合法性/Unicode 归一化也不在本层校验，需由 JSON/RPC 边界统一。
- **`terminalDelivered` 与 `shouldPublish` 的区别**：`render-v2.ts::shouldPublish` 只
  比较水位，不识别同代重复终态（PROTOCOL-V2 允许 Shell 以 `leaseId` 幂等）；协调器
  额外用 per-stream `terminalDelivered` 拒绝同代第二次 `submitTerminal`
  （`DuplicateTerminal`），但 `IntentCoordinator::shouldPublish` 本身仍只查水位，所以
  已交付或已 ack 后，该代仍可能返回 `true`。
- **不投递错误/取代事件**：被取代的旧意图在 `submitTerminal` 只得到
  `StaleGeneration`，不会生成 `render.superseded` 事件；重复终态返回
  `DuplicateTerminal`，不会生成第二条终态事件；没有 `render.error` 事件 API。
- **不包含 JSON/RPC 字段校验**：`adjustments`、`view`、`displayColorSpace`、
  `outputPreview`、`layers`、`priority`、`jobId`、`fullWidth/fullHeight`、`elapsedMs`、
  `curveHistogram`、`trace`、`histogram`、`encoding`、`colorSpace`、`outputProfile`、
  `x/y/width/height/rowBytes` 等由未来 JSON/RPC 适配层按 `parseRenderIntentV2`/
  `parseRenderIntentResultV2`/`parseRenderEventV2`/`parseFrameLeaseV2`/
  `parseFrameAckV2`/`parseFrameAckResultV2` 校验并映射；本层不保存、不产出这些字段。
- **不投递/不持久化**：没有 `captraw://lease/<leaseId>`、缓存文件读写/删除、
  `FrameTransport`、`lease_io_error`、JSON 行 framing、SQLite/持久化、超时计时器或
  自动过期窗口；`expireLease`/`LeaseTable::expire` 只是显式钩子，`closeSession` 会
  立即回收全部该会话 live 租约。单线程原型没有锁/原子量，多线程并发访问属于未定义
  行为；tombstone 不垃圾回收，内存随历史租约增长；没有内存预算/配额/背压或大 payload
  性能数据。

## 已验证、未验证与测试盲区

已验证（2026-12-20，Windows x64，MSVC 14.44 BuildTools + CMake/Ninja）：

- `core/protocol` 独立工程 3/3 通过：`captraw_protocol_stream_watermarks` 150 checks、
  `captraw_protocol_lease_table` 393 checks、`captraw_protocol_intent_coordinator`
  698 checks，0 failures；`core/` 根工程 4/4 通过（含 `captraw_core_memory_smoke`
  2308 checks，合计 3549 checks，0 failures）。
- 测试覆盖（与源码核对）：
  - 水位表：首次接受/发布、fit/detail 独立、同流旧代/同代 stale 且不降水位、两流同
    generation、跨会话隔离、`resetSession`/`clear`、非法参数顺序与无副作用、
    `shouldPublish`/`watermark` 防御、generation 1 与 `2^53-1` 边界。
  - 租约表：唯一 ID 与单调递增、同代多角色共存、读取附带的 `maskId`/字节元数据、首次
    ack/重复 ack/未知 ack/过期 ack/释放后读取空视图、`releaseSession`/`cancelGeneration`
    精确匹配、`expire`、`clear` 保留历史与峰值、校验顺序/空 payload 拒绝、`addBatch`
    空批/顺序 ID/全有或全无/首个校验失败下标；失败不消耗 ID、不改 live/峰值/计数。
  - 协调器：会话开闭与重开状态隔离；fit/detail 独立推进与同代双流；乱序 terminal、
    旧 detail 不阻塞 fit、接受水位拒绝旧 terminal；新意图取消旧代租约、旧 terminal
    为 stale 且不新建租约、迟到旧 ack 为 `Released`；四附件（base/mask+luminance+linear）
    的 `Published`→`readLease`→逐个 ack；`maskId` 仅 Mask 合法；重复 ack/未知 lease/
    跨会话或错 generation ack 不改 live；非法输入和各类非法附件（空列表、缺/多 base、
    重复角色、非法 role/maskId、空 payload）不改状态且之后合法请求仍可发布；关闭会话
    回收全部租约+两条水位且旧代/旧 terminal/旧 ack 不复活；重开后新 ID/水位；显式
    `expireLease` 及过期后读取/迟到 ack/重复过期/错身份过期；`2^53-1` 边界、跨会话隔离、
    最终 live 归零与峰值/ack/expire/cancel/release 计数不变量。
  - 复审补强回归：关闭 A 会话时 B 会话的 fit/detail 多角色 live 租约保持可读、逐条 ack
    正确，A 迟到 ack 不误伤 B；live 错身份 ack/expire 为 `IdentityMismatch` 且指标不变，
    已 ack/已过期/已取消的 tombstone 错身份 ack/expire 分别保持已文档的
    `AlreadyAcknowledged`/`Expired`/`Released`、`NotFound`/`AlreadyExpired` 分类且不二次
    释放；关闭后同 `sessionId` 重开并再次接受同 `(kind, generation)` 时，旧生命周期迟到
    terminal 按现有线协议边界发布为新租约（旧 lease ack 仍为 `Released` 且不误伤新 lease）。
- 源码/头/测试/CMake 与本文均为 UTF-8 可读文本（头/源/测试/CMake 为 ASCII 注释以避开
  MSVC 编码页告警）；README 为 UTF-8（无 BOM、LF）。

未验证 / 测试盲区：

- **分配与溢出失败注入未执行**：测试没有注入 `AllocationFailed`（`bad_alloc`）或
  `SizeOverflow` 用例；`addBatch` 提交循环失败时的节点回滚、`nextLeaseNumber_` 不推进、
  `added`/live/峰值保持原样等仅由代码阅读确认；`acceptIntent`/`openSession`/
  `submitIntent`/`submitTerminal` 的 `AllocationFailed` 分支同样未实测。`addBatch` 在
  `AllocationFailed` 时 `failedIndex` 未指定，不能依赖（见上）。
- **协调器层复审边界已补回归**：关闭 A 不释放 B 的 live 租约、tombstone 错身份 ack/expire
  分类、关闭后同 ID 重开并再次接受同代的旧 terminal epoch 边界，已由
  `intent_coordinator_test.cpp` 直接断言（测试注释标明文档边界；见
  [docs/INTENT-COORDINATOR-REVIEW.md](../../docs/INTENT-COORDINATOR-REVIEW.md)）。
- **平台/工具链**：仅在 Windows x64、MSVC 14.44 BuildTools + CMake/Ninja 验证；
  Linux/macOS/POSIX、GCC/Clang 严格警告、共享库/其它链接配置、32 位均未验证；未运行
  ASan/UBSan、sanitizer、fuzz 或大 payload/性能/压力测试。
- **集成**：未接入真实 Core 进程、JSON/RPC、`captraw://lease/<leaseId>` 或
   `FrameTransport`、缓存文件 I/O、真实超时计时器、调度器到渲染执行/租约回收的接线、
  Shell 多消费者引用计数、
  Electron 或 `native/`；原型不代替 v2 运行时实现，也未在真实文件/网络/跨进程场景验证。
- **并发**：单线程契约；未实现锁、原子量、线程池或并发读写验证。

## 许可证

GPL-3.0-or-later，Copyright (C) 2026 CaptRAW Contributors。所有文件均带 SPDX
版权/License 头；本目录为 CaptRAW 自写原型与测试，未复制或使用 ART 或第三方源码。
