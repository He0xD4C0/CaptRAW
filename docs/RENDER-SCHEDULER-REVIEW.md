# 渲染调度审查：leading single-flight latest-wins

> 范围：2026-12-20 未提交的 WP0 渲染调度改动（`useWorkbench.ts`、`renderGate.ts`、`render-gate.test.mjs`、`brush-e2e.mjs`，以及它们依赖的 `useRendering.ts`、`useEditing.ts`、`useDocumentState.ts`、事件桥和主进程 `image:update`）。本文是纯静态审查，不修改代码。Windows 无 Electron 依赖和原生构建物，未运行 GUI/native；只运行了 Node 26 的 `node --check`（相关 TS 文件）和 `node --test tests/unit/render-gate.test.mjs`（8/8 通过）。
>
> 总结：空闲立即发、在飞只保留最新态、`dispatchedRender` 阻止“预览先于 RPC 返回”的重复派发、同签名失败不自动重试，这些正常路径成立。发现两个应在 macOS 人工回归前处理的正确性问题：**取消/失效路径会永久卡在 busy**，以及**当前输入已变化但尚未派发时，同 revision 的旧帧仍会被接受并显示**。

## 1. 关键不变量逐条核对

| 不变量 | 结论 | 依据与边界 |
|---|---|---|
| 同一时刻最多一个在飞窗口 | 正常编辑路径基本满足；不是严格的 RPC 单飞 | `useWorkbench.ts:54-67` 在 `busy` 时返回 `wait`，只保留最新快照；`busy` 进入 deps，预览/错误清 busy 后 effect 重跑。`renderGate.ts:15-19` 在 busy 时不写 `dispatchedSignature`。但 `busy=false` 来自预览事件 `useWorkbench.ts:35`，不是 `window.captraw.update` Promise 已返回；若预览先于 RPC 返回且有新输入，effect 会立即发下一份，旧的 RPC continuation 尚未结束。另有错误事件清零 busy 的旁路，见 §3。 |
| 最新输入不丢 | 正常路径满足；取消/失效路径不满足 | 拖动期间每次 `setDocuments` 都换 `active.adjustments`，effect 以 busy=true 重跑但读取的是最新 `active`；busy 变 false 后同一次 effect 派发最新快照。`dispatchedRender` 按 JSON 签名区分输入。反例见 §2.1：取消只递增 revision、不改 busy，门永远返回 `wait`，恢复后的最新状态根本不会派发。 |
| 旧 revision 帧不覆盖新状态 | 旧“已派发 revision”的帧不会；旧“已派发快照”可能覆盖更新的未派发状态 | `useWorkbench.ts:32` 用 `frame.sessionId===idRef.current && frame.revision>=revision.current`。revision 只在 `renderDocument` 和失效路径递增，不在编辑/撤销时递增。`useRendering.ts:25-28` 的 `lastApplied` 防止旧 RPC continuation 覆盖较新 continuation，但无法阻止 effect 接受“等于当前 revision、却不对应当前 active 输入”的帧；见 §2.2。 |
| 失败不死循环 | 对 effect 派发的请求成立；直接派发有有限的一次自动重试 | `useRendering.ts:30-32` 仅当 id 匹配且 `rev===revision.current` 时清 busy；effect 派发前已记录签名，失败触发 effect 后 `renderGate` 因同签名返回 `skip`，不会循环；期间输入变化则只对最新输入再发一次。直接调用 `renderDocument` 的路径不写 `dispatchedRender`，失败后可能被 effect 自动补发一次（最多一次），见 §3.2。失效路径则可能不是重试而是永久等待（§2.1）。 |
| 打开/切图/关闭干净 | 成功路径干净；部分失败路径会落回旧的 busy 等待陷阱 | `openPaths`/`switchDocument` 在 `loading.current=true` 时令 effect 直接返回，循环结束后才清 loading/opening，旧会话帧由 sessionId 过滤；`closeDocument`/`endSession` 成功时清 active/frame/busy。失败且此前仍在渲染时，若已经 `++revision.current` 却未清 busy，就没有任何帧能再通过 revision 守卫来清 busy。逐点见 §1.1。 |

### 1.1 逐点说明

- **effect deps 中的 `busy`**：是 latest-wins 能继续派发的关键；在飞输入只更新 `active` 而不递增 revision。代价是任何“只让请求失效、不产生新终态”的路径都必须把 busy 释放掉，否则 effect 永远停在 `wait`。现有取消和失败关闭没有满足这个前提。
- **`dispatchedRender` 签名**：包含 `[idRef.current, active.image.id, active.profileId, active.adjustments, maskId, luminance, colorSampling]`（`useWorkbench.ts:57`），能覆盖请求的 adjustments、profileId、蒙版/亮度/取样开关以及换图。它没有包含实际发送给引擎的 `active.profile` 字符串，而是依赖 `profileId` 作为变更令牌；`runPrepared`、撤销和预设路径目前都同步维护 profileId，未找到现成漏增路径，但这是签名维护的隐含前提。直接调用 `renderDocument` 不更新该签名，因此失败补发和 `dispatchedRender` 的“最后一次派发”语义不一致。
- **`rendered.current` 与 `revision.current`**：`rendered` 记录的是 RPC continuation 已成功返回的最新请求（`useRendering.ts:25-28`），`revision` 是已派发/已失效的代号。`alreadyRendered` 同时要求 id、revision、adjustments、profileId、maskId、luminance、colorSampling 匹配，所以旧的 continuation 写了 `rendered.current` 不会让 UI 误判完成；`previewOutput` 和画布事务也检查 revision。问题只在于 `revision` 不表示“当前编辑意图”，只表示“最近派发或最近失效”。
- **预览事件先于 update RPC 返回**：若没有新输入，预览到达时 `rendered.current` 尚未写入，`alreadyRendered=false`，但签名等于 `dispatchedRender`，门返回 `skip`，不会重复派发；随后 RPC continuation 写入 rendered。若已有新输入，预览将 busy 清 false 后立即派发下一 revision；旧 RPC 即使稍后才完成，`alreadyRendered` 因 revision 不等而为 false，`lastApplied` 也会让最终较新的 continuation 胜出。因此这个窗口不会导致重复或最终旧结果覆盖，但意味着两个 update invoke 可以短暂并存，且 `busy=false` 不等于旧 RPC 已结算。
- **错误事件清 busy**：`useWorkbench.ts:47` 对所有 `event.event==='error'` 无条件 `setError`、`setBusy(false)`，不校验 session/revision/请求归属。若错误来自旧请求或其它任务，而较新的请求仍在飞，会把 busy 提前清掉，使 effect 派发下一请求，破坏单飞假设；旧请求后续的 catch 因 revision 不匹配也不会再收回 busy。
- **catch 后自动重试**：effect 派发的失败不会重试相同签名（符合预期）。`openPaths`、`switchDocument`、`runPrepared`、`flush`、预设同步等直接 `renderDocument` 的失败不写签名，若 busy 此时由 true 变 false，且 `alreadyRendered=false`、签名不等于旧值，effect 会自动再发一次；这是有限的一次，不是死循环，但失败调用方可能看到两次尝试。`runPrepared` 的 catch 还会在 loading 仍为 true 时补渲染回滚源文档，回滚也失败后 finally 清 loading，可能再触发上述一次补发。
- **loading/opening 清除时机**：成功打开/切图时 `await renderDocument(entry)` 已让 continuation 写好 `rendered.current`，之后 `finally { loading.current=false; setOpening(false) }` 触发 effect，若预览/字段未变则 `alreadyRendered=true` 直接 `clear`。若预览先于该 continuation 到达，事件先清 busy，但 loading 期间 effect 返回；loading 清掉后的重跑会因 rendered 已就绪而清签名，不漏发。若 RPC 成功而预览一直不来，busy 仍保持 true，这是现有“预览才代表完成”的语义，不是本次新增但值得用回归覆盖。
- **`openPaths` 多图循环**：进入循环前 `loading.current=true`、`setOpening(true)`、`setBusy(true)`，effect 在 loading 期间全部早退；每张图 `setActiveId/idRef` 后直接 `await renderDocument(entry)`，旧图的延迟预览因 sessionId 不匹配被丢弃。最后一张的 continuation 在 `finally` 清 loading/opening 前完成，正常收尾干净。若循环中某张直接渲染失败，catch 清 busy，随后可能对失败图自动补发一次；若 `captraw.open` 自身在首张失败，旧 active 的 `alreadyRendered` 仍可让它直接 clear，不会发脏请求。
- **`switchDocument`**：同样用 loading 屏蔽 effect；重新打开后先更新 docs，再改 `idRef/activeId`、清 frame，再直接渲染。旧会话的预览因 id 改变而失效。失败路径沿用上面的直接调用重试规则；新会话 id 通常已变，旧 rendered 不会误命中。打开过程中旧 `idRef` 仍指向旧图，旧图预览可能短暂进入 state，但 `.workbench` 处于 inert 且随后被 `setFrame(undefined)` 清掉，属于过渡显示而非最终覆盖。
- **`closeDocument`**：非活动文档关闭不触碰渲染；活动文档关闭先 `++revision.current`、loading=true，再等 `captraw.close()`，成功后清 `idRef/activeId/frame/detail/busy`，剩余文档走 `switchDocument`，旧帧被旧 session/revision 挡住。若 `captraw.close()` 抛错，catch 只设 error 后返回，finally 只清 loading/opening；若关闭前 busy=true，当前 revision 已递增、旧帧被拒、busy 无人清，回到 §2.1 的卡死。
- **`endSession`**：先 `++revision.current`、`resetEditing()`，再关闭引擎并 forgetSession；成功时清空 docs、active、frame/detail、busy。`resetEditing` 清手势但未复位 `rendered.current/lastApplied/dispatchedRender`；新会话/新图 id 和单调 revision 使旧值不会误匹配，因此不是当前可复现的脏读。失败时 `resetEditing` 已执行、revision 已递增、docs/active 未清；若原 busy=true，同样没有终态清 busy。

## 2. 已确认缺陷（静态可确定，附时序）

### 2.1 [高，阻塞] 取消/失效只递增 revision，不释放 busy，调度永久停在 `wait`

相关位置：`useEditing.ts:128-140`（`cancelGlobal` 非 linked 分支、`cancelEdit`）、`useWorkbench.ts:54-67`（effect 的 `wait`）、`useWorkbench.ts:32-35`（revision 过滤与 `setBusy(false)`）、`useRendering.ts:21-32`。

1. 初始状态 A 已完成（revision=R，busy=false）。用户拖动滑杆、在数值框输入或拖动裁切，触发 `edit/editGlobal(transient=true)` 到 B；effect 以 leading 立即派发 B，`renderDocument` 将 revision 设为 R+1 并 `setBusy(true)`。
2. B 的预览/RPC 尚未终结时，用户按 Esc。`cancelGlobal`/`cancelEdit` 恢复 A，执行 `++revision.current`（成为 R+2），但没有 `setBusy(false)`，也没有派发恢复后的 A。
3. 恢复 A 导致 effect 因 `active.adjustments` 变化重跑；此时 `busy=true`，`renderGate` 返回 `wait`，不派发。
4. B 的预览帧到达 revision=R+1：监听器要求 `frame.revision>=revision.current`（R+1>=R+2 为假），帧被丢弃，不能执行 `setBusy(false)`。
5. B 的 update RPC 若成功，continuation 可能写入 `rendered.current`（旧 revision），但不改 busy；若失败，catch 要求 `rev===revision.current`（R+1===R+2 为假），也不清 busy。没有任何路径再把 busy 置 false；effect 不会因 busy 重跑，A 永远不会重新派发，`.rendering` 与 busy 禁用态一直保留。

**触发面**：`AdjustmentsPanel` 的滑杆/数值 Escape（`Panels.tsx:26-46`）经 `cancelEdit` 走 `cancelGlobal`/`cancelEdit`；裁切等 transient 手势也走 `cancelEdit`。旧实现不依赖 busy，会在失效后另起一次渲染，因此这是本次改动引入的回归。`closeDocument` 的 `captraw.close` 失败分支（`useWorkbench.ts:115`）以及 `endSession` 的 close/forget 失败分支（`:101-102`）在 busy=true 时同样命中。

**最小修复建议**：让失效路径在递增 revision、恢复/清理状态后释放旧渲染的等待权，触发 effect 用新 revision 派发恢复后的 active 快照。例如给 `useEditing` 的 options 增加 `setBusy`，在 `cancelGlobal` 非 linked 分支和 `cancelEdit` 的 `++revision.current` 之后调用 `setBusy(false)`；`closeDocument` 的 close catch/finally、`endSession` 的失败分支也要保证 busy 被清掉（无 active 时保持 false）。旧请求的帧因 revision 更小仍会被拒，旧 RPC continuation 仍受 `lastApplied`/revision 约束，不影响最终结果。若要严格保持 RPC 单飞，则应在旧请求终结时只释放 busy 而不采纳其帧，再由 effect 派发最新快照；无论哪种，都不能让 revision 已失效而 busy 仍等待该帧。

### 2.2 [中高] 编辑/撤销改变当前意图但不递增 revision，同 revision 的旧帧会被接受并显示

相关位置：`useWorkbench.ts:32-38`、`useWorkbench.ts:54-67`、`useRendering.ts:21-28`。

1. A 已渲染（revision=R，busy=false）。用户改成 B，leading 派发 revision=R+1，busy=true；RPC/预览尚在飞。
2. 用户继续改成 C（或按撤销回到 A）。`setDocuments` 让 `active.adjustments` 改变；编辑和 `undo` 都不递增 `revision.current`，所以它仍是 R+1。effect 因 busy=true 返回 `wait`，仅保留 C/A 为最新意图。
3. B 的预览事件到达：sessionId 匹配，`frame.revision=R+1 >= revision.current=R+1` 为真，监听器接受它：`setFrame(B)`、`updateDocument(previewToken=B)` 并 `setBusy(false)`。此时界面控件/文档已是 C（或 A），画布却显示 B。
4. busy 变 false 触发 effect，才派发最新 C/A 为 R+2；新帧到达前 B 一直可见。若 R+2 请求失败，catch 清 busy 并显示错误，界面停在“控件是 C/A、画布仍是 B”的旧帧状态，直到再次输入。若 R+2 成功，最终收敛，但旧帧已经覆盖过新状态。

**证据**：`brush-e2e.mjs:86-90` 在 Undo 后释放被挂起的 stroke update，并显式等待 `framesBefore+2` 个 fit 帧；当前实现下这两个帧正是被 Undo 的 stroke 旧帧（R+1）与 Undo 后重渲染帧（R+2）。测试以此接受旧帧出现，而不是验证“旧帧不得画到新状态”。这不是最终 revision 倒序覆盖（`lastApplied`/`>=` 仍保证最终新帧胜出），而是“当前意图已有更新、但尚未获得新 revision”时的中间错误显示，按不变量文字应判不满足。

**最小修复建议**：把“最新意图签名”作为独立 ref 在每次 render 更新（与 §1.1 的签名一致），并记录每个已派发 revision 对应的签名；接收到非 detail 预览时，先判断它是否仍对应当前意图，而不只比较 revision：

```text
desiredSignature.current = signature            // 每次 render 更新
if frame.revision < revision.current: return    // 已失效的旧请求
if revisionSignature(frame.revision) !== desiredSignature.current:
  // 旧请求已终结，但不采纳其像素/预览 token
  setBusy(false)                                // 释放 effect，随后派发最新意图
  return
// 采纳 frame，setFrame/updateDocument/setBusy(false)
```

detail 帧也应做同样的意图签名校验（但不应用它清 busy）。这样旧帧不会绘制，effect 仍能在旧请求终结后立即发送最新快照；若同时修 §2.1，失效路径可复用同一个“释放 busy 而不采纳旧帧”的辅助路径。

## 3. 其余风险、反例与尚未验证项

### 3.1 [中，静态行为确定；触发时序未实测] 任意 error 事件清 busy 会让旧请求未结算就派发新请求

1. A 已派发 R+1，busy=true；用户在飞期间改成 B，effect `wait`，`dispatchedRender` 仍为 A 的签名。
2. 在 A 的 update invoke 仍未 reject/return 时，收到一条 error 事件（可能来自旧回调、先前工作或错误被 ART 回调异步报告）。
3. `useWorkbench.ts:47` 无条件 `setBusy(false)` 并设 error。effect 随即把 B 当成空闲态的新输入派发为 R+2；此时 A 的 RPC 仍未终结，违反严格单飞，且旧的错误文案可能覆盖新请求的状态。
4. A 的后续预览因 revision<R+2 被过滤，它的 RPC continuation 仍可能写 `rendered.current` 旧 revision；B 成功则最终正确，B 失败则旧帧/旧错误保留。当前代码没有请求 id/session/revision 的归属检查，无法从事件本身证明它属于 A，因此将此列为时序风险而非已复现崩溃；需用主进程延迟 error 事件的测试确认生产是否可触发。

建议 error 事件至少携带或由订阅侧按当前 session/rev 归属过滤；不要用通用错误事件清掉一个更新的在飞请求的 busy。若把 error 当作当前请求终态，也应走“释放 busy、丢弃旧帧、由 effect 派发最新”的同一路径。

### 3.2 [低] 直接调用 `renderDocument` 失败时可能自动补发一次

`openPaths`、`switchDocument`、`runPrepared`、`flush`、`usePresetSync`、`whiteBalance` 等直接调用不设置 `dispatchedRender`。失败时 `useRendering.ts:31` 清 busy，若之前已成功渲染过且 `dispatchedRender` 被清空，或当前签名不同于旧签名，effect 会把失败快照当作未派发输入再发一次。它只发生一次（effect 派发前写入签名，第二次失败后 `skip`），不是死循环；但“失败终端只尝试一次”的语义并未对所有调用方成立。建议记录 `origin`/request token，失败后把该签名标为已失败，只有输入变化才允许下一次派发；这也便于区分仅人工触发与自动补发。

### 3.3 其它静态观察（未发现当前可复现错误）

- 签名不含 `active.profile` 字符串、deps 也不含它；这依赖所有 profile 变化都递增 profileId 的约定。当前撤销/取消/`runPrepared` 都恢复 profileId，`useRendering.ts:27` 只在成功 continuation 中写派生 profile，未找到现成漏增路径；仍建议在类型或测试中固定这个前提，避免未来改签名时漏掉真实请求参数。
- `rendered.current` 的旧写不覆盖新状态：旧 RPC 若晚于新 RPC 完成，`rev>=lastApplied` 为假；旧完成早于新 RPC 时也只留下 revision 不匹配的旧记录，`alreadyRendered`/`previewOutput`/`beginCanvasEdit` 都要求当前 revision，因此目前只影响过渡字段，不会让旧帧被当完成。
- 多图打开和切图期间旧 session 的预览不会混入新图；没有发现由此导致的丢帧。真正的多图风险是前面两种失效/意图问题：任何一张的取消/失败都应按活动文档的请求归属处理，而不是靠全局 busy 猜测。

## 4. 测试评估

### 4.1 `render-gate.test.mjs`

- 已覆盖：空闲立即 `dispatch`、busy 时 `wait` 且不覆盖在飞签名、`alreadyRendered` 优先于 busy/同签名而 `clear`、同签名 `skip`、调整/蒙版/亮度/取样/profile/image/doc 任一变化在空闲时重新 `dispatch`、用字符串手写状态模拟“预览先于 RPC 后 skip → 失败 skip → 新输入 busy wait → busy 清后 dispatch → 已渲染 clear”的一步决策，以及输入不可变。Node 26 下 8/8 通过。
- 未覆盖：真实 React effect 的依赖触发与异步状态提交（特别是 busy 永远保持 true 的取消路径）；`rendered.current`、`revision.current`、`lastApplied` 的真实写入顺序；`window.captraw.onEvent` 的 session/revision 过滤；预览先于 RPC、RPC 先于预览、RPC reject 后 error 事件等交错；直接 `renderDocument` 调用、打开多图、切换、关闭、`endSession`、取消手势和错误事件。签名是在测试里另写的一份数组，而不是从实现导出，字段一旦漂移测试不会发现。测试断言 `step` 对任意输入都按模型推进，未表达“effect 根本没重跑”或“revision 已递增而 busy 未清”，所以 8 个通过不能证明 §2.1/§2.2。

### 4.2 `brush-e2e.mjs` 的 `__holdFirstUpdate` 与两帧等待

- 合理之处：在真实 `image:update` IPC handler 前挂起首个更新，消除了对 90ms debounce 时钟的依赖；`draw(..., false)` 后等待 `__heldUpdate`，随后 Undo、再释放，能实际覆盖“leading 已发但 preview 尚未被采纳时 Undo”的路径。line 85 还断言被挂起请求确实包含新 stroke 的 prepare id，能防止它在错误时机释放后直接漏测。这比旧 `page.clock.pauseAt` 更贴近新调度。
- 不严谨之处：`__holdFirstUpdate` 是全局一次性布尔，`image:update` 包装器不按请求内容/rev 匹配。若挂起期间先来的是遮罩/预览/其他待处理更新，它会被扣住；随后 line 85 的断言会失败（需确认释放/handler 结束，否则可能留下悬挂 promise），而不是准确说明调度错误。建议在 handler 内匹配目标 stroke 的 adjustments 内容或给更新分配测试 token，并在 finally 中保证释放。
- `framesBefore+2` 只数 fit 帧个数，不校验每帧的 revision、URL 或对应输入，也不检查第二帧到达前画布是否已经显示被 Undo 的 stroke 帧。重复/额外帧可能提前凑数（后续 `ready()` 的 `.rendering hidden` 与 canvas dataset 检查能挡住部分误报，但不能证明中间未显示旧帧）；反过来，如果核心合并了被挂起请求的帧、或只产生一帧，等待会一直等到 Playwright 默认超时（不是无限死等，但会以超时误报）。它实际上把 §2.2 的过渡旧帧当成预期行为：修正 §2.2 后此测试应改为等待“撤销后请求对应的 revision 帧”并验证旧 revision/旧签名从未成为最终画面，而不是等待总帧数 +2；等待结束条件要带明确 revision/URL 与 finally 中的释放/清理。

### 4.3 其它 E2E 的 180ms（及 140/160/90ms）等待

- `control-gesture-e2e.mjs:20-22`、`look-amount-gesture-e2e.mjs:21-24`、`parametric-gesture-e2e.mjs:14`、`global-boundaries-e2e.mjs:34-35`、`viewport-lifecycle-e2e.mjs:22-26`、`shortcuts-e2e.mjs:24-29` 等 helper 都是“固定等 180ms → 等 `.rendering` 隐藏 → 等 canvas 对应最新帧”。仅因 leading 更快返回，单次动作通常不会让它们更容易失败：如果渲染在 180ms 内完成，hidden 自然通过，随后 canvas/最新帧的等待仍有效；如果没有完成，hidden 会真正等待。旧 90ms debounce 下 180ms 还承担“等计时器至少启动”的作用，新实现不再需要它，注释中的 90ms 文字已过时（如 `control-gesture-e2e.mjs:20`、`global-boundaries-e2e.mjs:35`），不是产品错误但会误导后续测试维护。
- 真正的时序不稳定性在“动作之间按固定毫秒假设状态”：`look-amount-gesture-e2e.mjs:47-55` 每步只等 90ms 后立即 Escape，若此时某个 Look 更新仍在飞，就会踩中 §2.1 的取消卡死，`idle()` 因 `.rendering` 永不隐藏而超时；`control-gesture`/`parametric` 的 Escape 大多先 `await idle()`（渲染已完成、busy=false），反而不能覆盖“在飞取消”的回归。`shortcuts` 的连续按键和这些 helper 的固定延迟在快机器/慢核心上也可能出现一次动作产生不同数量的中间 leading 帧，已有测试若依赖帧数量或某时刻 `.rendering` 可见性，会有误判风险；应改为按请求 revision/最新帧 URL、`updates` 记录或 Playwright `expect.poll` 同步，不要依赖固定毫秒。
- `global-boundaries` 的 settle 记录首个帧 revision 后睡 180ms 比较是否出现第二 revision，能缓解旧 debounce，但同样把 180ms 当“没有更多排空工作”的代理；在核心很慢时不能证明没有后续 leading 帧，建议 wait 到目标 revision 或稳定的 update trace，而不是日志式检查。

### 4.4 建议补的测试

1. **调度器状态机单测（fake timer/纯 reducer）**：把“desired signature、in-flight signature/rev、rendered rev、busy、pending 最新 intent”抽成纯状态机或可注入时钟的 hook 测试；断言取消时只进入一次有效派发、旧帧被丢弃并释放等待、随后派发恢复快照；旧 RPC 晚返回不覆盖新 continuation；同签名失败不再自动发；直接调用失败最多补发一次；预览先于 RPC/无新输入不重复；预览先于 RPC/有新输入只发最新。现有 `render-gate` 测试可作为决策表种子，但不能替代这一层。
2. **React/事件集成测试（不启 Electron，mock `window.captraw`）**：用 deferred Promise 模拟 update，手工控制先 emit `preview` 再 resolve/reject、先 resolve 再 emit、emit 旧 error 再发新请求、取消后 release 旧请求；断言 `frame`、`detailFrame`、rendered revision、busy、控件/adjustments 的对应关系。重点把 §2.1 的“Escape 时 update 未决”、§2.2 的“Undo 后旧 preview 到达”写成确定性测试，并覆盖 `openPaths` 两张图、`switchDocument`、活动/非活动 `closeDocument`、`endSession` 及 close/forget 失败。
3. **E2E（主进程 IPC hold）**：给 `look-amount-gesture-e2e` 或 `control-gesture` 增加“挂起真实 update → 滑杆/数值 Escape → 断言 `held` 的请求为被取消值、释放后 `.rendering` 消失、最终 canvas 像素回到 Esc 前状态、undo/redo 与多图联动不串”的确定性用例；hold 条件按 adjustment 字段/请求 id 匹配，并在 finally 释放。Brush 用例用“撤销后请求的 revision 已到达且 canvas/最新帧一致”替代 `+2` 帧计数，同时验证持旧请求期间画布未显示旧 stroke 帧（若 §2.2 修好）。
4. **测试基础设施**：把 `waitForTimeout(180)` helper 改为记录 `image:update` revision 与 `preview` 帧，按“最新派发 revision 的 fit 帧已显示且 busy=false”轮询；保留真实隐藏窗口、可见性/像素断言，但不要以毫秒数代替协议终态。macOS 实机上还要分别记录 leading 首次帧延迟、拖动期间只派发一份在飞、Esc/切图/关闭的真实像素和资源清理。

## 5. 优先级与 macOS 手动回归判断

| 风险 | 优先级 | 是否阻塞正式 macOS 手动回归 |
|---|---|---|
| §2.1 取消/失效后 busy 永久卡住 | **高，阻塞** | **是**。Escape 发生在渲染未决时即可复现静态确定的永久等待，滑杆/数值框/裁切都是用户常用路径；先修复并在主进程 hold 更新下验证，否则后续人工回归会被卡死界面污染。仅修 `cancelGlobal/cancelEdit` 不够，close/endSession 失败分支要一起处理。 |
| §2.2 同 revision 旧帧被接受并显示 | **中高，阻塞验收声明** | **建议同轮修复后再跑正式回归；不修则不能签署“旧 revision 帧不覆盖新状态”通过。** 它通常最终收敛、不是数据永久写坏，但用户会看到控件已 Undo/新值而画布仍是旧 stroke；若新渲染失败则旧帧持续保留。修复后同步改 brush 用例的 `+2` 期望。 |
| §3.1 通用 error 事件清 busy 导致旧请求未结算就发新请求 | **中，先补测试再定** | 单独不必然阻塞一次手动冒烟，但阻塞“严格单飞”结论；在正式验收前至少加延迟错误事件测试并按当前 session/rev 归属过滤，避免旧错误干扰新请求。 |
| §3.2 直接调用失败自动补发一次 | **低** | 否；有界且不丢最终结果，但应明确语义并加测试，避免未来误当无限重试或掩盖真实失败。 |
| §4.2/§4.3 测试的两帧计数、固定毫秒与 hold 条件 | **中（测试质量）** | 不阻塞人工操作本身，但阻塞把这些测试结果当作调度不变量证明；按 §4.4 换为 revision/事件驱动并补在飞取消用例后，才能作为 macOS 回归门禁。 |

**判断**：当前实现不应直接进入正式 macOS 手动回归验收。先修 §2.1 的 busy 释放（并覆盖 close/endSession 失败）及 §2.2 的意图签名校验，补齐 §4.4 的确定性测试，再在 macOS 上用真实应用验证 leading 首帧、拖动期间单飞、Esc/切图/关闭/失败后的 busy 与像素；Windows 侧无需也不应尝试编译 Electron/native 来替代这次静态审查。

## 6. 后续处理记录（2026-12-20，lead）

- §2.1：`cancelGlobal` / `cancelEdit` 递增 revision 后调用 `setBusy(false)`（`useEditing` 新增 `setBusy` 选项）；`closeDocument` 的 close 失败分支、`endSession` 的失败路径也释放 busy。未经 React/E2E 实跑。
- §2.2：`useWorkbench` 增加 `desiredRender` 与当前 revision 的请求签名；`renderDocument` 包装器（含直接调用的路径）登记 `{revision,signature}`；预览事件先经纯函数 `frameGate`：旧签名的 fit 帧只释放 busy、不采纳，旧签名 detail 帧静默丢弃。`frameGate` 已加入 `tests/unit/render-gate.test.mjs`，10 条通过。
- 未修：§3.1 通用 error 事件仍无条件释放 busy；§3.2 直接调用失败后可能由 effect 补发一次；E2E 的固定毫秒等待未重构。
- `brush-e2e.mjs` 的 `framesBefore+2`：`window.__brushFrames` 记录的是主进程送达的全部预览事件（含被应用丢弃的旧签名帧），修 §2.2 后旧帧仍会在测试监听器里出现一次，再由 undone 帧收敛，因此保留等待数值；该测试仍需 macOS 实跑确认。

### 复审结论（scheduler-review，静态复审，未实跑）

- §2.1 的“永久显示正在显影”主症状已消除：取消确实在 revision 递增后清 busy，旧 RPC 的 continuation/catch 也受 revision 守卫，不再卡住 busy。但修复不完整：**取消/关闭失败后可能跳过重渲染**。典型时序：首个 transient 编辑 A 已派发且仍在飞，指针抬起提交后用户立刻开始第二个手势 B；取消 B 会恢复到 A 并把 revision 从 R+1 递增到 R+2、清 busy，但 `dispatchedRender` 仍是 A 的签名，`requestSignature.revision` 仍是旧 R+1。effect 此时 `busy=false`、`alreadyRendered=false`，却因 `signature===dispatchedRender` 返回 `skip`，A 的旧帧又因 revision 更小被过滤，最终 busy 虽为 false 但新 revision 的 A 从未渲染。`closeDocument` 的 close 失败、`endSession` 的 close/forget 失败在“当前签名等于在飞签名”时同样命中。建议失效路径统一清 `dispatchedRender`（或让 `skip` 仅在登记的派发 revision 等于 `revision.current` 时成立）；仅加 `setBusy(false)` 不足以释放已失效的同签名派发。
- §2.2 的正常旧帧路径已修：输入/Undo 改变后 effect 先更新 `desiredRender`，旧签名 fit 帧到达时只清 busy、不写 frame/token，旧 detail 直接 drop；busy 释放后 effect 以新 revision 派发最新签名。旧 RPC 晚完成仍由 revision 与 `lastApplied` 隔离；`previewOutput` 同 revision、同快照的帧因 `request.signature===desiredSignature` 继续接受。仍有两个边界：其一，`desiredRender` 只在 passive effect（及包装器调用时）更新，commit 后、effect 前的极窄窗口内若旧帧先到，门仍看到旧 desired 并可能接纳，建议在 render 阶段同步更新该 ref；其二，`frameGate` 对 `!request || request.revision!==frameRevision` 直接 `accept`，比注释声称的“只接受仍对应 desired 的帧”宽松。当前调用点在此前已有 `frame.revision>=revision.current`，正常流程每次派发也会同步登记同一 revision，因此未找到可实际产生更高 revision 帧的现有路径，但建议把不匹配/无登记改为 `drop`（不要释放 busy），并把测试中 `frameRevision:8, request:7 => accept` 改为拒绝，避免未来协议或乱序把未知帧画上屏。
- 其余复核：`renderDocument` 包装器在 `renderDocumentBase` 同步递增 revision 后、事件任务开始前登记 `{revision,signature}`，单条登记足以配合入口的 `frame.revision>=revision.current` 过滤所有更旧 revision；未发现旧帧清除新请求 busy 的路径。`openPaths`/`switchDocument` 的直接调用都会经包装器登记 desired/request，旧会话帧仍由 sessionId/更小 revision 过滤。`closeDocument`/`endSession` 成功后清 active 的路径仍干净。`brush-e2e.mjs` 的 `+2` 仍成立：测试自己的 `__brushFrames` 监听器会记下被应用 drop 的 held stroke 旧 fit 帧，随后记下 undone 新 fit 帧；应用修复后旧帧不再上屏，但按当前测试计数方式仍会收到两个事件，因此 `+2` 不改也会通过，只是仍不能证明两帧分别是旧/新意图。Node 26 下扩展后的 `render-gate.test.mjs` 10/10 通过，相关 `node --check` 通过；未运行 Electron/native。
- 建议：先补“首个编辑仍在飞时取消第二个手势”和“close/endSession 失败后恢复渲染”的确定性测试，并修同签名失效跳过（高）；随后收紧 `frameGate` 对 revision 不匹配帧的默认接受，在 render 阶段同步 desired 签名（中）；三项处理后再进行 macOS 手动回归。上一轮 §2.1 的 busy 卡死、§2.2 的主要旧帧上屏路径可判为已修，但不能据此判整个失效/成帧边界已完全收口。

### lead 最终处理（2026-12-20）

- 针对复审指出的“同签名失效被 `skip`”残留，lead 又加入 `invalidateRender()`：`useEditing` 的 Options 把 `setBusy` 换成 `invalidateRender`，`cancelGlobal`、`cancelEdit`、`closeDocument` 的 catch 与 `endSession` 的 catch（以及成功关闭活动文档时）调用它，清空 `dispatchedRender` 并 `setBusy(false)`；`renderDocument` 包装器也登记 `dispatchedRender`，因此同签名失效后 effect 不会再被 `skip` 跳过。`frameGate` 现为纯函数，`tests/unit/render-gate.test.mjs` 10 条通过（Node 26）。
- 以上为静态/纯函数单测层面的处理记录，未运行 React 或 Electron/E2E，不改变上文原审查结论；复审剩余边界**尚未收紧**：`frameGate` 对 `request` 不存在或 `request.revision !== frameRevision` 仍返回 `accept`；`desiredRender` 仍只在 passive effect（及包装器调用时）更新，commit 后、effect 前的窄窗口未消除。§3.1 通用 error 事件无条件释放 busy、§3.2 直接调用失败后 effect 至多补发一次、E2E 固定毫秒与 `+2` 帧计数等问题也未在本轮改变。

### Round45 补修（2026-12-20，静态/Node 单元测试）

- `frameGate` 收紧：`request` 缺失或 `request.revision !== frameRevision` 现在返回 `drop`（不释放 busy、不写 frame/token）；仅当登记 revision 匹配且 `request.signature === desiredSignature` 返回 `accept`；登记匹配但签名已被新意图替代时，fit 返回 `release`、detail 返回 `drop`。`tests/unit/render-gate.test.mjs` 更新未知请求/不匹配 revision 的期望，并补齐 fit/detail 两种不匹配拒绝；**10/10 tests 通过**（Node 26.13.1）。
- `useWorkbench.ts` 在组件 commit 后以 `useLayoutEffect` 同步 `desiredRender.current`（无 active 时清空），覆盖 commit 到 passive effect 之间的旧帧窗口；passive effect 与 `renderDocument` 包装器仍设置同一签名，`renderGate`/`invalidateRender` 语义未变。未做 render-phase 写 ref（避免并发生成被丢弃的渲染树污染 ref），layout effect 同样在任何后续事件任务前完成。
- 边界：未运行 React、TypeScript 构建、Electron 或 E2E；`node --check` 对 `renderGate.ts`、`useWorkbench.ts`、`render-gate.test.mjs` 通过，`git diff --check=0`。§3.1 通用 error 事件仍无条件清 busy、§3.2 直接调用失败后 effect 至多补发一次、E2E 固定毫秒等待与 `+2` 帧计数未改；这些问题与真实 macOS 手动回归仍在未完成范围。

### Round47 补修 §3.1（2026-12-20，静态/Node 单元测试）

- 协议归属（向后兼容）：`EngineEvent` 的 `error` 变体新增可选 `sessionId?: string; revision?: number`（`packages/contracts/index.ts`）；原生 `native/src/core.cc` 的 `EngineImpl::error` 发送 `{"event":"error","message":...,"sessionId":id,"revision":revision}`。既有无字段 error 生产者仍是合法的无归属错误。未在 Windows 编译 native（缺依赖）；该 JSON 构造与文件内 `publish` 帧已有同形字段一致。
- 渲染器纯函数 `errorGate`（`apps/desktop/src/lib/renderGate.ts`）：无归属 → `show`（只显示，不释放 busy）；带归属且 sessionId 与当前 `idRef`、revision 与当前 `revision` 都匹配 → `show-release`（显示并按当前请求终态释放 busy）；旧 session、旧 revision 或仅部分归属 → `ignore`（不显示也不释放 busy）。`useWorkbench.ts` 的 error 监听改为调用该函数，移除原先无条件 `setBusy(false)`；已无归属的菜单/许可错误不会干扰仍在飞的渲染，旧渲染错误不会覆盖当前错误/状态。
- 测试：`tests/unit/render-gate.test.mjs` 新增 `errorGate` 用例（无归属、当前、旧 revision、旧 session、部分归属），**11/11 tests 通过**（Node 26.13.1）；`node --check` 对 `renderGate.ts`/`useWorkbench.ts`/`render-gate.test.mjs`（及契约文件如支持）与 `git diff --check=0`。未运行 TypeScript 构建、React、Electron 或 native/E2E；真实 Core 是否在 error 回调后同时拒绝 update RPC、以及当前归属 error 提前释放 busy 与 RPC 收尾的时序仍需主进程故障注入/E2E 实测。
- 仍未处理：§3.2 直接调用失败后 effect 至多补发一次；E2E 固定毫秒等待与 `+2` 帧计数；当前归属错误作为终态提前清 busy 的严格单飞证明。本轮不将整个调度复审或 macOS 回归标为通过。
