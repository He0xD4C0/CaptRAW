# CaptRAW 开发备忘（2026-12-21 交接）

> 只保留继续开发所需的信息；逐轮历史与过程记录已删除。详细背景见 `docs/ARCHITECTURE.md`、`docs/PROTOCOL-V2.md`、`docs/ART-IMPORTS.md`、`docs/GPU-RESEARCH.md`、`docs/LINUX-VERIFICATION.md`。

## 1. 当前第一优先级：Core/Lib 真实文件输入输出闭环

用户最终纠正：**“第一要务是把 core 与 lib 整好了，让它能正确输入输出文件”**。

- 目标：固定真实 NEF → Core/Lib 读取/处理 → 标准图像输出 → 读回验证。App/E2E、正式锁、D3D11 产品化、macOS 不属于这第一道门。
- Goal：`goal-9e27aa1d-d346-41fb-aa9c-55cfe2d53fb9`（active，Core/Lib 文件处理闭环，maxGoalRounds 100）。
- Timeline：`tree-7c60e3eb2ca05e24`“真实NEF首交付”：`nef-fixture-decode` active；`core-lib-file-pipeline`、`core-lib-readback` pending；App 方向的 `own-engine-preview`/`own-lib-adjust`/`real-app-e2e` 已 retired。
- 旧 Goal/Timeline 的宽泛剩余项优先级更低：`wp1-submodule-cut`（正式 `captraw.lock.json`/`fetch:native` 未做；双库、CI、递归 clone 已有）、`wp2-intent-lease-impl`（Electron/产品 renderer/真实租约生命周期未接）、`wp5-gpu-pilot`（产品 GPU 后端未做）、`wp6-art-import-next`（真实 ART 像素 oracle、产品 DCP/发布未做）、`wp8-final-acceptance`（macOS、三平台真实性能/内存/故障验收未做）。
- **不得以假引擎、合成 NEF、占位结果、文档/测试数量冒充真实文件闭环。**

## 2. 当前工作区与交接物（未提交）

- 父仓在 `feat/kernel-rpc-gpu-legacy`；`lib` main pin `08af8f1`、`core` main pin `2647c6a`，两子模块工作树 clean。新公开库 `He0xD4C0/captraw-core`、`He0xD4C0/captraw-libs` 的 `.github/workflows/ci.yml` 已实际在 Actions 跑绿（core run `50723569429`、libs run `50723576065`）。
- 父仓唯一已跟踪修改：`scripts/fetch-samples.mjs`（尚未提交）。修复 Windows 下 `new URL(...).pathname` 生成 `/C:/...` 导致 ENOENT，改用 `fileURLToPath`。**该文件现为 CRLF，继续前先规范回 LF，仅保留 import 与 root 两行实质 diff**；该修复尚无测试/提交。
- 本轮未改 Core/Lib 源码；目前仍只有此前原型/GPU pilot，没有真实产品 RAW 文件闭环。
- `build/`（已 gitignore，交接保留；文件 I/O 验证完成后再清理）：
  - `build/samples/nikon-d850.NEF`：55,196,715 bytes，SHA-256 `0c9438258ddae5260b9f5a1aace6658a723f1cb1acace3a6cb507116dc6da4f2`（与 `tests/fixtures/fixtures.json` 一致，CC0）。
  - `build/vendor/raw/libraw-0.21.4.tar.gz`（SHA-256 `8baeb5253c746441fadad62e9c5c43ff4e414e41b0c45d6dcabccb542b2dff4b`）及解压 `build/vendor/raw/LibRaw-0.21.4/`。官方 LibRaw 0.21.4，**尚未登记仓库来源/许可证 notices，采用前须补固定来源与 notices**。
  - LibRaw MSVC 产物在 `build/vendor/raw/LibRaw-0.21.4/buildfiles/release-x86_64/`：`libraw.dll`（1,114,624 bytes）、`libraw.lib`、`libraw.exp`。运行测试需让 DLL 与 exe 同目录或在搜索路径。官方 vcxproj 默认因旧 SDK 失败；可用 `vcvars64.bat` 后 `msbuild ... /m /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /p:WindowsTargetPlatformVersion=10.0.26100.0 /v:minimal`。

## 3. 下一步设计草稿（均未编码）

1. **Lib 独立文件 API**（建议 `lib/include/captraw/file_image.hpp` + `lib/src/file_image.cpp`，命名待定）：
   - LibRaw C API 固定参数解码真实 NEF 为 RGB16 sRGB；自有 `captraw::sat::apply` 在线性 RGB 0..65535 上工作，非恒等 saturation/vibrance 生效，零参数逐像素恒等。
   - 编码标准未压缩 16-bit RGB TIFF（或另选标准格式）；读取器校验尺寸/长度/条带/溢出，截断/坏文件报错且不产生成功输出；原子写 temp→rename。
   - `saturation.hpp`：settings 仅要求有限任意值，saturation factor=`1+s/100`，vibrance factor=`1-v/1000`；自行确定 UI/API 范围，参数非法须先校验且不改图。
2. **Core 真实编排**：Core 应调用/编排这条输入输出链而非只转发。可在 `core/` 加可选产品组合目标/CLI，普通 core 保持不依赖 lib；用真实 `BufferStore`（预算硬约束、hot/warm/cold、spill）管理缓冲/临时输出。此前考虑的 `CAPTRAW_LIB_IMAGE_*` 选项与 Core CLI 均未编码，可重新取舍。
3. **验收**：固定真实 NEF 解码出非空真实尺寸/像素摘要；自有 Lib 处理使像素按独立参考变化；标准输出由自有读取器与独立工具（如可用的 Pillow/libpng）读回，尺寸/像素正确；坏/截断/非法参数/不可写路径不留下部分成功文件；MSVC Windows、WSL GCC/ASan 与现有测试不回归。

## 4. 长期架构与硬约束

- 目标态：Shell → Core → Libs。Shell：Electron/React/Node 宿主与 UX；Core（`core/` 子模块）：`captraw-engine` 进程、会话、调度、取消/合并、FrameLease、资源预算、XMP/导出事务；Libs（`lib/` 子模块）：单内核 + 按需动态模块（算子族/provider 粒度）。
- 最终不编译 ART `src/gui/*`、不链接 GTK/GTKmm/Cairo/rsvg；最终移除 ART `rtengine` 运行时，ART 只作移植源/oracle。
- Windows 用 MSVC + CMake/Ninja 原生；不走 WSL/MSYS2/Cygwin/Qt 模拟 Linux；legacy ART 不做 Windows 产品化移植。
- 协议版本与 `ENGINE_VERSION` 分开；`.captraw`、XMP 规则、原片不回写不变。
- 默认传输仍是缓存文件 + `captraw://` URL（Core 发 FrameLease，Shell ack 才回收）；只有 trace 证明搬运是瓶颈才做共享内存；JSON 永不放像素。
- 先量后改；GPU 默认启用需过容差/稳定性/端到端 ≥1.5× 门槛；CPU 是规范参考。
- **ART 路线：只做直接导入后大幅精简重构为自有 Core/Lib，禁止恢复 upstream 打补丁/compat 流水线（`native/patches/patch-*.mjs`、`native/compat` 等）。** 固定来源：ART commit `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b`，tarball SHA-256 `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855`；来源以 `docs/ART-IMPORTS.json` 为准（9 imports/18 local/35 upstream），`node scripts/art-imports.mjs validate [--upstream-root <ART树>]`。160 个 DCP 署名元数据清单为 `docs/DCP-ATTRIBUTION.json`（不嵌入数据、不是许可裁定）。
- Git：无用户指令不 commit/push；隐蔽模式要求提交信息/PR 不暴露工具或模型身份（见 `AGENTS.md`）。编辑后保持 LF 并跑 `git diff --check`。

## 5. 环境与工具链

- Windows：MSVC BuildTools 2022 `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat`（cl 14.44）、CMake `C:\Program Files\CMake\bin\cmake.exe`、Ninja（WinGet Links）；另有 Clang-cl 23.1.7。Node v26.13.1（可直接 `node --check`/类型剥离运行 `.ts`）；git 可用。无 pnpm/node_modules 时部分前端单测因缺 `esbuild`/`@captraw/*` 失败，属环境限制，不算回归也不算通过。无 PyYAML（WSL python3 有）。
- 临时原生构建用 `%TEMP%` 独立目录 + 临时 cmd `call vcvars64.bat` 后 `cmake`/`cmake --build`/`ctest`；`captraw_rpc_stdio_probe.exe` 位于构建目录 `rpc/` 下。构建/日志用完即清，保留最后一次失败现场，修复验证后清理。
- WSL Ubuntu：GCC 15.2.0、CMake 4.2.3、Ninja 1.13.2。内存受限，CMake/Ninja 用 `--parallel 1`，否则可能 OOM；`/tmp` 在调用间可能消失，持久临时物放 `%TEMP%`。WSL 构建目录用 `/tmp/captraw-*` 并 trap 清理。
- 行尾/编码坑：仓库 HEAD 多为 LF；用编辑工具可能把整文件写回 CRLF，导致整文件 diff 与 `git diff --check` 报尾随空白。修改后把该文件规范回 LF。C++ 注释避免非 ASCII 箭头（MSVC 可能 C4819）；PowerShell 双引号会解释反引号/`$`，写脚本优先单引号或文件。
- 子模块分别构建：Core 的独立测试在 `core/` 工程；本轮新库 CI 已实际通过。Lib 的公共 C/C++ 代码需在 MSVC/Clang-cl/WSL GCC/ASan 下保持零警告。

## 6. 已验证现状（截至 2026-12-21）

### Core（`core/`，原型，不是产品引擎）

- 验证基线：MSVC 14.44 Release、Clang-cl 23.1.7 静态、WSL GCC15 静态各 **22/22 CTest、0 warnings、17,863 checks**；WSL GCC ASan+UBSan+leak **22/22**。Node/TS `tests/unit/core-stdio-events.test.mjs` 指向真实临时构建探针时 **6/6 pass**（无 env 时 6 skip）。
- 已有：BufferStore（高低水位滞回、预算/回收、分配前 `PTRDIFF_MAX` 守卫）、协议层（StreamWatermarkTable、LeaseTable、IntentCoordinator、JobScheduler 含优先级/抢占/latest-wins、ResourceBudget 规划器）、RPC JSONL codec/transport、CoreRpcDispatcher、CoreControlPlane、CoreJsonlConnection、TerminalEventBridge、终态/错误/取代事件编解码、显式 flush 与 deferred 尾部、事件队列硬上限 1024、failRenderJob 队列满保护、completeRenderJob 绑定发布终态等。
- `CoreControlPlane` 默认 2 槽允许 fit/detail 并行（显式 1 可串行）；会话开关由宿主方法控制，不是 JSON RPC。
- 真实 OS stdio 诊断探针 `captraw_rpc_stdio_probe`（`--simulate-start/--simulate-fail/--simulate-terminal` 互斥）只用于验证协议与事件输出：无真实渲染器/像素/RAW 解码；`--simulate-terminal` 只发 2×2 固定合成字节租约；不接 Electron/Shell UI。
- 其他边界：事件队列仅按条数上限（1024），无字节预算/按流背压；写失败只保留未写的 deferred 尾部，失败行不重试；真实 renderer、自动租约生命周期、多线程竞态、分配失败注入未接。

### Lib（`lib/`，候选内核/库，不是真实 ART/RAW 产品）

- 验证基线：MSVC 14.44 静态与共享、Clang-cl 23.1.7 静态、WSL GCC15 静态 OFF/ON 各 **18/18 CTest、0 warnings、77,716 checks**；WSL GCC 完整 ASan+UBSan（静态 OFF/共享 ON）各 **18/18**、无报告（故意传非法 enum 的测试夹具与 3 个 ABI 边界函数用局部 `__attribute__((no_sanitize("enum")))` 隔离，无全局排除）。
- 已有：kernel/模块加载器/C ABI/缓冲校验、资源内存工具；静态库 `captraw_dcp_metadata`、`captraw_dcp_tables`、`captraw_dcp_color`、`captraw_colortemp`、`captraw_dcp_apply`、`captraw_softlight`、`captraw_chmixer`、`captraw_bw`（黑白混合器子集）、`captraw_saturation`；六个真实可加载 DSO：`captraw.exposure`、`captraw.tonecurve`、`captraw.whitebalance`、`captraw.softlight`、`captraw.chmixer`、`captraw.saturation`。
- `captraw::sat::apply(r,g,b,luminanceRow,Settings)` 在 0..65535 float 上做饱和度/自然饱和度（vibrance）；`operator_family_smoke` 用六个 DSO 跑合成曝光→通道混合→白平衡→柔光→曲线→饱和度链，并与独立 numpy/Python 冻结值对照（**不是真实 ART 运行时/RAW 像素 oracle**）。
- 来源：固定 ART 树 35 个上游文件 SHA 全通过；带树时 Node 来源/许可/品牌测试 27/27；`scripts/art-imports.mjs validate` 结构校验通过。DCP attribution 工具输出 160 条元数据/哈希清单。
- 未做：真实 RAW 解码与标准文件输出读回（当前第一优先级）、真实 ART 运行时/产品 DCP/ICC 集成、更多 ART 切片、产品 GPU 后端、关闭/重开真正端到端产品验收。

### GPU 试点（仅 pilot/能力探针）

- 机器：GTX 1070（驱动 CIM 32.0.15.8278，8 GB）；系统缺 `vulkan-1.dll` 注册，但 DriverStore `nv_dispi.inf_amd64_58519edca6172ba9` 有 `vulkan-1-x64.dll`、`nv-vk64.json`（API 1.4.312）；通过 `--loader <显式路径>` + `VK_DRIVER_FILES=<.../nv-vk64.json>` 可用。CLI 运行需设置环境。
- Vulkan 曝光 compute pilot：功能正确 0 mismatch，但 1M pixels×1..16 stages 的 P50/P95 加速均 <1×（host-coherent 带宽/简单算子限制），未过 1.5× 门槛，不默认启用。
- D3D11 饱和度 pilot（`lib/tools/d3d11_saturation_pilot.cpp`，仅 Windows MSVC 条件目标）：GTX1070 上 1,048,576 pixels×21：0 mismatch、maxAbsError 0.0234375（容差 0.25），CPU P50/P95 30.9175/43.8055 ms，GPU 1.6389/1.7534 ms，加速 18.86×/24.98×，`thresholdPassed=true` exit 0。已加 provider（RGB finite 预扫/恒等位复制对齐 CPU；非 WIN32 stub）与 opt-in 硬件 CTest（`CAPTRAW_ENABLE_HARDWARE_GPU_TESTS=OFF` 默认；开启后 `captraw_d3d11_saturation_hardware` 通过）。**仍非生产后端**：无多算子常驻调度/上传计时/取消超时/device-lost/预算/跨硬件/产品接入；`CAPTRAW_BACKEND_D3D11=3` 仅能力声明，串行 CPU 仍不支持该后端。
