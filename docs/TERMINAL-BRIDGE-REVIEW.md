# TerminalEventBridge 独立复审（`wp2-terminal-bridge-review`，tree-052443e3cb82dfae）

- 日期：2026-12-20。只读复审，仅新增本报告；未改源码/测试/CMake/README，未 commit/push。`CoreControlPlane` 为 root 并行改动，不在本次范围。
- 范围：`core/rpc/include/captraw/rpc/terminal_bridge.hpp`、`core/rpc/src/terminal_bridge.cpp`、`core/rpc/tests/terminal_bridge_test.cpp`，按需核对 `terminal_codec.hpp/.cpp` 校验/编码、`intent_coordinator.hpp/.cpp` 的 `submitTerminal`、`lease_table.cpp` 发放 `leaseId` 与 `addBatch`、`core/rpc/README.md` 终态桥接节、`docs/PROTOCOL-V2.md` 终态/租约/终端事件节、`packages/contracts/render-v2.ts` 与 `tests/unit/render-v2.test.mjs` 相关终态规则。
- 快照：`terminal_bridge.hpp` SHA-256 前缀 `BA8809594176FDA6`、`terminal_bridge.cpp` `0DA4D5011E9DC904`、`terminal_bridge_test.cpp` `4D7AB6D5740F2E98`（复审期间未变）；`core/rpc/README.md` 为 14:39:35 版本 `3D685113F4D3D5DD`（root 正并行编辑，下文行号以该快照为准，桥接章节标题为“终态桥接层（`TerminalEventBridge`…）”，在 666–674 行）。
- 方法：逐行静态复审并交叉核对协调器/编解码器/TS/PROTOCOL-V2/测试；root 已独立 MSVC 实跑 terminal_bridge 4059 checks/0，本轮未重复全套、未跑探针。复审开始时共享任务板 `team_task_list` 返回空，未取得 `wp2-terminal-bridge-review` 的可 claim 任务记录，已向 lead 报告。
- 结论：**未发现确认的功能性 bug、预校验期状态变更、发布后异常泄漏或 `invalid_argument` 外抛；实现与 README 流程描述、测试期望一致，可接受为进程内桥接原型。** 仅有下列 P3 文档/测试事项，不阻塞接入。

## 已核实通过项

1. **预校验与无状态变更**（`terminal_bridge.cpp:68-126`）：先比对 `layouts.size()==attachments.size()`；再按附件顺序构造候选 `RenderTerminalV2`：`sessionId/generation/kind/elapsedMs/curveHistogram/trace/jobId/fullWidth/fullHeight` 取 submission/metadata，每个 `FrameLeaseV2` 的 `leaseId` 用非空占位 `"captraw-bridge-pending-lease"`（与 `LeaseTable` 实际发放的 `lease-<n>` 不冲突且不返回），`role`/`maskId` 取 attachment，几何/编码/色彩空间/`outputProfile`/`histogram` 取对应 layout，`sessionId/generation/kind` 保持与事件一致（`:89-109`）。整个构造与 `encodeRenderTerminalV2(candidate)` 都在 try 内；编码器重建 JSON 后走同一 decoder（`terminal_codec.cpp:794-801`），覆盖身份/角色/重复角色/缺 base/坏 `maskId`/错角色 `outputProfile`/枚举越界/几何与 `rowBytes` 紧致及溢出/直方图/`elapsedMs`/`curveHistogram`/`trace` 的 NaN、Inf、负值、非文本等全部可由类型入参表达的 InvalidInput 情形；手构非法 UTF-8 由 nlohmann `dump()` 抛 `type_error`（`std::exception`）被 `:120-123` 归为 InvalidInput。预校验不触碰 coordinator，不耗 ID/水位/租约/指标；`bad_alloc` 归 InternalError 且 `coordinatorStatus` 未置位（`:114-117`），其余异常不逃逸。payload 不属于事件元数据，故空 payload 不在此处预检。
2. **InvalidInput / CoordinatorRejected 边界**：sessionId/kind/generation/role/maskId/空 attachments/缺 base/多 base/重复 role/`outputProfile` 错角色等已在预校验被 codec 拦截为 InvalidInput，协调器同名状态经本桥不可达；空 payload 留给 `submitTerminal`，实测为 CoordinatorRejected + `EmptyPayload`。SessionNotOpen、UnacceptedGeneration（含高于水位及流从未接受）、StaleGeneration（含已被取代的旧 generation）、DuplicateTerminal 均返回 CoordinatorRejected、`coordinatorStatus` 正确、无 event/eventLine，符合头文件与 README。协调器自身在这些路径先校验后修改（`intent_coordinator.cpp:140-217`），`addBatch` 全成全败（`lease_table.cpp:111-199`），仅成功后置 `terminalDelivered`（`:260-262`），所以“拒绝不改变状态”成立。
3. **Published 映射与顺序**：协调器按附件顺序为每个附件填 `IssuedLease`（`intent_coordinator.cpp:222-239`，`role/maskId/bytes` 取自同一 attachment，lease 逐一入表）；桥先核对 `terminal.leases.size()==candidate.leases.size()`（`:133-138`），再按下标用实际 `leaseId` 替换占位符（`:142-144`）。`sessionId/generation/kind` 来自同一 submission，`role/maskId` 与协调器取源一致，`outputProfile` 仅 `linear` 可通过 codec，base 不在首位时顺序原样保留（测试 `:694-775`）。实际 `leaseId` 为 `"lease-"+十进制计数`（`lease_table.cpp:137`），非空且为合法 UTF-8，故预校验通过后最终编码不会因新 ID 触发校验失败；事件与 `eventLine` 由同一 typed candidate 重建，`raw` 按约定不填充且被编码器忽略，预校验与最终编码使用同一 metadata 副本。`readLease` 返回的 `view.data/bytes/role/maskId/sessionId/generation/kind` 与事件逐项核验（测试 `:272-287`），payload 实际字节用独立生成序列比对，不以实现输出当 oracle。
4. **发布后异常路径**（`:146-171`）：最终编码包在 try 内，`std::exception` 与 `...` 都转 InternalError，保留 `coordinatorStatus=Published` 与已带实际 leaseId 的 typed `event`、不设 `eventLine`；不会把 `invalid_argument` 抛出。lease 数量不符分支在发布后只返回 InternalError + `coordinatorStatus=Published`、无 event/eventLine（`:133-138`），仅在协调器违反自身“Published 必有等量 leases”契约时可达；正常协调器下 `addBatch` 全成全败，该分支不可达，且不改变已发布事实，属防御性路径。
5. **测试独立性**：最小 fit 用硬编码期望 JSON 与 `lease-1`、精确字段核对（`:343-407`）；四附件覆盖 `histogram`/`maskId`/`outputProfile`/`elapsedMs`/`curveHistogram`/`trace`、eventLine 解析/解码/再编码一致、`readLease` 全字节比对、ack 只释放对应租约（`:409-571`）；可选三态、几何安全上限、base 非首位、合法 encoding/colorSpace 组合均有独立断言。`expectInvalidInput`（`:925-967`）每个用例都检查 InvalidInput 且 `coordinatorStatus` 未置位、全量 metrics/两条水位/旧 live 租约字节不变、新租约不存在，随后成功发布拿到 `lease-2..5`，证明未耗 ID 且待发布 generation 仍可交付；共 76 个非法用例。协调器拒绝 5 种状态各自断言无事件且状态不变，并覆盖取代、fit/detail 隔离、ack 后再发布。`sameEvent`/`sameLease` 只比 typed 字段，`expectLineRoundTrip` 以真实 decoder 独立回读，不构成循环 oracle。

## P3 文档 / 测试缺口（均不阻塞）

### P3-1（低 / README 措辞过宽）lease 数量不符分支并不返回 typed event

- 位置：`core/rpc/README.md:673`（快照）“协调器返回的 lease 数量不符或最终编码异常返回 `InternalError`（不抛 invalid_argument），若已发布则保留 `coordinatorStatus=Published` 与可用 typed event（无 eventLine）”；实现 `terminal_bridge.cpp:133-138` 在数量不符时只设 `coordinatorStatus=Published`，`event`/`eventLine` 均空；头文件 `terminal_bridge.hpp:60-63` 的“whenever they could be applied”才准确。
- 建议：README 拆开表述为“最终编码异常：保留 Published 与带实际 leaseId 的 typed event、无 eventLine；lease 数量不符：仅 coordinatorStatus=Published、无 event/eventLine（按协调器契约不可达）”。

### P3-2（低 / README 把 codec 层覆盖面写进桥接测试）桥接测试无可表达“未知字段”，非法用例数也不是约 50

- 位置：`core/rpc/README.md:674` “约 50 个非法输入（…、NaN/Inf、未知字段）”。`terminal_bridge_test.cpp` 共 **76** 次 `expectInvalidInput` 调用；`TerminalEventMetadata`/`TerminalLeaseLayout`/`TerminalSubmission` 均为强类型结构，调用方无法注入未知 JSON 键、重复键或 `raw`，测试文件也没有未知字段用例（grep 仅见 `unknown role enum` 与变量名 `extra`）；未知字段仅在 `terminal_codec_test.cpp` 覆盖。桥接测试对 trace 非法 UTF-8 键也未单独覆盖（非法 UTF-8 只经 jobId/sessionId/maskId 三个字段；trace 值 NaN/负值有覆盖）。
- 建议：README 删去“未知字段”或注明“未知字段/重复键由 codec 层测试覆盖，桥接 API 不可表达”；数量改为 76。若后续动测试，可顺手补“非法 UTF-8 的 trace 键（负值/合法值）”与较大 payload（现有最大 1024 B）的 `readLease` 字节回归。

### P3-3（低 / 失败路径未做故障注入）InternalError 的三个分支只有静态审查

- 位置：`terminal_bridge.cpp:114-117`（预校验分配失败）、`:133-138`（lease 数量不符）、`:157-171`（发布后最终编码失败）；README `:674` 已声明未做失败注入。当前代码把三处都收敛到 InternalError，静态看无 `invalid_argument` 外抛且发布后保留 `coordinatorStatus`/已发租约的 typed event；实际 OOM/编码失败/计数不符行为没有可执行回归（`IntentCoordinator` 非虚接口，计数不符正常不可达）。
- 建议：接受当前静态保证；若以后给桥接加依赖注入或故障钩子，再补三个分支的断言（尤其“发布后失败仍能用 event 的 leaseId ack 回收”）。本轮无探针改动，风险低。

### P3-4（低 / 诊断文本卫生，静态确认）`result.error` 原样透传 codec 文本，可为多行或含非法 UTF-8 字节

- 位置：`terminal_bridge.cpp:118-123` 把 `error.what()` 放入 `result.error`；`terminal_codec.cpp:768-770` 对非法 trace 指标构造 `render.terminal.trace.<key>` 路径时直接拼接开放的 key。例：`metadata.trace = {{"k\nX", -1.0}}` 或 key 为非法字节 `"\xFF"` 且值为负时，InvalidInput 的 `result.error` 会包含换行/原始非法字节（协议状态不变，仍为 InvalidInput）。若调用方把 `result.error` 原样写进 UTF-8 JSON 行，含非法字节的文本在 nlohmann `dump()` strict 下可能再抛异常。
- 建议：非协议语义 bug；在错误信封/传输层统一做转义或清洗，或在桥接/README 说明诊断仅供本地日志。优先级最低。

## 建议处理顺序

1. 不需要修改 `terminal_bridge` 实现；本轮结论为可接受。
2. root 同步桥接章节时顺手修正 P3-1/P3-2 的 README 措辞与计数（行号以 14:39:35 快照为准，README 正并行编辑）。
3. P3-3/P3-4 留作后续测试增强与错误输出层加固，不阻塞本轮。


## Lead 后续处理（2026-12-20）

结论可接受、无确认功能 bug；P3-1（README 把 lease 数量不符与最终编码失败混写）已拆开：数量不符→InternalError+coordinatorStatus=Published、无 event/eventLine；实际 leaseId 填充后最终编码异常→InternalError+coordinatorStatus=Published+typed event、无 eventLine；两者不抛 invalid_argument。P3-2 已改 README 为 76 个 InvalidInput 用例并删去桥接测试中的“未知字段/约50”误述（未知字段由 codec 测试覆盖）。P3-3 三处 InternalError 分支无故障注入已在 README 明示。P3-4 保留为已知最低优先：result.error 可透传 codec 诊断（trace key 含换行/非法 UTF-8 时诊断可能多行/含非法字节），调用者日志/错误输出层应清洗或转义；未改桥接错误文本。并行 root 新增 CoreControlPlane 后最终 core 10/10、16150 checks（memory2308 watermarks150 lease393 intent698 json_codec3603 dispatcher97 hardening40 terminal_codec4712 terminal_bridge4059 core_control_plane90）；详见 core/rpc/README.md。
