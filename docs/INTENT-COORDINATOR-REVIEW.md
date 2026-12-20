# IntentCoordinator / LeaseTable::addBatch 只读复审

> 2026-12-20，候选工作区；任务 `wp2-intent-coordinator-review`，Timeline `tree-052443e3cb82dfae`。仅复审并新增本报告，不改源码/测试/CMake，不 commit/push。

## 结论

- **可接受，未发现阻断或 P1/P2 缺陷**。`addBatch` 为全有或全无；`IntentCoordinator` 的接受/终态/ack/过期/关闭语义与 PROTOCOL-V2、`render-v2.ts` 一致，且未发现部分发布、live 租约误回收或 payload 泄漏路径。
- 确认问题仅 1 个 **P3 文档 nit**；另有 2 个 **P3 已文档化边界** 与若干测试盲区，均不阻断。
- 依据：只读所列文件 + 1 个独立 MSVC 探针（`%TEMP%` 编译 3 个 `.cpp` 与 3 个协议头，验证下述边界后已清理）。未重跑根 4/4 测试（沿用任务说明计数）。

## 1. `LeaseTable::addBatch` 原子性 —— 通过

- 空批：`lease_table.cpp:111-199` 直接返回 `Ok`、`leases` 空，不触碰 ID/entries/metrics（测试 `lease_table_test.cpp:657-661`）。
- 校验：`lease_table.cpp:126-134` 在写表前按与 `add()` 相同顺序逐条校验（sessionId→generation→kind→role→maskId→payload→字节溢出）；失败返回首个 `failedIndex` 并清空 `leases`，`entries_`、`nextLeaseNumber_`、全部 metrics、known-ID 历史均未动，payload 随局部 `specs`/`pending` 析构释放。
- 溢出：`validateLeaseSpec`（`:13-40`）以 `max - (liveBytes + pendingBytes)` 判定；每步通过后 `liveBytes + pendingBytes <= max` 归纳成立，加法不回绕。
- 提交：`lease_table.cpp:156-177` 先完成全部 `emplace` 再更新 ID 与 metrics；中途失败/抛异常则 `erase` 已插入节点并返回 `AllocationFailed`；回滚 `erase` 与析构不抛。`nextLeaseNumber_ += pending.size()`（`:185`）在全部节点进入后才执行，ID 连续（`lease-N..`）且不消费失败批。
- 峰值：`:186-196` 逐条累加与整体登记等价，`peakLiveCount/peakLiveBytes` 与 `add()` 语义一致（`:102-107`）。
- `add()`（`:50-109`）逻辑与头注释、既有 393 项测试一致；但 `core/` 是未跟踪新目录，无法与旧版做 diff 基线，只能确认当前行为自洽。
- **P3（文档 nit）**：`lease_table.hpp:55-58` 称失败时 `failedIndex` 为“首个被拒 spec 下标”；分配/提交失败路径（`lease_table.cpp:165,175,181`）保留默认 `0`，并非被拒下标。建议注明“仅校验失败时有效”。

## 2. `submitIntent` —— 通过

- 顺序 `sessionId→kind→generation→会话打开→水位`（`intent_coordinator.cpp:85-101`），与 README 一致。
- 仅当该 `(sessionId, kind)` 流无水位或候选严格大于水位才 `Accepted`（`stream_watermarks.cpp:29-38`）；同代/旧代返回 `Stale`（`intent_coordinator.cpp:117-122`）：不改水位、不取消租约、不改 `terminalDelivered`，`previousWatermark` 为空、`resultingWatermark` 为现水位。与 `isStaleGeneration`（`render-v2.ts:575-579`）和 PROTOCOL-V2:196 的 `<=` 规则一致，同代重复提交不应重置 `terminalDelivered`。
- `Accepted` 仅重置当前流 `terminalDelivered[kind]`（`:115`），并仅对旧水位 `(sessionId, kind, oldWatermark)` 调 `cancelGeneration`（`:112-113`）；requested generation 的租约、其他 kind、其他 session 均不受影响；`fit`/`detail` 独立数组索引。探针：已交付 fit 5 后再提交 fit 5 得 `Stale`，随后 terminal 5 为 `DuplicateTerminal`。
- `acceptIntent` 的 `AllocationFailed` 映射正确，错误路径水位字段为空（`:132-134`）。

## 3. `submitTerminal` —— 通过

- 顺序与 README 固定顺序一致：身份三字段→会话打开→水位存在→`<mark` 为 `StaleGeneration`、`>mark` 为 `UnacceptedGeneration`→已交付为 `DuplicateTerminal`→附件非空→逐附件 `role`/`maskId`/payload→`base` 计数→其余 role 计数→`addBatch`（`intent_coordinator.cpp:142-217,245-250`）。
- 多附件规则与 PROTOCOL-V2:148、171 及 `render-v2.ts:318-343` 一致：恰一 `Base`；`Mask/Luminance/Linear` 各 ≤1；`maskId` 仅 `Mask` 允许，非空且非纯 ASCII 空白，`Mask` 可省略；payload 非空；顺序任意、按输入顺序返回。
- `addBatch` 全有或全无：任何失败清空 `result.leases` 并映射状态（`:246-249`），不翻转 `terminalDelivered`；只有 `addBatch` 返回 `Ok` 后才搬运 leaseId、才置 `terminalDelivered=true`（`:251-261`，均不抛）。因此不存在部分发布或“已发布但报失败”。
- 拒绝/失败路径 payload 由按值传入的 `submission` 与局部 `specs`/`pending` 析构，不建租约、不消费 ID、不留 live 租约（测试 `intent_coordinator_test.cpp:604-705,724-821`）。
- role/maskId 与 `FrameLeaseV2` 对齐；`outputProfile`/几何/编码/直方图等由未来适配层校验（README:181-183,217-219 已列为边界），`LeaseRole` 枚举值越界按 `InvalidRole` 拒绝。

## 4. `ackFrame` / `expireLease` / `closeSession` / 重开 —— 通过（含已文档化边界）

- `ackFrame` 先验 `leaseId→sessionId→generation`（`intent_coordinator.cpp:267-278`），与 `parseFrameAckV2`（`render-v2.ts:377-385`）一致，格式错误不碰表与计数。
- 对 **live** 租约先比对 `sessionId`+`generation`（`:285-297`）：不匹配返回 `IdentityMismatch`，不调 `ack`、指标不变（测试 `:426-442,1122-1130`）；匹配才 `ack`。重复 ack→`AlreadyAcknowledged`+`doubleAck`；`Expired`→`Expired`+`staleAck`；已 ack/会话释放/代取消失效/未知分别经 `LeaseTable::ack` 计数分类为 `AlreadyAcknowledged`/`Released`/`UnknownLease`，均 `acknowledged:false`、不释放字节、不触及任何 live 租约。
- `expireLease` 同样先验身份，只对 live 且 `(sessionId, generation)` 匹配者调 `expire`（`:343-349`）。`closeSession` 先 `releaseSession`（该会话全部 live、两流各代）、再 `resetSession`（两条水位）、再擦 runtime（`:60-75`）；重开从零水位/零 terminal 状态开始，旧租约仅剩 tombstone，不会复活或被误放。
- **P3 已文档化边界（tombstone 身份盲区）**：`LeaseTable::read` 对非 live 状态不暴露原 session/generation（`lease_table.cpp:210-215`），因此对 `Acked/Expired/Released/Cancelled` 的 tombstone 带错身份 ack/expire 返回 `AlreadyAcknowledged`/`Expired`/`Released`/`AlreadyExpired` 而非 `IdentityMismatch`（探针：过期租约错身份 ack→`Expired`、expire→`AlreadyExpired`；已 ack 租约错身份 ack→`AlreadyAcknowledged`）；始终 `acknowledged:false`，不影响现役租约。README:195-199 已写明，PROTOCOL-V2:237,262 只要求 `acknowledged:false`，可接受。
- **P3 已文档化边界（会话 epoch）**：关闭后同 `sessionId` 重开并从零水位接受更低/相同 generation 是允许的；若重开后又接受与旧生命周期相同的 `(kind, generation)`，旧生命周期的迟到 `render.terminal` 会被当作现役终态发布。探针：close 后重开接受 fit 5，旧 lifetime 的 terminal 5 返回 `Published` 并生成新 `lease-2`；旧 `lease-1` ack 为 `Released` 且不误放新租约。README:220-225 已声明此线协议形状限制，PROTOCOL-V2:199 要求重开用新 `sessionId` 或双方共同重置水位、不复用旧 generation；协调器无法单独区分。可接受，仅文档化。

## 5. `shouldPublish` / 水位 / TS 对齐 —— 一致

- C++ 规则为“流存在且水位恰等于 generation”（`stream_watermarks.cpp:44-57`），未知会话/流、旧代、高于水位的未接受代、非法参数均 `false`；与 `render-v2.ts:628-640` 的有效输入语义一致。
- 差异均为已声明边界（README:217-219）：TS 对非法输入/非法水位集合抛 `ProtocolValidationError`，C++ 返回 `false`/不抛；空白判定 C++ 为 ASCII 六种字符（`common.hpp:41-53`），TS `trim()` 覆盖 Unicode 空白。
- 协调器额外用 `terminalDelivered` 拒绝同代重复终态（PROTOCOL-V2:200 明确该去重由 Core 状态机/Shell 租约幂等承担，TS `shouldPublish` 只比水位）；`shouldPublish` 本身不检查是否已交付或是否仍有 live 租约（accepted 未交付、已 ack/过期后仍为 `true`），与 TS 一致。`submitTerminal` 则额外要求会话打开且水位相等且未交付，二者职责不同但不矛盾。
- 同代重复 `submitIntent` 必为 `Stale`、不会二次接受，故 `shouldPublish` 只看水位不会放行重复终态；重复终态由 `terminalDelivered` 拦截（见第 2、3 节）。

## 6. 测试评估与未验证项

- 非“实现当 oracle”：`intent_coordinator_test.cpp` 断言具体状态枚举、`lease-1..` 等硬编码 ID/字节数；`checkAccounting` 仅核对 metrics 不变量，不拿实现输出当期望。根 MSVC 4/4（memory 2308、watermarks 150、lease 393、intent 473）据任务说明，本次未重跑。
- 覆盖良好：校验顺序、各种非法终态、重复终态、旧代被取代、跨会话/跨流隔离、最大 generation、close/reopen 后的迟到消息、ack 全部分类、expire、四角色多附件、失败不消费 ID、多附件各自 ack。
- 测试盲区（P3，无失败注入钩子）：`AllocationFailed` 与 `SizeOverflow` 路径未被测试执行；尤其 `addBatch` 提交循环失败回滚（`lease_table.cpp:154-177`）仅由代码阅读确认，`LeaseMetrics.added/live/peak` 在提交失败时保持原样属推断而非实测。
- 测试盲区（P3）：`intent_coordinator_test.cpp:1132-1136` 关闭会话前租约已全部 ack，只验证了水位隔离，未在协调器层验证“关闭 A 不释放 B 的 live 租约”（`lease_table_test.cpp` 的 `releaseSession` 测试已覆盖底层）；重开同代旧 terminal 被发布、tombstone 错身份分类两个已文档化边界无对应测试。
- 未验证：GCC/Clang/POSIX、ASan/sanitizer/fuzz、线程安全与真实 RPC/文件传输（`captraw://lease`、`lease_io_error`）、大 payload/性能；`add()` 与旧实现无 git 基线可比。


## Lead 后续处理（P3，2026-12-20）

已修 `lease_table.hpp` 的 `failedIndex` 文档：仅验证失败（Invalid* 或累计 SizeOverflow）时给出被拒/溢出 spec 下标；AllocationFailed 时值未指定、不得依赖。其余为已文档边界与测试盲区，另由测试补强任务处理；未改实现。
