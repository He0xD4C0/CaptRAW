# 显示路径与资源生命周期审查（2026-12-20）

> 审查基线：2026-12-20 CaptRAW 0.66.0-beta.1 工作树（含 WP0 未提交改动）。只做源码审查与文档，不改代码、不提交。
> 范围：渲染进程显示链路、纹理/URL 生命周期、PNG 写出成本与后续验证边界；不重复 GPU 调研内容。

## 1. 当前渲染进程显示路径

### 1.1 Core 发布与宿主映射

- Core 在 `publish` 中无条件写 sRGB PNG（`native/src/core.cc:239-261`，`writePreview` 见 `76-86`）；帧同时带 `mask`、`luminance`、`linear`（`255-258`）。
- `update` 决定线性附件：`linearEnabled = !before && (HDR 编辑模式 || linearPreview || requestedMonitor 非空)`；`monitorSpace = (requestedMonitor 为空 || HDR 模式) ? "rec709-linear" : requestedMonitor`（`core.cc:474-477,535`）。
- 显示 P3 时 Core 已在 `linearPixels` 中完成 sRGB 传递编码（`native/src/float-preview.cc:67-78`，尤其 `75`）；`rec709-linear` 保持线性值。
- `linearWindow` 写 `.rgba16f` 并生成 `linear` 描述（`core.cc:160-171`）；`floatPreviewReady` 接转换与写出（`172-184`）。
- Shell 默认请求 P3：`apps/desktop/electron/ipc/images.ts:11` 把 `monitorPreview` 缺省为 `display-p3`。
- 对比视图 `apps/desktop/electron/ipc/comparison.ts:44` 传 `monitorPreview: monitorSpace ?? 'display-p3'`，`monitorSpace==='rec709-linear'` 时另传 `linearPreview`。
- `apps/desktop/electron/main.ts:57-93` 把 Core 帧映射成 `captraw://preview/<sessionId>/<basename>`：PNG 存入 `frames`（`64-67`），`mask`/`luminance`/`linear` 各自登记同表并加 URL（`70-86`），随后 `send`（`87`）。
- 按 `kind` 记住当前 `registered` token，`pinned` 为仍显示的 fit/detail/before token（`main.ts:88`）；从 `frames` 头部删除不在最近 12 个且未 pinned 的条目并立即 `rm` 文件（`89-90`）。
- 删除发生在 `send` 后同一轮，不等待渲染进程 fetch 完成，存在理论 404/ENOENT 窗口（`.agents/MEMORY.md` 已记录该风险）。
- 协议处理 `main.ts:274-282` 依次查 `frames`、`comparisonFrames`、`synchronizer.previews`、`presetPreviewSynchronizer.previews`、`objects.previews`，用 `net.fetch(file URL)` 返回并加 `Access-Control-Allow-Origin: *`；找不到返回 404 `Expired preview`。
- 对比帧有独立清理（`comparison.ts:32-33`、`main.ts:44`）。
- 渲染进程只在 `useWorkbench.ts:31-38` 接 `preview` 事件：校验 `sessionId===idRef.current` 且 `revision>=revision.current`。
- `kind==='detail'` 只更新 `detailFrame`；否则 `setFrame`、丢弃不匹配的 `detailFrame`、`setBusy(false)`、更新状态栏，写 `previewToken`（`useWorkbench.ts:36`），并用 PNG `new Image()` 生成 180px JPEG 缩略图（`37`）。

### 1.2 sRGB PNG 仍被谁消费

- 宿主：`main.ts:64-67,87` 依赖 `frame.file` 存在并登记 token；`frames` LRU 与 `rm`（`89-90`）按 PNG 路径运作。
- 每次帧 URL 变化都会无条件用 `new Image()` 加载 PNG：`Viewport.tsx:62-66`（fit）、`67-71`（detail）、`48-49`（对比 before/beforeDetail）、`72-79`（亮度图）；effect 清理只置 `valid=false`，不取消加载。
- 即使 P3/WebGPU 就绪，这些 PNG 解码仍发生。
- Canvas2D 主画布在 `!linearActive` 且没有 P3 源时画 PNG（`Viewport.tsx:274-279`）；优先级是 `p3Image(frame) || image`。
- `wantsP3` 在亮度图或 `dustView` 开启时为假（`Viewport.tsx:98`）；`dustView` 直接复用 PNG `image/detail`（`135-144`）。
- `wantsLinear` 为假时（亮度/除尘/双图色域不一致，`Viewport.tsx:134`）也仍走 PNG。
- P3 能力缺失时显示不支持提示并要求回退 sRGB（`Viewport.tsx:263,404-406`）；`p3Ready` 在所有当前帧加载完前为假，新帧到达后主画面先显示 PNG 回退。
- 裁剪提示层 `Viewport.tsx:100-116` 优先取 P3 浮点画布作 `floatSource`，否则用 PNG `image/detail` 作 `source`（`102`），整层重绘后画回主画布（`280-285`）。
- 指针/交互就绪判定依赖 PNG 已加载：`Viewport.tsx:173-174`（引导放大镜）、`318`（down 入口要求 `image`）、`325/328`（透视/拉直）、`332`（画笔/蒙版）、`344`（亮度/颜色取样）、`346`（曲线）、`348`（修复），均比较 `image.src` 与 `p.frame.url`。
- 测试与状态也读取 PNG 结果：`Viewport.tsx:286` 写 `dataset.frame=image.src`、`dataset.colorSpace`、`dataset.detail` 等。
- `GuidedLoupe.tsx:11-18` 以 `detail.url` 的 `<image>` 显示放大镜，要求 PNG 已加载且尺寸匹配。
- 缩略图与后台流程：`useWorkbench.ts:37`；`useRendering.ts:16-19` 的 `previewThumbnail` 被 `useEditing.ts:87,94` 与 `usePresetSync.ts:56,60,77,80` 使用。
- `usePresetPreview.ts:23-26` 把预设预览帧交给 `Viewport`（`App.tsx:113-114,278`）。
- `packages/desktop-core/src/presets/synchronize.ts:79-80` 等待 fit `preview` PNG，`101-112` 复制 PNG（有线性附件时也复制 `.rgba16f`）并返回 `captraw://preview`。
- `editing/object-selection.ts:30-37` 读取 `frame.file` 字节作为分割输入；`editing/auto-perspective.ts:20-25`、`editing/curve-sampler.ts:45-50` 等待 PNG 预览事件后才继续。
- 独立产物：亮度灰度 PNG（`core.cc:206`）与蒙版覆盖 RGBA PNG（`core.cc:220-231`）与帧 PNG 不是同一文件，不能随帧 PNG 省略。

### 1.3 Display P3 浮点路径（默认 SDR）

- 触发与缓存见 `Viewport.tsx:80-98`。`p3Frames` 为 `frame`、`detailFrame`、`comparison.frame`、`comparison.detail` 中 `linear.colorSpace==='display-p3'` 的帧；`p3Key` 是这些 URL 的拼接。
- `p3Cache`（`Viewport.tsx:81`）按 `linear.url` 缓存 `{promise, abort}`。
- `p3Key`/`p3Retry` 变化时中止并删除不再需要的 URL 条目（`86`），对需要的 URL 复用或新建 `AbortController` 并调用 `loadFloatP3`（`88-91`），整批完成后 `setP3Images(new Map(entries))`（`92`）；卸载时中止全部并清空（`95`）。
- effect 清理只置 `alive=false`，不中止仍需要的请求；`p3Images` 只保留上一批完整结果，新批次完成前新帧取不到画布。
- 上传：`LinearCanvas.ts:74-83` 的 `loadFloatP3` 校验 `display-p3`/`rgba16float-le`/尺寸/`rowBytes` 后 `fetch(plane.url,{signal})`，读 `arrayBuffer` 并核对字节数（`77-78`）。
- 创建 `plane.width×plane.height` 的 canvas 与 `getContext('2d',{colorSpace:'display-p3',colorType:'float16'})`，用 `isFloatP3Context` 验证属性（`LinearCanvas.ts:69-73,80`）。
- 把 `Float16Array(bytes)` 包成 `ImageData`（`colorSpace:'display-p3', pixelFormat:'rgba-float16'`）执行 `putImageData(...,0,0)`（`LinearCanvas.ts:81-82`）。数据已是 P3 编码值，渲染进程不再做色域/传递转换。
- 绘制：主画布用 P3 float16 2D context（`Viewport.tsx:263`）`drawImage` 该 P3 画布（`278-279`）。
- `signal` 只传给 `fetch`，`arrayBuffer` 返回后、`putImageData` 前不再检查 abort（`LinearCanvas.ts:77-82`）：取消后仍可能多做一次 `putImageData`，结果画布随后不可达，属于迟到工作而非泄漏。

### 1.4 WebGPU Rec.709 线性路径

- 触发：`Viewport.tsx:134` 的 `wantsLinear`（`linear.colorSpace==='rec709-linear'`、非亮度/除尘、双图时对比帧同色域）；`linearKey` 汇集四个 linear URL、尺寸与布局变换（`145`）；`linearActive = wantsLinear && !!linearReady && !linearMessage`（`146`）。
- `Viewport.tsx:147-153` 在 `wantsLinear/linearRetry/monitorSpace` 变化时创建 `LinearCanvas`，清理或创建失败时 `destroy()`；设备丢失/未捕获错误使 `linearMessage` 置位并回退 PNG（`LinearCanvas.ts:34`，`Viewport.tsx:148-153,404-406`）。
- 绘制调用：`Viewport.tsx:154-169` 组装 `panes`（fit 与 `actual` 时的 detail、双图两半）并调用 `void linearRenderer.draw(...)`，解决且 `alive` 时写 `linearReady`；effect 清理只置 `alive=false`，不中止正在进行或排队的 draw。
- `LinearCanvas.create`（`23-36`）创建 adapter/device、配置 `rgba16float/srgb/premultiplied/extended`、编译 shader 与管线，失败时 unconfigure 并 `device.destroy()`。
- `texture(frame)`（`37-45`）按 `plane.url` 查 `cache`，未命中则新建 `AbortController`，`fetch`→`arrayBuffer`→核对字节数→检查 `disposed/aborted`→`createTexture(rgba16float, COPY_DST|TEXTURE_BINDING)`→`queue.writeTexture`。
- `texture` 在 promise 的 `.then` 中登记 `entry.texture`（若此时已 disposed/aborted 则立刻 destroy）（`LinearCanvas.ts:44`）。
- `draw`（`46-63`）先 `serial=++this.serial`、收集本帧需要的 URL、对不在集合中的缓存条目 `abort.abort(); entry.texture?.destroy(); cache.delete(url)`（`48-49`）。
- 等待全部纹理后再次检查 `disposed`、`serial`、context 设备（`52`）；编码一个 render pass、逐 pane 绘制、`queue.submit`、销毁 uniform buffer，并 `await queue.onSubmittedWorkDone()`（`61`）；`catch` 中只有仍为当前 draw 才抛出（`62`）。
- `destroy()`（`64`）置 `disposed`、递增 `serial`、中止并销毁缓存纹理、清空、unconfigure 当前 context 并 `device.destroy()`。

## 2. 按 (width,height,format) 池化纹理的并发安全性

- 现状并发：`draw()` 不是串行的，也没有请求级取消；快速曝光/平移/缩放会多次触发 Viewport 的 draw effect（`Viewport.tsx:154-169`），同一 renderer 上可有多个 `draw` 同时在等待 fetch。
- `serial` 只保证“较旧 draw 在加载完纹理后不再提交”，不阻止较旧 draw 已经提交的 GPU 工作继续执行。
- 当前 prune 窗口：新 draw 一开始就中止并 `destroy()` 不在其 URL 集合中的纹理（`LinearCanvas.ts:48-49`），不检查旧 draw 是否仍在 GPU 上读取它。分情况：
  - 旧 draw 尚未提交：它之后会在 `52` 看到 `serial` 不匹配并返回 `false`，不会使用已销毁纹理；切换只在 `await Promise.all` 之后同步执行到 `submit`，中间没有可被新 draw 插入的 await。
  - 旧 draw 已提交、正等待 `onSubmittedWorkDone`（`61`）：新 draw 立即 `destroy()` 旧纹理。按 WebGPU 规则，已提交命令缓冲持有其引用，`destroy()` 只是让资源不再用于新命令，因此当前“只销毁、不复用”的写法不会让旧读看到被覆盖的数据；但代码把这一保证当作前提，并未显式等待旧 draw 完成。
  - 两个 draw 使用同一 URL（如仅平移、尺寸不变，或 fit URL 相同而复用缓存）：共享同一纹理只读，无 prune；当前 `cache` 按 URL 对应的每帧文件名唯一，真正新增纹理主要发生在每帧新 URL（曝光变化导致新 fit、新 detail 窗口）。同帧 fit/detail 若尺寸相同也各有独立 URL 与纹理。
- 池化打破安全前提：若把纹理归还 (width,height,format) 池后立刻给新帧 `writeTexture`，新帧写入可能与旧帧已提交的 render pass 并发读同一纹理，`serial` 无法阻止（旧 pass 在提交后已不检查）。
- “快速拖动/曝光”恰好是新 fit 尺寸相同、URL 不同、最易命中池且旧帧仍在 GPU 上的场景。
- 其它风险：abort/未提交的加载、同一批 fit/detail 同尺寸被分配到同一槽、两个并发 draw 共享池条目、`destroy()`/设备丢失后池中纹理来自旧 device 或已被销毁、归还后仍被旧 draw 引用导致重复释放/双写。
- 若测量后确实要池化，最低约束（本次不实现）：
  1. 每个 renderer 单飞或队列化 draw，新请求到来时合并到最新并在上传/提交前丢弃过期帧。
  2. 只在绘制提交对应的 `await device.queue.onSubmittedWorkDone()` 之后才把该次签出的纹理归还池，不能在 prune/abort/catch 中归还；`onSubmittedWorkDone` 拒绝或设备丢失时销毁池而不是归还。
  3. 按 draw 跟踪“已签出/已归还”，归还前确认没有其他在飞 draw 仍引用该槽，或保留每 URL 所有权直到其所有提交 draw 完成。
  4. 池属于具体 `GPUDevice` 实例，`destroy()` 或设备丢失时整体丢弃，不能跨 `LinearCanvas.create` 复用。
  5. 设置字节预算与淘汰，`createTexture` 的 usage 固定匹配。
  6. `onSubmittedWorkDone` 只覆盖队列提交的 GPU 工作，不影响画布呈现纹理（呈现纹理不在池中）。
- 结论：当前“每帧 `createTexture` + URL 缓存 + 过期 prune”的资源生命周期已较保守；池化收益上限受新帧尺寸变化、detail 窗口变化与已有 URL 复用限制，而正确性风险集中在旧 GPU 读与新写入并发。**在获得 Shell 端实测 trace 并能在 macOS 真机跑设备丢失/快速拖动验证前，先不要改池化。**
- 若只想降低当前 destroy 的不确定性，更小的改动是把 prune/销毁延迟到相关在飞 draw 的 `onSubmittedWorkDone` 之后，而不是引入复用池。

## 3. PNG 写出的实际成本假设

- 已查证：`writePreview`（`core.cc:76-86`）只调用 `png_set_compression_level(png,0)`（`81`），IHDR 使用 8 位 RGB、无隔行，最后两个参数为 `PNG_COMPRESSION_TYPE_DEFAULT` 与 `PNG_FILTER_TYPE_DEFAULT`（`82`）。
- `PNG_FILTER_TYPE_DEFAULT` 只是写入 IHDR 的过滤方法声明，不等于关闭行过滤；仓库内没有 `png_set_filter` 或 `png_set_compression_strategy` 调用（全仓检索仅见 `core.cc:81-82,224-225` 与 `brush.cc:130` 的 IHDR）。
- 因此在 libpng 默认配置下，压缩级别 0 只让 zlib 输出 stored block，逐行自适应 filter 选择（含各 filter 尝试与行缓冲复制）仍可能执行；每个 chunk 的 CRC 与 zlib 校验仍由 libpng 计算（PNG 规范要求 CRC，不能简单关闭而不产出损坏文件）。
- 本机无 libpng 源码/构建物，filter 与 CRC 在 `pngMs` 中的具体占比未实测，不能用推测替代测量。
- 写出位置：`publish` 在 `writePreview` 前后计 `pngMs`（`core.cc:244-247`），随后在锁内统计 3 通道直方图并计 `histMs`（`248-250`）。
- `CAPTRAW_TRACE` 未设置时不产生 `trace`（`core.cc:129,259`）；设置时才有 `stopWaitMs/rtMs/floatConvertMs/floatWriteMs/pngMs/histMs/totalMs`。
- 无论是否启用线性预览，`publish` 都先写 PNG；`floatPreviewReady` 的 `floatConvertMs`、`floatWriteMs` 另计（`core.cc:172-184`），不包含 PNG 与 Shell 侧开销。
- P3 可用后不能直接停 PNG，仍依赖帧 sRGB PNG 的有：
  - `main.ts` 的 `frame.file` 校验、token 登记、`frames` LRU/`rm` 与 `captraw://preview` 解析；
  - 渲染进程每次 URL 变化无条件加载的 `Image`（`Viewport.tsx:48-49,62-79`）、`dataset.frame` 与测试断言、指针就绪判断（`173,318,325,328,332,344,346,348`）；
  - `GuidedLoupe` detail 图（`GuidedLoupe.tsx:11-18`）、`dustView`（`Viewport.tsx:135-144`）、亮度/颜色/对比回退画布（`278-279`）以及 P3/WebGPU 失败或未就绪时的回退与状态/重试 UI（`263,404-406`）；
  - 缩略图链路（`useWorkbench.ts:37`、`useRendering.ts:16-19`、`useEditing.ts:87,94`、`usePresetSync.ts:56,60,77,80`）；
  - 同步/预设预览（`synchronize.ts:79-80,101-112`、`usePresetPreview.ts:23-26`）；
  - 对象选择输入（`object-selection.ts:30-37`）及等待 PNG 预览事件才继续的自动透视/曲线取样（`auto-perspective.ts:20-25`、`curve-sampler.ts:45-50`）；
  - 独立蒙版/亮度 PNG（`core.cc:206,220-231`）。
- 候选改法与测量顺序（均不改行为、本次不落地）：
  1. 先量：在 macOS 构建上以 `pnpm bench:preview`（`tests/bench/preview-trace.mjs`，仅 Core 顺序请求，不含 Shell/fetch/上传）跑 fit+detail，记录 `pngMs`、`histMs`、`floatWriteMs`、`totalMs` 的分布；再补 Shell 侧 trace 区分 fetch、`putImageData`/上传与绘制。同步测 P3/WebGPU 路径闭合后的帧是否能长期不触发 PNG 解码。
  2. 低风险候选（原生）：在 `writePreview` 的 `png_set_compression_level(png,0)` 旁显式 `png_set_filter(png, PNG_FILTER_NONE)`（必要时显式压缩策略），只改变 PNG 编码器设置，像素不变、文件字节会变化；必须用独立解码器与现有整像素/回归测试验证 PNG 可读且像素一致，并复测 `pngMs` 与拖动延迟。不尝试跳过 CRC。
  3. 结构候选（跨层，后置）：在测量确认 PNG 占端到端延迟显著后，才为“仅 P3/线性显示消费且已就绪”的帧引入显式的 PNG 可省略/按需请求契约；`before`、对比所需帧、蒙版、亮度、缩略图、同步/预设、对象选择输入、自动透视/曲线取样及所有回退路径仍必须提供 PNG（或各自迁移到等价像素源）。在此之前保留无条件 PNG。
  4. 缩略图候选：若壳层已具备 P3 浮点画布或线性纹理读回能力，可由其生成 180px JPEG，解除缩略图对 PNG 的依赖；需单独验证同步/预设批量路径与画质。

## 4. 改动落点、提交拆分与验证

- 精确文件/函数：
  - `native/src/core.cc`：`writePreview`（76-86）、`linearWindow`（160-171）、`floatPreviewReady`（172-184）、`publish`（239-261）、`maskReady` PNG（220-231）、`update` 线性选择（474-535）、`viewport` 细节线性窗口（960-985）。
  - `native/src/float-preview.cc`：`linearPixels`（60-78）、`writeLinearPixels`（80-86）。
  - `apps/desktop/src/lib/LinearCanvas.ts`：`create`（23-36）、`texture`（37-45）、`draw`（46-63）、`destroy`（64）、`loadFloatP3`（74-83）。
  - `apps/desktop/src/components/Viewport.tsx`：PNG 加载（48-49,62-79）、`p3Cache`（80-98）、裁剪（100-116）、线性 renderer 与 draw（145-169）、2D 主绘制（260-288）、指针门控（173,318-357）、状态/重试（404-406）。
  - `apps/desktop/src/hooks/useWorkbench.ts`：预览事件与缩略图（31-38）；`hooks/workbench/useRendering.ts:16-19`；`hooks/workbench/useEditing.ts:87,94`；`hooks/workbench/usePresetSync.ts:56,60,77,80`；`hooks/usePresetPreview.ts:23-26`；`components/GuidedLoupe.tsx:11-18`。
  - `apps/desktop/electron/main.ts`：`createEngine`（57-93）、协议处理（274-282）、退出清理（329）；`electron/ipc/images.ts:11`；`electron/ipc/comparison.ts:10-47`。
  - `packages/contracts/index.ts:326-338`（`PreviewFrame`/`LinearPreview`/`PreviewTrace`）；`packages/contracts/render-v2.ts`（目标态 v2 帧租约类型，当前仅新契约，未接入显示）。
  - `packages/desktop-core/src/presets/synchronize.ts:79-112`、`editing/object-selection.ts:30-37`、`editing/auto-perspective.ts:20-25`、`editing/curve-sampler.ts:45-50`。
- 建议提交拆分（未来若实施，逐项独立验证，不混在一个提交）：
  1. 仅 trace：Shell 侧显示 trace（§5）+ 基准/单测，不改渲染行为。
  2. 原生 PNG 编码设置实验（`PNG_FILTER_NONE` 等）与测量证据；如无收益则只保留测量，不改默认。
  3. 显示资源生命周期加固：若需要，仅做“延迟销毁/排空”而非池化，附并发与设备丢失验证。
  4. 纹理池（仅当端到端实测证明收益且上述安全约束均有测试）：单独提交，默认开关可回退。
  5. 帧 PNG 按需化/去 PNG：先迁移 Shell 消费者与缩略图，再迁移同步/对象选择等 desktop-core，最后改协议/宿主 LRU；每一步保留 PNG 回退。
- 验证清单：
  - Node 语法/单测：`node --check` 改动 `.ts/.mjs`；`node --test tests/unit/preview-bench.test.mjs tests/unit/render-gate.test.mjs`（当前 Windows 可运行，仅验证脚本/契约，不证明原生或 GUI）；契约改动补 `packages/contracts` 相关单测；`pnpm test:unit` 需在工具链完整的机器执行。
  - 原生/集成（macOS 构建）：`CAPTRAW_TRACE=1` 下 `pnpm bench:preview`（或 `CAPTRAW_BENCH_OUT` 保留报告），对比改动前后 `pngMs/floatWriteMs/totalMs` 与 PNG 解码像素；运行 `tests/integration/color/float-preview.mjs`、`hdr-edit.mjs`、`preview-output.mjs` 及图像 PNG 解码/回归相关集成测试。
  - 隐藏 GUI E2E（macOS、真实 Electron/GPU，需先构建应用）：`node tests/e2e/workflows/linear-canvas-e2e.mjs`（WebGPU 实际绘制、连续十次 detail 平移、活跃 fit 附件保活与 LRU 文件上限 `79`、真实 `GPUDevice.destroy()` 设备丢失回退与点击恢复 `80-81`、四种布局/裁切）；`node tests/e2e/color/float-preview-e2e.mjs`（默认 P3 putImageData 像素校验 `31-49`、预设 hover、对比、目标色域、能力缺失回退与重试 `53`、保存重开）；另需跑 `workbench-e2e.mjs`、`brush-e2e.mjs`、蒙版交互相关 E2E 以覆盖 PNG 指针门控与缩略图。
  - 快速拖动/连续曝光需在可见或至少隐藏真实 GPU 窗口上人工或自动化复测，且报告需区分隐藏窗口通过、可见布局验收与安装包验收。
  - 当前 Windows 无法验证：本机仅 Node 26.13.1 与 git 2.56.1 可用，无 pnpm、clang/CMake、Electron 依赖与 `build/` 产物（有 ninja 但无其余工具链）；无法编译 C++/原生引擎、无法运行真实 WebGPU 设备丢失或 P3 float16 `getContext/putImageData`、无法运行 Electron GUI E2E 与安装包、也无法实测 libpng filter/CRC 成本或跨显示器/跨机器色彩。Windows 上只可做 Node 语法检查、纯脚本单测与本文档 lint。

## 5. Shell 侧 trace 字段建议（未实现）

- 在现有可选 `PreviewTrace`（`packages/contracts/index.ts:332`）旁增加一个可选的 Shell 段，例如：
  `shell?: {displayPath:'p3-canvas2d'|'webgpu'|'png-srgb'|'svg'|'fallback'; fetchMs?:number; decodeMs?:number; uploadMs?:number; paintMs?:number; fetchBytes?:number; textureWidth?:number; textureHeight?:number; cacheHit?:boolean; fallbackReason?:string}`
- 仅在 `CAPTRAW_TRACE` 启用时由渲染进程采集并回传/记录，不放进未启用 trace 的帧 JSON，不携带像素或 Base64。
- 采集点：`loadFloatP3` 的 fetch/arrayBuffer 与 `putImageData` 分段（`LinearCanvas.ts:77-82`）；`LinearCanvas.draw` 的纹理加载/`writeTexture`/`submit→onSubmittedWorkDone` 分段（`41-61`）；Viewport 2D `drawImage` 与主画布合成（`Viewport.tsx:263-288`）；PNG `Image` 加载到 `onload`（`48-79`）。
- 这样 Core 的 `pngMs` 与 Shell 的 fetch/解码/上传/绘制可对齐到同一 `sessionId/revision/kind`。
- 明确：以上仅为字段与采集点建议，当前源码未实现 Shell trace，`tests/bench/preview-trace.mjs` 也明确只覆盖 Core 侧顺序请求。
