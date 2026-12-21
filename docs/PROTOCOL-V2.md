# Shell–Core v2：渲染意图、分流水位与多附件帧租约

> **状态（2026-12-21 按源码更新）：目标是 v2；可选 Shell 路径已实现，macOS 产品默认仍走 v1，原生引擎仍是 v1。** 本文、[`packages/contracts/render-v2.ts`](../packages/contracts/render-v2.ts) 与 [`tests/unit/render-v2.test.mjs`](../tests/unit/render-v2.test.mjs) 定义并校验 Shell–Core v2 控制面；同一契约模块包含纯 TypeScript 的 `RenderV2Client` 与 `RenderV2JsonlRpc`。`packages/desktop-core/src/engine/` 提供 `RenderV2Engine` 子进程封装、`RenderV2LeaseConsumer`、`RenderV2LeaseProtocol` 与 `RenderV2ShellHost`；Electron main 仅在同时配置 `CAPTRAW_RENDER_V2_BINARY` 与 `CAPTRAW_RENDER_V2_LEASE_DIR` 时创建 `RenderV2Bridge`，preload 再暴露 `window.captrawV2`。渲染器侧 `RenderV2Preview` 已挂载到 App，但只在 `captrawV2.status().available` 为真时显示；它经 `RenderV2FrameClient` 读取租约，并用 `presentRenderV2Frame` 解码后写入 2D canvas，当前生产 App 不传 `displayColorSpace`，默认 `srgb`。仓库里的 `native/src/core.cc` 与产品默认桌面路径仍使用 v1：`revision`、`preview` 事件、PNG URL 与 `linear` 浮点预览，没有 `generation`、多附件 `FrameLease`、`frame.ack` 或 `render.terminal`；未配置上述环境变量时 `window.captrawV2` 的 `status()` 为不可用，不提交 v2 intent。因此不能把本文的消息当成产品默认运行时行为。

本契约不改变图像或元数据格式。相关架构边界见 [ARCHITECTURE](ARCHITECTURE.md)。

## 版本域互不等同

以下版本各自独立递增、独立校验，不能互相替代、比较或从其中一个推导另一个：

| 版本域 | 来源/含义 | 与本契约的关系 |
|---|---|---|
| `ENGINE_VERSION` | 处理引擎/配方兼容版本（`packages/contracts/index.ts`；当前为 `CaptRAW-32_ART-1.26.10_LibRaw-3b20539`）。决定 `.captraw`/XMP 等处理版本的读写兼容。 | 与协议 major 无关；v2 不改变 `ENGINE_VERSION` 的规则，锁清单只把它作为独立字段记录。 |
| 协议 major | 本文与 `PROTOCOL_MAJOR` 定义 Shell–Core 控制面消息形状与状态机，当前 `PROTOCOL_MAJOR = 2`。 | v2 intent/lease/ack 以其为准。 |
| C ABI major | Core–Libs 内核 ABI 主版本，由内核头 `lib/include/captraw/abi.h` 的 `CAPTRAW_KERNEL_ABI_MAJOR` 声明（当前为 `1`）；各模块 manifest 另带自己的 ABI 版本。 | 与 Shell–Core 协议 major 无关。 |
| 锁清单 `schemaVersion` | `captraw.lock.json` 清单本身的字段格式版本，由 [`scripts/captraw-lock.mjs`](../scripts/captraw-lock.mjs) 约束（2026-12-20 当前实现为 `2`，v1 明确拒绝；字段与校验语义见 [LOCK-SCHEMA](LOCK-SCHEMA.md)，升级清单字段时单独升版）。 | 锁清单同时记录 `protocolMajor`/`abiMajor`/`engineVersion`，但 `schemaVersion` 不等于其中任何一个。 |
| 应用版本 | `package.json` 的发行版本（当前 `0.66.0-beta.1`）。 | 仅用于发行/打包标识，不参与控制面或 ABI 握手替代。 |

目标握手/启动校验应分别比对协议 major、内核 ABI major、`ENGINE_VERSION` 与锁清单对应字段，不一致即拒绝启动（该握手尚未实现）。

## 范围与传输

v2 替换 Shell 与 Core 之间的渲染控制面状态机；渲染结果仍由 Core 写入缓存文件，Shell 经传输层读取像素缓冲：

- Shell → Core：`render.intent`（`RenderIntentV2`，成功应答 `RenderIntentResultV2`）与 `frame.ack`（`FrameAckV2`，成功应答 `FrameAckResultV2`）。
- Core → Shell：`render.terminal`（携带 `fullWidth/fullHeight` 与 `leases: FrameLeaseV2[]`）、`render.error`、`render.superseded`。
- 不包含：导出作业（仍在独立作业进程中运行，不属于 `render.intent`）、Core–Libs C ABI、缓存文件命名、XMP/`.captraw` 保存事务、GPU/WebGPU 实现。
- **v2 首期保留的独立通道**：v1 `before` 视图与独立 comparison 进程（`comparison`/`comparisonViewport`/`comparison-preview`/`comparison-error`）不进入 fit/detail 流，也不出现在 `render.terminal` 的租约中；`sampleColor`、`sampleLuminance`、`sampleCurve` 仍走各自 RPC 返回结果，不由终态租约承载；这些入口由 legacy adapter 保留。
- 像素传输仍是 Core 缓存文件 + `captraw://lease/<leaseId>`（或等价 `FrameTransport.read(leaseId)` 适配器）；`FrameTransport` 只是内部接缝。只有 trace 证明搬运仍是瓶颈时才引入共享内存。**UTF-8 JSON 行永远不携带像素或 Base64。**

控制面继续使用 UTF-8 JSON Lines：一行一个完整 JSON 对象，以 `\n` 结束，不切换为二进制编码或压缩帧。请求行沿用现有 `{ "id", "method", "params" }` 封装；成功应答为 `{ "id", "result": ... }`，失败应答为 `{ "id", "error": { "code": "...", "message": "..." } }`；事件行直接是带 `event` 字段的对象。行封装与错误信封不属于 `render-v2.ts` 校验的形状：`parseRenderIntentV2` / `parseFrameAckV2` 校验 `params`，`parseRenderIntentResultV2` / `parseFrameAckResultV2` 校验 `result`，`parseRenderEventV2` 校验事件对象。

## 通用约束

- 必填字段缺失、类型不符或 `null` 都会被拒绝；可选字段只能省略，不能传 `null`（`curveHistogram` 例外：允许显式 `null`，对应 v1 detail 帧的 `null`）。
- `generation` 必须是**大于 0 的安全整数**（`Number.isSafeInteger`，上限 `2^53 - 1`）。`0`、负数、小数、`NaN`、`Infinity`、超出安全范围的数与非数字都会被拒绝。
- `sessionId`、`leaseId`、`jobId`、`code`、`message`、`artProfile`、`maskId` 必须是非空字符串（仅空白也算空），但 `RenderIntentResultV2.artProfile` 按 v1 原值允许任意字符串（含空串）。
- 除 `adjustments` 外，意图、意图结果、租约、事件、`frame.ack`、`frame.ack` 结果、`view` 与 `layers` 都只接受本契约列出的字段；拼错的字段或试图夹带的字段会被拒绝。
- 失败抛出 `ProtocolValidationError`，错误消息包含出错的字段路径与原因，例如 `render.intent.generation：generation 必须是大于 0 的安全整数`。对应的 `is*` 判断函数返回布尔值，不抛错。

### `adjustments` 是不透明快照

`RenderIntentV2.adjustments` 必须是 JSON 对象（非 `null`、非数组、非基本值），但本层**不约束内部键**：

- 它表示完整调整状态，不是增量补丁；Shell 每次提交完整快照。
- 旧读者必须原样转发未知键，不得过滤、重命名或补默认值。`parseRenderIntentV2` 校验成功后返回传入对象本身，`adjustments` 的引用和全部键（包括未知的新版本字段）原样保留。
- `adjustments.hdrEnabled`（以及蒙版、曲线、局部调整等）继续由 `Adjustments` 契约与 Core 解释。HDR 编辑模式由 `adjustments` 控制，见下面的显示映射表；本层不会改写该字段。

## `render.intent`

`RenderIntentV2` 是 `render.intent` 请求的 `params`。

| 字段 | 类型 | 必填 | 约束与语义 |
|---|---|---|---|
| `sessionId` | string | 是 | 非空；Core 会话标识。 |
| `generation` | number | 是 | 正安全整数；在所属 `(sessionId, kind)` 流内严格递增，见“分流水位”。 |
| `adjustments` | object | 是 | 完整调整快照；不透明，未知键原样保留；HDR 开关在此对象内。 |
| `artProfile` | string | 否 | 非空；省略表示不指定，由 Core 按会话当前配置处理。 |
| `view` | object | 是 | `{ "kind": "fit" }` 或 `{ "kind": "detail", "x", "y", "width", "height" }`；未知 `kind` 拒绝。 |
| `displayColorSpace` | string | 是 | 显示目标/传递函数，取 `srgb`、`display-p3`、`display-p3-linear`、`rec709-linear`；不是导出 `OutputColorSpace`。 |
| `outputPreview` | string | 否 | 目标输出配置预览：`srgb` / `adobe-rgb` / `prophoto-rgb` / `display-p3` / `rec2020`。非 HDR 时落到 `role="linear"` 租约的 `outputProfile`；HDR 编辑模式下忽略。 |
| `layers` | object | 否 | 可含 `mask`、`luminance`、`sampling` 三个可选布尔值；`false` 与省略均表示不请求该层。`sampling` 仅开关取样模式，取样结果仍由 `sampleColor`/`sampleLuminance`/`sampleCurve` RPC 返回。 |
| `maskId` | string | 否 | 非空；指定叠加或取样使用的蒙版 ID。 |
| `priority` | string | 否 | `interactive` / `detail` / `background`；省略时由 Core 按视图推导（`fit` → `interactive`，`detail` → `detail`）。导出不属于渲染意图。 |

`view.kind` 细节：

- `fit`：适屏预览请求，只允许 `kind` 一个字段；附带 `x/y/width/height` 会被拒绝。
- `detail`：1:1 细节区域请求。`x`、`y` 是非负安全整数，`width`、`height` 是正安全整数；`width <= 0` 或 `height <= 0` 直接拒绝。
- **坐标统一**：`view` 的 `detail` 区域 `x/y/width/height` 以及租约的 `x/y` 都使用**旋转/翻转后、裁切前完整画布像素坐标**（与 v1 `viewport` 一致），不使用裁切后输出坐标或归一化坐标。完整画布尺寸由终态的 `fullWidth/fullHeight` 给出；解析器只校验局部类型/符号/安全整数，是否超出原图边界由 Core 按完整画布尺寸校验/裁剪。

完整的适屏意图示例（`adjustments` 为说明只列部分键；真实请求必须携带完整快照）：

```json
{"id":"intent-41","method":"render.intent","params":{"sessionId":"session-7f3a","generation":41,"adjustments":{"exposure":0.35,"temperature":5200,"tint":0,"contrast":12,"saturation":0,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null},"view":{"kind":"fit"},"displayColorSpace":"display-p3"}}
```

带可选字段的细节区域意图：

```json
{"id":"intent-42","method":"render.intent","params":{"sessionId":"session-7f3a","generation":42,"adjustments":{"exposure":0.35,"temperature":5200,"tint":0,"contrast":12,"saturation":0,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null},"artProfile":"Adobe Standard","view":{"kind":"detail","x":1200,"y":800,"width":1024,"height":768},"displayColorSpace":"display-p3","outputPreview":"adobe-rgb","layers":{"mask":true,"luminance":false,"sampling":true},"maskId":"mask-17","priority":"detail"}}
```

一个最小合法的细节视图是 `{"kind":"detail","x":0,"y":0,"width":1,"height":1}`。`render.intent` 解析失败时由接收方按协议错误拒绝整行请求，不创建租约、不进入作业状态机。

### `render.intent` 的 RPC 应答：`RenderIntentResultV2`

`render.intent` 是 JSON 行 RPC。接受请求的成功应答保留 v1 `update` 的返回信息（`artProfile`、`lensStatus`、`geometry`），在 `result` 中返回 `RenderIntentResultV2`；它不包含像素或租约，帧仍只由 `render.terminal` 交付：

| 字段 | 类型 | 必填 | 含义 |
|---|---|---|---|
| `sessionId` | string | 是 | 非空；对应已接受的意图会话。 |
| `generation` | number | 是 | 正安全整数；对应已接受的意图流 generation。 |
| `artProfile` | string | 是 | 处理后的 profile 文本，原样保留（沿用 v1 `artProfile`）。 |
| `lensStatus` | `LensProfileStatus` | 否 | 镜头状态（v1 类型：`cameraMake`/`cameraModel`/`lens`/`distortion`/`vignette`/`ca`/`reason`）；可用时随接受应答返回。 |
| `geometry` | `EffectiveGeometry` | 否 | 原生投影几何（v1 类型，见 `packages/contracts/index.ts`）；只读投影，不是可编辑配方。 |

成功应答示例（请求 `id` 为 `intent-41`）：

```json
{"id":"intent-41","result":{"sessionId":"session-7f3a","generation":41,"artProfile":"Adobe Standard","lensStatus":{"cameraMake":"Nikon","cameraModel":"D850","lens":"AF-S NIKKOR 24-70mm f/2.8E ED VR","distortion":true,"vignette":true,"ca":true,"reason":""},"geometry":{"rotation":0,"angle":0,"flipHorizontal":false,"flipVertical":false,"sourceFlipHorizontal":false,"sourceFlipVertical":false}}}
```

请求被拒绝时返回错误信封（目标错误码示例：`invalid_request`、`stale_generation`），不产生终态帧事件：

```json
{"id":"intent-42","error":{"code":"stale_generation","message":"render.intent.generation 不大于该流已接受的 generation"}}
```

解析器只校验 `RenderIntentResultV2` 的必需/可选字段与 `lensStatus`/`geometry` 为 JSON 对象，其内部字段沿用 v1 类型定义，本层原样保留。

## 显示语义：从意图到租约格式

在“意图 → Core 渲染输出”的目标映射中，`displayColorSpace` 表示显示目标/传递函数，`outputPreview` 表示目标输出配置预览，**HDR 由 `adjustments.hdrEnabled` 控制**（契约层不解析该键，但 Core 按它选择路径）。有效显示空间与 `base` 租约格式如下：

| 条件 | 有效显示空间 | `base` 租约 `encoding` / `colorSpace` | 说明 |
|---|---|---|---|
| `adjustments.hdrEnabled === true` | 强制 `rec709-linear`（覆盖意图里的 `displayColorSpace`） | `rgba16float-le` / `rec709-linear` | HDR 编辑模式只看 `adjustments`；此时忽略 `outputPreview`，不返回带 `outputProfile` 的目标预览租约（与 v1 HDR 模式清空 `outputPreview` 一致）。 |
| 非 HDR，`displayColorSpace: "srgb"` | `srgb` | `rgba8` / `srgb` | 新内核的紧密 RGBA8 原始缓冲，`alpha=255`。 |
| 非 HDR，`displayColorSpace: "display-p3"` | `display-p3` | `rgba16float-le` / `display-p3` | 浮点 SDR P3 显示路径（WebGPU/浮点 P3 画布使用）。 |
| 非 HDR，`displayColorSpace: "display-p3-linear"` | `display-p3-linear` | `rgba16float-le` / `display-p3-linear` | 线性 P3 浮点路径。 |
| 非 HDR，`displayColorSpace: "rec709-linear"` | `rec709-linear` | `rgba16float-le` / `rec709-linear` | 线性 Rec.709 浮点路径（WebGPU 线性显示要求）。 |

补充规则：

- **`outputProfile` 放在 `role="linear"` 的租约上**：非 HDR 且意图带 `outputPreview` 时，Core 除 `base` 外返回一个 `role: "linear"`、`encoding: "rgba16float-le"` 的租约，并把 `outputPreview` 原值写入该租约的 `outputProfile`。`outputProfile` 只允许出现在 `role="linear"` 租约，且只允许上述五个输出色彩空间值；`base`/`mask`/`luminance` 租约携带 `outputProfile` 会被拒绝。
- `linear` 租约的 `colorSpace`：有效显示空间为 `display-p3`、`display-p3-linear`、`rec709-linear` 时与其一致；有效显示空间为 `srgb` 时使用 `rec709-linear`（`rgba16float-le` 不接受 `srgb`），目标输出配置由 `outputProfile` 表达。
- `mask` 与 `luminance` 租约通常为新内核/适配器给出的紧密 `rgba8`（`colorSpace: "srgb"`，`alpha=255`）；蒙版租约可在 `maskId` 标明所属蒙版。角色与编码的通用兼容表仍按 `rgba8`/`rgba16float-le` 两行校验。
- **`rgba8` 的定义**：新内核的紧密 RGBA8 原始缓冲，每像素 4 字节，顺序 R,G,B,A，`alpha` 固定为 255，`rowBytes = width × 4`，无行尾填充。它**不是 PNG**。
- **v1 PNG 只是过渡适配器**：当前 v1 的 `frame.file`/`url` 是 8 位 RGB/RGBA PNG，不是 v2 lease 的编码（`encoding: "png"` 会被拒绝）。迁移期由 legacy adapter 把 v1 单帧里的 PNG base、mask、luminance 解码/转换为紧密 RGBA8 原始缓冲（`alpha=255`）后再交给 v2 形状，或继续留在 v1 通道；v1 `frame.linear` 的 `rgba16float-le` 附件可直接映射为 `role="linear"` 租约。
- **2048 不是 v2 上限**：`2048` 是 v1/legacy 的适屏缩放策略（`setPreviewScale(max(1, ceil(max(baseW,baseH)/2048)))` 一类实现），只影响 fit 缓冲缩略尺寸。v2 协议不对 `fit` 或 `detail` 设 2048 限制；`detail` 范围由原图像素边界（完整画布 `fullWidth/fullHeight`）决定，租约的 `width/height` 是该租约缓冲的实际尺寸。

## `render.terminal` 与多附件 `FrameLeaseV2`

每个被接受的 generation 只产生一个终态事件，但成功的 `render.terminal` 同时携带任意组合的附件租约（`leases` 数组），足以表达 v1 单帧的 base、mask、luminance、linear 四个附件。租约只描述元数据，不携带像素、文件路径或 URL。

### 终态字段

| 字段 | 类型 | 必填 | 约束与语义 |
|---|---|---|---|
| `event` | string | 是 | 固定 `"render.terminal"`。 |
| `sessionId` | string | 是 | 非空；必须与每个 lease 的 `sessionId` 一致。 |
| `generation` | number | 是 | 正安全整数；必须与每个 lease 的 `generation` 一致。 |
| `jobId` | string | 是 | 非空；Core 作业标识。 |
| `kind` | string | 是 | 仅 `fit` 或 `detail`；必须与每个 lease 的 `kind` 一致。v1 `before`/对比帧不在 v2 终态租约中。 |
| `fullWidth` | number | 是 | 正安全整数；旋转/翻转后、裁切前完整画布宽度。 |
| `fullHeight` | number | 是 | 正安全整数；旋转/翻转后、裁切前完整画布高度。 |
| `leases` | array | 是 | 非空 `FrameLeaseV2[]`；**恰好一个 `role="base"`**，`mask`/`luminance`/`linear` 各至多一个；每个 lease 的 `sessionId`/`generation`/`kind` 必须与事件一致。顺序不强制，惯例 `base` 在前。 |
| `elapsedMs` | number | 否 | 有限非负数；沿用 v1 单帧内部耗时。 |
| `curveHistogram` | number[] \| null | 否 | v1 `curveHistogram`：有限非负数数组，或 `null`（v1 detail 帧为 `null`）；省略表示无。 |
| `trace` | object | 否 | 有限非负数记录：每个自有键的值必须是有限非负数，键名开放（沿用 v1 `stopWaitMs`/`rtMs`/`floatConvertMs`/`floatWriteMs`/`pngMs`/`histMs`/`totalMs` 等）；空对象合法。 |

`leases` 规则：空数组、缺少 `base`、两个 `base`、重复的 `mask`/`luminance`/`linear`、未知 `role` 一律拒绝。`render.error` 与 `render.superseded` 禁止携带 `lease` 或 `leases`，所以失败/被取代的 generation 不会留下半帧或悬空租约。

### `FrameLeaseV2` 字段

| 字段 | 类型 | 必填 | 约束与语义 |
|---|---|---|---|
| `leaseId` | string | 是 | 非空；Core 发放的唯一租约标识，传输层据此映射 `captraw://lease/<leaseId>`（或等价适配器）。 |
| `sessionId` | string | 是 | 非空；与事件一致。 |
| `generation` | number | 是 | 正安全整数；与事件一致。 |
| `kind` | string | 是 | 仅 `fit` 或 `detail`；与事件一致。 |
| `role` | string | 是 | `base`（主显示帧，恰好一个）、`mask`（蒙版覆盖附件）、`luminance`（亮度图附件）、`linear`（浮点线性/目标输出预览附件）。 |
| `x` | number | 是 | 非负安全整数；旋转/翻转后、裁切前完整画布像素坐标中的左上角 X。`fit` 通常为 `0`。 |
| `y` | number | 是 | 非负安全整数；同上左上角 Y。 |
| `width` | number | 是 | 正安全整数；本租约缓冲的实际宽度（`fit` 可为缩略尺寸，`detail` 为区域缓冲尺寸）。 |
| `height` | number | 是 | 正安全整数；本租约缓冲的实际高度。 |
| `rowBytes` | number | 是 | 正安全整数；紧密排列，必须等于 `width × 每像素字节数`；`rowBytes × height` 也必须是安全整数。 |
| `encoding` | string | 是 | `rgba8`（4 字节/像素，紧密 RGBA8，`alpha=255`）或 `rgba16float-le`（8 字节/像素，16 位浮点 RGBA 小端，沿用现有名称与布局）。不接受 `png`。 |
| `colorSpace` | string | 是 | 见编码兼容表，必须与 `encoding` 兼容。 |
| `maskId` | string | 否 | 非空；仅 `role="mask"` 允许，标识蒙版覆盖属于哪个蒙版（v1 `frame.mask.id`）。其他角色携带会被拒绝。 |
| `outputProfile` | string | 否 | `srgb` / `adobe-rgb` / `prophoto-rgb` / `display-p3` / `rec2020`；仅 `role="linear"` 允许，承载意图的 `outputPreview`。其他角色携带会被拒绝。 |
| `histogram` | array | 否 | 恰好 3 个通道（R、G、B）的数组，每通道恰好 256 个分箱；每个计数为非负安全整数。通道数、分箱数越界或计数非法即拒绝。 |

编码与色彩空间兼容表：

| `encoding` | 每像素字节 | 允许的 `colorSpace` |
|---|---|---|
| `rgba8` | 4 | `srgb` |
| `rgba16float-le` | 8 | `display-p3`、`display-p3-linear`、`rec709-linear` |

`rgba8` + `display-p3`、`rgba16float-le` + `srgb` 等不兼容组合会被拒绝。租约对象出现任何额外键（如 `pixels`、`data`、`bytes`、`buffer`、`base64`、`url`）都会被拒绝，从协议层保证 JSON 不携带像素。

四附件终态示例（`base` 为 P3 浮点，`mask` 带 `maskId`，`linear` 带 `outputProfile`）：

```json
{"event":"render.terminal","sessionId":"session-7f3a","generation":42,"jobId":"job-9c1e","kind":"detail","fullWidth":8256,"fullHeight":5504,"leases":[{"leaseId":"lease-base-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"base","x":1200,"y":800,"width":1024,"height":768,"rowBytes":8192,"encoding":"rgba16float-le","colorSpace":"display-p3"},{"leaseId":"lease-mask-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"mask","maskId":"mask-17","x":1200,"y":800,"width":512,"height":384,"rowBytes":2048,"encoding":"rgba8","colorSpace":"srgb"},{"leaseId":"lease-luminance-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"luminance","x":1200,"y":800,"width":512,"height":384,"rowBytes":2048,"encoding":"rgba8","colorSpace":"srgb"},{"leaseId":"lease-linear-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"linear","x":0,"y":0,"width":8256,"height":5504,"rowBytes":66048,"encoding":"rgba16float-le","colorSpace":"display-p3","outputProfile":"adobe-rgb"}],"elapsedMs":42.5,"curveHistogram":[0,0.25,0.5,1],"trace":{"stopWaitMs":1.2,"rtMs":30,"floatConvertMs":2,"floatWriteMs":3,"pngMs":0,"histMs":0.4,"totalMs":40}}
```

该例中 `1024 × 8 = 8192`、`512 × 4 = 2048`、`8256 × 8 = 66048`，各 `rowBytes` 紧密且总字节数为安全整数。

## 分流水位与发布判定

水位按 **`(sessionId, kind)` 流** 维护，`kind` 为 `fit` 或 `detail`。规范键由导出的 `streamKeyV2(sessionId, kind)` 生成（`JSON.stringify([sessionId, kind])`），不要手写分隔符拼接。水位集合是 `Map<string, number>` 或键为该规范字符串的普通 JSON 对象（`Record<string, number>`）；每个值必须是正安全整数，缺席的流不得存 `0`/`null`。

- **接受意图**：Shell 为每条流保存最近已接受/发出的 generation。候选意图的 generation 只有满足 `!isStaleGeneration(该流当前水位 or null, candidate)` 即严格大于该流水位时才接受，并把该流水位推进为 `generation`。`isStaleGeneration(latestAccepted, candidate)` 保持单流数值语义：`candidate <= latestAccepted` 为 stale，`null`/`undefined` 表示尚无。`0`、负数、非安全整数输入抛错。
- **发布判定**：`shouldPublish(watermarks, frame)` 的 `frame` 至少含 `{ sessionId, kind, generation }`（可直接传 `FrameLeaseV2` 或带同名顶层字段的终态事件）。它先校验整个水位集合与 frame，然后只在该 frame 自己的 `(sessionId, kind)` 流水位**恰好等于** `frame.generation` 时返回 `true`；跨会话（该会话无对应流）、未知/缺席流、落后于水位的旧 generation、高于水位且未在该流接受的 generation 一律 `false`。非法 frame 或非法水位值抛出 `ProtocolValidationError`。
- **fit 与 detail 独立**：两条流的水位互不影响，`fit` 与 `detail` 帧可同时发布；例如 fit 水位 7、detail 水位 8 时，fit generation 7 与 detail generation 8 都返回 `true`。同一次新编辑可以给 fit 与 detail 提交**相同的新 generation**（两条流各自接受）；之后平移/缩放 detail 需要为 detail 流分配新 generation 并推进 detail 水位，fit 水位不变、旧 fit 帧仍可发布。同一流接受更新 generation 后，该流旧 generation 的迟到帧不再发布，其他流不受影响。
- **跨会话隔离**：会话 B 的 fit 流即使与会话 A 同 generation 也返回 `false`，除非水位集合里确有条目 B 自己的该流水位。Core 重启/会话重建时使用新 `sessionId`（或由 Shell/Core 一起重置该会话两条流水位），不复用旧 `sessionId` 走更低 generation。
- **同流重复帧**：协议规定每个被接受的 generation 每条流至多一个终态事件；`shouldPublish` 只比较流水平，不负责识别同 generation 的重复终态，Shell 可用 `leaseId` 幂等/去重。
- **与 v1 区别**：v1 的 `revision` 是 update 的 fit 与 viewport 的 detail 共享的单一编号；v2 拆成 fit/detail 两条流后，同一次编辑的 fit/detail 可同 generation，而 detail 单独导航只推进 detail 流。

判定示例：

```text
isStaleGeneration(7, 8) === false      isStaleGeneration(7, 7) === true
isStaleGeneration(7, 6) === true       isStaleGeneration(null, 1) === false

水印: { (session-scan-1, fit): 7, (session-scan-1, detail): 8 }
shouldPublish(水印, {session-scan-1, fit, 7})    === true
shouldPublish(水印, {session-scan-1, detail, 8}) === true
shouldPublish(水印, {session-scan-1, fit, 8})    === false   # fit 流未接受 8
shouldPublish(水印, {session-scan-1, detail, 7}) === false   # detail 流回退
shouldPublish(水印, {session-scan-1, fit, 6})    === false   # 落后于水位
shouldPublish(水印, {session-scan-2, fit, 7})    === false   # 跨会话
shouldPublish(水印, {session-scan-1, detail, 9}) === false   # 该流未接受 9
```

## 租约传输绑定与 `frame.ack`

### 传输绑定与错误

- `leaseId` 由 Core 发放且在一次会话生命周期内唯一。v2 目标绑定为 `captraw://lease/<leaseId>`：Shell 宿主注册 `captraw://` 协议处理器，把该 URL 解析到 Core 租约记录背后的私有缓存文件；不使用自定义协议的平台/测试环境可用等价 `FrameTransport.read(leaseId): Promise<ArrayBuffer>` 适配器，返回相同字节与相同错误码。
- `FrameLeaseV2` 不含文件路径或 URL；`captraw://lease/<leaseId>` 的路径绑定由传输层实现，不进入 JSON。
- Core 在发出 `render.terminal` 前把该 generation 的全部租约缓冲完整写入缓存文件；不存在“文件尚未写完就被读到”的半帧。文件表与删除时机由租约记录控制，不依赖“先 `rm` 后 `open`”的竞争。
- 读取失败返回明确错误：`lease_expired`（超过 Core 超时窗口已自动回收）、`lease_not_found`（未知 leaseId 或已 ack 回收）、`lease_io_error`（底层读取失败）；自定义协议等价地把这些代码放入失败响应，适配器则 reject 带 `code` 的错误。过期/已回收后的读取不得返回旧字节或部分字节，Shell 收到这些错误时丢弃该帧并中止其消费者，不重试旧 generation。

### 生命周期与多消费者

1. Core 完成某流某 generation 的渲染，写完所有附件缓冲后发出 `render.terminal`，登记该事件里全部 `leaseId`。
2. Shell 用 `parseRenderEventV2` 校验事件，并用 `shouldPublish(watermarks, event)` 判定该流是否允许发布。不可发布的终态：不解码/不显示，不进入缩略图/纹理缓存；对其租约尽快 ack 或等 Core 超时回收。
3. 可发布时，Shell 通过 `captraw://lease/<leaseId>`（或适配器）读取对应角色的缓冲，完成 `arrayBuffer()`、解码、上传或绘制。
4. **同一 lease 可有多个 Shell 内消费者**（主画布、缩略图、GuidedLoupe、同步/预设预览、对象选择、P3/WebGPU 纹理缓存与回退等）。Core 只把 Shell 当作单一租约所有者；Shell 必须保证所有消费者都完成后才发一次 `frame.ack`：
   - **先复制再 ack**：Shell 先把字节复制到自有存储（如 `ImageBitmap`/自有 canvas/独立 `ArrayBuffer`/自有临时文件），之后消费者使用副本；复制完成后即可 ack 租约。适合 PNG 基帧及其缩略图等需要跨帧复用的消费者。
   - **等待全部消费完成再 ack**：不复制时，Shell 在内部对租约引用计数；WebGPU 在纹理上传/使用完成（如 `queue.onSubmittedWorkDone()` 之后）、P3 画布在 `putImageData`/复制完成后、图片在解码并绘制完成后，且引用计数归零才发送一次 `frame.ack`。
   - 禁止在第一个消费者完成时 ack 而让其他消费者继续读取已回收 URL；禁止在 GPU 提交工作尚未完成时 ack。需要长期复用的消费者必须持有副本或由 Shell 内部延长租约引用。
5. 完成所有消费后，Shell 发送 `frame.ack` RPC；Core 收到第一个与现役租约完全匹配（`leaseId`、`sessionId`、`generation`）的 ack 后，才回收租约、删除缓存文件并移除记录。重复 ack、未知/已回收租约、身份不匹配的 ack 幂等返回 `acknowledged:false`，不改变现役租约状态。
6. **超时自动回收**：若 Shell 崩溃、断开、漏发 ack，Core 在租约超时后自动回收记录并删除缓存文件。超时时长是 Core 的配置策略（不写死在 JSON schema 中），必须覆盖正常读取/上传窗口；过期后的读取返回 `lease_expired`，迟到的 ack 返回 `acknowledged:false`。
7. 读取、解码或上传失败：不发布部分帧或半帧，不启动依赖该帧的后续消费者；释放该租约（Shell 仍可发送 ack，或由超时回收），再走正常错误呈现。若失败发生在更新意图之后，旧 generation 的结果直接丢弃并 ack。
8. 取消/关闭会话、作业被取代或应用退出：Core 回收该会话/作业的全部租约与临时文件；Shell 中止在途读取并丢弃旧帧。正常路径仍以 ack 回收为准，超时只是兜底。

### `frame.ack` 请求与应答

请求（`params` 为 `FrameAckV2`，只含三个字段）：

```json
{"id":"ack-42","method":"frame.ack","params":{"leaseId":"lease-base-42","sessionId":"session-7f3a","generation":42}}
```

成功应答的 `result` 为 `FrameAckResultV2`（`leaseId` 非空字符串，`acknowledged` 布尔值）。首次有效 ack：

```json
{"id":"ack-42","result":{"leaseId":"lease-base-42","acknowledged":true}}
```

重复、过期或未知 ack 的幂等应答（不是 RPC 错误）：

```json
{"id":"ack-43","result":{"leaseId":"lease-base-42","acknowledged":false}}
```

`params` 形状非法（缺失字段、空 ID、非法 generation、多余字段）时由 RPC 返回 `invalid_request` 错误信封；形状合法但不对应现役租约的 ack 一律返回 `acknowledged:false`。每个多附件终态里的每个 lease 都单独 ack（一个 `frame.ack` 只针对一个 `leaseId`）。

## 终态事件与顺序

### 事件形状

所有事件都带 `event`、`sessionId`、`generation`、`jobId`。

| 事件 | 字段 | 语义 |
|---|---|---|
| `render.terminal` | `event: "render.terminal"`、`sessionId`、`generation`、`jobId`、`kind`、`fullWidth`、`fullHeight`、`leases`、可选 `elapsedMs`/`curveHistogram`/`trace` | 成功终态；多附件租约规则见上。 |
| `render.error` | `event: "render.error"`、`sessionId`、`generation`、`jobId`、`kind?`、`code`、`message`、`retryable?` | 失败终态。`code` 与 `message` 非空；`retryable` 为可选布尔值；`kind` 可选（在确定视图前失败时可省略，出现时只能是 `fit`/`detail`）。**不允许带 `lease` 或 `leases`**，失败不会留下半帧或租约。 |
| `render.superseded` | `event: "render.superseded"`、`sessionId`、`generation`、`jobId`、`kind`、`supersededBy` | 被同流更新意图取代的终态。`supersededBy` 是正安全整数且必须严格大于 `generation`；不带 `lease` 或 `leases`。 |

对每条 `(sessionId, kind)` 流上被接受并进入调度的每个意图 generation，事件通道可达时 Core 以且仅以一个终态事件收尾：`render.terminal`、`render.error`、`render.superseded` 三选一。校验失败或 generation 不严格递增的意图在请求边界以 RPC 错误拒绝，不进入该状态机。

### 顺序与旧 generation 不发布

- **Core 侧**：同一 `(sessionId, kind)` 流内的事件按 `generation` 严格递增顺序发出，每个 generation 至多一个终态事件。接受同流更新的 `generation` 后，Core 不再为该流旧 generation 发布租约或成功终态；旧 generation 若尚未终结，只能以 `render.superseded` 结束，且该事件先于新 generation 的终态事件发出。`fit` 与 `detail` 是独立流，两条流的事件可交错（例如 fit 7、detail 8、detail 9、fit 8 可同时存在），各自保持流内递增。排队时同会话同流只保留最新意图；被合并的旧意图以 `render.superseded` 收尾，不在之后生成租约。被抢占的作业在安全取消点停止，不提交部分输出。
- **Shell 侧**：按 `(sessionId, kind)` 维护水位（见“分流水位”）。只有 `shouldPublish(watermarks, frame)` 为 `true` 的终态租约才进入显示/缓存路径。旧流帧、跨会话帧、回退帧和未接受 generation 的帧直接丢弃并 ack 其租约；不得让旧 generation 的帧把画布或缩略图回退到更旧画面。
- **错误/取代事件**：只有与目标流当前水位 generation 相同的 `render.error` / `render.superseded` 才清除该流当前忙碌态并更新 Shell 状态；旧 generation 的错误或取代事件直接丢弃。另一条流的终态不影响本流的忙碌态（fit 与 detail 可同时渲染/显示）。

一次典型顺序（fit 与 detail 同用新编辑 generation 9，随后 detail 平移用 10）：

```text
Shell: 水印 = {}
Shell -> Core: render.intent session=7f3a generation=9 view=fit
Core -> Shell: {"id":"intent-fit-9","result":{sessionId:"7f3a",generation:9,artProfile:"Adobe Standard",...}}
Shell: 接受 (7f3a, fit) 水位 = 9
Shell -> Core: render.intent session=7f3a generation=9 view=detail x/y/w/h
Shell: 接受 (7f3a, detail) 水位 = 9（与 fit 同 generation，不同流）
Core -> Shell: render.terminal generation=9 kind=fit       # shouldPublish(fit 9) = true → 读取/消费后 ack
Core -> Shell: render.terminal generation=9 kind=detail    # shouldPublish(detail 9) = true → 读取/消费后 ack
Shell -> Core: render.intent session=7f3a generation=10 view=detail x'/y'/w'/h'
Shell: 推进 (7f3a, detail) 水位 = 10；fit 水位仍为 9
Core -> Shell: render.terminal generation=10 kind=detail   # shouldPublish(detail 10) = true
# 若 detail generation=9 的帧迟到：shouldPublish(detail 9) = false，丢弃并 ack 旧租约
# 此时 fit generation=9 仍可发布（另一条流水位未变）
```

## 优先级、调度与取消

- 作业类别为 `interactive`、`detail`、`background`、`export`。`render.intent.priority` 只取前三者，默认推导为 `fit → interactive`、`detail → detail`。导出始终在独立作业进程中运行，不参与预览优先级抢占，也不被预览拖动取消或取代。`before`/comparison 与取样 RPC 在 v2 首期继续走独立 legacy 通道，不属于这些预览流。
- 同一 `(sessionId, kind)` 流采用 latest-wins：同流新意图到达即取消/取代尚未终结的旧 generation；排队中的同流意图只保留最新一份，旧意图不堆积、不产生租约。fit 与 detail 可并行：接受 detail 新 generation 不会取消 fit 的待发布帧，反之亦然。Shell 的预览调度保持 leading + single-flight + latest-wins：空闲立即发，在飞只保留最新快照，终态返回后立刻发送最新快照；detail 降优先级。
- 调度权在 Core：交互作业可抢占低优先级的 `detail` / `background` 作业。抢占与取消在安全取消点生效，被取消的作业释放缓冲与租约，不提交半帧；若其 generation 被同流更新的意图取代，则以 `render.superseded` 结束。
- 取消触发包括：同流更新的 generation 取代旧意图、会话关闭/遗忘、应用退出、作业被更高优先级抢占。取消/关闭必须回收该作业或会话的缓冲与全部租约（正常 ack、Core 主动回收或超时兜底），不留下占用预算的孤儿租约。
- v2 不单独定义 Shell 发起的 cancel 请求行；取消由 Core 调度与生命周期（新 generation 取代、会话关闭、作业抢占）驱动。Shell 通过停止等待旧 generation、丢弃旧帧结果并 ack 旧租约来配合。

## v1 → v2 迁移映射表

v1 的 `update`/`viewport` 与 v2 意图/终态对应如下；迁移期由 Core legacy adapter 在两种形状间转换，完成前 v1 实现仍是运行时事实。

| v1 方法/字段 | v2 对应 | 说明 |
|---|---|---|
| `update.sessionId` | `render.intent.sessionId` | 会话标识。 |
| `update.revision` | 所属流的 `render.intent.generation` | v1 单一 `revision` 同时用于 fit（update）与 detail（viewport）；v2 拆为 `(sessionId, fit)` 与 `(sessionId, detail)` 两条流各自严格递增，同一次编辑可同 generation，detail 单独平移/缩放需 detail 流新 generation。 |
| `update.adjustments` | `adjustments` | 完整调整快照，不透明原样保留（含 HDR 等未知键）。 |
| `update.artProfile` | `artProfile?` | 可选；省略表示由 Core 决定。 |
| `update.maskId` | `maskId?` | 指定蒙版 ID。 |
| `update.luminance` | `layers.luminance` | 请求亮度图附件 → 终态中 `role="luminance"` 租约。 |
| `update.colorSampling` | `layers.sampling` | 仅开关取样模式；取样结果仍由独立 `sampleColor`/`sampleLuminance`/`sampleCurve` RPC 返回，不进入终态租约。 |
| `update.monitorPreview`（`display-p3` / `display-p3-linear` / `rec709-linear`） | `displayColorSpace` 同名值 | v2 另允许 `srgb`；映射到 `base` 租约格式见“显示语义”。 |
| `update.linearPreview`（布尔） | 无单独布尔字段 | 需要浮点线性显示时直接使用 `displayColorSpace: "display-p3-linear"` 或 `"rec709-linear"`；需要额外浮点附件时由 Core 返回 `role="linear"` 租约（见显示映射）。 |
| `update.outputPreview`、`previewOutput(sessionId, revision, colorSpace)` | `outputPreview?`（意图字段） | 取值集合不变；非 HDR 时 Core 返回 `role="linear"` 租约并把值放入 `outputProfile`；HDR 编辑模式忽略。 |
| `update(...)` 返回值 `{artProfile,lensStatus,geometry}` | `render.intent` RPC 成功应答的 `RenderIntentResultV2` | 接受意图时立即返回 `artProfile`/`lensStatus?`/`geometry?`；不放进 `render.terminal`，不与帧租约混合。 |
| `update` 产生的 fit 预览帧 | `render.terminal`（`kind:"fit"`） | 单终态带 `leases`：base 与可选 mask/luminance/linear 附件。 |
| `viewport(sessionId, revision, x, y, width, height)` | `render.intent` 的 `view: {kind:"detail", x, y, width, height}` | 细节流 generation 独立于 fit；`priority` 默认 `detail`；坐标使用旋转/翻转后、裁切前完整画布像素坐标，与 v1 一致。 |
| `viewport` 产生的 detail 预览帧 | `render.terminal`（`kind:"detail"`） | 同样使用多附件 `leases`；平移/缩放需 detail 流新 generation。 |
| `PreviewFrame.fullWidth/fullHeight` | `render.terminal.fullWidth/fullHeight` | 完整画布尺寸放在终态事件上，不重复放进每个 lease。 |
| `PreviewFrame.url`/`file`（PNG 显示基帧） | `role="base"` 租约（新内核 `encoding:"rgba8"`/`srgb` 或浮点格式） | v1 PNG 只是过渡适配器来源，`encoding:"png"` 不是 v2 lease；读取改为 `captraw://lease/<leaseId>` 或等价适配器。 |
| `PreviewFrame.mask`（`{id,url,x,y,width,height}` PNG） | `role="mask"` 租约，`maskId` = 原 `id` | 通过 legacy adapter 转为紧密 RGBA8（`alpha=255`）或由新内核直接生成；`x/y/width/height` 使用相同完整画布坐标。 |
| `PreviewFrame.luminance`（PNG） | `role="luminance"` 租约 | 同上适配为紧密 RGBA8。 |
| `PreviewFrame.linear`（`rgba16float-le`、`colorSpace`、`width/height/rowBytes`、`outputProfile?`） | `role="linear"` 租约 | `encoding`/`colorSpace`/`width`/`height`/`rowBytes` 对应；`outputProfile` 移到该 lease；v1 `linear.histogram` 的 HDR 头room对象（`bins/headroom/below/above`）尚未纳入本轮 v2 形状，v2 `lease.histogram` 是 3×256 分箱计数，不把两者混用。 |
| `PreviewFrame.histogram`（3×256） | 相应租约的 `histogram`（通常 `base`） | 3 通道 × 256 非负整数计数。 |
| `PreviewFrame.curveHistogram` | `render.terminal.curveHistogram` | 有限非负数数组或 `null`（v1 detail 为 `null`）。 |
| `PreviewFrame.elapsedMs`、`PreviewFrame.trace` | `render.terminal.elapsedMs`、`render.terminal.trace` | `elapsedMs` 有限非负数；`trace` 为有限非负数记录，键名开放。 |
| `update.before` / `before` 帧、comparison 进程（`comparison`、`comparisonViewport`、`comparison-preview`、`comparison-error`） | v2 首期不映射为 `fit`/`detail` 流 | 仍由独立 comparison 进程与 legacy adapter 保留；`FrameLeaseV2.kind` 不接受 `before`，终态租约不承载对比帧。若将来迁移，需另立流/视图契约。 |
| `sampleColor` / `sampleLuminance` / `sampleCurve` | v2 首期保持各自独立 RPC 通道（legacy adapter） | `layers.sampling` 只切换取样模式，不产生取样结果租约；取样数值仍由这些 RPC 返回。 |
| 所有坐标参数（`viewport`、`mask` 覆盖、lease `x/y`） | 统一为**旋转/翻转后、裁切前完整画布像素坐标** | 与 v1 `viewport` 一致；`fullWidth/fullHeight` 是完整画布尺寸；裁切只影响渲染外观，不改变坐标基准。 |

## 可执行契约与验证

契约文件：[`packages/contracts/render-v2.ts`](../packages/contracts/render-v2.ts)。它不导入运行时构建产物（仅 `import type` 引用 v1 返回类型），Node 可直接剥离类型后加载；单测为 [`tests/unit/render-v2.test.mjs`](../tests/unit/render-v2.test.mjs)，位于 `tests/unit/*.test.mjs` 的 unit 套件范围内，不依赖 `@captraw/*` 构建产物或 `npm install`。

导出的形状与校验：

- 常量：`PROTOCOL_MAJOR = 2`、`DISPLAY_COLOR_SPACES_V2`、`OUTPUT_PREVIEW_COLOR_SPACES_V2`、`RENDER_PRIORITIES_V2`、`FRAME_LEASE_ROLES_V2`、`FRAME_FORMATS_V2`、`FRAME_ENCODINGS_V2`、`FRAME_COLOR_SPACES_V2`、`HISTOGRAM_CHANNELS_V2`、`HISTOGRAM_BINS_V2`。
- 类型：`RenderIntentV2`、`FitViewV2`、`DetailViewV2`、`RenderViewV2`、`RenderLayersV2`、`RenderIntentResultV2`、`FrameLeaseV2`、`FrameAckV2`、`FrameAckResultV2`、`HistogramV2`、`PreviewTraceV2`、`RenderTerminalEventV2`、`RenderErrorEventV2`、`RenderSupersededEventV2`、`RenderEventV2`、`PublishWatermarksV2`、`PublishFrameV2`、`RenderV2JsonlWrite`、`RenderV2IncomingLine`、`RenderV2RpcError`。
- 解析与判断：`parseRenderIntentV2` / `isRenderIntentV2`、`parseRenderIntentResultV2` / `isRenderIntentResultV2`、`parseFrameLeaseV2` / `isFrameLeaseV2`、`parseFrameAckV2` / `isFrameAckV2`、`parseFrameAckResultV2` / `isFrameAckResultV2`、`parseRenderEventV2` / `isRenderEventV2`，以及错误类型 `ProtocolValidationError`。
- 水位辅助：`streamKeyV2(sessionId, kind)` 生成规范流键；`isStaleGeneration(latestAccepted, candidate)` 为单流数值判定（`candidate <= latestAccepted` 为 stale）；`shouldPublish(watermarks, frame)` 以 `(sessionId, kind)` 流水位判定当前 generation 是否可发布（仅当该流水位 `=== frame.generation`）。不接受单 number 作为 `watermarks`。
- Shell 客户端：`RenderV2Client`、`RenderV2Transport`、`LeaseIdentityV2`、`RenderEventDispositionV2`（`packages/contracts/render-v2.ts` 导出，`packages/desktop-core/src/engine/render-v2-client.ts` 再从 `@captraw/desktop-core/engine` 导出）。构造参数是异步调用函数 `(method, params) => Promise<unknown>`；Shell 传输适配层可用下条 `RenderV2JsonlRpc` 处理行封套/ID/应答信封，v1/legacy 通道仍由 Shell 负责。`submitIntent(intent)` 校验输入和本地流水平，调用 `render.intent` 并核对应答 `sessionId/generation` 后**单调**推进该流水位（transport 拒绝/错配不改水位；重叠请求乱序返回不会回退水位）。`handleEvent(raw)` 先做完整事件校验（非法抛错且不改状态）：当前代首次 `render.terminal` 返回 `action:'publish'`；未知流、非当前代、重复终态返回 `action:'discard'` 并携带事件（调用方不显示，须 ack 其租约）。`render.error`/`render.superseded` 仅当前流且未终结代返回 `action:'error'`/`action:'superseded'`；旧代、重复与无 `kind` 无法归属的事件返回 `action:'ignore'`（调用方仍可记录日志），不影响其他流。`ackLease(identity)` 只构造/校验三字段 `FrameAckV2` 并核对结果 `leaseId`；`acknowledged:false` 是合法幂等结果。`retainLease(identity)` 提供多消费者引用计数：每消费者先 retain，完成后调用释放函数一次；前 N-1 次释放解析为 `null`，最后一次只发一次 `frame.ack` 并解析其结果；最终释放开始后不能新增消费者，重复释放拒绝，transport 失败可显式 `ackLease` 重试。`watermark`/`watermarks`/`nextGeneration` 提供分流水位与下一代号（可达最大安全整数时报错）；`reset()` 清除本地水位、终态去重与租约持有状态，仅在旧引擎/会话工作停止后调用。
- 引擎进程封装：`RenderV2Engine`（`packages/desktop-core/src/engine/render-v2-engine.ts`，经 engine index 导出；类型 `RenderV2EngineOptions`、`RenderV2EngineExit`、`RenderV2EngineEvent`）。构造接收 `binary`、可选 `args/env/cwd/idPrefix`，spawn 一个以 stdin/stdout JSONL 通信的子进程，写行自带唯一 LF；stdout 行经 `RenderV2JsonlRpc.handleLine` 并按**串行微任务队列**处理，保证同一 tick 的响应续期先推进水位再分类紧随的终态行；`render-event` 携带 `{event, disposition}`，坏行/坏事件发 `protocol-error` 且不中断后续行；stderr 捕获最后至多 64 KiB（`stderrTail()`），子进程退出/错误时 `abortPending`、发 `engine-exit` 并只解析一次退出 Promise；`close()` 结束 stdin 等正常退出，`terminate()` 结束 stdin 并 kill；`alive`、`pendingCount()`、`submitIntent/ackLease/retainLease/watermark/watermarks/nextGeneration/reset` 委托客户端。Shell 仍须在该封装外消费租约字节、按需 ack、处理 UI/取消；当前不接入原生 v1 产品引擎。
- JSONL RPC peer：`RenderV2JsonlRpc(writeLine, {idPrefix?})` 与 `RenderV2RpcError`（`code`/`message`）。`writeLine` 收到**完整 JSON 行（含唯一结尾 LF、无 CR）**，可同步或异步；`call(method, params)` 自动分配单调请求 id `prefix+序号` 并关联 pending，错误应答/写入失败会 reject（错误信封 → `RenderV2RpcError`；畸形应答若可识别待处理 id 会先 reject 该调用再抛 `ProtocolValidationError`）。`handleLine(lineWithoutTerminator)` 严格区分事件行与应答行：合法事件返回 `{kind:"event", event}`（不经 `RenderV2Client.handleEvent` 自动处理）；应答返回 `{kind:"response", id, matched}`，未知/过期 id 为 `matched:false`，按类型+值匹配（字符串 `"2"` 不匹配数字 `2`）；非法 JSON/行终止符/非对象/缺 id/同时有 result 与 error/未知顶层键/坏 error 信封均抛 `ProtocolValidationError`。`abortPending(reason?)` 在引擎退出/重置时拒绝全部 pending 并清空（请求序号继续单调，避免迟到旧应答碰新请求）；`pendingCount()` 便于诊断。Shell 回灌方式：`const incoming = rpc.handleLine(line); if (incoming.kind === "event") { const d = client.handleEvent(incoming.event); ... }`。
- 租约字节读取与消费协调：`packages/desktop-core/src/engine/render-v2-lease.ts`（经 engine index 导出）提供 `RenderV2LeaseConsumer`、`RenderV2LeaseReadError`、`readLeaseBytesV2`、`expectedLeaseByteLengthV2`、`RENDER_V2_LEASE_ERROR_CODES`。租约元数据先由 `parseFrameLeaseV2` 严格校验，期望字节数=`rowBytes × height`；传输回调 `read(leaseId)` 可返回 `ArrayBuffer` 或 `Uint8Array`（含带偏移视图/Node Buffer）且长度必须精确匹配，否则 `lease_io_error`；传输错误若带 `lease_expired`/`lease_not_found`/`lease_io_error` 保留 code（`RenderV2LeaseReadError.code` + `originalError`），未知异常/类型/长度错误包装为 `lease_io_error`。`RenderV2LeaseConsumer(ackSource, read).useLease(lease, consume)` 先校验租约并 retain，读取字节后调用可同步/异步的 `consume(bytes, lease)`，无论读取、消费或 ack 失败都在最后释放持有；只有全部消费者的释放都完成后 `frame.ack` 才发送一次（读取失败/消费失败也会释放该消费者的持有，主错误优先于后续 ack 错误）。返回的字节视图不复制，消费者若需在回调外保留字节须自行复制或保持自己的租约持有；`ackSource` 可为 `RenderV2Client`、`RenderV2Engine` 或实现 `retainLease(identity)` 的对象。
- `captraw://lease/<leaseId>` 协议与 fetch 适配（同文件/engine index 导出）：`leaseProtocolUrlV2(leaseId)` 生成单路径段编码 `captraw://lease/<encodeURIComponent(leaseId)>`，`.`/`..` 或非空校验失败抛 TypeError；`parseLeaseProtocolUrlV2(url)` 仅接受无凭据/端口/查询/片段的该 host 单段路径，安全解码，畸形百分号/额外斜杠/其他协议或 host 返回 null。`RenderV2LeaseProtocol(read)` 维护校验后的租约注册表（`registerLease` 重复或非法抛 ProtocolValidationError、`unregisterLease`/`hasLease`/`registeredCount`/`clear`），`handle(request|url)` 只接受 GET，返回标准 `Response`：成功 200 `application/octet-stream` 字节体 + `content-length`/`cache-control:no-store`/`access-control-allow-origin:*`；非法请求 400、非 GET 405、未注册 404 `lease_not_found`、读取错误按 `lease_expired`=410/`lease_not_found`=404/`lease_io_error`=502 的 JSON `{error:{code,message}}` 并在租约错误时带 `x-captraw-lease-error`。处理器不自行 ack/删文件、不按 URL 打开文件。`createFetchLeaseReadV2(fetchImpl)` 以 `captraw://` URL 调 fetch，读取 `arrayBuffer()`；失败响应优先采用合法 `x-captraw-lease-error` header，否则按 HTTP 404/410/其他映射 lease_not_found/lease_expired/lease_io_error，并尝试提取 JSON error.message，网络拒绝留给 `readLeaseBytesV2` 包装。

在当前 Node 26 源码环境验证：

```sh
node --test tests/unit/render-v2.test.mjs
```

单测覆盖：合法 fit/detail 意图与意图结果、未知 `adjustments` 字段保留、缺失字段/空 ID/非安全整数/越界数组/未知 kind/不兼容编码色彩空间/像素夹带、四类 lease 角色与 `maskId`/`outputProfile` 约束、多附件终态（恰好一个 base、其他角色不重复、逐 lease 与事件一致）、`fullWidth/fullHeight`/`elapsedMs`/`curveHistogram`/`trace` 校验、三种终态事件、ack 与其结果、按 `(sessionId, kind)` 的分流水位发布判定及跨会话/未知流/回退/同 generation 双流场景。

Shell 客户端单测为 [`tests/unit/render-v2-client.test.mjs`](../tests/unit/render-v2-client.test.mjs)（源 `.ts` 直接由 Node 26 strip-types 加载，共 **12 tests**）：合法/非法/transport 错误/错配响应不推进水位、重叠请求乱序返回不回退水位、最大安全整数耗尽、fit/detail 独立、未知流/非当前/重复终态分类、跨会话丢弃、多附件终态发布、error/superseded 仅当前代处理一次、无 kind 错误忽略、非法事件不改状态、reset 清空、ack 三字段/结果身份/`acknowledged:false`/失败、多消费者 ack 仅最终释放一次、释放后拒绝新增/重复释放、不同租约互不阻塞、失败后可显式重试。既有 `render-v2.test.mjs` 27 tests，加上新增 [`tests/unit/render-v2-jsonl.test.mjs`](../tests/unit/render-v2-jsonl.test.mjs) **10 tests**（写行封套/转义、乱序应答与类型化 id 匹配、Core 错误信封、畸形应答拒绝对应 pending 后抛错、事件行校验、坏行、写失败/异步写/abortPending、client+rpc 集成、RPC 错误与写失败不推进水位）后合计 **49 pass / 0 fail**。另新增 [`tests/unit/render-v2-engine.test.mjs`](../tests/unit/render-v2-engine.test.mjs) **8 tests**（构造参数校验、真实子进程 intent/终态/ack、同 tick 响应+事件串行顺序、重复终态 discard、多消费者 retain 单次 ack、RPC 错误不改水位、坏 stdout 行 protocol-error 后恢复、崩溃/关闭 pending 拒绝与 stderr 尾部），四文件合计 **57 pass / 0 fail**。新增 [`tests/unit/render-v2-lease.test.mjs`](../tests/unit/render-v2-lease.test.mjs) **10 tests**（租约字节长度/元数据校验、ArrayBuffer/Uint8Array 偏移视图/Node Buffer、错误长度与非法返回值映射、传输错误码保留与未知错误包装、useLease 异步消费后 ack、并发消费者仅最后一次 ack、读取/消费失败仍释放、ack 失败优先级、非法构造/租约/回调零读取零 ack、RenderV2Engine 假进程端到端），五文件合计 **67 pass / 0 fail**。新增 [`tests/unit/render-v2-lease-protocol.test.mjs`](../tests/unit/render-v2-lease-protocol.test.mjs) **8 tests**（URL 编解码/非法 URL 矩阵、注册表校验与唯一性、octet-stream 响应、非法请求/方法/未注册零读取、三种租约错误/长度错误映射、fetch 适配成功与 header/状态/网络失败优先级、消费者经协议读取后注销 URL 不可用），六文件合计 **75 pass / 0 fail**；连同套件 runner/边界/许可 11 tests 共 **86 pass / 0 fail**。`tests/suites.json` 的 unit `pathTriggers` 已加入 `packages/contracts/**` 与 `packages/desktop-core/src/engine/**`，使契约/客户端改动触发 unit 套件。

另有一次性真实链路验证（2026-12-20，Windows MSVC 14.44 临时构建 Core）：Node 以 `RenderV2JsonlRpc` 写 JSONL 行到子进程 `captraw_rpc_stdio_probe --session probe-session` stdin、用 readline 逐行回灌 `handleLine`，再由 `RenderV2Client` 调用。实际 5 个 Core 应答：`render.intent` fit generation 1、detail generation 1、fit generation 2 均成功（`artProfile` 空串）；直接绕过客户端本地水位发送旧 fit generation 1 得到 Core `stale_generation` 错误信封并映射为 `RenderV2RpcError`；未知租约 `frame.ack` 返回 `acknowledged:false`。水位保持 fit 2 / detail 1；合成 `render.superseded` 行经 `rpc.handleLine` 提取事件并由 `client.handleEvent` 处理（含重复忽略）。probe 退出码 0、stderr 空、5 个真实响应全部关联 matched；临时脚本/构建已清理。该探针不发射终态事件、无渲染/像素，故未实测真实 `render.terminal` 事件、`captraw://lease/<leaseId>` 或 Electron 集成。

另有 `RenderV2Engine` 真实进程验证（2026-12-20，同一 Core probe）：Node 用 `new RenderV2Engine({binary: probe, args: ['--session', 'probe-session']})` 启动，经真实 stdin/stdout 完成 fit gen1、detail gen1、fit gen2 与未知租约 `frame.ack` 共 4 个 RPC 响应；本地重复 intent 未发到 Core；服务端无终态事件（events 0）；`engine.close()` 得到 `{code:0,signal:null}`、stderr 空、`alive=false`。临时构建/脚本已清理；仍不代表产品 Core v2/租约像素/Electron 已接通。

另有真实 Core 终态与租约文件端到端验证（2026-12-20）：在临时目录构建诊断宿主 `captraw_rpc_terminal_probe`（`core/rpc/tools/core_terminal_probe.cpp`，**非渲染器/非产品 Core**，仅在 `BUILD_TESTING` 构建、无 CTest 注册），其用真实 `CoreControlPlane::handleLine`/`publishTerminal` 对每个已接受 intent 发固定 2×2 RGBA8 样本终态，并在写事件行前把 16 字节 payload 写为 `<lease-dir>/<leaseId>.bin`。Node 通过 `RenderV2Engine` 经 OS stdout 收到真实 `render.terminal`（fit gen1、detail gen1、fit gen2，均 action=publish），`RenderV2LeaseConsumer` 以实际 `readFile(<lease-dir>/<leaseId>.bin)` 作为传输逐条校验固定字节并消费；消费者完成前文件存在，最终 `frame.ack` 后 Core 删除文件、随后重复 ack 返回 `acknowledged:false`；第三条未经 consumer 手动 `engine.ackLease` 得到 `acknowledged:true` 并删除文件、重复 false；水位 fit2/detail1、pending0、protocol-error0、`engine.close()` 退出码 0、租约目录最终为空。临时构建/脚本已清理。这验证了真实 C++ Core 的终态发布/租约分配/ack 生命周期与 Shell 封装/消费者的跨进程链路，但样本字节固定、无渲染器/像素解码/GPU，且文件传输由测试回调完成而非已注册的 `captraw://` Electron 协议层。

同一日期进一步验证 `captraw://` 协议层：Node 把每个真实 Core 终态的 lease 元数据注册进 `RenderV2LeaseProtocol`，消费者用 `createFetchLeaseReadV2` 将请求路由到协议 `handle()`，读取真实 `<leaseDir>/<leaseId>.bin` 并校验固定字节；fit gen1/detail gen1 两个真实终态均消费成功、最终 ack 令 Core 删除文件；注销后直接 fetch 该 URL 返回 404 `lease_not_found`，再次 `readLeaseBytesV2` 抛同码错误。临时构建/脚本/租约目录已清理。此验证使用注入的 fetch 调度到处理器，**不是** Electron 实际 `protocol.handle` 的 captraw 注册或 renderer UI 读取。

**导出状态**：[`packages/contracts/package.json`](../packages/contracts/package.json) 已声明 `./render-v2` 出口（`types`/`import` 指向 `dist/render-v2.d.ts`、`dist/render-v2.js`）；本轮没有构建 `dist`、没有运行 `tsc`，该出口及 `desktop-core` 的再导出包装未经类型检查/构建验证。`packages/contracts/index.ts` 仍未再导出 `./render-v2`；单测直接 import 源 `.ts`，不经过 package export 或 `dist`。

**验证边界**：本契约只做静态与 Node 运行时校验，未执行 `tsc` 类型检查、`native/` 引擎构建、Electron 桌面集成或任何 GPU/性能验证。`captraw://lease/<leaseId>` URL/`RenderV2LeaseProtocol`/fetch 适配已在 Node 源码测试，并用诊断 Core 宿主+真实租约文件经注入 fetch 路由验证；但尚未在 Electron `protocol.handle`/renderer 中注册或运行真实 UI，也未有产品 Core 渲染器。这些需要在实现 v2 的 Shell/Core 与对应 CI 环境中补做。截至 2026-12-20，`lib/` 内核骨架随后已扩展至 30 个文件（含 `modules/exposure/exposure_module.cpp`），在 Windows x64 上用 MSVC 14.44 + CMake/Ninja 的静态/共享两种配置均构建成功、CTest 各 3/3（含 1904 checks 的 exposure smoke），并以 clang-cl 23 在静态/共享 × 常规/ASan 四套配置均 3/3（见 [`lib/README.md`](../lib/README.md)、[KERNEL-ASAN-REPORT](KERNEL-ASAN-REPORT.md) 与 [KERNEL-ABI-REVIEW](KERNEL-ABI-REVIEW.md) §8）；`native/` 引擎与 macOS/Linux/POSIX 仍未编译验证，且 `lib/` 验证不覆盖 v2 `render.intent`/租约链路。v1 与 v2 在迁移完成前不要混用：不能给 v1 的 `revision` 帧套用 v2 的流水平或租约语义。


### Shell host 组合层（Goal Round32）

- 新增 `packages/desktop-core/src/engine/render-v2-shell-host.ts` 并由 engine index 导出 `RenderV2ShellHost`。构造参数为 `engine: RenderV2Engine`、`readLease: RenderV2LeaseRead`、可选 `onPublished/onError`；监听真实 engine 的 `render-event`，仅对 `publish` 的 `render.terminal` 逐个注册 lease 后才回调 `onPublished`，注册中途失败回滚本轮已注册 lease 并报错。`discard` 终态仅自动 `ackLease` 未注册的 lease，避免重复终态提前释放已发布 lease。`useLease` 通过 `createFetchLeaseReadV2` → `RenderV2LeaseProtocol.handle` 实际协议路径读取并校验字节；consumer 保留 host ackSource 包装，最终 `frame.ack` 成功返回后注销 protocol lease，非最终释放保持注册。`dispose/close` 移除监听、清空租约并终止/等待 engine；`handle` 转发协议请求。
- 新增 `tests/unit/render-v2-shell-host.test.mjs`，用真实 `tests/support/fake-render-v2-engine.mjs` 子进程验证 publish 注册→协议 200 字节/headers→consumer 读取→最终 ack 注销/再次 ack=false；404/400/405、字节长度错配 502 且失败消费仍释放、重复终态 discard 不提前 ack 已发布租约、两个并发消费者最后释放才注销、关闭返回 503。与既有 engine/lease/client 测试合并 **44/44 pass、0 fail**，源模块 `node --check` 通过。
- 边界：`RenderV2ShellHost` 尚未在 `apps/desktop/electron/main.ts` 实例化/注册 `captraw://lease`，也没有真实产品 v2 Core 可执行文件或真实 Core 租约文件 reader；当前用 fake engine + 注入内存字节。未执行 TypeScript 7 项目 typecheck/构建（无 node_modules），未做 Electron/renderer UI 验证。原生产品仍 v1。


### Electron 主进程 v2 bridge/IPC/preload 接入（Goal Round33）

- 新增 `apps/desktop/electron/render-v2-bridge.ts`：`createFileLeaseRead(leaseDir)` 只接受单文件安全 leaseId（拒绝空/./../斜杠/反斜杠/NUL/盘符前缀），读取 `<leaseDir>/<leaseId>.bin`，拒绝符号链接与非普通文件，ENOENT/ENOTDIR→`lease_not_found`、其他读错→`lease_io_error`；`createRenderV2Bridge({binary,args?,leaseDir,env?,cwd?,onError?})` 先验证并解析 leaseDir，再创建 `RenderV2Engine`+`RenderV2ShellHost`，host 构造失败会终止已启动 engine。
- `apps/desktop/electron/main.ts` 仅当同时设置 `CAPTRAW_RENDER_V2_BINARY`（可执行文件）和 `CAPTRAW_RENDER_V2_LEASE_DIR` 时启动 bridge；可选 `CAPTRAW_RENDER_V2_ARGS` 必须是 JSON 字符串数组。启动失败只记录错误、不阻断 v1 产品。产品默认仍 v1，不自动配置/启动 v2。
- Electron `protocol.handle('captraw')` 新增 `captraw://lease/<id>` 路由：配置成功交 `bridge.host.handle(request)`；未配置返回 503 JSON `{error:{code:'unavailable'}}`，保留 no-store/CORS。新增主进程 IPC `render-v2:status`（available/leases）与 `render-v2:intent`（未配置明确抛错，否则 host.submitIntent）；`preload.ts` 独立暴露 `window.captrawV2.{status,submitIntent}`，未改动既有 `CaptRAWAPI` 形状。before-quit 调用 `renderV2Bridge.host.dispose()` 与 engine.terminate 清理。
- 测试：新增 `tests/unit/render-v2-bridge.test.mjs` 3 项，使用真实 fake v2 engine 子进程与临时真实租约文件 verified 启动、HTTP 200 字节、消费 ack 注销、短文件 502、删文件 404、关闭 engine 死亡；文件 reader 负例 traversal/目录/缺失/symlink、返回普通 Uint8Array 归一化。与 ShellHost/engine/lease/client 合并 **47/47 pass**；main/preload/bridge `node --check` 通过。未运行 Electron 实机/UI、未做 TypeScript 7 typecheck 与 Electron/esbuild bundle（无 node_modules），也无真实 v2 产品 Core 二进制/真实像素生成器。


### `window.captrawV2` 类型契约（Goal Round34）

- `packages/contracts/render-v2.ts` 新增 `RenderV2ShellStatus{available,leases}`、`CaptRAWAPIV2{status(),submitIntent(intent)}` 与 `declare global Window.captrawV2`；`preload.ts` 按 `CaptRAWAPIV2` 注解独立桥接对象，与 main IPC 返回值/参数一致，不修改既有 `Window.captraw`/`CaptRAWAPI`。bridge+shell-host+契约源测试合并 **36/36 pass**、`node --check` 与 `git diff --check` 通过。仍未执行 TypeScript 7 tsc（无 node_modules）、Electron bundle/实机 UI；仍是可选 env 配置且无真实 v2 产品 Core。


### Electron v2 bridge 启用方式与诊断边界（Goal Round35）

- 默认不启用任何 v2 路径。仅在启动 Electron 前同时设置 `CAPTRAW_RENDER_V2_BINARY=<v2-jsonl-engine 可执行文件>` 与 `CAPTRAW_RENDER_V2_LEASE_DIR=<lease <leaseId>.bin 所在目录>`；可选 `CAPTRAW_RENDER_V2_ARGS='["--arg1","value"]'`（严格 JSON 字符串数组）。设置不全只记录错误；启动/构造失败会终止已启动子进程、记录错误并退回未配置状态。
- 启用后 renderer 可调用 `await window.captrawV2.status()` 得到 `{available:true,leases:<当前注册租约数>}`；`await window.captrawV2.submitIntent(intent)` 经 main IPC 调 `RenderV2ShellHost.submitIntent`，返回值由 v2 契约校验。未启用时 `status().available=false`，`submitIntent` 明确拒绝；`fetch('captraw://lease/<encodedId>')` 返回 503 JSON error.code=unavailable。启用后仅注册的 publish 租约可读，未知/过期/释放 404，非 GET 405，坏 URL 400，读/长度错误 502 并带 `x-captraw-lease-error`。
- 诊断用 fake engine 可用 `CAPTRAW_RENDER_V2_BINARY=<node>`、`CAPTRAW_RENDER_V2_ARGS='["<绝对路径>/tests/support/fake-render-v2-engine.mjs"]'` 与临时 lease 目录（**测试用途，不产生真实像素**）。真实产品 v2 Core 与 renderer 帧消费仍未实现，不能将此配置等同于产品切换。


### 真实 TypeScript/Electron 构建验证（新 Goal Round1 更新）

- 此前“未做 tsc/Electron bundle”的边界已部分解除：临时安装锁定依赖后 `pnpm typecheck` 5/5 tasks成功、`pnpm build:ui` 成功产出renderer与Electron main/preload bundles；`pnpm test:unit`修复两处源测试问题后 **269 pass/0 fail/18 skip**。仍未启动真实 Electron GUI/用户可见E2E，无真实v2产品Core/像素生成器；构建/依赖产物已清理。


### 发布终态事件推送到 renderer（新 Goal Round10）

- `RenderV2BridgeOptions` 增可选 `onPublished(event)` 并传给`RenderV2ShellHost`；Electron main创建bridge时回调通过`win.webContents.send('render-v2:event', event)`转发publish终态（host已先注册lease）。`CaptRAWAPIV2`新增`onEvent(listener: (event: RenderTerminalEventV2)=>void): ()=>void`，preload通过`ipcRenderer.on('render-v2:event')`订阅并返回removeListener取消函数；原status/submitIntent不变。
- 测试：render-v2-bridge.test在真实fake engine子进程发布后断言onPublished收到lease-fit-1且host.hasLease为true；源bridge+shell-host9/9通过。重新安装锁定依赖后真实`pnpm typecheck`5/5、`pnpm build:ui`3/3、全量`pnpm test:unit` **290 tests/272 pass/0 fail/18 skip**。验证后node_modules/dist/.turbo与临时pnpm清理。仍未启动Electron GUI或真实renderer组件消费该事件/绘制租约帧。


### renderer 租约确认 `captrawV2.ackLease`（新 Goal Round11）

- `RenderV2LeaseConsumer.retainLease(lease)` 公开单消费者 hold，返回幂等 release（最终持有者释放时发送唯一 frame.ack）；`useLease` 复用它。`RenderV2ShellHost.ackLease(lease)` 做一次 retain→release，完整 FrameLeaseV2 先经 parseFrameLeaseV2，关闭后拒绝，成功最终 ack 后注销 protocol lease。Electron main新增IPC `render-v2:ack`，preload `captrawV2.ackLease(lease)`，类型契约同步。renderer现可 onEvent→fetch captraw://lease→解码使用→ackLease 释放。
- 测试：bridge detail事件真实子进程租约经 host.handle 200后，用 onPublished 的完整 lease metadata 调 host.ackLease得到acknowledged=true，host.hasLease false，随后handle返回404。源render-v2套件46/46；真实依赖typecheck5/5、build:ui成功、unit290(272pass/0fail/18skip)。未导致重复ack或残留注册；验证后产物清理。仍未接入真实renderer组件/GUI/真实v2核心。


### Renderer `RenderV2FrameClient`（新 Goal Round12）

- 新增 `apps/desktop/src/lib/renderV2FrameClient.ts`（纯renderer，无Node依赖）：构造接收 `CaptRAWAPIV2`、可注入fetch与timeout；先订阅 `onEvent` 再按其key(session/generation/kind)登记等待并submitIntent，处理事件早于RPC返回的竞态；收到publish terminal后依次fetch `captraw://lease/<encodeURIComponent(id)>`，拒绝`.`/`..`，将非2xx的`x-captraw-lease-error`/JSON message映射错误，验证字节数=rowBytes×height，全部成功才返回 `{terminal,result,leases:[{lease,bytes}]}`。读取失败自动尝试ack该终态全部leases（不让清理错误覆盖主错误）；submit失败/超时清除等待；`acknowledge(bundle)`幂等，只有全部ack成功才记录，失败可重试；`dispose`取消订阅并拒绝挂起请求。
- 测试新增8项fake API/fetch覆盖竞态、URL编码、多lease失败清理、长度不符、超时可重试、提交失败清理/ack失败重试与dispose。真实依赖 `pnpm typecheck`5/5、`pnpm build:ui`成功、全量unit **298 tests / 280 pass / 0 fail / 18 skip**。仍未把该客户端接到现有renderer UI组件/画布显示或真实产品v2 Core；未运行Electron实机。


### FrameClient↔Bridge 软件集成测试（新 Goal Round13）

- 新增`tests/unit/render-v2-frame-client-bridge.test.mjs`：RenderV2FrameClient连接真实createRenderV2Bridge（fake engine子进程），api.submitIntent/ackLease委托host，onPublished经内存listener与preload语义一致，fetch transport直接调用host.handle；fit/detail两次请求分别验证lease bytes与pattern、读取时host已注册、client.acknowledge后hasLease=false/同URL404、最终registeredCount=0与dispose退订。与frame-client 8项合跑9/9通过。仅Node软件集成，不证明Electron主/预加载/IPC实机或真实renderer UI消费；真实fake engine只产生合成2x?合成测试图，非真实RAW像素。


### Renderer 租约字节解码（新 Goal Round14）

- 新增`apps/desktop/src/lib/renderV2LeaseImage.ts` `decodeRenderV2Lease(lease, bytes)`：验证正安全整数width/height/rowBytes、pixel count不溢出、严格rowBytes=width×bpp、bytes长度=rowBytes×height、encoding/colorSpace契约；rgba8仅srgb→复制独立`Uint8ClampedArray`；rgba16float-le仅display-p3→逐16位little-endian重组到native`Float16Array`（含NaN/Inf/-0保留）。display-p3-linear/rec709-linear暂明确报错（无颜色转换/错误显示）；不保留租约原buffer，调用者可在复制完成后ack。尚未创建ImageData/上传2D/WebGL画布或接到UI组件。
- 测试5项覆盖字节/alpha/独立复制、subarray、非法字段/长度/overflow、half LE正负/零/subnormal边界/NaN/Inf及linear拒绝。真实pnpm typecheck5/5、build:ui成功、全量unit304(286pass/0fail/18skip)。


### ImageData 构造适配（新 Goal Round15）

- `renderV2LeaseImage.ts`新增`createRenderV2ImageData(decoded, ImageDataCtor?)`（泛型可注入构造器）：rgba8传Uint8ClampedArray/宽高/`{colorSpace:'srgb'}`；display-p3 half传Float16Array/宽高/`{colorSpace:'display-p3',pixelFormat:'rgba-float16'}`。构造器缺失/非function抛TypeError；不复制decoded.data、不调用putImageData。测试新增假构造器捕获实参校验两分支+缺失拒绝（源6项）；真实typecheck5/5、unit305(287pass/0fail/18skip)、build:ui成功。仍未创建真实Canvas 2D/WebGL纹理、未绘制UI或验证浏览器Float16 ImageData运行时支持。


### opt-in renderer 预览组件（新 Goal Round16）

- 新增`RenderV2Preview.tsx`并挂载App stage（Viewport之后），仅当preload `captrawV2.status().available` 时显示按钮/状态/报警/canvas；默认v1且未配置v2时返回null不改Viewport。点击前需当前文档、未busy；每会话单调递增generation（Date.now与上次+1最大），提交intent `{view:{kind:'fit'},displayColorSpace:'srgb',adjustments}`；view组件通过RenderV2FrameClient订阅、读取字节，用presentRenderV2Frame选base lease→decode→createRenderV2ImageData→取2D context→客户端acknowledge成功→才canvas resize/putImageData；失败未ack时组件尝试清理ack并清空canvas；dispose/会话切换递增请求代号、dispose client、清状态。
- `presentRenderV2Frame`纯函数测试验证ack→put顺序、ack失败不绘制不改canvas尺寸、无base/无context/解码失败在ack前拒绝由调用者清理；lease-image源测试8/8。真实typecheck5/5、build:ui成功、unit307(289pass/0fail/18skip)。App/styles既有v1路径未改逻辑；尚未启动Electron GUI做可见性/可访问性/截图/用户操作E2E，未验证真实浏览器Float16 ImageData或真实产品v2像素。


### 无文档时始终挂载预览面板与 Electron 启动检查（新 Goal Round17）

- App改为无条件挂载RenderV2Preview（此前仅active文档时挂载）；组件仍只在captrawV2.status().available为true时渲染，无active文档时“生成 v2 预览”按钮disabled，无session/adjustments时不提交intent；填充当前文档时沿用原行为。生产renderer bundle确认包含Render v2 预览/生成 v2 预览及样式。
- 真实类型检查/build:ui/全量unit307(289pass/0fail/18skip)通过。尝试以仓库electron-background helper启动隐藏Electron欢迎页并配置fake v2 engine，但Playwright报`Process failed to launch!`且无stderr诊断；直接运行安装的electron.exe --version返回v24.22.0（与锁文件electron45.0.0不一致）。因此不声称任何GUI可见/可访问性树/截图/用户操作E2E结果；无代码绕过/无跳过验证谎报。清理node_modules、dist、.turbo、临时tool与日志。


### FrameClient dispose取消竞态修复（新 Goal Round39）

- 审查发现`RenderV2FrameClient.request`只在进入时检查disposed：等待`status()`期间dispose不会阻止后续submit；读取lease期间dispose仍可能返回bundle。修复：status返回后立即复查disposed，抛`RenderV2FrameClient is disposed`且不submit；每个lease字节读取后复查disposed，抛错由现有catch统一尝试ack该终态全部leases，不返回部分bundle。
- 新测试用deferred status/fetch：status挂起时dispose→reject且submitCalls=0；两lease读取挂起时dispose→reject disposed且两lease各ack一次、不返回字节。源frame-client10/10；真实pnpm typecheck5/5、build:ui成功、unit **309 tests：291pass/0fail/18skip**，清理产物。


### Float16 display-p3实际Canvas上下文修复（新 Goal Round49）

- 审查发现`presentRenderV2Frame`原先对所有base帧调用默认`canvas.getContext('2d')`（sRGB），发布display-p3 half-float租约时无法正确启用float16预览context。修复按decoded encoding请求：rgba8→`{colorSpace:'srgb'}`；rgba16float-le→`{colorSpace:'display-p3',colorType:'float16'}`；RenderV2CanvasTarget接口同步settings类型。
- 单元新增P3 presenter context断言（检查传入的context settings、ImageData display-p3/rgba-float16及Float16值[1,-1,.5,0]）；lease-image+frame-client源19/19；真实typecheck5/5、build:ui、unit310(292pass/0fail/18skip)。增强`verify-render-v2-canvas`真实Electron P3上下文attributes colorSpace display-p3/colorType float16、读回Float16Array `[1,-1,0.5,1,0.25,2,0,1]`与RGBA8精确32字节双通过，exit0。透明像素在预乘canvas读回会清RGB为0是浏览器语义，脚本fixture使用alpha1验证颜色。仍fake API/fetch、非真实engine/React按钮。


### display-p3-linear Float16解码与呈现（新 Goal Round50）

- 此前float16仅接受display-p3并拒绝linear；现`display-p3-linear`租约解码到显示用display-p3：仅在RGB通道应用Display-P3/sRGB分段OETF（|x|≤0.0031308线性段12.92x，大于段sign(x)*(1.055*|x|^(1/2.4)-0.055)），alpha不转换，NaN/Inf/负值扩展符号保留，输出仍Float16Array；`rec709-linear`需色域矩阵仍拒绝、srgb非法组合仍拒绝。
- 单测覆盖拒绝/线性分段/幂次段/负值/超1 HDR/NaN/alpha；lease-image源10/10、typecheck5/5、build:ui、unit **311(293pass/0fail/18skip)**。真实Electron canvas脚本新增display-p3-linear opaque像素`[.5,-.5,.001,1,2,.25,-.001,1]`presenter→真实P3 float16 context，读回`[.7353515625,-.7353515625,.01292419,1,1.353515625,.537109375,-.01292419,1]`符合half舍入，linear ok=true与RGBA8/P3直接路径同过exit0。rec709仍无转换/真实engine/产品UI按钮。


### rec709-linear Float16→Display-P3矩阵转换（新 Goal Round51）

- 接受rec709-linear：依据CSS Color 4 D65线性sRGB/Rec709→XYZ与XYZ→Display-P3矩阵组合，先线性RGB转Display-P3线性RGB，再应用共用OETF到RGB；alpha保持，不得把linear直接当P3 primaries显示。srgb Float16仍拒绝。矩阵系数与期望单测硬编码，含纯R/G/B与混合(0.5,0.25,0.125)半浮点期望；未做ICC/负超范围裁剪或真实engine profile。
- lease-image源11/11；typecheck5/5、build:ui、unit **312(294pass/0fail/18skip)**。真实Electron Canvas脚本新增rec709-linear 4×1：读回R≈[0.91748,0.20032,0.13855]、G≈[0.45850,0.98535,0.29834]、B[0,0,0.95947]、混合≈[0.70557,0.54541,0.41064]，alpha1，rec709 ok=true exit0；RGBA8/display-p3/display-p3-linear回归通过。仍fake API/fetch非真实engine/React按钮，未承诺ICC精确匹配。


### 复用Canvas上下文属性不匹配保护（新 Goal Round52）

- HTMLCanvas首次创建2D context后再次getContext不同colorSpace/colorType会返回旧context。presentRenderV2Frame现检查可选getContextAttributes：rgba8须srgb；float须display-p3+float16；不匹配在ack/改尺寸/put前抛`use a fresh canvas`，不消费租约。未实现自动重建React canvas；调用方需为新颜色模式使用新canvas或先确认上下文。
- 新单测验证mismatch不ack不draw不改尺寸；源22/22、真typecheck5/5/build:ui、unit **313(295pass/0fail/18skip)**。真实Electron脚本实际同HTMLCanvas先srgb再present P3 float：reuse.rejected=true/ack=false/width7×7/colorSpace srgb且exit0。四正向路径保持。


### 预览组件ack等待期间会话切换不再回绘旧帧（新 Goal Round53）

- 代码审查发现`RenderV2Preview.render`在`client.acknowledge`挂起期间sessionId变化/unmount：effect先清空canvas，但旧ack成功后presenter会继续resize/putImageData回绘旧会话；finally因req不匹配不清理。修复ack callback在acknowledge完成后复查req，不匹配抛`v2 预览请求已取消`，presenter在绘制前拒绝；acknowledged已标记避免catch重复ack，session effect仍清空canvas/dispose。真实typecheck5/5、build:ui、unit **313(295pass/0fail/18skip)**。注：当前无活动RAW文档/native engine，无法通过实际按钮直接执行该组件竞态测试；修复经代码路径审查与构建/全量unit回归，未冒充GUI E2E。


### RenderV2Preview真实组件按钮/切会话测试（新 Goal Round54）

- 组件增加可选`api?:CaptRAWAPIV2`注入（生产App不传，仍取globalThis.captrawV2；真实Electron preload导出属性不可写，不能用测试赋值覆盖）。stub status effect依赖[apiOverride]。新增`scripts/verify-render-v2-preview-component.mjs`+package `verify:render-v2-preview`：esbuild真实React组件/React DOM bundle，在隐藏Electron renderer额外容器挂载，Playwright实际点击“生成 v2 预览”。fake api/fetch返回16字节RGBA8；成功态status`v2 fit 租约帧已绘制 · 4 × 1`、canvas4×1逐字节exact、log submit→ack。
- 竞态：第二次点击后fake ack挂起，同root rerender切到session-after；session effect清canvas为0×0，resolve旧ack等200ms后canvas仍0×0、无status/alert、未submit session-after，旧ack日志存在；无page/console errors，exit0 ok=true。真实typecheck5/5、build:ui、unit313(295pass/18skip)。这是真实React组件按钮+同实例canvas/session effect，但仍挂载测试容器+fake API/fetch，不是整个活动RAW App/native引擎/可见人工GUI验收。


### 预览按钮ack失败/重试不提交部分结果（新 Goal Round55）

- 真实React组件脚本新增：fake ack首次抛错、FrameClient cleanup第二次ack成功。状态：canvas0×0、status=null、alert=`AggregateError: one or more v2 lease acknowledgements failed`（真实client聚合错误），log submit→ack失败→ack cleanup；不绘制部分帧，按钮恢复可用。再次点击：清alert、新submit/ack成功、status `v2 fit 租约帧已绘制 · 4 × 1`、canvas4×1像素exact。完整四段success/race/failure/retry本地exit0 ok=true；仍测试容器+fake API/fetch，非整活动RAW App。


### 预览组件可选displayColorSpace与P3实际Canvas（新 Goal Round56）

- `RenderV2Preview`新增可选`displayColorSpace?:DisplayColorSpaceV2`默认srgb（生产App未改），intent使用该值；canvas以`key={displayColorSpace}`按请求颜色空间重建，session effect依赖[sessionId,displayColorSpace]清理/取消/dispose旧请求。避免同一canvas从srgb context切到display-p3/float16被浏览器忽略settings或guard拒绝。
- 真实React组件测试：同root已有srgb画布后切display-p3，fake返回rgba16float-le/display-p3 4×1半浮点；实际新canvas contextAttributes display-p3/float16，读回16 half `[1,.5,0,1,-1,.25,0,1,.5,-.5,.25,1,2,0,0,1]` exact，alert null/status正确，日志仅新session submit/ack，exit0。typecheck5/5/build:ui/unit313(295pass/18skip)。仍fake API/fetch+测试容器/请求空间显式prop；生产UI仍默认srgb，未提供颜色空间选择器/真实engine协商/ICC。


### React预览组件覆盖四种显示空间（新 Goal Round57）

- 真实RenderV2Preview组件脚本同root顺序切换default srgb→display-p3→display-p3-linear→rec709-linear，fake API按intent返回相应rgba8或rgba16float-le租约；每次canvas key重建，context均display-p3/float16（sRGB为srgb），实际按钮click后linear/Rec709读回与OETF/matrix期望容差匹配，alert null、每空间仅新session submit/ack日志，exit0 ok=true。调试仅修测试linear帧从8half增为16half匹配4×1声明（组件正确展示长度16 vs expected32 alert，不掩盖长度校验）。组件本身无新改动。


### rec709-linear非有限与扩展值边界（新 Goal Round59）

- 新单测覆盖rec709-linear半浮点NaN、+Inf、负值、HDR>1：NaN经矩阵传播到RGB、+Inf乘积保留Inf、负值和>1输出不裁切并按扩展OETF编码、alpha恒1。源lease-image+frame-client **23/23通过**；本轮未安装前端依赖，未宣称新跑全量unit/Electron。
