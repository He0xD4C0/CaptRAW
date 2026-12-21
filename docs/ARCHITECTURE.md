# 目标架构与迁移门槛

> 状态：2026-12-20 批准的重构目标，2026-12-21 按源码更新进展。本文描述要建成的结构和切换门槛，是否达标仍以源码、测试与验证记录为准。当前源码已包含 `core/`（`captraw-core`）与 `lib/`（`captraw-libs`）子模块原型、`packages/contracts/render-v2.ts` 及可选的 Shell–Core v2 路径（见 [PROTOCOL-V2](PROTOCOL-V2.md)、[REPO-SPLIT](REPO-SPLIT.md)、[GPU-RESEARCH](GPU-RESEARCH.md)）；macOS 产品构建仍默认旧 native v1 与 legacy UI，GPU `auto` 未启用。发布产品行为仍以 [ENGINE](ENGINE.md) 和源码为准。

> **2026-12-20 路线纠正（用户要求）**：不再以“给固定版 ART 打补丁/维护 compat 层”推进新功能。固定版 ART 的相关源码要直接纳入 `core/` 或 `lib/`，大幅精简、改写、重构为我们的 Core 与 Lib 自有实现；不要求保留上游 GUI、全局状态或原目录结构，保留上游版权、许可证与来源哈希。此前本轮新增的 `native/compat`、headless patch 接线和 DCP patch 已回滚。下文关于 `core/legacy/patches` 保留/迁移/逐步删除的描述仅指旧 native 的临时状态，不再是新增功能的做法。

## 依赖方向

```text
Shell (本仓库：apps/desktop、packages/desktop-core)
  │  版本化 JSON 控制面 + FrameLease 像素租约
  ▼
Core (core/ 子模块：captraw-engine 进程)
  │  稳定 C ABI、ROI/halo、缓存键、取消点
  ▼
Libs (lib/ 子模块：libcaptraw-kernel 单内核 + 按需模块 DSO)
```

- **Shell** 只提交渲染意图、显示帧并处理 OS 交互与文档 UX；不实现像素算法。
- **Core** 拥有跨作业调度：会话、优先级、取消/合并、资源预算、帧租约、XMP 与导出事务。调度权在 Core，库只执行 Core 给出的单次计划。
- **Libs** 提供 `libcaptraw-kernel`（缓冲、图计划、执行器、缓存键、模块加载）及按需加载的模块库。模块按算子族/provider 划分，不按单个函数拆成大量动态库。

## 仓库和制品

| 仓库 | 内容 | 约束 |
|---|---|---|
| Shell（`CaptRAW`） | Electron/React、Node 宿主、Shell 领域契约、构建/打包脚本、GUI E2E | 只固定 Core/Libs 的 gitlink；不复制计算代码 |
| `captraw-core` | 引擎进程、协议 schema 与生成类型、会话/作业/租约/预算、XMP 与导出事务 | 能独立 CMake 构建和跑 CTest；处理版本 `ENGINE_VERSION` 独立递增 |
| `captraw-libs` | 内核、CPU/GPU 后端、算子、解码/色彩/DCP/编码 provider、直接导入并精简重构的 ART 源码、上游来源清单 | 不依赖 Shell；每个模块有 manifest、ABI 主版本和许可证；不照搬上游目录结构或 GUI |

根 `captraw.lock.json` 目标固定 Core/Libs 的提交、协议 major、C ABI major、预编译产物（含 URL、字节数、SHA-256）和第三方声明哈希；`scripts/captraw-lock.mjs` 已实现 schemaVersion 2 字段与本地产物核验，`scripts/fetch-native.mjs` 与 `pnpm fetch:native` 已实现按锁从 HTTPS 取件、SHA-256/字节核验、内容寻址缓存、离线复用与 staging 原子安装（见 [LOCK-SCHEMA](LOCK-SCHEMA.md)）。仓库仍没有真实 `captraw.lock.json`；应用运行握手与真实发布验证尚未实现，不能把脚本能力当作已发布的锁定产物。

## Shell–Core v2：意图与租约

控制面继续使用 UTF-8 JSON 行协议。改变的是状态机，不是编码。

- `render.intent` 携带 `sessionId`、单调 `generation`、完整调整、可选 `artProfile`、显示空间、目标视图（fit 或 region）和可选层（蒙版/亮度/取样）。Core 只执行最新 generation；排队时同会话只保留最新意图。
- 作业类别：interactive、detail、background、export。交互作业可抢占低优先级；导出仍在独立作业进程中运行。
- 事件带 `sessionId`、`generation`、`jobId`、`kind`。同一会话严格有序；任何比已接受 generation 更旧的结果不发布。请求失败以终端事件结束，不留下半帧。
- **FrameLease**：Core 发放 `leaseId`，Shell 经 `captraw://` 读取，完成 `arrayBuffer()` / 上传后 ack，Core 才回收；超时自动回收。内存中的文件表与先 `rm` 后 `open` 的竞争不再属于正确性路径。
- 像素缓冲暂时仍由 Core 写缓存文件；`FrameTransport` 是内部接缝。只有 trace 证明搬运是瓶颈时才增加共享内存实现，JSON 永不携带像素。
- Shell 的预览调度为 leading + single-flight + latest-wins：空闲时立即发；在飞时只保留最新状态；终态返回后立刻发送最新快照。detail 降优先级，拖动期间不堆积。

## Core–Libs C ABI

- 边界只传句柄、POD 结构、回调；C++ 类型、异常和 `std::*` 容器不得跨 DSO。内存使用宿主传入的分配器，ABI 主版本不匹配拒绝加载。
- 模块 manifest 至少包含：`id`、模块版本、ABI 版本、后端列表（`cpu`/`vulkan`）、依赖、许可证、来源与产物哈希。加载器只在打包目录中按 manifest 解析，失败返回明确错误或选择等价 provider。
- 算子声明参数 schema、输出矩形到输入矩形/halo 的映射、精度、取消点及后端实现。图计划以「算子版本 + 参数摘要 + 输入内容键 + 区域 + 精度 + 后端」为缓存键，用依赖摘要失效，替代新内核中的手写 `ProcEvent` 位掩码。
- 每个算子保留 CPU 规范实现，作为 GPU 与优化的对照。

## 热/温/冷资源

`BufferStore` 是唯一分配入口，Core 持有预算和策略。

| 等级 | 内容 | 存放与策略 |
|---|---|---|
| 热 | 当前会话拖动用的适屏/可见细节工作集、暂存、GPU staging | GPU 时驻显存、CPU 时驻 RAM；generation 失效即回收 |
| 温 | 全分辨率解码/前段结果、昂贵的可复用节点输出 | RAM，按重算成本/字节做 LRU 淘汰 |
| 冷 | 非活动会话、全分辨率快照 | 内存映射到会话私有缓存文件；关闭会话删除 |

预算由物理内存、显存容量与 Electron 占用推导，带高低水位。高水位先丢温缓存，再写冷存储；落盘失败只丢缓存并重算，不使编辑失败。取消/关闭必须回收缓冲与租约；热路径默认不写冷层。
- 2026-12-20 进展：`core/memory/BufferStore` 原型已实现显式 high/low 水位滞回（2603 checks）；`resource_budget` 纯规划器可把显式可用物理内存、GPU 共享显存、Electron RSS、安全余量与百分比换算为 budget/high/low（69 checks）；平台探针 CLI 已实现 Windows `GlobalMemoryStatusEx` / Linux `/proc/meminfo` 实测，并可按可重复 `--electron-rss-pid`、调用者指定 `--electron-process-tree ROOT_PID` 或进程名 `--electron-process-name NAME` 汇总 RSS（Windows `GetProcessMemoryInfo`/Toolhelp32，Linux `/proc/<pid>/status`/`comm`）。CoreControlPlane/CoreRpcDispatcher 已把接受的 render.intent 按优先级原子排入 JobScheduler（先调度快照、协调器拒绝回滚、会话双写；CoreControlPlane 默认 2 槽使 fit+detail 可并行（可配置），同流 Superseded 生成预编码 `render.superseded` 并由 takeRenderEvents 取出、CoreJsonlConnection 可 auto-flush 写出 JSONL LF 行，真实 OS stdio 诊断探针 --simulate-start 输出两行响应+一行取代事件、--simulate-fail 输出两响应+两 render.error、--simulate-terminal 输出两响应+两 render.terminal 租约并由 Node/TS 契约解析校验（可选 env 探针测试，默认 skip），Preempted 不生成；scheduler_wiring 124 checks，含宿主显式 failRenderJob→render.error 并释放运行槽位；job_terminal 54 checks，含 completeRenderJob 校验身份/发布终态后释放运行槽位；core_jsonl_connection 144 checks（含 Round64 serveNextLineAndFlushEvents 自动排空））。显式 `--gpu-probe` 探针已能报告原始适配器容量（Windows DXGI 实测 NVIDIA GTX 1070，Linux `/sys/class/drm` 最佳努力；不自动修改 `--gpu-shared`）。Electron 进程归属与生命周期刷新、GPU 显存自动预算策略、真实 renderer 自动消费调度/失败报告/回收租约/解码/GPU 接入仍待完成；Windows DXGI 可见 GTX1070 但无 vulkan-1.dll，硬件 Vulkan pilot 未复测成功。

## GPU 规则

- 先评估固定版 ART 已有的 Vulkan compute 后端（`src/engine/gpu/`，含 MoltenVK/CPU 回退；当前构建设为 `ENABLE_VULKAN=OFF`）作为试点和 shader 来源，并对照 darktable OpenCL、vkdt 的算子实现；不引入它们的运行时。固定版实查与试点建议见 [GPU-RESEARCH](GPU-RESEARCH.md)。
- 新内核首个 GPU 后端为 Vulkan compute + SPIR-V，macOS 经 MoltenVK。后端接口可替换，Metal 需要时另行实现。
- 按「GPU 常驻链」执行：连续可 GPU 执行的算子之间留在显存，只在链首上传、最终显示/导出读回；不支持的节点退回 CPU 并记录原因。
- 设备初始化失败、OOM、设备丢失时自动切 CPU 并重试当前 generation，不提交部分结果。
- `off` / `auto` / `required` 三档；`auto` 只有在跨硬件像素容差、稳定性与端到端至少 1.5× 加速通过后才成为默认。

## 来源、DCP 与移除 ART UI

- 来自 ART/第三方的文件保留原版权头与 GPL 文件，并登记逐文件来源（上游 URL、commit、SHA、修改摘要）。发布包保留上游许可证、`AUTHORS` 与 [THIRD_PARTY](../THIRD_PARTY.md)；CI 检查覆盖率和 SPDX 头。
- DCP 以固定 ART 版本的加载/插值/LookTable/矩阵/校验语义为兼容目标；直接导入其 DCP 源码后，在自有 provider 内精简重构并修复审计指出的严格校验、路径缓存与自动选择缺口，不通过上游 patch。用户自备 DCP 与随包数据分开，不捆绑 Adobe 资产。完整配方和 DCP 兼容回归在迁移前后都必须通过。
- **直接导入并重构为自有 Core/Lib（2026-12-20）**：新实现直接把固定版 ART 所需的源码导入 `core/` 或 `lib/`，按 Core/Libs 边界大幅精简、改写、重构为自有结构；不要求保留上游 GUI、全局状态、`art::gui` 兼容类型或原目录结构。不再新增或维护针对上游的 patch/compat 层；导入时在自有模块内删掉不需要的 GUI/GTK 类型与依赖，不沿用同名 compat 类型，也不把 `captraw-art-reference` 与新核心混链。现有 `native/patches/patch-*.mjs` 只属于旧 native 的遗留，不是未来功能的实现途径，随 legacy 退场删除；新仓不携带 patch 流水线。ART 的 `src/gui/*` 不进入目标构建；最终不链接 GTK/GTKmm/Cairo/rsvg，运行时也不含 `rtengine`。Windows 使用 MSVC + CMake/Ninja 原生工具链，不使用 WSL、MSYS2、Cygwin 或 Qt 模拟 Linux。
- **用户可见文案清理（2026-12-20）**：渲染器不再以 ART 品牌称呼功能：默认配置文件回退文案改为“默认显影”，色差去边提示改为“内置 Lab 色差边缘抑制”，HDR 曲线提示改为“按 HDR 白点扩展曲线范围”；源码注释中的 GPL 来源说明、内部模型标识与 Electron 许可证/版权对话框中的 ART/RawTherapee 署名保留（法律归属不是产品品牌）。`tests/unit/art-ui-branding.test.mjs` 静态守卫渲染器非注释文本不得出现 ART/RawTherapee/artraweditor；本轮只做源码/静态验证，未运行 TypeScript 构建或 GUI E2E。后续 legacy UI/原生路径移除仍按总任务推进。

## 测量与性能门槛

设置 `CAPTRAW_TRACE=1` 后，预览帧附带 `trace`（不改 `.captraw`，不设置时帧结构不变）：

`stopWaitMs`、`rtMs`、`floatConvertMs`、`floatWriteMs`、`pngMs`、`histMs`、`totalMs`。

各值单位均为毫秒，只覆盖 Core 内的单请求测量，**不是 rtengine 纯计算耗时**：

- `totalMs`（等于 `elapsedMs`）：从 `update` 的 `started`（参数准备之后、`beginUpdateParams` 前）或 `viewport` 最后一次 `started` 到 `publish` 计算 `elapsed` 处（之后的帧 JSON 构造/序列化/emit 不计入），含 ART 处理本身、引擎回调等待、回调里的浮点转换/写出、PNG 写出与直方图。不含 `stopProcessing` 等待、参数校验/准备、JSON/IPC、Shell 调度、`fetch`、解码、GPU 上传和绘制。
- `stopWaitMs`：在 `started` 之前单独量 `stopProcessing()`，不计入 `totalMs`。
- `rtMs`：从 `started` 到首个 ready 监听回调（`imageReady` 或 `setDetailedCrop`）。经过 `floatPreviewReady` 的 `update` 或非缓存 `detail` 路径中，浮点回调在同一处理线程上先执行，因此 `rtMs` 已包含 `floatConvertMs + floatWriteMs`；缓存 full-detail 的 `viewport` 不调用 `floatPreviewReady`，所以 `floatConvertMs`/`floatWriteMs` 为 0（reset 后未累加），但 `rtMs` 仍含 `linearWindow`、mask 与亮度重编码以及 PNG、直方图（该路径只在 `publish` 时标记 ready，`rtMs ≈ totalMs`）。不要把 `floatConvertMs`/`floatWriteMs` 与 `rtMs` 重复相加。
- `floatConvertMs` / `floatWriteMs`：`floatPreviewReady` 内的色域转换与浮点窗口写出（后者可能含线性直方图）。`pngMs` / `histMs`：`publish` 内的 PNG 写出与直方图统计。它们都在 `totalMs` 内。

基准入口：

```sh
CAPTRAW_BENCH_SOURCE=build/samples/nikon-d850.NEF pnpm bench:preview
```

`preview-trace.mjs` 的 `summary` 按 `initial`、`exposure`、`detail` 分组，避免把冷启动和单次 detail 混进曝光更新的 P50/P95。

- CPU 默认切换门槛：8-bit sRGB 参照逐像素一致、16-bit 最大差不超过 1 个码值、几何无位移、导出不慢于基线。
- GPU 门槛：相对 CPU 的像素容差通过、跨硬件稳定、同机端到端 P50/P95 至少 1.5× 加速；否则保持 opt-in。具体容差、样本量与设备矩阵以 [GPU-RESEARCH](GPU-RESEARCH.md) §4.1 的待验证提案为输入，须先固化为测试基线再据此判默认。
- 交互门槛：45 MP 适屏基础调节提交到稳定 P95 相对基线至少下降 50%，输入反馈 P95 ≤ 100 ms；隐藏 E2E 与可见窗口验收分开记录。当前唯一可引用的基线是 0.64 安装版在 M4 Pro / 48 GB、29 个 Nikon HE 样本上的“曝光提交到画面稳定 P95 379 ms”（[ACR-PARITY](ACR-PARITY.md)）；0.66 的 530.39 ms（[CLOSEOUT](CLOSEOUT.md)）是 smoke 最大单次更新，不是 P95，二者不可混为同一指标。输入反馈 100 ms 尚无完整工具链实测，需由 Shell trace 补上后再声明通过。
- 资源门槛：取消/关闭后缓冲与租约归零，池占用水位内，热路径无无意义落盘。
