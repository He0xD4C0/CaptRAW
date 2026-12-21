# 仓库拆分映射：Shell / captraw-core / captraw-libs

> 状态：2026-12-20 的**建议映射**，未执行任何移动、建仓或子模块操作。基线为 `8f1f230` 加工作树未提交改动（WP0 埋点与调度）。盘点后工作树又出现并行任务新增的 `lib/` 内核骨架（`include/captraw/*.h`、`src/*.cpp`）、`scripts/captraw-lock.mjs`、`docs/PROTOCOL-V2.md`，本文第 5 节按这些现有约定对齐，但未替它们做决定。目标架构见 [ARCHITECTURE](ARCHITECTURE.md)，本文只回答“哪个文件去哪里、和谁同一批改、按什么顺序切”。标记“已决定”的是已批准计划中的硬约束；“建议”可在执行前评审调整。2026-12-20 晚些时候的实际进展（平铺 `lib/`、`render-v2.ts`、新脚本与单测的归属）补记在 §5 末“2026-12-20 实现进展”。

> **2026-12-20 路线纠正（用户要求）**：不再给 ART 打补丁或通过 compat 层扩展上游。固定版 ART 的相关代码要直接取下来，在 `core/`/`lib/` 中大幅精简、改写、重构为自有实现（保留版权、许可与来源记录），不要求保留上游 GUI、全局状态或原目录结构。本轮新增的 compat、headless patch 接线、DCP patch 及其测试已回滚。下文 §3/§5/§6 中仍保留的 `core/legacy/patches`、patch 序列迁移与旧 `captraw-art-reference` 混链/oracle 建议均为**历史方案（已作废）**，只说明旧 native 的临时参考或旧运行路径，不进入新仓；§6 已按直接导入重构路线修订。

## 1. 已决定的边界

- 依赖方向固定为 Shell → Core → Libs；Shell 不实现像素算法，Core 拥有会话/调度/租约/预算/XMP 与导出事务，Libs 拥有内核、算子、解码/色彩/DCP/编码 provider。
- **已决定**：协议 schema 归 Core，TypeScript 类型由 Shell 再导出；不允许 Core/Libs 依赖 Shell 的 `packages/contracts` 源码。协议版本独立于处理版本 `ENGINE_VERSION`。
- **已决定**：最终不编译 ART `src/gui/*`，不链接 GTK/GTKmm/Cairo/rsvg，不含 `rtengine` 运行时；Windows 用 MSVC + CMake/Ninja 原生。旧 ART 补丁集成与 `patch-*.mjs` 只作为旧 native 运行路径的临时遗留，不进入新 Core/Libs，也不作为新功能的实现途径。
- **已决定**：默认像素传输仍是缓存文件 + `captraw://`，JSON 不装像素；`ENGINE_VERSION` 与 `.captraw`、XMP 规则、原片不回写不变。

以下属于**建议**而非已决定：新目录名 `app/`、`core/`、`lib/` 及 3.x 表中的逐文件去向；`core.cc`/`recipe.cc` 的具体拆分线；“保持 `build/native|xmp|segmentation` 输出路径不变”；测试与 probe 的归属；`bundle-native.mjs` 留 Shell；segmentation provider 归 Libs、XMP SDK 桥接归 Core；先目录切缝、后建仓/子模块的顺序；以及 `captraw.lock.json` 的字段落地（2026-12-20 校验器已实现 `schemaVersion:2`，见 [LOCK-SCHEMA](LOCK-SCHEMA.md)；真实锁、取件与握手仍待新增）。未决项见第 8 节，执行前由 lead 确认。

## 2. 基线盘点（2026-12-20 工作树）

| 区域 | 现状 |
|---|---|
| `native/src`、`native/include` | 27 个 `.cc`、25 个 `.h`（含 segmentation 与 xmp） |
| `native/patches` | 14 个 `.mjs`（13 个 `patch-*` + `repair-patch.mjs`）；`build-native.mjs:5-19` 用 15 行 import 静态导入全部 13 个 `patch-*`（`repair-patch.mjs` 未导入） |
| `native/cmake`、`config` | `targets.cmake`（85 行）、`xmp-files.cmake`；增强 Look 来源清单与许可证 |
| `scripts/` | 20 个文件：构建/打包/候选/测试编排/来源发布/图标/样本，另有 2026-12-20 新增的 `captraw-lock.mjs`（锁清单只读校验）与 `art-provenance.mjs`（固定 ART 上游/补丁树差异清单） |
| `tests/` | unit 23（含 `art-provenance`、`captraw-lock`、`preview-bench`、`render-gate`、`render-v2` 等单测）、native 51、integration 106、e2e 111、probes 25、support 46、fixtures 19、bench 1（`preview-trace.mjs`） |
| 仓库级现状 | 无 `.gitmodules`、无 `captraw.lock.json`、无 `build/`；已有只读锁校验器 `scripts/captraw-lock.mjs`（**schemaVersion 2**，v1 明确拒绝，`validate`/`verify` CLI；25 条 `node:test` 通过，契约见 [LOCK-SCHEMA](LOCK-SCHEMA.md)）、ART 来源清单脚本 `scripts/art-provenance.mjs` 及 `tests/unit/captraw-lock.test.mjs`、`tests/unit/art-provenance.test.mjs`；`package.json` 仍无 `fetch:native`，真实锁、取件脚本、下载/校验与握手均为**待新增** |

## 3. 文件级映射

### 3.1 Shell（CaptRAW 根，保留）

| 现路径 | 新路径（建议） | 说明 |
|---|---|---|
| `apps/desktop/**`（`electron/main.ts`、`preload.ts`、`src/**`） | `app/**` | 机械改名；`electron-build.mjs:6` 的入口与 `dist/electron/preload.cjs` 输出随之变化 |
| `packages/desktop-core/src/**` | 原处 | Node 宿主：进程启动、XMP/文档服务适配、导出/预设编排、IPC。`engine/runtime.ts` 的工具留在 Shell；`engine/engine.ts` 只保留传输客户端；调度权后续移交 Core |
| `packages/desktop-core/src/documents/xmp.ts`（698 行） | 规则计划归 Core | 现有 TS 侧 XMP 编解码与 C++ `native/src/xmp.cc` 平行维护；**建议**把 RDF 规则/字段表收敛为 Core 的 schema，Shell 只保留调用与显示投影，禁止长期双份实现 |
| `packages/contracts/**` | 薄再导出层 | 目标：只 re-export Core 生成的类型/常量与校验；不再手写领域 schema。2026-12-20 过渡期中 `render-v2.ts` 是手写的 v2 目标契约（多附件租约/分流水位/ack，见 [PROTOCOL-V2](PROTOCOL-V2.md)），`package.json` 已声明 `./render-v2` 子路径（`types`/`import` 指向 `dist/render-v2.d.ts`/`dist/render-v2.js`；`dist` 未构建、未跑 `tsc`），`index.ts` 尚未再导出它；迁移后在 `core/protocol/` 生成、此路径只做再导出 |
| `apps/desktop/src/lib/**`、`packages/desktop-core/src/{editing,presets,export,profiles}/**` | 原处 | 纯前端/宿主逻辑留 Shell；其中 `editing/curve-sampler.ts`、`brush.ts`、`segmentation.ts`、`object-selection.ts` 为客户端适配，计算由 Core/Libs 承担 |
| `scripts/{dev,candidate,test-suite,fetch-samples,make-icon,check-dco,source-release,verify-app-build}.mjs` | `scripts/` | Shell 自己的构建编排与门禁；`bundle-*` 的通用部分另见 3.4。`scripts/captraw-lock.mjs` 留根 `scripts/`（跨仓锁清单只读校验、Shell/CI 门禁）；`scripts/art-provenance.mjs` 仅服务旧 native 的上游/补丁树 GPL 来源清单，留根 `scripts/` 随 legacy 退场，不迁入新 Core/Libs；直接导入源码另按逐文件来源/许可清单审计 |
| `tests/{unit,integration,e2e,support,fixtures,bench}` 中 Shell/编排用例、`tests/suites.json`、`.github/workflows/*` | 原处 | 门禁定义留 Shell，原生套件改指 `core/tests`、`lib/tests`。2026-12-20 的 `tests/bench/preview-trace.mjs` 与 `tests/unit/{preview-bench,render-gate,captraw-lock,art-provenance}.test.mjs` 留 Shell 门禁；`tests/unit/render-v2.test.mjs` 在契约归 Core 后随契约迁移；`lib/tests/*` 随 Libs 走 CTest |
| `README.md`、`docs/**`、`assets/**`、`package.json`、`pnpm-workspace.yaml`、`turbo.json` | 根 | 安装/使用/打包文档与根脚本 |

### 3.2 Core（`captraw-core` → 仓内过渡目录 `core/`）

| 现路径 | 建议去向 | 说明 |
|---|---|---|
| `native/include/core.h`、`native/src/worker.cc` | `core/src/rpc/` | JSON 行进程入口与 `Engine` 门面；`worker.cc:5-8` 用 POSIX `unistd.h`/`dup`，Windows 需重写 |
| `native/src/core.cc` | 拆分，见下表 | 1289 行中会话壳、协议与 legacy 适配混在一起 |
| `native/include/recipe.h`、`native/src/recipe.cc`（842 行） | `core/src/recipe/` | JSON 配方 ↔ 内部参数计划与校验（`defaults`、`applyAdjustments:368-828`、`validateInputProfile`、`externalMaskAssets`、`profileText/loadProfile`）。纯数值 helper 见 3.3 |
| `native/include/repair-recipe.h`、`native/src/repair-recipe.cc` | `core/src/recipe/repair.cc` | 把 JSON 修复点翻译成 `pp::SpotEntry`，属配方翻译而非像素算子 |
| `native/include/{xmp,xmp-qnames}.h`、`native/src/{xmp,xmp-worker}.cc` | `core/src/xmp/` | XMP 事务与 qname 规则归 Core；固定 SDK 的桥接与独立 worker |
| `native/cmake/xmp-files.cmake`、`scripts/build-xmp.mjs` | `core/cmake/`、`core/scripts/` | 脚本内嵌 CMake 现用 `../../native/src/xmp.cc`、`../../tests/native/documents/xmp-sdk-probe.cc`（`build-xmp.mjs:36-37`），必须与源码同批改 |
| `native/include/output-metadata.h`、`native/src/output-metadata.cc` | `core/src/export/` | 导出元数据规则（Exif/XMP 输出事务）；是否把 Exif 写入下沉为 Libs 编码 provider 见风险 |
| `native/patches/*.mjs`、`native/src/tat-sample.{cc,h}`、`build-native.mjs` 的补丁序列 | 旧 native 原处（历史映射，已作废：不迁入 `core/legacy/`） | 新实现直接把固定版 ART 所需源码导入 `core/` 或 `lib/` 后精简重构；旧 native 与补丁序列仅作临时参考或旧运行路径，不进入新仓，随 legacy 退场删除 |
| `native/cmake/targets.cmake` 中 `CAPTRAW_SUPPORT`（5 个 `src/gui/*.cc`）、`captraw-art-reference`、`captraw-core` 旧静态库 | 旧 native 运行路径（历史映射，已作废：不迁入 `core/legacy/art/`） | `targets.cmake:29-34,35-42,70-76`；这些旧目标只随旧 native 作临时参考或旧运行路径，随 legacy 退场删除；新 Core/Libs 不混链旧 ART GUI/oracle，直接导入所需 ART 源码重构。旧目标名 `captraw-core` 与新仓库同名，仅在旧 native 继续存在时需避免 CMake 目标冲突 |
| `packages/contracts/index.ts:432` 的 `ENGINE_VERSION`、各接口/校验器 | `core/protocol/` | **已决定** canonical schema 归 Core；`packages/contracts` 变生成/再导出。`targets.cmake:44-54` 与 `verify-app-build.mjs:23-26` 现在直接从 `packages/contracts/index.ts` 正则读版本，需改为读 Core 契约 |

`core.cc` 的逐段归属（**建议**，行号指当前文件）：

| 行/符号 | 归属 | 理由 |
|---|---|---|
| `RequestTrace` 90-101、`markReady/emit/close` 149-158、`open` 359-470、`update/before` 471-567、`viewport` 960-986、`cancel/save/close` 1284-1286、`Engine::call` 1178-1288 | Core `session/` | 会话状态机、修订号、事件发布、取消 |
| `Impl` 构造 128-147（`art::gui::options`、`ae::init`、资源路径 `wbpresets.json`/`iccprofiles`/`lensfun`）与 `#include "gui/options.h"` 28 | Core `legacy/art-adapter` | 现在直接写 ART 全局 `options`；最终换自有 headless 设置后删除 |
| `publish` 239-261、`imageReady/histogramChanged` 262-276、`linearWindow` 160-235、`publishDetailWindow` 284-310 | 拆两层 | 帧序号/租约/JSON 事件/落盘位置 → Core `frame/`；PNG 编码 `writePreview` 76-86、直方图累加 248-249、浮点转换/写 `.rgba16f` → Libs 编码/色彩 provider |
| `resolveWhiteBalance` 52-62、`isRaw` 63-67、`classifyInputKind` 68-75、`geometryProjection` 568-575、`maskBorder` 942-959 | 边界适配 → Core；算法 → Libs | Core 只持有 JSON 适配与响应形状；WB 系数、解码 `inputKind`、几何投影由 Libs 返回 |
| `coordinates` 576-647、`repairSource` 648-703、`autoPerspective` 704-797、`straighten` 798-870 | Core 外壳 + Libs 求解 | 会话/修订/事务在 Core；`GeometryMap`、`findRepairSource`、`PerspectiveCorrection::autocompute`、直线求解在 Libs |
| `wbResult/relativeWhiteBalance/whiteBalance` 871-941、`prepareBrush` 987-1000、`sampleCurve` 1001-1015、`sampleLuminance/sampleColor` 1016-1059 | Core 外壳 + Libs 采样 | 状态与错误语义在 Core；采样/刷子覆盖计算在 Libs |
| `exportImage` 1060-1175、`publish` 1225-1237、`compose/validate/inputProfileAsset/maskAssets/metadataPacket/outputMetadata` 1179-1208,1209-1224,1239-1256 | Core 事务 + Libs 管线 | Core：格式/色彩空间选择 1065-1078、原片别名拒绝 1081、原子发布 1225-1237、资产清单；Libs：解码、显影、AVIF/JPEG/TIFF 编码 |
| `adjustmentBase`、`parametricCurve`、`curve` 1257-1269 | Core recipe；数值采样可移 Libs | 曲线采样只是参数投影 |

### 3.3 Libs（`captraw-libs` → 仓内过渡目录 `lib/`）

| 现路径 | 建议模块 | 内容 |
|---|---|---|
| `native/src/{grading,effects}.cc`、`include/{effects}.h` | `modules/color` | 调色、Glow/Effects 算子；旧 native 中目前以 ART 钩子注入（`patch-color-grading` 等），新实现直接导入固定版 ART 相关源码到 Libs 后精简重构为自有模块，保留 CPU 规范参考，不迁移补丁流水线 |
| `native/src/{float-preview,white-balance,input-profile,enhanced-table,enhanced-profile,enhanced-art}.cc` 及头文件 | `modules/color` | 线性浮点转换/直方图、WB、DCP/ICC 解析、RAWmakase 增强 Look 表与曲线；纯表/曲线数学优先脱离 ART 类型 |
| `native/config/enhanced-profile-sources.json`、`enhanced-profile.LICENSE` | `modules/color/config/` | 来源 SHA 清单与 MIT 许可随代码走 |
| `native/src/{geometry-map,geometry-field,source-frame,preview-crop}.cc`、`include/{geometry-map,geometry-field,geometry-reference,source-frame,source-frame-libraw}.h` | `modules/geometry` | 几何映射/场、源帧几何、裁切管线、预览裁切 |
| `native/src/{brush,repair,repair-source}.cc`、`include/{brush,repair,repair-source}.h` | `modules/masks` | 刷子程序/覆盖、修复像素算子与源块搜索 |
| `native/src/hdr-avif.cc`、`include/hdr-avif.h` | `modules/encode` | HDR AVIF 编码与封装 |
| `native/src/segmentation{,-worker,-input}.cc`、`include/segmentation*.h` | `modules/segmentation`（建议） | ONNX 推理 provider 与独立 worker；调度/取消/租约在 Core。**未决**：也可先留在 Core 的独立进程，待 Core–Libs ABI 稳定后下沉 |
| `native/src/repair-recipe.cc` 之外的纯参数 helper：`recipe.cc:111-119` `parametricCurve`、`308-319` `blackWhiteHues`、`347-367` `localWhiteBalance` | `modules/color`/`modules/masks` | 属数值数学；**建议**以 Libs 函数暴露，Core recipe 调用 |
| `native/patches/*.mjs` | 不放新 Core/Libs（历史 `core/legacy/patches` 迁移建议已作废） | 旧 native 的 ART 集成脚本留原处作临时参考/旧运行路径，随 legacy 退场删除；不迁入新仓，新内核不应用运行期补丁 |
| 2026-12-20 已存在的平铺 `lib/`（起点 57 个文件；本轮 71 个见下）：`CMakeLists.txt`、`README.md`、20 个 `include/captraw/*.h(pp)`（含 `module_loader.h`、`dcp_metadata.hpp`、`dcp_tables.hpp`、`dcp_color.hpp`、`colortemp.hpp`）、17 个 `src/*.cpp` 加 `src/internal.hpp`、18 个 `tests/*.cpp`（15 个 smoke 与 3 夹具）、`modules/exposure/exposure_module.cpp` | Libs 的 kernel/abi、ART 派生 DCP/ColorTemp 与首个可加载 exposure 模块起点（目标目录 `lib/kernel`、`lib/abi`、`lib/modules/exposure`；当前平铺在 `lib/`） | 属于新内核，不是从 `native/` 搬来的文件；CMake 目标 `captraw_kernel`（别名 `captraw::kernel`）、模块 `captraw_exposure_module`/`captraw_module_demo`，以及 ART 派生静态库 `captraw_dcp_metadata`、`captraw_dcp_tables`、`captraw_dcp_color`（PUBLIC 链接 metadata）与 `captraw_colortemp`；注册 11 个 CTest：kernel、module loader、exposure、tonecurve、whitebalance、dcp_metadata、dcp_tables、dcp_color、colortemp、dcp_apply、softlight、softlight 模块。2026-12-20 Windows x64 MSVC 14.44 + CMake/Ninja 的静态与 `BUILD_SHARED_LIBS=ON` 两套构建成功，CTest 各 **12/12**（kernel 292、loader 91、exposure 1929、tonecurve 2357、whitebalance 2721、dcp_metadata 2437/含真实扫描 2598、dcp_tables 10438、dcp_color 932、colortemp 54,080、dcp_apply 1220/含真实扫描 1700、softlight 169、softlight 模块 125 checks）；clang-cl 23.1.7 的 P3 修复前 Round 6 快照（静态无 ASan/静态 ASan/共享 ASan 三套各 **7/7**、68,709 checks / 0 failures）见 [KERNEL-ASAN-REPORT](KERNEL-ASAN-REPORT.md) 的 Round 6 节（较早的 3 测试节为历史快照）。Linux：WSL2 Ubuntu x86_64 GCC 15.2.0 + CMake 4.2.3 + Ninja 1.13.2 以 `BUILD_SHARED_LIBS=OFF` 与 `ON` 两种 Release 单 job 均已实际构建并各 **12/12 CTest、76,791 checks/0、0 warnings**（未重跑真实 160 DCP 扫描；macOS/其它 POSIX 与 `native/` 尚未编译验证），未接入 `native/`、Electron 或打包。详见 `lib/README.md` 与 [ART-IMPORTS](ART-IMPORTS.md) |
| 待建 `lib/kernel`、`lib/abi`、`lib/backends/{cpu,vulkan}`、`lib/modules/*/manifest`、`lib/config`、`lib/manifests` 等 | Libs 新代码（目标分层） | 截至 2026-12-20 这些目标子目录尚未创建（`lib/modules/` 下目前只有 `exposure/` 示例），`lib/` 仍以平铺为主；`libcaptraw-kernel` 单内核 + 按算子族/provider 的模块 DSO 仍是目标；每个模块带 manifest（id、版本、ABI major、后端、依赖、许可、来源与哈希） |

### 3.4 构建脚本、资源与产物的混合归属

| 现路径 | 归属 | 过渡处理 |
|---|---|---|
| `scripts/build-libraw.mjs`、`build-avif.mjs` | Libs `scripts/deps/` | 现在从根 `build/upstream`、`build/vendor` 取源与安装；Libs 独立构建应支持自带前缀目录参数 |
| `scripts/build-native.mjs`（105 行） | 拆（旧 native 接线不迁入新仓） | 旧 native 的补丁编排、ART 拉取/校验与 legacy 目标仅留在旧运行路径，随 legacy 退场；LibRaw/AVIF 依赖脚本 → Libs；新 Core/Libs 自有构建直接编译导入并重构的源码。根 `pnpm build:native` 变薄包装，输出路径暂不变 |
| `scripts/build-segmentation-worker.mjs`、`build-segmentation-probe.mjs`、`bundle-segmentation.mjs`、`prepare-segmentation.py`、`export-segmentation-preprocess.py` | Libs `scripts/segmentation/` | `build-segmentation-worker.mjs:29-33` 硬编码 `native/src/segmentation*.cc`；`:8` 取 `build/bundle/native/lib/libpng16.16.dylib`；`build-segmentation-probe.mjs:9` 读 `~/Applications/CaptRAW-0.26.app/...`（HOME/本机安装依赖，必须改为参数） |
| `scripts/bundle-native.mjs`（135 行） | Shell 打包 + 归属校验 | 它是 macOS 产物组装脚本：`otool`/`install_name_tool`/`codesign`（:12-13,43-47）、`brew info` 取许可（:78）、pnpm 依赖许可（:101-123）。**建议**保留在 Shell 的打包层，但二进制来源改由 Core/Libs 的构建产物或 `captraw.lock.json` 指定；当前 :9、:50-52 写死 `build/upstream/ART-*`、`build/native/*`、`build/xmp/*` |
| `build/upstream/{ART,redlamp-libraw,libavif-1.4.2,xmp-sdk}`、`build/vendor/{libraw,libavif}` | 不提交 | `.gitignore:2` 已忽略 `build/`；由各仓脚本重新下载/校验，不随子模块 |
| `build/native/resources/{iccprofiles,dcpprofiles,profiles,wbpresets.json,camconst.json,lensfun}` | 运行时资源 | `build-native.mjs:97-104` 从 ART/Homebrew 复制；最终由 Libs 的数据包或 Core 资源清单提供，源与哈希入 `captraw.lock.json` |
| 模型：`build/segmentation/upstream`、`build/segmentation/models/{small,person-parts,subject}`、`build/bundle/segmentation` | 独立模型包（不提交） | 来源/转换哈希在 `tests/fixtures/segmentation-sources.json`；`bundle-segmentation.mjs:5-20` 校验并写 manifest/许可；锁文件只固定模型包 URL、大小、SHA-256 与清单哈希 |
| `build/native/captraw-engine`、`captraw-xmp`、`captraw-art-reference`、`build/segmentation/captraw-segment`、`build/bundle/native`、`build/bundle/segmentation` | 构建产物约定 | `.gitignore` 已忽略；迁移期间**保持这些路径不变**，由根脚本写适配/汇总，测试无需一次性改 80+ 文件 |
| `scripts/candidate.mjs`、`verify-app-build.mjs`、`dev.mjs` 中的产物清单与版本读取 | Shell | 与目录切缝同批改；见第 4 节 |
| `tests/native/**` | 按域迁入 `core/tests/`、`lib/tests/` | 纯 C++ probe（`color-chain-probe.cc` 等）与对应算子测试随实现走；文档接入/几何/XMP/平台文档行为测试可留 Core；E2E 与 GUI 留 Shell。`targets.cmake:57-69` 现用 `${CAPTRAW_SOURCE_DIR}/../tests/native/...`，拆仓后不能跨仓相对引用，probe 与测试目标必须一起迁 |
| `tests/integration/**`、`tests/support/engine-client.mjs`、`tests/support/offline-native.sb` | Shell 集成层（引用方） | 测试本身是 Shell 门禁；默认路径 `:7-11` 改由根脚本/环境变量注入，Core/Libs 自带 CTest 单测 |
| `docs/{ENGINE,COLOR-GRADING,HDR,SEGMENTATION,ACR-PARITY,BRUSH-REFERENCE}.md`、`THIRD_PARTY.md` | 拆分后各归其主 | 迁移批次同时更新路径与命令；见第 4 节文档清单 |

测试按“离被测算子/事务最近”归属，门禁仍汇总在 Shell 的 `tests/suites.json`：

| 测试组 | 归属 | 依据 |
|---|---|---|
| `tests/unit/{workspace-boundaries,workspace-imports,license,dco,ipc-registration,test-suite-runner,workbench-history,preview-bench,render-gate,captraw-lock,art-provenance,render-v2}.test.mjs` | Shell（`render-v2` 在 canonical schema 归 Core 后随契约迁移） | 只约束 Shell 导出面、许可、编排与前端逻辑；`workspace-boundaries.test.mjs:17-38`、`workspace-imports.test.mjs:7-22` 是拆仓后防反向依赖的第一道静态门；`art-provenance.test.mjs` 仅校验旧 native 的 ART 来源清单脚本（不迁入新仓），`captraw-lock.test.mjs` 校验根锁校验器，`render-gate`/`preview-bench` 测 Shell 调度纯函数与基准编排 |
| `tests/unit/{curve-refine-patch,linear-gradient-patch}.test.mjs` | 旧 native 遗留（历史建议已作废） | 直接 import `native/patches/patch-{art,curve-refine,linear-gradient}.mjs`（`curve-refine-patch.test.mjs:8-9`）；仅随旧 native 的补丁保留作临时回归，不迁入 `core/legacy/patches` 或新仓，随 legacy 退场删除 |
| `tests/unit/{brush-program,enhanced-profiles,geometry,mask-guides,perspective-scale,perspective-signed,preset-semantics,repair-guides}.test.mjs` | Core protocol / Libs | 现依赖 `@captraw/contracts`、`@captraw/desktop-core` 的校验与编解码；schema 与校验归 Core 后随规则迁移，测试不得再由 Shell 源码反向被原生仓引用 |
| `tests/native/{color,geometry,masks}` 的算子/Probe（`color-chain-probe.cc`、`effects-*-probe`、`white-balance-probe.cc`、`geometry-probe.cc`、`auto-crop-probe.cc`、`brush-test.mjs`、`repair-test.mjs` 等） | Libs | 直接测像素/几何/图层数学，带 C++ probe；`targets.cmake:57-69` 的 probe 目标一并迁入 Libs 的 CMake/CTest |
| `tests/native/documents`、`tests/native/color` 中 XMP/配方类（`already-applied-*`、`labels-native`、`presets-native`、`session-save-native`、`output-metadata-native`） | Core | 验证 XMP 事务、配方与文档保存语义 |
| `tests/native/platform/**`、`tests/integration/**`、`tests/e2e/**`、`tests/probes/**`、`tests/support/**` | Shell（调用方） | 以真实产物/进程作集成与 GUI E2E；可由 Core/Libs 仓提供的最小 CTest 先行，但不得替代 Shell 的 candidate 门禁；`tests/probes` 中引用补丁的探针（`curve-refine-probe.mjs`、`hsl-projection-probe.mjs`）仅留旧 native 随 legacy 退场，不迁入新 Core |

## 4. grep 证据与必须同批修改的调用点

> 2026-12-20 路线注：本节统计与“必须同批修改”清单记录旧 native 的现路径契约（含 `native/patches` 与 `captraw-art-reference`），仅作旧运行时退场/旧代码参考；新 Core/Libs 不迁入 patch 流水线或旧 oracle，按 §6 直接导入重构路线执行。

统计口径：`tests/` + `scripts/` + `.github/` 下 `.mjs/.json/.yml/.cc` 的匹配引用数（含同文件多次）与文件数。

| 被引用路径 | 引用数/文件数 | 代表位置 |
|---|---|---|
| `build/native/captraw-engine` | 87 / 80 | `tests/support/engine-client.mjs:9`、`scripts/verify-app-build.mjs:47`、`scripts/dev.mjs:5`、`tests/bench/preview-trace.mjs:30` |
| `build/native/resources` | 64 / 58 | `engine-client.mjs:10`、`scripts/verify-app-build.mjs:47`、`tests/integration/color/white-balance.mjs:21` |
| `build/xmp/captraw-xmp` | 105 / 102 | `apps/desktop/electron/main.ts:262`、`scripts/verify-app-build.mjs:13`、`tests/native/documents/native-documents.mjs:21`、`tests/integration/color/input-profiles.mjs:10` |
| `build/native/captraw-art-reference` | 15 / 14 | `scripts/candidate.mjs:24`、`tests/integration/geometry/parametric-curve.mjs:37` 等参考对照 |
| `build/segmentation` / `build/bundle/*` | 14 / 9；10 / 10 | `apps/desktop/electron/main.ts:257-258`、`tests/integration/masks/semantic-masks.mjs:10`、`scripts/build-segmentation-worker.mjs:5-10`、`scripts/candidate.mjs:25` |
| `native/patches/` | 25 / 10 | `scripts/build-native.mjs:5-19`（15 行 import，覆盖 13 个 `patch-*`）、`tests/unit/{curve-refine-patch,linear-gradient-patch}.test.mjs`、`tests/integration/color/{calibration-shadow-source,effects-contracts}.mjs`、`tests/integration/geometry/{guided-perspective,perspective-manual-source,source-frame-source}.mjs`、`tests/probes/color/{curve-refine-probe,hsl-projection-probe}.mjs` |
| `native/src/`、`native/include/` | 22 / 9；5 / 5 | `scripts/build-native.mjs:86`、`scripts/build-xmp.mjs:36-37`、`scripts/build-segmentation-worker.mjs:29-33`、`turbo.json:12-13,24-25`、`tests/suites.json:40,51,86,98,122,134,146,182,194` |
| `packages/contracts`、`packages/desktop-core` | 16 / 11；22 / 13 | `native/cmake/targets.cmake:44`、`scripts/verify-app-build.mjs:23,33`、`tests/unit/workspace-boundaries.test.mjs:17-38`、`tests/unit/workspace-imports.test.mjs:7-22` |
| `tests/{native,integration,e2e,probes}` 引用任一原生/包路径 | 33 / 69 / 53 / 11 个文件 | `tests/e2e/geometry/perspective-manual-e2e.mjs:17` 把 `apps/desktop/dist/electron/{main,preload}.cjs` 与 `build/native/captraw-engine` 一起做候选指纹 |

计数可复现（2026-12-20 的 PowerShell 7，在仓库根运行；`$p` 换成表中任一路径）：

```powershell
$hits = Get-ChildItem tests,scripts,.github -Recurse -File -Include *.mjs,*.json,*.yml,*.cc |
  Select-String -SimpleMatch $p
"refs=$($hits.Count) files=$(@($hits | Select-Object -ExpandProperty Path -Unique).Count)"
```

必须同一批修改（“路径契约”清单；拆成多批会留下不可运行的中间态）：

1. **构建入口**：`scripts/build-native.mjs:5-19`（补丁 import）、`:24-36`（ART pin/校验）、`:37-80`（补丁顺序与 CMake 替换）、`:84-96`（`-DCAPTRAW_SOURCE_DIR=${root}/native`、输出 `build/native`、目标 `captraw-engine captraw-art-reference`）、`:97-104`（资源复制）；`turbo.json:8-30` 的 `build:native`/`build:xmp` 输入输出；`scripts/build-xmp.mjs:36-40`；`scripts/build-segmentation-*.mjs`；`scripts/build-libraw.mjs`/`build-avif.mjs` 的根相对路径。
2. **CMake**：`native/cmake/targets.cmake:10-16,21,26`（`CAPTRAW_SOURCE_DIR` 源与 include）、`:29-42`（`CAPTRAW_SUPPORT` gui 源与旧 `captraw-core` 目标）、`:44-54`（从 `packages/contracts/index.ts` 提取 `ENGINE_VERSION`）、`:57-69`（`../tests/native` probes）、`:70-76`（`captraw-art-reference`）；`native/cmake/xmp-files.cmake` 随 XMP 迁入 Core。
3. **打包/产物身份**：`scripts/bundle-native.mjs:9,50-52,54-61,65-98,101-134`；`scripts/candidate.mjs:15-16`（`buildInput` 正则只认 `^(apps|packages|native|scripts)/`）、`:24-25`（固定产物清单）、`:54`（bundle 调用）、`:72-73`（只收集 `tests/(support|fixtures)` 与参数里出现的 `tests/...` 文件）；`scripts/verify-app-build.mjs:9-21,23-26,33-42,47,69`；`scripts/dev.mjs:5-7`；`scripts/source-release.mjs:9-15`；`.gitignore`（新增 `core/`、`lib/` 前确认不忽略其源码，仍忽略 `build/`）。
4. **candidate / 套件要求**：`tests/suites.json:18,29,40,51,62,86,98,122,134,146,182,194` 的 `pathTriggers` 与 `files`；`:26,37,48,59,70` 的 `requirements`（`file:build/native/captraw-engine`、`file:build/native/resources`、`file:build/xmp/captraw-xmp`、`file:build/samples/nikon-d850.NEF`）；`scripts/test-suite.mjs:16,22`（只遍历根 `tests/` 与 `join(root, requirement)`）；`scripts/candidate.mjs:15-16,72-73`。
5. **Electron 与 preload 路径**：`apps/desktop/electron-build.mjs:6` 产出 `dist/electron/{main,preload}.cjs`；`scripts/verify-app-build.mjs:18-20`、`scripts/candidate.mjs:24-25`、`tests/e2e/documents/session-save-e2e.mjs:17`、`tests/e2e/geometry/perspective-manual-e2e.mjs:17`、`tests/e2e/geometry/perspective-preset-fill-e2e.mjs:11` 都把 `apps/desktop/dist/...` 当作指纹；`apps/desktop/electron/main.ts:254-262` 区分 `app.isPackaged`（`process.resourcesPath/native|segmentation`）与开发目录（`../../../../build/native|xmp|segmentation`）；`package.json:64-77` 的 `files`/`extraResources`。`apps/desktop → app/` 改名必须与这组清单同批。
6. **文档命令与路径**：`README.md:81-110`、`docs/README_ZH.md:81-113`、`native/README.md:18-27`、`tests/README.md:42-54`、`docs/COLOR-GRADING.md:167-168`、`docs/HDR.md`、`docs/ENGINE.md`、`docs/SEGMENTATION.md:93-97,121-124`、`THIRD_PARTY.md:30`、`docs/ACCEPTANCE.md`（已忽略，历史记录保持原路径，不改写）、`docs/ARCHITECTURE.md:29,84`。另：`docs/SEGMENTATION.md:107` 提到的 `apps/desktop/electron/segmentation.ts` 在当前树不存在（只有 `main.ts`、`preload.ts`），迁移时不要据此搬文件，应改文档。

## 5. 拟议目录布局与独立构建

```text
CaptRAW/                      # Shell 仓库（根）
  app/                        # 现 apps/desktop，机械改名
  packages/desktop-core/      # Shell Node 服务与传输适配
  packages/contracts/         # 仅再导出 core/protocol 生成的 TS 类型/常量
  core/                       # git submodule captraw-core（过渡期先为普通目录）
    protocol/                 # 协议 schema、ENGINE_VERSION、生成器
    src/{rpc,session,recipe,frame,xmp,export}/  # 旧建议 legacy/{art,patches}/ 已作废，不进入新仓
    cmake/、scripts/、tests/
  lib/                        # git submodule captraw-libs（过渡期先为普通目录）
    kernel/、abi/、backends/{cpu,vulkan}/、modules/{color,geometry,masks,decode,encode,segmentation}/
    config/、scripts/、tests/、manifests/
  scripts/ tests/ docs/ .github/ captraw.lock.json
```

> 上为 2026-12-20 批准时的目标布局。截至 2026-12-20，`core/` 已出现 `memory/`、`protocol/`、`rpc/` 原型目录（见本节末“2026-12-20 实现进展”，已合并入 core 根 CMake 并由 MSVC 构建、CTest 22/22 通过（17863 checks），但尚未接入 native/Shell）；`lib/` 实际是平铺的 `CMakeLists.txt`/`README.md`/`include/captraw/`/`src/`/`tests/` 加 `modules/{exposure,tonecurve,whitebalance}/*_module.cpp`，没有 `kernel/`、`abi/`、`backends/`、`config/`、`scripts/`、`manifests/` 子目录。详见本节末“2026-12-20 实现进展”。

**独立 CMake 目标（建议）**

- `captraw-libs`：当前（2026-12-20）实际 CMake 目标为 `captraw_kernel`（别名 `captraw::kernel`，平铺在 `lib/`）；下文 `libcaptraw-kernel` 是目标架构昵称。目标：`libcaptraw-kernel`（缓冲/图计划/执行器/缓存键/模块加载）+ 按需 `MODULE` 库（`captraw-mod-color`、`-geometry`、`-masks`、`-decode`、`-encode`、`-segmentation`）；`captraw-libs-abi-check`、每模块 manifest/许可证/来源校验；不新设 `captraw-art-legacy` 兼容目标，旧 ART 运行时只留旧 native 随 legacy 退场。Windows 上 MSVC + Ninja，`ENABLE_VULKAN=OFF` 为默认，Vulkan 仅 opt-in。
- `captraw-core`：静态/共享 `captraw-core-engine`（避免与旧 `captraw-core` 目标重名）、可执行 `captraw-engine`、`captraw-xmp`；`captraw-protocol-generate` 生成 TS/JSON 校验代码；CMake 通过 `find_package`/ABI 头使用 Libs 的导出头或加载 `captraw-mod-*` 路径，不 include Shell，不直接访问 Libs 私有源文件。旧 `captraw-art-reference` 不迁入新 Core/Libs，也不与新核心混链充当 oracle；仅留旧 native 作临时对照或旧运行路径，随 legacy 退场。
- 两个新仓库各自 `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build`；Libs 的 CTest 跑内核/算子 CPU 参考、ABI 版本、manifest；Core 的 CTest 跑配方校验、XMP 规则、协议 schema 生成一致性，可选接入已构建的 legacy 后端做回归。
- CI：Shell 保留现有 Ubuntu `pnpm ci:check`（`ci.yml:17-48`）并新增静态检查（schema 再导出漂移、路径存在性、不得跨仓深引用）；macOS `macos-26`（`macos-smoke.yml:21,64-81`）构建并跑 candidate/gate；Core 与 Libs 各自 CI 在 macOS arm64 跑原生构建与 CTest，Windows runner 先只跑可编译的独立目标与 ABI 检查，未通过前不宣称 Windows 产品支持；模型资产不进 CI 源码缓存。

**子模块、临时路径与 `captraw.lock.json`（建议，按现有校验器对齐）**

- 过渡期 `core/`、`lib/` 是仓内普通目录，根脚本照常产出 `build/native/captraw-engine`、`build/xmp/captraw-xmp`、`build/segmentation/captraw-segment`、`build/bundle/{native,segmentation}`；所有测试默认路径不动。建仓后用子模块 gitlink 固定 `core/`、`lib/` 提交。
- 目标：根 `pnpm build:native` 优先用本地 `core/`+`lib/` 源构建（开发态）或调用 `pnpm fetch:native` 取固定预编译（CI/安装态）；两者产物都写同一 `build/` 约定。环境变量 `CAPTRAW_ENGINE`/`CAPTRAW_RESOURCES`/`CAPTRAW_XMP_BINARY` 仅作调试覆盖，不能绕过版本校验。`pnpm fetch:native` 尚未新增（`package.json` 无该脚本）。
- **现有契约（2026-12-20，`schemaVersion: 2`；字段与校验语义见 [LOCK-SCHEMA](LOCK-SCHEMA.md)）**：`scripts/captraw-lock.mjs` 只读校验并本地核验 v2 清单，**v1 明确拒绝**；`tests/unit/captraw-lock.test.mjs` 25 条 `node:test` 通过。顶层必填 `schemaVersion:2`、`engineVersion`（非空、无空白的记录值，不硬编码比较）、`protocolMajor`（必须 2）、`abiMajor`（必须 1，仅内核 C ABI；模块 `abi_version` 由 manifest/加载器管理）、`repositories.{core,libs}.{url,commit}`、`upstream.art.{url,commit}`（只单列 ART 一个必填 pin；其它上游未定）、`artifacts.<target>.files[].{path,url,bytes,sha256}`（`url` 仅 `https://`；`verify` 同时校验实际字节数与 SHA-256）、`noticesSha256`；可选 `modelPacks[]`（每项 `{id,url,bytes,sha256}`）。`path` 为根下相对路径、`/` 分隔，禁止 `..`/盘符/越界 symlink；未知字段拒绝。校验器只读、不生成锁、不联网、不下载模型，也不读取 notices/模型文件。
- **与 fetch 的关系（目标，尚未实现）**：未来的 `pnpm fetch:native` 应调用 `readLock`/`validateLock`/`getArtifact`/`verifyTarget`，按 `artifacts.<target>.files[].{url,path,bytes,sha256}` 下载并核对；当前 `package.json` 无该脚本，下载、缓存、安装与模型包下载/校验均未实现。锁文件本身不内嵌二进制。
- **仍缺**：真实 `captraw.lock.json`（根目录尚无锁；`validate` 在无锁时按预期失败）、`pnpm fetch:native`、按锁下载/缓存/安装、模型包实际下载/校验、notices 实际核对、`ready`/启动握手（`protocolMajor`/`abiMajor`/`engineVersion` 与锁比对），以及 ART 之外的其它上游 pin（LibRaw、XMP SDK、libavif、增强 Look 等尚未定字段，若增字段须升 schema）。

### 2026-12-20 实现进展（不改上文目标映射）

- **`lib/` 现状**：2026-12-20 共 73 个文件——`CMakeLists.txt`、`README.md`、20 个 `include/captraw/*.h(pp)`、18 个 `src/*.cpp` 加 `src/internal.hpp`、21 个 `tests/*.cpp`（18 个 smoke + 3 个夹具）、六个模块（exposure/tonecurve/whitebalance/softlight/chmixer/saturation）。ART 派生静态库为 `captraw_dcp_metadata`、`captraw_dcp_tables`、`captraw_dcp_color`、`captraw_colortemp`、`captraw_dcp_apply`、`captraw_softlight`、`captraw_chmixer`、`captraw_bw`、`captraw_saturation` 九个；exposure/tonecurve/whitebalance/softlight/chmixer 注册为六个可加载模块（`captraw.exposure`/`captraw.tonecurve`/`captraw.whitebalance`/`captraw.softlight`/`captraw.chmixer`/`captraw.saturation`）。当前仍平铺在 `lib/`。本轮 2026-12-20 实跑：Windows MSVC 14.44 与 Clang-cl 23.1.7 静态 Release 各 **18/18 CTest、0 warnings**；WSL2 Ubuntu GCC 15.2.0 `BUILD_SHARED_LIBS=OFF` 与 `ON` 各 **18/18、0 warnings**；默认合成 checks **77,716 / 0 failures**（含 channel mixer 模块 265、operator family 106、blackwhite 197、saturation 47、saturation 模块 92；前轮真实 160 DCP 扫描计数带扫描 77,629，后续轮未重跑，算术叠加 78,199 非实测）；MSVC 共享配置亦复测 **18/18、0 warnings**。`docs/ART-IMPORTS.json` 登记 **9 imports / 18 local / 35 upstream files**，35 个上游 SHA 已用真实解压固定 ART 树核对通过。另在 `THIRD_PARTY.md` 登记 Core/Lib ART 直接导入与 DCP 署名清单的发布审计链接（Round74，由 `tests/unit/license.test.mjs` 防回退）；新增 DCP 署名工具 `captraw_dcp_attribution` 与 `docs/DCP-ATTRIBUTION.json`（固定 ART 160 个 DCP 的路径/SHA-256/ProfileName/UniqueCameraModel/ProfileCopyright/ProfileEmbedPolicy 元数据；不嵌入 DCP 数据，独立哈希与 WSL 重生成一致）；新增动态 Vulkan 能力探针 `captraw_vulkan_caps_probe` 及条件构建的曝光 compute pilot `captraw_vulkan_exposure_pilot`（WSL lavapipe 上 4096 floats 0 mismatch 功能验证与 21 样本基准：CPU P50/P95 0.456/0.759 ms、GPU 0.764/1.038 ms、speedup 0.597×/0.731× 低于 1.5× 门槛退出 8；仅软件设备显式允许，未测硬件/性能达标，不是产品 GPU 后端）；macOS/其它 POSIX 与 `native/` 尚未编译验证，未接入 `native/`、Electron 或打包。详见 `lib/README.md` 与 [ART-IMPORTS](ART-IMPORTS.md)。
- **`packages/contracts/render-v2.ts`**：2026-12-20 的 v2 目标契约；`packages/contracts/package.json` 已声明 `./render-v2` 出口（指向 `dist/render-v2.d.ts`/`dist/render-v2.js`，`dist` 未构建、未跑 `tsc`），`index.ts` 未再导出；`tests/unit/render-v2.test.mjs` 直接 import 源 `.ts`。归属：过渡期留 Shell 包，schema 归 `core/protocol/` 后 Shell 只再导出。
- **`scripts/captraw-lock.mjs` + `tests/unit/captraw-lock.test.mjs`**：根 `captraw.lock.json` 的只读校验器，2026-12-20 实现为 **schemaVersion 2**（v1 明确拒绝；`validate`/`verify`；25 条 `node:test` 通过），契约见 [LOCK-SCHEMA](LOCK-SCHEMA.md)。归属 Shell 根/CI 门禁；真实锁、`pnpm fetch:native`、模型包下载/校验与启动握手仍待新增。
- **`scripts/art-provenance.mjs` + `tests/unit/art-provenance.test.mjs`**：固定 ART 上游与补丁树差异清单（changed/added/removed + SHA-256）的生成/校验脚本与单测。仅服务旧 native 的 GPL 来源治理，留根 `scripts/` 随 legacy 退场，不迁入新 Core/Libs；直接导入源码另按逐文件来源/许可清单审计。
- **`tests/bench/preview-trace.mjs` + `tests/unit/preview-bench.test.mjs`**：`pnpm bench:preview` 的 Core-only 分段基准与假引擎协议自测；留 Shell 门禁，不替代 GUI/端到端性能验证。
- **`tests/unit/render-gate.test.mjs`**：`renderGate`/`frameGate` 纯函数决策表测试（2026-12-20 为 10 条）；随 Shell 调度代码留 Shell。
- **`.github/workflows/core-rpc.yml`**：Core 根 CTest 的 Windows/Linux CI 定义；Round66 增加 Node 24 `setup-node` 步骤，在 CTest 后以定位到的探针绝对路径设置 `CAPTRAW_RPC_STDIO_PROBE` 实跑 `tests/unit/core-stdio-events.test.mjs`，并把 contracts 与该测试加入路径触发。仅本地静态/`bash -n` 检查，Actions 运行结果未验证。
- **`.github/workflows/lib-kernel.yml`**：并行任务新增的 `lib/` 可移植内核 CI（Windows/Linux × `BUILD_SHARED_LIBS` OFF/ON）；按 §3.1 属根仓 Shell 门禁定义，不代表 Libs 独立 CI 已建，Round82 增 `provenance` job（本地等价结构校验+25 pass/2 skip 来源/品牌测试；上游 SHA 与 DCP 树仍需归档）、Round90 增 `sanitizers` job（静态 OFF ASan+UBSan 本地18/18），Actions 未运行；本地 WSL2 Ubuntu GCC 15 已另行验证 lib 默认静态与共享各 16/16（77,558 checks/0）。
- **`core/`**：2026-12-20 已出现新建原型目录，含 `core/memory/`（BufferStore 原型；含显式高低水位滞回，memory smoke 2603 checks；resource_budget 规划器 69 checks，显式输入物理/GPU/Electron/余量；`tools/resource_probe.cpp` 做 Windows/Linux 物理内存及显式 PID/指定根进程树/按进程名匹配的 RSS 实测 CLI（Windows Toolhelp32、Linux `/proc PPid`/`comm`），并可显式 `--gpu-probe` 报告原始 GPU 容量（Windows DXGI，Linux sysfs 最佳努力；不自动修改 gpu-shared）；GPU 自动预算策略与 Electron 生命周期归属仍需调用者处理）、`core/protocol/`（stream watermarks、lease table、IntentCoordinator、JobScheduler 等 v2 控制面状态原型）与 `core/rpc/`（JSON 编解码与 `CoreRpcDispatcher` 进程内分发、`CoreControlPlane` 进程内闭环（已原子接入 JobScheduler 的 render.intent 优先级入队、快照回滚与会话双写，scheduler_wiring 210 checks（含 render.superseded 与宿主显式 failRenderJob→render.error 并释放槽位）、job_terminal 54 checks（completeRenderJob 绑定作业发布终态后释放槽位）；CoreJsonlConnection 支持 flushRenderEvents/serveNextLineAndFlushEvents（Round64））、有界 JSONL 行封装、分步 CoreJsonlConnection、真实 OS stdio 探针与 render.error/render.superseded 事件编解码（另有可选 Node/TS 契约解析真实探针输出的 `tests/unit/core-stdio-events.test.mjs`，无 env 时 skip）；vendor nlohmann/json 3.12.0 MIT）；root 已把它们合并进 `core/CMakeLists.txt`（`add_subdirectory(protocol)`、`add_subdirectory(rpc)`）并用 MSVC 实建，CTest **22/22 通过**（17863 checks，包含 memory 2603、resource_budget 69、job_scheduler 137、scheduler_wiring 210（含 render.superseded）；完整明细见 docs/LINUX-VERIFICATION.md），另加 `captraw_rpc_stdio_probe` 真实 OS 子进程 smoke 及 `--simulate-start` 的 `captraw_rpc_stdio_probe_supersede`（真实 stdio 两行响应+一行 render.superseded，无 CAPTRAW_CHECK 计数）；后续 `BUILD_TESTING` 还新增非渲染器诊断宿主 `captraw_rpc_terminal_probe`（无 CTest 注册），用真实 `publishTerminal` 发合成终态并写 `<leaseId>.bin` 供 Shell 端到端校验。仍为原型：Windows MSVC 14.44、Clang-cl 23.1.7 与 WSL2 Ubuntu GCC 15.2.0（`--parallel 1`）均已实跑 CTest **22/22、17863 checks/0**（Round56 重新验证，Linux/Windows 0 warnings）；Linux ASan+UBSan 组合 13/14、无 sanitizer 报告（唯一例外为 BufferStore 故意 `SIZE_MAX-1` 分配测试在 ASan 分配器内终止，详见 `docs/LINUX-VERIFICATION.md`）；有真实 OS stdio 探针但无渲染器/终态事件，尚未接入带渲染器的产品 Core、native/Shell、Electron 或打包，完成状态以最终任务为准，不能视为 Core 已实现。 Round85 增 Windows Clang-cl23.1.7 静态全量 **22/22、0 warnings**；Round86 BufferStore 对超出 PTRDIFF_MAX 的对象分配前返回 AllocationFailed（溢出仍 BudgetExhausted），Core WSL ASan+UBSan+leak 22/22 通过（仅 Linux 的 resource_probe helpers 条件编译隔离；Core checks 17,863）。
- **仓内 core/lib 边界守卫（2026-12-20）**：`tests/unit/core-lib-seams.test.mjs` 静态扫描 `core/` 与 `lib/` 的 C/C++ include 和 CMake 引用，禁止两树互引、越界相对 include 或拉入 `native/`、`apps/`、`packages/`；`tests/suites.json` 的 `unit.pathTriggers` 增加 `core/**`、`lib/**`，核心/库变化会触发 unit 套件。当前扫描无违规；本地 `node --test tests/unit/core-lib-seams.test.mjs tests/unit/render-v2.test.mjs tests/unit/test-suite-runner.test.mjs` 为 33/33 pass（其中边界检查 2）。未执行全量 JS `ci:check`/pnpm 测试。

## 6. 可执行的迁移顺序（建议；2026-12-20 按直接导入路线修订）

> **2026-12-20 路线纠正：旧建议作废**：不再把 `native/patches` 整体迁入 `core/legacy/patches` 后逐步删除，也不再要求保留或混链 `captraw-art-reference` legacy oracle。新路线是先把要用的固定版 ART 源码直接导入 `core/` 或 `lib/`，大幅精简、改写、重构为自有结构；旧 `native/patches` 与旧 ART 运行时只留旧 native 作临时参考或旧运行路径，不进入新仓，随 legacy 退场删除。

0. **冻结基线**：记录根提交与工作树 diff；映射时本机（Windows）无 Node 依赖安装、无 cmake/ninja/cl，只能做静态验证（随后 `lib/` 已在本机用 MSVC 14.44/CMake/Ninja 与 clang-cl 23 完成构建/CTest，见 §5 实现进展；`native/` 与 macOS 仍未编译），不做伪造的“原生通过”。
1. **仓内切缝 A：契约先行**。把 canonical 协议 schema 与 `ENGINE_VERSION` 声明移入 `core/protocol/`；`packages/contracts` 保留导出面但指向 Core；同步 `targets.cmake:44-54`、`verify-app-build.mjs:23-26`；加静态测试证明 Shell 只从导出入口引用，Core/Libs 源码不出现 `@captraw/` 或 `packages/`。
2. **直接导入重构 ART 切片 + 纯 Libs 文件**：按目标 Core/Lib 模块选择固定版 ART 的所需源码，直接导入 `core/` 或 `lib/` 后大幅精简、改写、重构为自有结构；在自有模块内删掉 GUI/GTK 类型、全局状态与原目录依赖，保留版权/许可/逐文件来源哈希。无 Shell 依赖的算子/几何/图层/色彩实现、`enhanced-*` 配置、segmentation provider、对应 probe 与算子测试按归属迁入 `lib/`；同批改用新 Core/Libs 的 CMake/CTest，不调用 `native/patches`。旧 native/patch 仅作临时参考或旧运行路径，此批不改旧 `core.cc` 逻辑。
3. **Core 导入重构与旧接口边界**：把 Core 需要的 ART 源码直接导入 `core/`，按 `session`/`recipe`/`frame`/`export` 等自有边界重写，把参数准备改为显式输入或自有配置；不建 `core/legacy/art-adapter`，不接收 `native/patches`，不与 `captraw-art-reference` 混链。旧 `native/src/core.cc`、`native/patches` 与 `build-native.mjs` 的补丁序列仅留旧 native 运行路径，随 legacy 退场删除。
4. **脚本、资源、文档**：新 Core/Libs 用各自构建脚本直接编译导入并重构的源码，不包含 patch 流水线；拆 `build-native.mjs`/`build-xmp.mjs`/segmentation 脚本时，LibRaw/AVIF 等依赖脚本归 Libs，旧 native 补丁编排不迁入新仓。把 `build/` 产物清单、candidate 正则、`verify-app-build`、`suites.json`、`.github/workflows`、文档命令随旧运行时退场或新产物接入同批更新；`bundle-native.mjs` 留 Shell 但改为从锁/参数取输入。完成后跑第 7 节静态检查。
5. **机械改名 `apps/desktop → app/`**（单独一小批）：同步 `package.json:17,64-77`、`pnpm-workspace.yaml`、`turbo.json` 过滤、`electron-build.mjs` 入口、`verify-app-build.mjs`、`candidate.mjs`、e2e 指纹、文档；不改功能。
6. **建仓/子模块**：分别从 `lib/`、`core/` 建立 `captraw-libs`、`captraw-core`（保留历史的 filter-repo 等操作只在实际迁移批次做，本轮不执行），根仓库添加 gitlink；新仓只带自有源码、测试、构建和来源/许可清单，不带 `native/patches`、旧 ART GUI/运行时或旧 oracle 目标；把 `build:native` 变编排器，新增 `pnpm fetch:native` 与 `captraw.lock.json`（初始回填 2026-12-20 基线的 macOS arm64 构建哈希）；两个新仓接独立 CI/CTest。
7. **旧 native/ART 运行时退场**：新 Core/Libs 接管算子/解码/编码并切为产品路径后，删除旧 native 的 `native/patches`、`CAPTRAW_SUPPORT` 的 5 个 gui 源与 GTKmm/Cairo/rsvg 链接（`targets.cmake:22-34,40-42`）、旧 `captraw-art-reference` 及旧 ART 运行时；不保留 `core/legacy/patches` 或混链 oracle。完成 Windows/Linux 原生构建。每步独立可回退，禁止一次搬完再修。

### 历史方案（已作废，2026-12-20 前）

以下为原建议，已废弃，仅保留历史记录，不再执行：

> 3. **仓内切缝 C：Core 与 legacy**。移动 Core 文件；`core.cc` 先保持单文件仅改路径，随后按 3.2 拆成 `session.cxx`/`frame.cxx`/`preview.cxx`/`export.cxx`，把 `gui/options.h` 与 ART 全局设置收进 `core/legacy/art-adapter`；`patches/` 整体移入 `core/legacy/patches/`，更新 `build-native.mjs:5-19`、第 4 节列出的 9 个测试/探针文件 import 与 `tests/suites.json` 的 `native/patches/**` 触发器。
>
> 7. **去除 ART 运行时**：新内核接管算子/解码/编码，legacy `captraw-art-reference` 只留 oracle 验证；删除 `core/legacy/patches`、`CAPTRAW_SUPPORT` 5 个 gui 源与 GTKmm/Cairo/rsvg 链接（`targets.cmake:22-34,40-42`），完成 Windows/Linux 原生构建。每步独立可回退，禁止一次搬完再修。

## 7. 本机能做的检查与必须在 macOS 验证的事项

**本轮（Windows，无编译/运行）**：对改动脚本/测试执行 `node --check`（含 `.mjs` 与 Node 26 可直接检查的 `.ts`），`JSON.parse` 检查 `package.json`/`tests/suites.json`/`turbo.json`/fixtures，按第 4 节清单 grep 旧路径与新路径存在性；本映射任务只新增本文档，未改代码，亦未运行构建。后续切缝批至少还要跑通 `node --test tests/unit/workspace-boundaries.test.mjs`、`workspace-imports.test.mjs`、`test-suite-runner.test.mjs`、`captraw-lock.test.mjs`（需先 `pnpm install` 并构建 contracts/desktop-core；锁测试为纯 Node）与一个自写的路径一致性静态检查；锁校验器可直接 `node scripts/captraw-lock.mjs validate --root .`（无锁文件时应明确失败，而不是跳过）。

**必须在 macOS arm64 完成（当前无法验证）**：`pnpm candidate:build`（实际调用 `build-native.mjs`→ART 补丁/CMake/Ninja→`build-xmp.mjs`→`bundle-native.mjs` 的 otool/install_name_tool/codesign/brew 许可采集）；`node scripts/build-segmentation-worker.mjs` 与 `bundle-segmentation.mjs`（ONNX Runtime arm64、libpng、模型哈希、codesign）；`pnpm test:gate macos-smoke` 全部门禁（`native.geometry-core`、`native.documents-core`、`integration.documents-qname`、`e2e.smoke`）；人工抽跑 `native.color`、`native.masks`、`integration.*`、`e2e.*`；安装包（dmg）启动、升级/卸载、离线沙箱测试；Core/Libs 新仓的 CTest、ABI/manifest 检查与 lock 产物哈希比对。任何“已通过”结论都必须绑定 candidate ID，不能由本机静态检查替代。

## 8. 风险与未决项

- **本机/路径硬编码**：`build-native.mjs:20,81-95` 只接受 darwin/arm64，依赖 `/opt/homebrew`、`glibmm@2.66`、`cairomm@1.14` 等公式和 macOS 26.0；`build-xmp.mjs:3,34-35` 用 `xcrun` SDK 头；`bundle-native.mjs:7,12-13,78`、`bundle-segmentation.mjs:7-9` 依赖 macOS 工具；`segmentation.cc:4` 用 CommonCrypto；`worker.cc:5`、`segmentation-worker.cc:4` 用 POSIX 头；`core.cc:1227-1237` 原子发布按平台分支。跨平台时需逐项替换，legacy ART 不做 Windows 产品化移植。
- **HOME/本机安装依赖**：`scripts/build-segmentation-probe.mjs:9` 指向 `~/Applications/CaptRAW-0.26.app/Contents/Resources/native`；多个集成测试把 `build/native/captraw-art-reference` 复制成 `build/reference/Contents/MacOS/...` 再运行（如 `tests/integration/geometry/parametric-curve.mjs:37`）；`tests/support/engine-client.mjs:11` 与各 `.sb` 依赖 `/usr/bin/sandbox-exec`。这些都要参数化或限定到 macOS 专用套件，不能成为新仓默认 CI 前提。
- **资源/模型/许可**：ART 数据 `iccprofiles`、`dcpprofiles`、`profiles`、`wbpresets.json`、`camconst.json`、Homebrew `lensfun` 目前由 `build-native.mjs:97-104` 复制；模型来自 `build/segmentation/upstream` 且许可/来源清单分散在 `bundle-segmentation.mjs:19-20` 与 `tests/fixtures/segmentation-sources.json`。分包后许可证、来源、哈希需由 Core/Libs 仓与锁文件共同登记，`THIRD_PARTY.md` 随之拆分；不得把模型或上游源码提交进子模块。
- **安装/打包**：`package.json:64-92` 只配置 mac arm64（asar、extraResources、dmg）；`main.ts:254-262,305-307` 的 packaged/dev 两套路径与许可文件位置随 `app/` 改名和 Core/Libs 产物名变化；Windows `.exe` 命名只在 `packages/desktop-core/src/engine/runtime.ts:4-6` 体现，原生构建尚无 Windows 产物，不能据此宣称支持。
- **未决（需 lead/评审拍板）**：① segmentation provider 是否现在归 Libs，还是先留 Core legacy（建议 Libs，Core 调度）；② `output-metadata.cc` 与 `hdr-avif.cc` 中元数据/编码的切分点；③ `float-preview.cc` 的写文件部分归 Core 帧存储还是 Libs 编码；④ XMP SDK 放 Core 还是作为 Libs 元数据 provider（本文建议 Core）；⑤ `packages/contracts` 生成物是随 Core 发布 npm 包还是根脚本生成；⑥ 开发态默认本地构建还是预编译，以及 dirty 工作树与 lock 的关系；⑦ 旧 native/`captraw-art-reference` 的退场时点与冻结回归基线（不再迁入新仓或混链）；⑧ Windows 上的 `sandbox-exec` 替代、CMake preset 与签名/公证方案。
- **文档漂移**：除 `docs/SEGMENTATION.md:107` 的失效路径外，`native/README.md:29-40` 记录的是上一轮 `native/` 重排映射；拆仓后应以各仓 README/本文为准，历史 `docs/ACCEPTANCE.md` 不改写。


## Round98 实际执行记录（2026-12-20）

- 已创建并推送公开库 `https://github.com/He0xD4C0/captraw-core.git` 与 `https://github.com/He0xD4C0/captraw-libs.git`；父仓分支 `feat/kernel-rpc-gpu-legacy` 的重命名基线 `8c31f7d` 覆盖 215 文件，随后子模块提交 `ea64e6f`。.gitmodules 指向上述 URL/branch main，挂载路径仍为 `core/`、`lib/`，保留原仓构建路径。
- Core 独立库附加 GPL/COPYRIGHT/STANDALONE；Libs 独立库附加 GPL/THIRD_PARTY、docs 来源快照、scripts/art-imports.mjs 并将 manifest localPaths 归一为库根相对（独立校验9/18/35通过）。尚未将 core-rpc.yml/lib-kernel.yml 迁入新库、未写入正式 captraw.lock.json、未做干净递归 clone/新库 Actions 实跑，因此 wp1 仍非完整验收。


### Round99 拆分收尾进展

- 新库 CI 已写入并推送：captraw-core `.github/workflows/ci.yml`（Windows/Ubuntu CTest + Ubuntu GCC ASan+UBSan）；captraw-libs `.github/workflows/ci.yml`（Windows/Ubuntu shared OFF/ON CTest + Ubuntu GCC ASan+UBSan + provenance manifest 结构校验）。父仓 pin 更新为 core `2647c6a`、lib `14ebdbe` 并推送 `feat/kernel-rpc-gpu-legacy`。
- 以 `git clone --recurse-submodules --branch feat/kernel-rpc-gpu-legacy --single-branch` 到临时目录验证成功：两个子模块 pin 一致、core 70 文件/lib 83 文件、clone 工作树干净；临时 clone 已删。GHA 新库 workflows 仍未远端运行；正式 captraw.lock.json、fetch:native 与父仓整体构建验收仍未做。


### Goal Round 4：新库 CI 远端实跑证据

- captraw-core Actions run 50723569429 success（Ubuntu release、Windows release、Ubuntu GCC ASan+UBSan）。
- captraw-libs Actions run 50723576065 success（Ubuntu/Windows shared OFF/ON、Ubuntu GCC ASan+UBSan static、ART provenance structural validation）；push runs同样 success。新库 CI 不再是本地仅静态定义；正式 lock/fetch 与 Shell 集成仍待。
