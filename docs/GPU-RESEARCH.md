# CaptRAW GPU 后端调研与试点建议

> 日期：2026-12-20。状态：**调研与待验证建议，不是已验证通过**。本次未编译任何代码、未安装工具链、未运行 GPU 基准、未改动源码或提交；唯一交付物是本文件。
>
> 固定 ART 源码来源：`1e0e12c62e4f329d30bb5624d62a23a663ffbe6b`（tarball SHA-256 `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855`），下载到系统临时目录逐文件阅读后已删除。目标架构见 [ARCHITECTURE.md](ARCHITECTURE.md)。网络资料仅作外部参考。

## 0. 结论摘要

- 固定版 ART 确有一套可编译的 Vulkan compute 后端（`src/engine/gpu/`，53 个 `.comp` shader），但上游 `ENABLE_VULKAN` 默认 `OFF`；
  本仓库 macOS 构建脚本也固定传 `-DENABLE_VULKAN=OFF`，所以 CaptRAW 当前固定构建**不含** Vulkan 路径。
- ART 只把 GPU 用在工具**内部**：降噪/噪声估计/细节恢复、NL-means、小波平滑/收缩、引导滤波与局部蒙版辅助；
  `hasFullGPUStage()` 返回空表，曝光、饱和度/自然饱和度、tone equalizer 的早期 GPU 路径已因传输不划算被移除。
  没有任何工具能端到端常驻 GPU。
- ART 的 `ImageResidency` 只保证一次工具调用内的“上传一次、读回一次”；
  `PassSeq` 可把最多 64 次 dispatch 合成一次提交。
  其真实经验值是：**逐算子往返搬迁会吃掉收益，常驻链是 CaptRAW 必须自己补的层**。
- 首个后端建议仍为 Vulkan 1.1 compute + 离线 SPIR-V，macOS 经 MoltenVK；
  loader 运行时 `dlopen`，禁止把 loader/ICD 链接成构建依赖。CPU 规范实现始终保留。
- 试点顺序建议：**① 逐像素色彩/曲线（含矩阵、曝光、LUT/曲线融合）→ ② 引导滤波/局部蒙版 → ③ 降噪（NL-means / 小波）**。
  ①验证接口、容差与常驻链收益，②复用 ART 已证明可移植的局部滤波，③计算量最大、最可能过 1.5× 门槛，但全局统计、halo 与多阶段 tiling 风险最高，应最后放量。
- 所有性能/容差门限在下文只是**待批准的测试提案**，必须在同一硬件的真实设备上测出后，才能决定 `auto` 是否默认开启。

## 1. 固定版 ART：`src/engine/gpu/` 实查

### 1.1 构建开关、依赖与 shader 锁定

- 上游 [CMakeLists.txt](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/CMakeLists.txt) 第 157 行 `option(ENABLE_VULKAN ... OFF)`。
  启用时查找 `vulkan/vulkan_core.h`（要求 `VK_HEADER_VERSION >= 200`），并查找 `glslc` 或 `glslangValidator`；
  两者缺一时仅打印状态并退回无 Vulkan 编译，不报配置错误；成功才 `add_definitions(-DART_USE_VULKAN)`。
- 不链接 Vulkan loader：`target_link_libraries(art_engine ${CMAKE_DL_LIBS})`，[engine CMake](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/CMakeLists.txt) 同时定义 Vulkan 源文件与 shader 规则。
  构建期用 `file(GLOB .../*.comp)` 收集 shader，`glslc -O --target-env=vulkan1.1`（或 `glslangValidator -V --target-env vulkan1.1`）编译为 SPIR-V，并生成内嵌字节数组 `gpu_shaders_generated.cc`；
  增删 shader 要重新 configure，改内容只需重编。
- 上游声明了 `ART_VULKAN_EMBED_SHADERS`（默认 `ON`），但在 pin 版的 `src/` 与 `cmake/` 中 grep 不到任何引用；
  实际行为始终是内嵌生成。
- 非 Vulkan 构建仍编译 `gpu/gpu.cc`、`gpu/residency.cc`、`gpu/tiling.cc`，它们以 `return false`/无操作桩让调用方无需 `#ifdef`；
  `vk_*.cc` 与 `ops.cc` 只在找到 Vulkan 时进入目标。
- 本仓库 [build-native.mjs](../scripts/build-native.mjs) 第 84–95 行固定 `-DENABLE_VULKAN=OFF`；
  `docs/ARCHITECTURE.md` 的“当前构建设为 OFF”与源码一致。
  上游 pin 的 CMake 注释称使用 “vendored volk meta-loader”，实际 [vk_api.cc](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/gpu/vk_api.cc) 是手写 `dlopen`/`LoadLibrary`，没有 volk 依赖。
- 耦合现状：`gpu/gpu.h` 引入 `glibmm/ustring.h`；
  `vk_context.cc` 依赖 ART 的 `settings.h`、`Glib::ustring`/`Glib::build_filename`；
  入口依赖 `Imagefloat`、`ImProcFunctions::getGPUContext()/getGPUPool()`。
  它是 ART 内部组件，不是可直接放进 `libcaptraw-kernel` 的独立库。

### 1.2 加载、设备枚举与 macOS/MoltenVK

- [vk_api.cc](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/gpu/vk_api.cc) 按平台尝试动态库：macOS 先 `libMoltenVK.dylib`、可执行文件旁 `../Frameworks/libMoltenVK.dylib`、`libvulkan.1.dylib`、Homebrew 路径；
  Windows 为 `vulkan-1.dll`；Linux 为 `libvulkan.so.1`/`libvulkan.so`。`ART_VULKAN_LIBRARY` 可整体覆盖。
  加载后先取 `vkGetInstanceProcAddr`，再分 global/instance/device 三层解析函数指针；
  全部失败只返回错误文本。
- [gpu.cc](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/gpu/gpu.cc)：`enumerateDevices()` 委托 `Context::enumerate()`；
  `init()` 只记录偏好，设备在首次 `Context::get()` 时惰性打开；
  `available()` 在无 context 或 `deviceLost()` 时返回 false；
  `cleanup()` 先清 pipeline 缓存、刷盘，再销毁 device 并卸载动态库。
  所有公开入口“不抛异常、不 abort，`false` 即回 CPU”。
- [vk_context.cc](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/gpu/vk_context.cc) 选设备：必须 `apiVersion >= 1.1` 且存在 `VK_QUEUE_COMPUTE_BIT` 队列族（优先纯 compute 族）。
  软件设备（`VK_PHYSICAL_DEVICE_TYPE_CPU` 或名称含 llvmpipe/lavapipe/SwiftShader）默认拒绝，`ART_VULKAN_ALLOW_SOFTWARE=1` 才放行。
  `"auto"` 按离散 1000 > 集成 500 > 虚拟 100 > 其他 50 打分；也可传数字索引或名称子串。
  `ART_GPU=0` 强制关闭，`ART_GPU=1/force` 在原本为空/off 时改为 auto；`ART_VULKAN_DEVICE` 覆盖偏好；
  `ART_GPU_DISABLE_OPS` 按算子名禁用。
- **MoltenVK 适配**：`createInstance` 先带 `VK_KHR_portability_enumeration` 扩展与枚举 flag 尝试，失败后去掉再试；
  注释记录在 MoltenVK 1.4.2 上实测“带则失败、不带成功”。
  设备若宣称 `VK_KHR_portability_subset` 就必须在 `vkCreateDevice` 启用（MoltenVK 总会宣称）。
  直接 `dlopen` MoltenVK 绕过 loader，因此 `ART_VULKAN_VALIDATION=1` 请求的 Khronos validation layer 在 macOS 上不可用。
- 能力探测集中在 [vk_context.h](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/gpu/vk_context.h) 的 `Caps`/`queryCaps()`：API 版本、各级 workgroup 限制、共享内存、push constants、`maxStorageBufferRange`、`minStorageBufferOffsetAlignment`、`nonCoherentAtomSize`、`bufferImageGranularity`、`maxMemoryAllocationCount`、timestamp 能力、subgroup 属性、`portability_subset`、`push_descriptor`、`external_memory_host`、`host_visible_device_local`、`unified_memory`、`device_local_bytes`、`is_software`、`preferred_local_size`。
  `unified_memory` 按设备类型（非 DISCRETE）判定，不按显存类型判定；
  源码注释特别指出离散 NVIDIA 也有 BAR 窗口的 `DEVICE_LOCAL|HOST_VISIBLE` 类型，不能把两者混同。

### 1.3 有 GPU 路径的算子与调用点

在 pin 版 `src/engine` 中 grep `gpu::`、`ART_USE_VULKAN`、`gpu::ops::` 得到如下清单（GUI 与 `src/engine/gpu/` 自身之外）：

| 位置 | GPU 入口/调用点 | 加速内容 |
|---|---|---|
| `ipdenoise.cc` | `denoiseGPUUsable`、`denoiseInfo`、`denoiseWaveletGPU`、`RGB_denoise_GPU` / `RGB_denoise_tiled`、`DenoiseSession::*`、`detailRecovery`、`finalSmoothingGPU` | 噪声估计（MAD 直方图）；`DenoiseSession::waveletCore`（小波收缩，含亮度/色度）；细节恢复；整图/分块降噪及最终平滑（引导滤波 + NL-means） |
| `ipsmoothing.cc` | `nlmeans_smoothing` 第 533 行、`wavelet_smoothing` 第 818 行 | 先尝试 `gpu::ops::...`，返回 false 才执行原 CPU 实现 |
| `nlmeans.cc` | `NLMeans` → `nlmeansSimpleOnDevice`（`nlm_simple` 等） | NL-means 核心与 log remap/laplacian/scurve 辅助 |
| `wavelet.cc` | `gpu::ops` 小波原语 | FIR/Haar 分解与重构、gamma、收缩、最大绝对值归约、MAD 直方图 |
| `guidedfilter.cc` | `guidedFilterGPU`（`gf_pass1..4`、`mask_guided_combine`） | 遮罩/局部处理用对数域引导滤波（整图或带 `TileFrame` 的 ROI） |
| `gauss.cc`、`gpu/ops.cc` | `gaussWeights`/`gaussianBlurPasses`；`logTransform`、`logGuidedFilter*`、`rgb2yuv/yuv2rgb`、`rgbLuminance`、`yuvRecombine`、`rescaleBilinear`、`transferPlane` | 供降噪/平滑/遮罩共用的设备端小算子与一次性 Pass 包装 |
| `improcfun.cc` | `getGPUContext()`/`getGPUPool()`；`apply()` 第 627 行在工具前按 `hasFullGPUStage(name)` 决定是否 `syncCpuForWrite()` | 统一的阶段入口强制同步；因白名单为空，每个工具开始前都会把 CPU 像素同步回来 |

- [gpu.cc](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/src/engine/gpu/gpu.cc) 第 103–132 行：`hasFullGPUStage` 白名单**故意留空**；
  注释明确说曝光、饱和度/自然饱和度、tone equalizer 曾有 GPU 路径，但测量显示传输不划算后被移除。
- 因此固定版 ART 没有任何**逐像素色彩/曲线/曝光**的独立 GPU 实现可供直接参考；
  其可借鉴资产集中在“降噪/平滑/引导滤波”的 shader 与管线机制。
  53 个 `.comp` 中包括 `log_lin`、`rgb2yuv`、`yuv2rgb`、`rgb_luminance`、`yuv_recombine` 等颜色/重采样辅助，但它们只服务于上述滤波链。

### 1.4 批处理、常驻状态与回退机制

- **提交与同步**：每个 `Pass` 一个 command buffer，可容纳多 dispatch；
  `PassSeq::reserve(n)` 把整条链记录进同一 buffer，超过 64 dispatch 的预算才新开一次提交。
  `Pass::barrierFor()` 在本 Pass 内按 buffer 指针推导 WAR/RAW/WAW，合并成一次 `vkCmdPipelineBarrier`，并显式同时覆盖 `COMPUTE_SHADER|TRANSFER`（`fillBuffer`/`updateBuffer` 走 transfer 阶段）。
  `submitAndWait()` 是唯一 `vkQueueSubmit` 位置，队列访问由互斥锁串行化，但等待期间不持锁。
- **计时**：`Stats` 与 `RunCounters` 分开累计 `submit_wall_ms`（线程阻塞在提交→等待的总时长）与 `device_ms`（device timestamp 括住整个 command buffer）。
  文档强调在离散 GPU 上前者还含提交/栅栏延迟和 PCIe staging，不能当纯计算时间。
- **ImageResidency**（`gpu/residency.h/.cc`）：每个 `Imagefloat` 持有一个设备 buffer 与 `CPU_ONLY`/`GPU_ONLY`/`BOTH` 状态；
  `forRead` 在需要时上传，`forWrite` 上传后标记 `GPU_ONLY`，`forDiscardWrite` 跳过上传（内核会覆盖全像素）；
  `syncToCpu` 读回。
  CPU 平面在 GPU 为权威时 debug 构建写入 NaN 毒值（`0x7FC0DEAD`，release 需 `ART_GPU_DEBUG=poison` 开启）以暴露漏同步；
  `ResidencyGuard` 在失败时使设备状态失效。尺寸变化会丢弃旧设备 buffer。
- **内存**：`HostMemoryMode` 分 `PREFER_DEVICE_LOCAL`、`DEVICE_LOCAL_ONLY`、`STAGING_ONLY`。
  统一内存设备上映射设备内存后直接 `memcpy`；
  离散 GPU 走 host-visible staging 或 BAR 映射，`BufferPool` 在本设备驱动下复用 buffer（源码注释记录新建 `VkDeviceMemory` 曾占小波降噪墙钟约 28%）。
  读回在离散 GPU 上默认走 `HOST_CACHED` staging，避免逐字节读未缓存 BAR。
  达到 `maxMemoryAllocationCount` 或任一内存层失败时返回无效 `Buffer`，调用方回退 CPU。
- **分块**：超限图像由 host 侧 tile 循环（`gpu/tiling.h/.cc`）处理，不要求 shader 懂 tile。
  按算子 halo/对齐切块，块外裁剪到图像边界；
  `TileFrame` 把 tile 原点与全图尺寸传给依赖全图采样网格的算子（NL-means 细节遮罩、引导滤波粗网格）。
  依赖全图统计的小波降噪/自动色度分析使用多阶段重放 tile 并用区间直方图汇总；
  `processTiled` 用 `phases * 带 halo 的 tile 面积 / 全图面积` 估算代价，超过 `max_cost` 直接回 CPU。
- **失败回退**：所有 GPU 入口先查 `ctx/pool/opEnabled/available`，再逐级检查每一步返回值；
  任何一步 false 都让 CPU 路径从头执行，且 `PoolScope` 归还 scratch。`vkWaitForFences` 超时为 10 秒；
  `VK_ERROR_DEVICE_LOST` 或超时调用 `markDeviceLost()`，此后 `available()` 对全进程返回 false（**一次性锁死，不重连**）。
  超时路径的注释说明此时故意泄漏 Vulkan 句柄，以免销毁仍被队列引用的对象。

### 1.5 明显未完成、限制与上游自述的实测

- 无全阶段 GPU 工具（`hasFullGPUStage` 空表）：每个工具进入时上传、退出前读回；
  `ImageResidency` 的设备常驻只在工具内部（如 `DenoiseSession` 输出交给 `finalSmoothing`）复用。
- 分块代价已有反例：上游 [doc/gpu_pipeline.md](https://github.com/artraweditor/ART/blob/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/doc/gpu_pipeline.md) §3b 记录在 M4、128 MiB 预算下，同一测试导出“全部 tile 23.0 s、仅 NL-means/final smoothing tile 11.9 s、全 CPU 14.9 s、无超限整图 9.6 s”；
  小波平滑因 3 个阶段几乎总是超成本回 CPU。可见 tile 不是免费的正确性开关，必须带成本拒绝。
- 上游明确写出 GPU 结果**逐次运行不保证位级可复现**（文档 §4：同一配置两次 GPU 运行的 1 个码值差异是噪声底板，不能当回归；
  强制 staging 的 A/B 需对比 CPU 基线）；
  分块只在部分算子上做到与整图位级一致（NL-means、小波、final smoothing、整图降噪，细节恢复浮点原子计数可有约 0.005 差异）。
- 依赖 MoltenVK 时无 validation layer 可用；软件 Vulkan 设备默认被拒；
  `ART_VULKAN_EMBED_SHADERS` 声明未接线；CMake 注释与实际 loader 实现不一致。
  这些是上游代码事实，不代表 CaptRAW 的实现状态。

## 2. darktable OpenCL 与 vkdt 对照

| 项目 | 后端与调度 | 可参考的做法 | 许可证与不能直接搬的部分 |
|---|---|---|---|
| **darktable** OpenCL | OpenCL C 内核在运行时由驱动编译；`src/common/opencl.{h,c}` 管理每设备队列、程序/内核表、事件表；pixelpipe 逐模块估算 CPU 与 GPU 工作负载并按阈值决定走哪条路径，模块内嵌 OpenCL C 内核并管理临时 `cl_mem` 与 tiling | ① **每模块/算子做 CPU vs GPU 代价估算**，并把“GPU 需重 tile”的成本算进去，估算比超过阈值就用 CPU；② 设备级 **GPU 内存上限与安全余量**（`DT_OPENCL_DEFAULT_HEADROOM 600` MB，可调；按统一内存设备限制可用比例）；③ 明确的 tiling 状态（no/fast/normal/fallback）；④ 运行时错误自动重跑 CPU 管线，不交付半成品；⑤ 调度 profile 区分预览与全尺寸/导出，并允许 “fast mode” 显式换取精度换速度 | darktable 为 **GPL-3.0-or-later**（[opencl.h](https://github.com/darktable-org/darktable/blob/master/src/common/opencl.h) 文件头、[LICENSE](https://github.com/darktable-org/darktable/blob/master/LICENSE)）。不能直接搬：OpenCL C 内核字符串与 `dt_opencl_t`/`dt_*` 运行时是 OpenCL 专属且深度绑定 darktable 模块 ABI；CaptRAW 的首个后端是 Vulkan/SPIR-V、C ABI、独立 Core/Libs。若复用任何代码，须按 [ARCHITECTURE.md](ARCHITECTURE.md) 逐文件登记上游 URL/commit/哈希、保留 GPL 版权与对应源；仅参考思路无需复制代码 |
| **vkdt** | 整条 RAW 处理是通用有向无环图，每个节点一个 GLSL compute shader；模块用 connectors 声明 I/O 格式/通道数，图经拓扑排序后录成 Vulkan command buffer；所有处理与显示纹理都留在 GPU；内存是**一次大 `vkAllocateMemory` + 自研子分配/别名**，SSBO 用 buffer device address 传递偏移，参数放 uniform 区 | ① **图编译为调度**：连接器类型/ROI 决定 buffer 大小与 tiling 需求；② 大块 arena + 偏移/别名，减少逐次 `vkAllocateMemory`；③ 用 `VK_EXT_memory_budget` 的 `heapBudget` 在分配前判定（`dt_check_device_allocation` 注释指出 `vkAllocateMemory` 会 overcommit/迁移到系统内存，所以不能只看调用成功）；④ 端到端 GPU 常驻（含显示）是可行方向，但 CaptRAW 的显示仍经缓存文件 + `captraw://` FrameLease，暂不应照搬显示栈 | 主许可 **BSD-2-Clause**，但 readme 明示部分源文件含 **GPLv3** 片段，并依赖 rawspeed/ffmpeg（LGPLv2）、nuklear（public domain）；不能按整仓单一许可证处理，也不能把 GPL 片段当 BSD 搬。工程上不能直接搬：vkdt 的图/连接器/QVK/子分配器与 GUI/显示强耦合；readme 自述在支持浮点原子（`shaderImageFloat32AtomicAdd`）的设备上表现更好，建议 ≥4 GB 显存、>8 GB 面向 50MP+ 图；它是 GPU-only 工作流，没有 CaptRAW 所需的“CPU 规范实现 + 设备丢失回退 + 部分结果不提交”契约。只能参考调度/预算/常驻思想，或经逐文件许可审计后借鉴具体 shader |

- darktable 资料：[memory & performance tuning](https://docs.darktable.org/usermanual/4.8/en/special-topics/mem-performance/)（balanced OpenCL vs CPU tiling、OpenCL 内存份额/余量、tiling 可能慢至多倍）、[processing 偏好](https://docs.darktable.org/usermanual/5.6/en/preferences-settings/processing/)（OpenCL 开关、scheduling profile、fast mode 精度取舍、headroom 默认 600 MB）、[problems & solutions](https://docs.darktable.org/usermanual/development/en/special-topics/opencl/problems-solutions/)（检测到 OpenCL 运行错误会在 CPU 上重处理全部内容；
  CPU 仿真的 OpenCL 设备默认丢弃）、[opencl.c](https://github.com/darktable-org/darktable/blob/master/src/common/opencl.c)。
- vkdt 资料：[readme](https://github.com/hanatos/vkdt/blob/master/readme.md)（GPU-only 节点图、许可证、显存要求、超时 FAQ）、[src/pipe/readme.md](https://github.com/hanatos/vkdt/blob/master/src/pipe/readme.md)（DAG、单一大分配、ROI+context、每节点一个 compute shader）、[graph-run-nodes-allocate.h](https://github.com/hanatos/vkdt/blob/master/src/pipe/graph-run-nodes-allocate.h)（arena/别名、`VK_EXT_memory_budget` 检查）。
- **MoltenVK** 是 Apple Metal 之上的 Vulkan Portability 实现，[LICENSE](https://github.com/KhronosGroup/MoltenVK/blob/main/LICENSE) 为 Apache-2.0；
  其 [README](https://github.com/KhronosGroup/MoltenVK/blob/main/README.md) 明示目前**并非完全符合 Vulkan 规范**，少数能力只能放弃或降级，限制见其 `MoltenVK_Runtime_UserGuide.md`。
  它只解决“Vulkan 调用落到 Metal”，不提供算法或颜色管线，不能替代设备探测与容差测试。

## 3. 对 CaptRAW 自研内核的落地建议

### 3.1 首个 Vulkan 后端的边界与能力探测

- **构建锁定**：固定 Vulkan-Headers 与 SPIR-V 编译器版本/参数（建议固定 `glslc --target-env=vulkan1.1 -O` 或经评审的等价命令）、把编译产物 SPIR-V 以内容哈希嵌入或随 manifest 锁定，运行时不编译 GLSL；
  loader 仅运行时动态加载（macOS 优先随包的 `libMoltenVK.dylib`，Windows `vulkan-1.dll`，Linux `libvulkan.so.1`），保留显式 override 路径用于测试。
  映射到 `captraw.lock.json`/模块 manifest 时记录编译器、SPIR-V 哈希、ABI 版本。
- **最小设备要求**：Vulkan 1.1 实例与设备、compute 队列、离线生成的 SPIR-V 仅用存储缓冲（flat SSBO）与 push constants；
  软件设备默认拒绝。
  不要假设 `VK_KHR_push_descriptor`、`VK_EXT_memory_budget`、subgroup 算术或浮点原子一定存在，按 `Caps` 分支或直接不启用依赖它们的算子。
- **启动/首次使用探测清单**（建议输出结构化 `BackendCaps` 并进日志/测试报告）：
  - 实例：loader 路径、API 版本、`VK_KHR_portability_enumeration` 是否需要、是否 MoltenVK/portability subset；
  - 设备：名称、类型（区分统一内存/离散）、vendor/device/driver 版本、`pipelineCacheUUID`、compute 队列族；
  - 限额：`maxStorageBufferRange`（规范地板 128 MiB）、`maxStorageBufferRange` 对应单 buffer 上限、`maxPushConstantsSize`、`maxComputeSharedMemorySize`、`maxComputeWorkGroupSize/Count/Invocations`、`maxMemoryAllocationCount`、`minStorageBufferOffsetAlignment`、`nonCoherentAtomSize`、`bufferImageGranularity`；
  - 内存：各 heap 的 `size`/`budget`/`usage`（若可用）、device-local/host-visible/host-coherent/host-cached 类型、是否统一内存；
  再结合宿主机可用 RAM 推导预算（高/低水位与安全余量）；
  - 可选能力：timestamp 与 `timestampPeriod`、subgroup、`VK_KHR_push_descriptor`、`VK_EXT_memory_budget`、host external memory、validation layer 是否可用（MoltenVK 直载时不可用，必须用独立 smoke/回归补足）。
- **后端接口**：返回显式结果（完成/不支持/资源不足/设备丢失/取消），算子仍声明“输出矩形→输入矩形/halo/精度/是否逐像素/是否依赖全图统计/取消点”。
  设备丢失与 OOM 是状态，不是异常。

### 3.2 先试点的 3 组算子

| 优先级 | 算子组 | 为什么先做 | 主要风险/界限 |
|---|---|---|---|
| **P1** | **逐像素色彩/曲线**：白平衡增益/矩阵、曝光、RGB 曲线/参数曲线、3D LUT、HSL 类逐像素变换 | 一对一像素映射，无 halo、无全局统计，最容易定义 CPU 参照与容差；任意长链可融合成一次上传→多次 dispatch→一次读回，最适合先验证 `GPU 常驻链` 是否跨过 1.5× 门槛；ART 在该 pin 已移除曝光/饱和度/tone equalizer 等曾有的独立 GPU 路径，正好由自研内核按常驻链重做，避免重复其逐工具往返的失败模式 | 纯访存受限，单算子离散 GPU 上可能因上传/读回反而慢；需测预览 fit、100% ROI 与导出三种长度；曲线/LUT 的 LUT 上传与边界外插、NaN/>1 HDR 值必须与 CPU 同语义；首版不做直方图/自动分析（需全局归约） |
| **P2** | **引导滤波/局部蒙版**：盒式均值（横/纵 pass）、guided filter 的 a/b 均值与合并、遮罩双线性缩放/羽化/重采样 | ART 已有经实测的 `gf_pass1..4`/`mask_guided_combine`、`mask_rescale_bilinear` 路径可作 shader 参考；固定半径的局部窗口适合 GPU；局部蒙版是 CaptRAW 编辑核心且与显示分辨率/ROI 强相关，常驻收益明显 | 半径/粗网格由全图尺寸决定，分块必须带 `TileFrame` 与足够 halo，否则块边界可见；遮罩语义有符号背景 0.5、图外为 0、蒙版几何与逆变换需由 CPU 规范实现判等；先做单层 guided filter 与缩放，不把整套蒙版图一次性搬上 GPU |
| **P3** | **降噪**：NL-means、小波收缩/平滑，含噪声估计与最终平滑 | CPU 基线耗时最大，最可能达到 ≥1.5×；ART 与 darktable 都把降噪/去噪作为 GPU 重点；可在 P1/P2 建好常驻链、预算、tiling 与回退后再接入，风险可控 | 最复杂：依赖全图统计（MAD/直方图/噪声剖面）、多阶段 `phases`、大 scratch（ART 文档提到降噪约 8 组 band）、超大 halo；tile 可能比 CPU 更慢；部分浮点原子归约非确定。首版只选局部性最强的 NL-means/final smoothing 作试点，自动参数分析和小波全链后置 |

- 暂不优先：去马赛克/RAW 解码（LibRaw 边界与逐位兼容要求高、采样模式复杂）、镜头/透视几何变换（不规则重采样、与几何元数据强耦合）、修复/补洞（稀疏/迭代）、3D LUT 之外的全局直方图/自动曝光分析（需回读或跨 stage 同步）。
  这些不是永远不上 GPU，而是不应占用首批试点。

### 3.3 GPU 常驻链的输入输出布局与读回点

- **统一像素块**：链内统一为 float32 线性工作空间（建议 planar RGB 或 16 字节对齐的通道包；
  若引入 fp16 必须单独设精度门限）；每块附带 `width/height/stride/format/colorspace` 与有效 ROI。
  行跨度按 `minStorageBufferOffsetAlignment`/16 字节对齐，整块按 256 字节/对齐要求分配；
  tile 缓冲区存“padded ROI + halo”，shader 只用 flat SSBO（避开 image/sampler 特性矩阵）。
- **常驻与 ping-pong**：Core 先把同一 generation 的算子编译成区域计划；
  连续可 GPU 执行的节点共享同一对/多块显存缓冲，仅在需要时 ping-pong，不逐算子分配新 `VkImage`/`VkBuffer`。
  scratch 走按线程/会话的池，长期缓存用统一 `BufferStore` 预算记账（热层显存、取消/关闭即回收）。
- **只在三处读回**：① 链尾生成显示帧/导出结果时读回最终画面一次；
  ② 下一节点是未移植 CPU 算子，必须交还 CPU 平面；
  ③ 小体量控制数据（直方图、归约最大值、参数摘要等），应尽量在 GPU 归约后只读回几十字节，绝不把整帧读回 CPU 再上传。
  GPU 为权威时 CPU 侧旧平面标脏（调试期可用毒值），禁止把“CPU 侧恰好还留着旧数据”当正确性依据。
- **与现有协议的关系**：显示/导出仍按 [ARCHITECTURE.md](ARCHITECTURE.md) 的 FrameLease/缓存文件契约交付最终帧；
  GPU 常驻只发生在 Core–Libs 内部的缓冲层，JSON 协议绝不携带像素。
  v1 阶段不要把 vkdt 式 GPU 显示纹理当默认传输，除非 trace 证明文件搬运是端到端瓶颈。

### 3.4 CPU 回退契约

- **计划时拒绝**：loader/实例/设备不可用、被禁用、软件设备、缺 shader、能力不满足（workgroup/push constant/内存类型）、图像超出预算或预计 tiling 成本过高 → 计划直接选 CPU，不创建输出或只做只读探测。
- **执行时失败**：上传失败、分配失败、shader/pipeline 创建失败、dispatch/提交失败、fence 超时、设备丢失/走失 → 丢弃该链所有 GPU 中间与输出，**不提交部分结果**；
  从 CPU 规范输入重算整个 generation（或已由 Core 决定的等价安全边界），并将错误/原因写入诊断。
  设备丢失锁存到进程/上下文重建，不能每帧重试死设备。
- **取消/generation**：取消或更新的 generation 到达时，已提交 GPU 工作可继续跑完但结果必须被丢弃；
  禁止发布比已接受 generation 更旧的结果。
  切换 CPU 重算期间不得占用已回收的 BufferStore 槽位或 FrameLease。
- **预算**：提交前按“输入+ping-pong+scratch+staging+余量”估算峰值；
  不依赖驱动 overcommit 成功（参考 vkdt 的 `heapBudget` 检查与 ART 分配失败即 decline）；
  统一内存设备与 CPU 争用同一物理内存，安全余量应比离散设备更保守。

### 3.5 何时不应上 GPU

- 设备是软件光栅器/CPU Vulkan；无 loader、无 compute 队列或设备被禁用；`off` 模式。
- 工作量太小（缩略图、极小 ROI、单次逐像素轻算子），上传/提交/读回固定开销大于计算；
  或链只在 GPU 上停留一个轻算子且需两次往返。
- 显存/统一内存预算不足、需要重度 tiling 才放得下（ART 实测小波 tiling 3 阶段全超成本；
  darktable 也承认重度 tiling 常不如 CPU 整图）；或算子需要不支持的全局统计/原子/精度。
- 首次冷启动 shader/pipeline 编译（尤其 MoltenVK 还要 SPIR-V→MSL 翻译）会破坏交互延迟的路径，应先用缓存/预热或让 CPU 服务首帧。
- 实测未过本机容差或 <1.5× 的算子/设备档位；
  `auto` 只在通过后默认启用，未通过保持 opt-in（`off`/显式实验开关）。
  `required` 建议用于验收/诊断并要求显式报错而非静默降级；该语义待产品确认。

## 4. 可测验收矩阵（提案，尚未执行）与风险

### 4.1 验收矩阵

| 类别 | 测试方法 | 初始门槛（**待批准，非实测结论**） |
|---|---|---|
| 像素容差（同硬件 CPU vs GPU） | 固定 fixture（含 45MP、高光/深阴影、NaN/Inf 边界、遮罩边缘、8-bit sRGB 与 16-bit 输出），GPU 链 vs 强制 CPU 规范实现，同一输入/参数/输出尺寸 | 16-bit 输出：逐通道最大绝对差 ≤1 码值，且 >1 码值像素数为 0；8-bit sRGB：编码后逐像素一致（若实测浮点舍入导致偶发 1 码值，须书面批准放宽并记录占比）；float 中间缓存：归一化最大绝对误差 ≤ 2e-5（约 1 LSB@16-bit），HDR>1 相对误差另列；NaN/Inf 位置与比较语义一致；不接受“只测平均误差” |
| 性能门槛 | 同一机器、同一构建、同一 fixture/分辨率/线程设置，GPU 链 vs 强制 CPU 路径；端到端从请求提交到帧可用，含上传、dispatch、提交等待、读回；预热后重复 ≥20 次取 P50/P95，冷启动单列 | 每个目标试点算子组在目标设备档位端到端 **≥1.5×**（P50 与 P95 均需达到；未达到则该设备档不启用 `auto`）；冷启动首次编译时间单列并设交互上限；同时记录 `submit_wall_ms` 与 `device_ms`，不得把设备时间冒充端到端时间 |
| 预算/资源 | 在固定显存预算下跑 45MP/100MP 预览 fit、100% ROI、导出、取消、连续 100 次滑杆更新；注入分配失败 | 峰值显存不超预算与安全余量；取消/关闭/切图后存活分配与租约回零；连续更新无逐帧增长；OOM 后自动回 CPU 且不出半帧 |
| 回退与故障 | 逐项注入：无 loader、无设备、仅软件设备、缺 shader/编译失败、pipeline/descriptor 创建失败、fence 超时、device lost、非 Coherent 内存、离散 staging（强制走 staging） | 每种故障均产生完整 CPU 结果或明确终态错误；不崩溃、不死锁、不提交部分帧；device lost 后不再反复重试；故障后下一 generation 可正常编辑 |
| 兼容性矩阵 | 至少覆盖 macOS Apple Silicon（MoltenVK，随包 dylib）、Windows 原生 Vulkan 的离散 NVIDIA/AMD 与核显；有条件的 Intel Mac/Linux 另记；记录 OS、驱动版本、MoltenVK 版本、设备名、预算档 | 每个声明支持的档位通过容差、性能、回退三组；未覆盖的设备档默认 `off`/实验；MoltenVK 直载无法用 validation layer，另设 smoke + 结果对比回归 |
| 构建与 shader 锁定 | 固定编译器版本与参数重建两次，比对 SPIR-V/内嵌字节哈希；校验 manifest/lock 不匹配即拒绝加载；验证 pipeline cache UUID 不匹配/损坏时重建 | 重建产物哈希稳定；lock/ABI 不匹配启动即报错不静默回退；pipeline cache 不喂给不同设备/驱动；无运行时 GLSL 源码编译 |

### 4.2 风险与未决事项

- **显存/内存预算**：45MP（8256×5504）单张 float32 三通道约 520 MiB，单平面约 173 MiB，已超过 Vulkan 规范地板的 `maxStorageBufferRange` 128 MiB，因此低端/规范地板设备上 45MP 整图必然 tile 或退回 CPU；
  再加上 ping-pong/scratch/staging，峰值可能是图像的数倍。必须按实测峰值做预算，不可只数输入输出两块。
- **设备丢失/超时/TDR**：ART 用 10 s fence 超时并把超时等同 device lost，且之后锁存回退、故意泄漏句柄；
  Windows TDR 与长 dispatch（降噪/小波）风险更高。
  需要短 dispatch 上限、取消点与超时注入测试，并决定是否做上下文重建；
  未测之前不要把 ART 的“泄漏句柄”做法当默认设计。
- **驱动兼容**：MoltenVK 不完全符合 Vulkan 且存在 portability 枚举兼容分支；其验证层不可用；
  Windows/Linux ICD 对 descriptor、push constant、内存类型和 barrier 行为有差异。
  ART 文档记录的“binding 顺序/编号写错导致数轮后 device lost”“shared shader push constant 漏改不报错”都是真实排障成本，须用生成式绑定校验与 CI 回归覆盖。
- **数值非确定性**：ART 明确 GPU 结果逐次运行不一定位级一致；不同硬件浮点收缩/FMA/原子顺序不同。
  CPU 必须是唯一规范参考，GPU 候选需要容差而不是 bit-exact 期待；
  `fast mode`/快速数学若启用必须显式 opt-in 并单列质量损失。
- **tiling 与全局统计**：halo 尺寸按算子半径/分解级数计算，不能统一 hardcode；
  依赖全图采样的算子必须携带 `TileFrame`。
  重 tile 可能倒亏（ART 实测小波多数回 CPU），应先实现成本估算与 CPU 拒绝，再考虑多阶段 tile。
- **许可与来源**：ART GPU 文件为 GPL-3.0-or-later；darktable 为 GPL-3.0-or-later；
  vkdt 主体 BSD-2-Clause 但含 GPLv3 片段与 LGPLv2 依赖。
  任何引入 shader/代码的路径都必须按 [ARCHITECTURE.md](ARCHITECTURE.md) 和 [THIRD_PARTY.md](../THIRD_PARTY.md) 逐文件登记、保留版权与许可证；
  不得直接引入 darktable/vkdt/ART 运行时或打包依赖。
  本文的建议均为自研实现方向，除链接引用外未复制任何上游代码。
- **尚未验证的事项**：本文未编译 Vulkan 后端、未在 MoltenVK 或任何 Windows GPU 上运行、未测任何加速比、未确认 CaptRAW 的 GPU shader 工具链（glslc/头文件/MoltenVK 打包）在当前环境可用、未批准 4.1 的任何门槛。
  下一阶段应先做最小 capability probe + 强制 CPU 对照 harness，再按 P1→P2→P3 逐组实测。

## 5. 后续实测：capability probe（2026-12-20 Round41）

> 以下为本文件写作后的实际进展；原始调研正文保留为历史建议。

- 新增 `lib/tools/vulkan_caps_probe.cpp` / CMake 目标 `captraw_vulkan_caps_probe`（不链接 Vulkan loader、不依赖 SDK 头文件；运行时动态打开 `vulkan-1.dll` / `libvulkan.so.1` / MoltenVK，仅解析 6 个核心入口加可选 `vkEnumerateInstanceVersion`）。小 ABI 结构以官方 Vulkan-Headers 1.4.341 校验：`VkApplicationInfo` 48、`VkInstanceCreateInfo` 64、`VkPhysicalDeviceProperties` 824、`VkQueueFamilyProperties` 24、`VkPhysicalDeviceMemoryProperties` 520 字节；64 位宿主 `static_assert`。
- 功能：创建 Vulkan 1.1 实例（无 layer/extension），枚举物理设备，读取设备名/类型/API/driver/vendor/device、队列族 compute 位、memory type/heap；根据类型 CPU 或名称 llvmpipe/lavapipe/swiftshader 标记 `software`，只有非软件设备 `hardwareEligible`；`--json` 输出机器可读结构，`--require-hardware` 无硬件合格设备时退出 5，`--help` 退出 0、参数错误退出 2。无 loader 退出 3、实例/枚举失败退出 4。
- 验证：
  - Windows MSVC 14.44 构建 0 warnings；本机无 Vulkan loader，`--help`/坏参数/无 loader 分别退出 0/2/3，未伪报 GPU。
  - WSL2 Ubuntu GCC 15 临时构建 0 warnings；运行 `libvulkan1` + Mesa lavapipe：loader `libvulkan.so.1` API 1.4.341，1 个设备 `llvmpipe (LLVM 21.1.8, 256 bits)`，type CPU，设备 API 1.4.335 / driver 26.0.3，vendor 0x10005，1 个队列族 flags=0xf count=1 compute=true，1 个 heap 4,103,970,816 字节 deviceLocal，1 个 memory type flags=0xf（deviceLocal/hostVisible/hostCoherent/hostCached）。text 与 `--json` 输出一致且 stderr 空；`--require-hardware` 退出 5，正确拒绝软件设备。
- 边界：这只是设备枚举/能力探针，**不是 compute 后端**，没有创建逻辑/计算设备、队列、buffer、descriptor、shader 或 pipeline，没有 GPU 与 CPU 像素对照、延迟/吞吐测量，不能作为 4.1 门槛或“已启用 GPU”的证据。当前环境无硬件 Vulkan 设备、无 Windows Vulkan loader、无系统 glslc/Vulkan 头文件；后续若推进 P1 compute 试点需固定头文件/SPIR-V 工具版本，在真实硬件设备上测 P50/P95 端到端 ≥1.5× 门槛，并保留软件设备拒绝与 CPU 回退。

### 5.1 曝光 compute 功能 pilot 实测（2026-12-20 Round42）

- 新增条件构建目标 `captraw_vulkan_exposure_pilot`（`lib/tools/vulkan_exposure_pilot.cpp`，仅 `find_path(vulkan/vulkan.h)` 成功时构建；`lib/tools/vulkan_exposure.comp` 经 glslangValidator 16.2.0 `-V --target-env vulkan1.1` 离线生成 `lib/tools/vulkan_exposure_spv.hpp`，305 words/1220 字节，SHA-256 `f38eaf59b6f425988727ec09a21c1e73b5fb2035aacb7f5b4651637883d315bd`）。不链接 loader，使用动态函数指针。
- 实际链路：Vulkan 1.1 instance → 枚举/选择 compute 设备（软件设备默认拒绝，`--allow-software` 显式打开）→ 逻辑设备+queue → host-coherent storage buffer（4096 float）→ descriptor set layout/pool/update → push constant + pipeline layout → shader module + compute pipeline → command pool/buffer → HOST→COMPUTE 与 COMPUTE→HOST memory barriers → dispatch 64 groups → fence wait（5 s）→ mapped readback → CPU float 逐元素对比（容差 1e-6）→ 全对象清理。
- WSL GCC 15（临时解包官方头，未系统安装）构建 0 warnings。默认运行返回 5（仅软件设备），`--allow-software` 在 lavapipe `llvmpipe (LLVM 21.1.8, 256 bits)` 上：`elements=4096 factor=0.75 mismatches=0 maxAbsError=0 submitWaitMs≈14.99`（一次首跑；随后 JSON 运行约 0.9326 ms），`result=PASS`、stderr 空、JSON 字段一致。0.93/15 ms 仅为单次功能试跑记录，不是重复基准、不是吞吐或 1.5× 证据。
- Windows 默认构建未找到 `vulkan/vulkan.h`，明确跳过该目标；当时默认 Lib 构建与 CTest 仍 15/15（Round46 新增 blackwhite 切片后为 16/16）。未在 MSVC 编译该可选目标，未在真实硬件 GPU 运行。
- 结论：这是 **Vulkan compute 功能 pilot**（P1 方向的最小单 shader 验证），不是产品 Vulkan 后端；尚未实现 device-local/staging 优化、多算子融合、pipeline 缓存、tiling/预算/超时/取消/device-lost 恢复或 CPU↔GPU 常驻链。4.1 的性能（P50/P95 ≥1.5×）、内存预算、故障注入与硬件设备档位门槛仍全部未验证，不能在 `auto` 中启用。
- **Round44 基准/门槛实测（2026-12-20）**：pilot 新增 `--elements N`（1..16,777,216）、`--iterations N`（1..200）、`--require-threshold`（至少 20 样本，P50 与 P95 加速比均 ≥1.5×，否则退出 8）。计时为 pilot harness：GPU 端到端样本覆盖 `vkResetFences`→相干映射内存上传→`vkQueueSubmit`→`vkWaitForFences` 完成（校验在计时外），CPU 为连续数组逐 float 乘法循环（输出计时后回读校验，编译器可向量化）；这不等价产品完整色彩链或真实帧端到端，也不能用作 `auto` 切换证据。WSL GCC 15 lavapipe（临时官方头，构建 0 warnings）复测：功能默认 4096 floats 1 样本 PASS/0 mismatch；`--iterations 19 --require-threshold` 与 `--elements 0` 退出 2。
- 基准运行 1,048,576 floats、21 样本、`--require-threshold`：文本档 CPU P50 `0.455698 ms` / P95 `0.759135 ms`，GPU P50 `0.763886 ms` / P95 `1.03839 ms`，speedupP50 `0.596552` / speedupP95 `0.731069`，`thresholdPassed=false`、退出 **8**；紧随 JSON 档 CPU P50 `0.406838 ms` / P95 `0.509756 ms`，GPU P50 `0.752721 ms` / P95 `0.7942 ms`，speedupP50 `0.54049` / speedupP95 `0.641848`，0 mismatch、退出 **8**。软件 lavapipe 上 P50/P95 都未达 1.5×（实际低于 1×），门槛拒绝符合预期；两次样本有波动，不把该数据当硬件基准或稳定性能结论。真实硬件 GPU、硬件门槛、生产后端工程与故障/内存验收仍 pending。
- **Round67 Windows Vulkan 可用性复查（2026-12-20）**：重建并运行 `captraw_vulkan_caps_probe.exe`（MSVC 14.44，0 warnings）仍退出 **3**：`vulkan-1.dll` 未找到。同期资源探针 DXGI 可枚举 `NVIDIA GeForce GTX 1070`（vendor 4318/device 7041，详见 Round62 记录），但该适配器在当前环境未暴露 Vulkan loader，因此仍不能进行 Windows 硬件 Vulkan compute/性能门槛验证；无新增着色器、驱动或硬件性能结论。


## 6. 2026-12-20 本机 GTX 1070 硬件实测（Round98）

- 驱动包 `C:/Windows/System32/DriverStore/FileRepository/nv_dispi.inf_amd64_58519edca6172ba9` 自带 `vulkan-1-x64.dll`、`nv-vk64.json` 与 `vulkaninfo-x64.exe`，但系统目录/注册表未注册；无需安装 SDK 即可用**进程级显式 loader + ICD**验证。
- `captraw_vulkan_caps_probe --require-hardware --json --loader <DriverStore>/vulkan-1-x64.dll`（环境 `VK_DRIVER_FILES=<DriverStore>/nv-vk64.json`）：rc0，`present=true`，physicalDeviceCount=1，`NVIDIA GeForce GTX 1070`，DiscreteGpu，software=false，hardwareEligible=true，device API **1.4.312**，vendor 4318/device 7041，含 compute queue family，显存堆 **8,458,862,592** bytes。
- 临时取固定官方 Khronos Vulkan-Headers `v1.4.341`（归档 SHA256 `8876aad926b2e72bdefddc34885472d5332e2d20aa3ed57313466f0bc982cf3f`）编译 `captraw_vulkan_exposure_pilot`；修复 Windows min/max 宏冲突（`(std::max)`）并新增显式 `--loader`、`--stages N`（单次上传/提交内连续 N 次 compute dispatch、阶段间 compute barrier、一次读回；CPU 同 float 顺序重复 N 次）。
- 真实硬件 Vulkan 结果（1,048,576 floats，factor 0.75，21 samples，`--require-threshold`，NVIDIA 驱动包 loader/ICD 环境）：

| stages | mismatches / maxAbsError | CPU P50/P95 ms | GPU P50/P95 ms | speedup P50/P95 | threshold |
|---:|---|---:|---:|---:|---|
| 1 | 0 / 0 | 0.5185 / 0.6319 | 0.8305 / 0.9434 | 0.6243× / 0.6698× | 失败 exit8 |
| 4 | 0 / 0 | 0.7514 / 1.0413 | 1.9883 / 2.5626 | 0.3779× / 0.4063× | 失败 exit8 |
| 8 | 0 / 0 | 0.9392 / 1.1081 | 3.5143 / 3.6774 | 0.2673× / 0.3013× | 失败 exit8 |
| 16 | 0 / 0 | 1.7644 / 2.6327 | 6.7607 / 7.6746 | 0.2610× / 0.3430× | 失败 exit8 |

- 首次单阶段独立运行（相同 1M/21）GPU P50/P95 0.858/1.093ms、CPU 0.458/0.581ms、speedup 0.534×/0.531×、exit8；不同次运行波动但结论一致。4096/5 功能样本 0 mismatch。
- 结论：**硬件 Vulkan 路径已真实打通且像素完全一致**，但简单曝光/乘法是带宽与提交开销主导演算，在当前 host-coherent 单 buffer pilot 上未达到 1.5×；多 stages 在旧卡上反而更低。不得将此路径启用默认 GPU。下一步如需真实加速，应针对算术更重的真实算子（曲线/查表/饱和度/滤波）与 device-local staging/批处理测量，或实现 D3D11 compute 后备；本轮没有生产 GPU 后端、没有硬件达标门槛。临时下载/Headers/构建/驱动 DLL 副本均已删除，驱动 DLL 未进仓库。


## 7. Round100：D3D11 Compute 饱和度/自然饱和度重算子突破

- 新 `lib/tools/d3d11_saturation_pilot.cpp` + CMake WIN32 target `captraw_d3d11_saturation_pilot`（链接 captraw_saturation/d3d11/d3dcompiler/dxgi）；D3D11 hardware device FL11.0，运行期 D3DCompile `cs_5_0`，CPU 规范调用 captraw::sat::apply(sat+50,vib+20,默认sRGB亮度行)，GPU 同公式 float32 `pow`、caption noise 下界1/65536，输入/输出 StructuredBuffer+staging。
- GTX 1070 实测 1M pixels/21 样本：**mismatches=0、maxAbsoluteError=0.0234375（容差0.25）、thresholdPassed=true、exit0**；CPU P50/P95 **30.9175/43.8055 ms**，GPU **1.6389/1.7534 ms**，speedup P50 **18.8648×**/P95 **24.9832×**，requiredSpeedup1.5。4096×5 smoke：0 mismatch/maxAbs 0.015625、speedup1.641×/1.323×（不达门槛但仅smoke）。
- 结论：此 GTX1070（Pascal）上，**D3D11 Compute 对算术密集型真实像素算子是有效加速路径**；它不依赖缺失的 Vulkan loader/注册或 CUDA/OpenCL。当前仍为 opt-in pilot：未实现通用生产后端、多算子驻留链调度/缓存、取消/超时/设备丢失、预算、模块 ABI/backend enum、跨厂商硬件与端到端上传读回产品路径验收，不得据此启用默认 GPU。Vulkan 曝光 pilot 的通过硬件枚举/0 mismatch/不达门槛证据仍保留作对照。


## 8. Goal Round28：D3D11 持久 Session 与端到端吞吐

- 新增 `captraw_d3d11` Session/SessionOptions API 与显式显存预算；`captraw_d3d11_session_bench` 测量每次调用上传+compute+读回，而非只测常驻缓冲区域。真实 GTX1070、1,048,576 pixels/21样本、连续3次 `--require-threshold` 均通过：0 mismatch/maxAbs0.0234375；CPU P50/P95 29.53/30.30ms、29.63/34.63ms、29.62/30.69ms；GPU 7.85/8.42ms、8.30/9.31ms、8.31/10.95ms；speedup P50 **3.76×/3.57×/3.56×**、P95 **3.60×/3.72×/2.80×**（门槛1.5×）。常驻 pilot 16–19× 对照显示上传/读回占主要耗时；当前仍为单算子会话 gate，未接产品Shell/多算子链/预算压力与跨硬件。


## 9. D3D11 饱和度按需模块（DSO）与边界

- WIN32 新增 `captraw_saturation_d3d11_module.dll`（模块 identity `captraw.modules.saturation.d3d11` v1，operator `captraw.saturation` 声明 `CAPTRAW_BACKEND_D3D11`/flag）。ROI RGB32F（stride/padding）→互斥保护单例持久Session→成功才写回；支持0字节位精确identity（含非有限）、8字节与默认sRGB行20字节参数，自定义亮度行/非有限/取消/非法参数不写输出。
- 真实硬件 `captraw_d3d11_saturation_module_hardware`：**1585 checks / 0 failures**；全量ON CTest **22/22**（4个硬件门+18常规）、MSVC `/W4` 0 warnings，CHECK总数 **79,304**。
- 卸载边界：D3D11 COM资源不能在 `FreeLibrary` loader lock 的静态析构释放（实测挂起）；当前会话有意进程生命周期保留，重复load/unload每副本保留一个GPU会话直到进程退出，无ABI shutdown hook。该模块仍为opt-in单算子DSO，不自动选择/不启默认，未接Shell/多算子链/预算压力/跨硬件产品验收。


## 10. 模块卸载生命周期与重载验证（Round29）

- module loader新增可选 `captraw_module_shutdown_v1`：`captraw_module_unload` 在FreeLibrary/dlclose前调用；旧模块无符号兼容。D3D11 DSO导出shutdown，锁内释放Session与heap SharedGpu，解决Round28记录的每load/unload保留设备问题。模块smoke完成两次load/execute/unload（起新Session）**1591 checks/0fail**。
- Windows默认18/18、ON22/22（含4硬件门）、WSL19/19，全部0 warnings；ON曾因外部进程占用GPU97%使性能门失败（0mismatch），GPU恢复0%后重跑22/22通过。未放宽1.5×门槛。DSO仍单算子opt-in，未做Shell/多算子链/跨硬件总验收。


## 11. 自定义亮度行完整对齐（Round30）

- `captraw::d3d11::saturationSessionRow` 与 `captraw_d3d11` shader支持显式有限luminanceRow[3]（constant buffer32B）；8字节参数/旧API仍默认sRGB行。D3D11饱和度DSO的20字节参数现支持任意有限行，与CPU `sat::apply`同式；非有限行仍拒绝且不写输出。provider smoke覆盖 {0,1,0}/sat-100灰度与NaN行拒绝；模块smoke逐像素对照CPU自定义行，通过 **1966 checks/0fail**。Windows ON全量22/22、0warnings；WSL19/19、0warnings；显式CHECK总79,685。仍单算子opt-in DSO，无默认启用/多算子链/Shell/跨硬件产品验收。


## 12. 第二 D3D11 算子：线性曝光（新 Goal Round3）

- 相同持久Session/device/context/buffers/capacity新增 exposure shader（RGB×gain），provider API `exposureSession/exposureRgbaf32Ex/exposureRgbaf32`；ev∈[-16,16]，gain按double exp2后float化，alpha保留，RGB非有限值按乘法语义不拒绝，预算与取消/超时边界继续复用。
- WIN32 DSO `captraw_exposure_d3d11_module`（module `captraw.modules.exposure.d3d11` v1、operator `captraw.exposure` backend D3D11）支持0字节/EV0位恒等与4字节合法EV，ROI/stride/padding/in-place/取消语义对齐CPU；整数EV精确、分数EV 8eps相对容差。
- 真实GTX1070测试：exposure module smoke **2338 checks/0fail**、MSVC ON全量23/23（5个D3D11硬件门+18常规）0warnings、WSL非Windows19/19 0warnings；CHECK总82,023。尚未做exposure吞吐门槛、双算子常驻dispatch链或默认启用；当前仍是opt-in算子集合/实验后端。


## 13. 常驻双算子链 saturation → exposure（新 Goal Round4）

- 同一持久D3D11 Session新增中间GPU buffer/UAV、saturation输出SRV、独立exposure常量缓冲与 `saturationExposureSession`：一次输入上传→saturation dispatch写output→exposure dispatch从output读并写mid→一次copy/readback。取消/超时边界与不写部分输出继承单算子；显式亮度行与EV均须有限/范围合法。
- 真实GTX1070 1M/21连续3次：0 mismatch/maxAbsError0.046875；CPU P50/P95与GPU P50/P95分别：42.55/49.61ms vs10.45/16.15ms（speedup P504.072×/P953.072×）、31.35/109.14ms vs10.36/16.32ms（3.026×/6.688×）、30.86/36.98ms vs9.92/12.24ms（3.111×/3.021×），三次均过1.5×。Windows ON全量24/24 0warnings、WSL19/19 0warnings。
- 对比：saturation单算子端到端GPU约7.85–8.31ms P50，双算子约9.9–10.45ms，增加约2ms；仍为显式opt-in链，不自动选择算子/默认切后端，未验证更多算子图、设备丢失回退或跨厂商硬件。


## 14. 设备丢失识别与 CPU 回退 API（新 Goal Round7）

- `captraw::d3d11::Status::DeviceLost=9`；Session入口/Map失败查询`GetDeviceRemovedReason`并标记lost。`saturationRgbaf32WithFallback`/`exposureRgbaf32WithFallback`尝试GPU，恢复类错误回退到CPU暂存结果后一次提交；取消/超时/invalid不回退。WSL stub以UnsupportedPlatform真实走CPU路径，与CPU apply/×2位级一致；Windows GTX1070 auto GPU成功usedGpu=true，Win ON24/24 0warnings、WSL19/19。未向运行中D3D11设备注入真实DEVICE_REMOVED，也未把回退接到产品自动backend选择。


## 15. 双算子链 CPU 回退与远端 Lib 矩阵（新 Goal Round8）

- `saturationExposureWithFallback` 沿用GPU成功usedGpu=true/恢复类错误CPU暂存回退/invalid与取消不回退语义；CPU顺序为sat::apply(settings,row)后double exp2(ev)转float，一次memcpy提交。Windows GTX1070验证auto GPU链正确，WSL stub验证真实CPU链回退及预取消不写；Win ON24/24 0warnings、WSL19/19 0warnings。远端 captraw-libs run50742158303 的Ubuntu/Windows shared OFF/ON、Ubuntu GCC ASan+UBSan、provenance六个jobs全部success。仍未实际注入D3D设备移除或接入产品自动路由。


## 16. Exposure 单算子负结果（新 Goal Round9）

- GTX1070、Session端到端 `--exposure` 1M/21：0 mismatch/maxAbsError0，CPU P50/P95 3.6453/7.2352ms vs GPU 6.1902/6.5983ms，speedup P50 0.5889×/P95 1.0965×，低于1.5×；4097 smoke正确但GPU 0.5238ms远慢于CPU 0.0096ms。结论：线性曝光乘法在host上传+dispatch+读回下带宽/提交开销主导，不得独立默认上GPU或放宽门槛；它只作为Hadamard/算术重链路中可选第二算子，链测试通过仍需归功于主导算子与常驻中间结果。


## 17. 第三 D3D11 算子：通道混合矩阵 provider（新 Goal Round20）

- 同Session新增chmixer compute shader与64B cbuffer（float4 rows[3]）；`chmixerRgbaf32/chmixerSession`执行row-major有限3×3矩阵RGB混合后逐通道负值clamp至0、无上限、NaN传播、alpha保留，复用设备状态/预算/取消/读回。CPU captraw_chmixer保持矩阵构建唯一权威（RGB/primaries模式），未增加DSO/fallback/性能门。
- 实测：修正HLSL cbuffer数组寄存器步长后，GTX1070 provider smoke（4097像素）矩阵/负值/NaN/alpha/非法矩阵/一次性全通过bad=0 rc0 0warnings。尝试全量ON时nvidia-smi报告外部GPU占用97%，四个性能门失败；不放宽1.5×标准、不把受干扰数据当验收。仅provider正确性完成，未提交全量通过声明。


## 18. D3D11 chmixer 按需 DSO（新 Goal Round21）

- 新增WIN32 DSO `captraw_chmixer_d3d11_module`（id captraw.modules.chmixer.d3d11 v1，operator captraw.chmixer backend D3D11）链接CPU chmixer以沿用0/40/64字节参数解析与primaries/chroma矩阵构建权威；执行走共享Session `chmixerSession`，布局/取消/重载语义同exposure DSO。
- 真实GTX1070 smoke：40字节RGB矩阵混合/负值clamp/padding、0字节identity clamp、非法参数不写、null/卸载重载，37 checks/0fail，MSVC build0warnings；WSL全量19/19 0warnings，总显式CHECK82,060。64字节primaries路径未专项DSO测试；未做chmixer性能门、WithFallback或产品默认选择，外部GPU高占用未重跑全量ON性能门。


## 19. chmixer DSO primaries 与取消补测（新 Goal Round22）

- 真实GTX1070模块smoke扩到53 checks/0fail：新增64字节primaries/chroma参数走CPU权威buildChannelMixerMatrix+GPU矩阵，逐通道与CPU applyChannelMixerRgb误差容限1e-4；非法hue101拒绝；合法40字节payload预取消输出不变。验证了先前未专项覆盖的primaries DSO解码路径与取消边界，build0warnings，总CHECK82,076。未做chmixer性能门/WithFallback/产品默认。


## 20. chmixer CPU 回退入口（新 Goal Round23）

- `chmixerRgbaf32WithFallback`延续GPU优先/恢复类错误CPU暂存回退/invalid与取消不回退契约；CPU调用权威applyChannelMixerRgb，alpha与padding不涉及（一次缓冲RGB）。WSL stub实际走UnsupportedPlatform→CPU回退验证负值clamp/alpha/预取消/NaN矩阵，WSL19/19 0warnings；Windows provider smoke重建运行4097 bad=0 rc0 0warnings。未接入DSO/性能门/产品自动选择。


## 21. chmixer fallback 双路径验证（新 Goal Round24）

- Windows真实GTX1070 provider smoke新增chmixerRgbaf32WithFallback成功路径usedGpu=true且输出与直接GPU一致（含NaN/负clamp/alpha），非法矩阵usedGpu=false不写；叠加WSL CPU回退验证，覆盖GPU优先与CPU回退两端。pixels=4097 bad=0 rc0 0warnings，未做性能/DSO自动回退。


## 22. chmixer DSO 自动回退接线（新 Goal Round25）

- chmixer WIN32模块在共享Session执行遇可恢复错误时，DeviceLost/Error重置Session并转chmixerRgbaf32WithFallback（新会话GPU一次再CPU暂存），其他恢复类直接fallback；非恢复类直接map。正常GPU路径smoke 53checks/0fail 0warnings保持。未注入真实设备丢失/GPU错误验证接线；仍未做性能门或产品默认。


## 23. 常驻链 saturation→chmixer（新 Goal Round26）

- 同Session复用现有资源与Chmixer矩阵shader新增saturationChmixerSession，一次上传/两次dispatch/一次读回；GTX1070 provider smoke 4097正确性：CPU参考(饱和度后applyChannelMixerRgb)容差0.1、alpha精确、非法矩阵不写，bad=0 rc0 0warnings；WSL19/19 0warnings。未做性能门槛、DSO组合或CPU fallback链入口，仍opt-in。


## 24. saturation→chmixer 链式 CPU 回退（新 Goal Round27）

- saturationChmixerWithFallback完成GPU成功usedGpu=true与恢复类错误CPU暂存(sat→matrix)双路径，引用CPU权威。WSL stub真实Unsupported→CPU回退、负clamp/alpha、NaN矩阵invalid验证；Windows GTX1070 provider smoke4097对照CPU参考成功/非法矩阵不写。Win build0warnings、WSL19/19 0warnings，总CHECK82,076，未做性能/故障注入。


## 25. chmixer单算子性能负结果（新 Goal Round31）

- `--chmixer` 1M/21，固定二进分数矩阵CPU applyChannelMixerRgb vs GPU chmixerSession：0 mismatch/maxAbs0；外部GPU约47%负载下CPU P50/P95 3.1509/3.9358ms，GPU 8.3065/12.8758ms，speedup P50 0.3793×/P95 0.3057×，thresholdPassed=false。仅研究模式，不注册为门槛；与exposure一样轻量带宽算子独立上GPU不划算，应作重算术算子链候选。未声称空闲精确性能或通过1.5×。


## 26. saturation→chmixer链式benchmark与98%外部争用（新 Goal Round32）

- `--chain-chmixer` 1M/21：CPU sat+矩阵 vs GPU saturationChmixerSession，0 mismatch/maxAbs0.01171875 ok=true；但nvidia-smi显示外部GPU98%占用，GPU P50/P95 128.5443/144.4887ms、CPU34.1383/94.4037ms，speedup0.2656×/0.6534× thresholdPassed=false。该测量受严重共享抢占，不能据此判断链空闲性能，也不能放宽门槛或声称通过；仅证明模式/正确性并记录争用影响。此前空闲时sat→exposure链三次过1.5×，需GPU空闲再测sat→chmixer正式门槛。


## 27. D3D11 Session 实际内存统计（新 Goal Round33）

- 新查询sessionDeviceBufferBytes/sessionStagingBufferBytes揭示实际驻留：device三结构化buffer+三常量buffer，host staging只读回缓冲；provider smoke精确验证cap65536(3,145,856+1,048,576B)、budget64(3,200+1,024B)、未分配/null0。GTX1070 4097 bad=0 rc0 0warnings，WSL19/19 0warnings。为资源分级提供真实占用数据，未接上层自动预算调度。


## 28. Session 总设备/host内存预算（新 Goal Round34）

- SessionOptions增maxTotalDeviceBytes/maxTotalHostBytes（0禁用额外总量），ensureCapacity按实际device/host公式在分配前检查，超限BudgetExceeded保留既有资源不写输出。GTX1070 provider smoke覆盖cap65536精确总量允许、70000扩容拒绝/旧容量保持/输出不变、初始设备或host过小拒绝，4097 bad=0 rc0 0warnings；WSL19/19。总CHECK82,076。未接上层自动调度。


## 29. Windows全量性能门恢复通过（新 Goal Round35）

- 外部GPU占用降至约36%时重跑Windows MSVC ON全量：**25/25 CTest通过、0 warnings**（含chmixer provider/module、session内存统计与总量预算、fallback断言）。饱和pilot三连：0 mismatch/maxAbs0.0234375，gpu P50 2.48–2.85ms，speedup P50 10.62–12.11×/P95 9.13–9.28× thresholdPassed=true。session saturation三连：0mismatch/maxAbs0.0234375，gpu P50约9.01–9.11ms，speedup P50 3.27–3.31×/P95 3.11–3.13×通过。saturation→exposure常驻链三连：0mismatch/maxAbs0.046875，gpu P50约8.73–8.96ms，speedup P50 3.37–3.44×/P95 3.03–3.15×通过。chmixer单算子/exposure单算子仍仅研究负结果未注册门；新chmixer链benchmark在先前98%争用数据不作本征结论。


## 30. saturation→chmixer正式硬件门槛（新 Goal Round36）

- CTest `captraw_d3d11_chain_chmixer_hardware`正式注册，执行相同4097 odd smoke与三轮1M/21 `--require-threshold`。独立三轮P50 speedup3.351×/3.386×/3.355×、P953.204×/3.355×/3.269×；Windows ON全量26/26、0warnings，其中该gate三轮GPU P50分别为11.6707/13.1109/11.2199ms，speedup P50 2.7935×/2.4911×/2.9790×、P952.3716×/2.5266×/3.6296×，全部0mismatch/maxAbs0.01171875且thresholdPassed=true。与空闲/较低负载下sat→exposure 3.37–3.44×相当，说明重算子主导下第二矩阵算子有常驻链收益；单算子chmixer仍0.38×研究负结果，不应单独上GPU。


## 31. chmixer DSO 布局/重叠/逐行取消验证（新 Goal Round41）

- chmixer module smoke增至137checks/0fail：带stride padding子ROI仅处理输入ROI像素并保持外部sentinel；CPU权威矩阵匹配；in-place；非相同重叠拒绝不改数据；第二行取消不写输出。build0warnings，总CHECK82,160。仅测试覆盖增强，不改算法/性能。


## 32. 扩展测试后的全量26项与链门复测（新 Goal Round42）

- 外部GPU约29%时Windows ON全量 **26/26、0warnings**，包含扩展137-check chmixer module layout/cancel smoke。saturation→chmixer正式门三连：0mismatch/maxAbs0.01171875；GPU P50 9.3614/10.6376/9.5037ms；speedup P50 3.4898×/3.0936×/3.3628×、P95 3.1255×/2.9047×/3.1779×，全部thresholdPassed=true。远端captraw-libs run50753436874六个jobs success，CaptRAW run50753443911三jobs success（隐藏Electron GUI/协议再次success）。


## 33. CPU回退超时边界（新 Goal Round43）

- WSL stub慢取消sleep5ms+timeout1ms覆盖chmixer与saturationChmixer fallback：均Timeout、usedGpu=false、输出保持sentinel；WSL19/19 0warnings。总CHECK82,160。未做真实GPU设备丢失注入或产品默认路由。


## 34. 三算子常驻链 saturation→chmixer→exposure（新 Goal Round44）

- 同Session新midSrv视图，三dispatch链sat.output→chmixer.outputSrv/mid→exposure.midSrv/output，一次输入上传+一次读回，复用cbs/mid无额外显存buffer。GTX1070 provider smoke4097正确性：CPU sat+matrix+×2参考容差0.1、alpha精确、非法EV不写，bad=0 rc0 0warnings；WSL19/19 0warnings。总CHECK82,160；无该三链benchmark/性能门/fallback/DSO。


## 35. 三算子链 CPU 回退（新 Goal Round45）

- saturationChmixerExposureWithFallback完成GPU优先/恢复类错误CPU暂存/取消超时非法不回退；WSL stub真实Unsupported→CPU回退数值位一致/alpha/非法EV不写；Windows GTX1070 provider smoke GPU成功usedGpu=true与CPU参考一致、非法EV不写，4097 bad=0 rc0 0warnings，WSL19/19 0warnings，总CHECK82,160。未接DSO/性能门/产品默认。


## 36. 三算子常驻链 performance gate（新 Goal Round46）

- 新增`--triple-chain` benchmark与正式CTest `captraw_d3d11_triple_chain_hardware`：一次上传三dispatch一次读回（sat→chmixer→exposure），CPU三步参考。独立三连speedup P503.4059×/3.3049×/2.8568×、P952.2208×/3.0034×/3.2508×；Windows ON全量 **27/27 0warnings**，门内三连GPU P50 10.8601/9.5094/9.3639ms、speedup P50 3.3237×/3.7094×/3.7721×、P952.7024×/3.5628×/3.4798×，0mismatch/maxAbs0.0234375全部通过。说明把多个轻量矩阵/曝光算子串在重饱和后常驻可维持约3.3–3.8×P50收益，无需读回中间帧；未做DSO/产品自动图。


## 37. GPU空闲时全量27项复测（新 Goal Round58）

- 查询nvidia-smi GPU利用率0%、1636MiB占用后重跑Windows MSVC ON全量：**27/27、0warnings**。空闲时三道链门槛均显著高于早期共享争用数据：sat→exposure GPU P50 7.8601/7.7476/7.6962ms，speedup P50 3.9312×/3.9967×/4.0197×、P95 3.8790×/3.8043×/3.8605×；sat→chmixer GPU P50 7.8235/7.6630/7.6335ms，speedup P50 4.1894×/4.2829×/4.3270×、P95 4.0447×/4.0706×/4.1212×；三链GPU P50 8.0526/7.9351/7.8114ms，speedup P50 4.3623×/4.4154×/4.4823×、P95 4.0298×/3.7778×/4.2521×。所有轮0mismatch、maxAbs分别0.046875/0.01171875/0.0234375、thresholdPassed=true。未改变算法/门槛；GPU共享负载会影响绝对值但本次仍满足1.5×。


## 38. exposure DSO 重叠/逐行取消覆盖（新 Goal Round60）

- exposure D3D11 module smoke增至2342checks/0fail/0warnings：input/output不共享同data但重叠→InvalidArgument且buffer不变；第二行取消→Cancelled不提交输出。JSON线协议取消仍任务协作式；总显式CHECK82,164。仅测试覆盖未改算法。


## 39. saturation DSO重叠/逐行取消覆盖（新 Goal Round61）

- saturation D3D11模块smoke 1966→1970checks/0fail/0warnings：非相同重叠视图InvalidArgument不写；取消回调第2次调用返回1时Cancelled全sentinel。三D3D11 DSO（saturation/exposure/chmixer）测试覆盖对齐；总显式CHECK82,168。未改算法/默认路由。


## 40. 更新DSO smoke后的空闲全量27项（新 Goal Round62）

- GPU0%时Windows MSVC ON：**27/27、0warnings**，含扩展saturation D3D11 DSO 1970checks/0fail、exposure D3D11 DSO 2342/0、chmixer D3D11 DSO 137/0。三链正式门三轮GPU P50 7.9379/7.9161/7.9826ms，speedup P50 4.4194×/4.4416×/4.3887×、P95 4.4020×/4.0426×/4.2306×，0mismatch/maxAbs0.0234375 thresholdPassed=true。仅测试覆盖增加，未改算法门槛。
