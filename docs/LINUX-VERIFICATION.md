# Linux/WSL2 验证记录（Core 与 Lib）

> 日期：2026-12-20。验证范围仅限本机 WSL2 Ubuntu 上的库级构建、CTest 与传输探针；不包含
> Linux 桌面、Electron、打包、Linux GPU、真实 RAW 解码/渲染或真实 Core 产品进程。

## 环境

- WSL2：`Linux Hexified-Fubuki 6.18.58.1-microsoft-standard-WSL2 x86_64`
- 发行版：Ubuntu（WSL），内存约 3.9 GiB
- 编译器：GCC/G++ `15.2.0`（`Ubuntu 15.2.0-16ubuntu1`）
- 通过 apt 安装：CMake `4.2.3`、Ninja `1.13.2`
- 源码目录只读经 `/mnt/c/Users/He0xD/CodeBank/CaptRAW/{core,lib}`；所有构建在独立 `/tmp`
  目录进行并已清理；未修改仓库之外的构建结果。

## 结果

| 目标 | 配置 | CTest | Checks | Warnings |
|---|---|---|---:|---|
| `core` | `-G Ninja -DCMAKE_BUILD_TYPE=Release`，`--parallel 1` | **22/22** | 17,863 / 0 failures | 0 |
| `lib` | 默认 `BUILD_SHARED_LIBS=OFF`，Release，`--parallel 1` | **18/18** | 77,716 / 0 failures | 0 |
| `lib` | `BUILD_SHARED_LIBS=ON`，Release，`--parallel 1` | **18/18** | 77,716 / 0 failures | 0 |
| `core` | `-fsanitize=address,undefined`，RelWithDebInfo，`--parallel 1` | **22/22** | 17,863 / 0 failures | 0 编译警告 |
| `lib` | `-fsanitize=address,undefined`（Round89 起无 enum 排除），RelWithDebInfo，static OFF / shared ON | **18/18**（两配置） | 77,716 / 0 failures | 0 编译警告 |

### Core 明细（22/22）

memory 2603、resource_budget 69、stream_watermarks 150、lease_table 393、intent_coordinator 698、job_scheduler 137、json_codec 3603、
core_dispatcher 97、json_hardening 40、terminal_codec 4712、terminal_bridge 4059、
core_control_plane 90、scheduler_wiring 210、job_terminal 54、jsonl_transport 99、render_event 705、core_jsonl_connection 144，以及
真实子进程 `captraw_rpc_stdio_probe` 与其 `--simulate-start` 取代事件用例
`captraw_rpc_stdio_probe_supersede`（无 `CAPTRAW_CHECK` 计数）通过。

- GCC 首次暴露测试 `terminal_codec_test.cpp` 中 `parsesAsJson` 的 `json::parse` 返回值被
  `(void)` 丢弃的 `-Wunused-result`；改为接收局部变量后重新从零构建为 0 warnings。
- `terminal_bridge_test.cpp` 的未使用辅助函数已在 Windows Clang 验证中删除。
- `captraw_rpc_stdio_probe` 在 Linux 上真实读取 JSONL 并输出 2 个 LF 行、无 CR；二进制/文本
  行为与 Windows `_O_BINARY` 路径一致。
- 2026-12-20 后续新增的 `BUILD_TESTING` 诊断目标 `captraw_rpc_terminal_probe`（不注册 CTest）
  也在 WSL GCC 15 全新构建成功（0 warnings），Core 仍为 14/14；它的真实终态/租约文件
  端到端验证在本机 Windows MSVC + Node Shell 客户端完成，未做 Linux 端到端运行。
- 2026-12-20 Round50：新增 `JobScheduler` 纯状态机（latest-wins、fit/detail 独立、优先级/FIFO、并发槽位、安全取消点抢占、会话关闭/重开），独立测试 **137 checks**；Core MSVC 与 WSL GCC 均 **15/15、0 warnings**，总 **17,451 checks / 0 failures**。尚未接入 Core RPC/渲染器/租约回收。
- 2026-12-20 Round51：新增 `resource_budget.hpp/cpp` 纯规划器（物理可用 - GPU共享 - Electron RSS - 安全余量，饱和防溢出，按显式百分比取整 budget/high/low）；`captraw_resource_budget_smoke` **69 checks**，并与 BufferStore 高低水位联动；MSVC 与 WSL GCC 均 **16/16、0 warnings**，Core 总 **17,520 checks / 0 failures**。未接入 OS/GPU/Electron 实测采集或真实 Core 调度。
- 2026-12-20 Round52：新增 `captraw_resource_probe` 平台 CLI（Linux 从 `/proc/meminfo`
  读取 `MemTotal`/`MemAvailable`，缺失时回退 `sysinfo`；Windows `GlobalMemoryStatusEx`）；
  WSL GCC 15 目标构建 0 warnings，运行输出 Linux 物理内存并套用显式 GPU 共享/Electron
  RSS/安全余量，JSON 的 budget/high/low 经独立 Python 核对通过；只做物理内存实测，
  GPU/RSS 仍为调用者输入，不是自动采集或真实 Core 集成。
- 2026-12-20 Round56：`CoreRpcDispatcher`/`CoreControlPlane` 原子接入 `JobScheduler`
  （`render.intent` 优先级映射、先调度快照后协调器提交、拒绝恢复快照、会话双写）；
  `captraw_rpc_scheduler_wiring` **206 checks**。MSVC 与 WSL GCC 均 **22/22、0 warnings**，
  Core 总 **17,863 checks / 0 failures**。真实 renderer 执行/取消消费仍未接线。
- 2026-12-20 Round57：`CoreRpcDispatcher` 为真实发生的同流 `Superseded` 取消生成预编码
  `render.superseded` 事件并由 `CoreControlPlane::takeRenderEvents()` 取出；事件入队容量
  在协调器提交前预留，拒绝/回滚无事件；`Preempted` 不发该事件，`jobId` 原型约定为
  `core-job-<调度 id>`。`scheduler_wiring` 70→**206 checks**；MSVC/WSL GCC 均 **22/22、
  0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round58：`CoreJsonlConnection::flushRenderEvents()` 显式排空 Core 生成的
  `render.superseded` 队列并逐行写 LF（失败标志/写出数；不改变 serveNextLine 单行响应）。
  `captraw_rpc_core_jsonl_connection` 65→**91 checks**，真实 JSONL 两代 intent+acquire
  触发并解码校验事件；MSVC/WSL GCC 均 **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round64：`CoreJsonlConnection::serveNextLineAndFlushEvents()` 一步写响应后自动 flush 事件；响应写失败不 flush、事件写失败返回 WriteFailed、eventsWritten 输出写出数。`core_jsonl_connection` 91→**144 checks**（两代 fit 一步输出两响应+一行可解码 render.superseded）；MSVC/WSL GCC **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round65：`CoreControlPlane(maxRunningJobs = 2)` 默认 2 槽位允协议要求的
  fit+detail 并行（0 归一 1）；需单槽抢占/串行测试显式传 1。`scheduler_wiring` 124→
  **206 checks**（默认双槽 fit+detail 同时运行、第三作业 CapacityFull、0→1）；MSVC/WSL
  GCC 全量 **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round66：`.github/workflows/core-rpc.yml` 增加 Node 24.22.2 setup、`packages/contracts/render-v2.ts`/`tests/unit/core-stdio-events.test.mjs` 路径触发，并在 CTest 后定位构建探针、以绝对路径设置 `CAPTRAW_RPC_STDIO_PROBE` 运行 3 个跨语言测试（Windows 用 `cygpath -w`）。本地仅静态检查 YAML/结构（无 tab/CR）与提取 run 块 `bash -n` 通过；**GitHub Actions 远端未执行**，Core CTest/checks 不变 22/22、17,863。
- 2026-12-20 Round67：Windows 重测 Vulkan caps probe 仍无 `vulkan-1.dll`（退出3），未产生硬件 GPU 证据；Core 竞态测试验证运行作业已被请求 Superseded 后渲染先调用 failRenderJob 能完成、事件队列顺序 superseded→error、晚到取消 ack/重复失败 NotFound、新代可启动。`scheduler_wiring` 140→**206 checks**；MSVC/WSL GCC 均 **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round68：`CoreControlPlane::closeSession` 在调度器会话打开且 `closeSession` 返回 `!closed` 时不再关闭协调器，保持两侧一致可重试；新增未知会话/正常幂等/仅调度器外部关闭的控制面关闭用例。`scheduler_wiring` 167→**206 checks**；MSVC/WSL GCC 全量 **22/22、0 warnings**，总 **17,863 checks / 0 failures**。分配失败分支未注入实测。
- 2026-12-20 Round69：新增第 9 ART 切片 `captraw_saturation`（`saturation.hpp/.cpp`，`captraw::sat::apply`：显式工作空间亮度行、ART 0..65535 标度、饱和度/自然饱和度、`2^-16` 噪声阈值/下界与 float 顺序；`std::pow` 替代 `pow_F`，非位精确 ART oracle，无效输入不改输出，不注册 DSO）。`captraw_saturation_smoke` **47 checks**；`docs/ART-IMPORTS.json` 9 imports/18 local/35 upstream，真实固定树 SHA 校验通过，Node art-imports 18/18（有树）。MSVC 静态与 WSL GCC OFF/ON 各 **18/18、0 warnings**，Lib 总 **77,716 checks**。
- 2026-12-20 Round70：第 9 切片 `captraw_saturation` 验证矩阵补齐：Windows MSVC 14.44
  `BUILD_SHARED_LIBS=ON` 全量 **18/18、0 warnings**；Windows Clang-cl 23.1.7 静态全量
  **18/18、0 warnings**（含新静态库与 smoke）；Lib 默认合成总 checks 保持 **77,716**。
  仍无 macOS/实体 Linux GPU/真实 ART 完整渲染 oracle。
- 2026-12-20 Round71：新增第六个可加载模块 `captraw_saturation_module`（`modules/saturation/saturation_module.cpp`，算子 `captraw.saturation`，v1 identity `captraw.modules.saturation`）：链接 `captraw_saturation`，0 字节参数位精确恒等（保留 NaN/Inf 位），8 字节 `saturation,vibrance` 固定 sRGB 亮度行，20 字节追加显式亮度行；非空参数先检查 ROI 全 finite，拒绝错误长度/非有限/错误格式/非原位重叠，支持 padding 保持、原位一致视图与逐行取消。`tests/saturation_module_smoke.cpp` 经真实 `captraw_module_load` 加载运行 **66 checks**。MSVC 静态与 WSL GCC OFF/ON 各 **18/18、0 warnings**，Lib 总 **77,716 checks / 0 failures**（新增 DSO/测试后文件 73、模块 6、测试 21）。
- 2026-12-20 Round72：`operator_family_smoke` 扩为六模块真实链：exposure→chmixer→whitebalance→softlight→tonecurve→saturation（argv 新增 DSO 路径，20 字节参数 saturation+30/vibrance+20/显式亮度行 {0.20,0.70,0.10}），新增 numpy float32 独立预计算 kStage6 容差 0.5、五阶段输出不被后续阶段改写、saturation 首行取消不写、12 字节非法参数拒绝不写。operator family 87→**106 checks**；MSVC 静态与 WSL GCC OFF/ON 各 **18/18、0 warnings**，Lib 总 **77,716 checks / 0 failures**。
- 2026-12-20 Round73：saturation DSO 与六模块链加入后补齐 Windows 验证矩阵：MSVC 14.44 `BUILD_SHARED_LIBS=ON` 全量 **18/18、0 warnings**；Clang-cl 23.1.7 静态 Release 全量 **18/18、0 warnings**（均含真实加载 `captraw_saturation_module` 的 module smoke 与六模块 operator family）；Lib 默认合成总 checks 保持 **77,716**。macOS/真实GPU/真实ART oracle 仍未验证。
- 2026-12-20 Round74：`THIRD_PARTY.md` 新增候选 Core/Lib ART 直接导入记录（链接 ART-IMPORTS manifest/规则、9 imports/18 local/35 upstream、saturation-vibrance）与 DCP-ATTRIBUTION 说明（成工具/160 .dcp 元数据、不嵌入 DCP、非再分发许可裁定、待最终发布审计）；`tests/unit/license.test.mjs` 新增第三方声明链接防回退 test。Node `license.test.mjs` + `art-ui-branding.test.mjs` 共 **6/6 pass**（含许可 SHA/工作区GPL/许可对话框保留）；未改 Core/Lib 测试，Core 22/22 17,863、Lib 18/18 77,716 保持。
- 2026-12-20 Round75：`captraw_rpc_stdio_probe` 增 `--simulate-fail`（与 `--simulate-start` 互斥，同时传退出2）：ResponseWritten 后 acquireNext 并 failRenderJob("diagnostic_error","simulated renderer failure",false)，每次响应后 flush `render.error`。新增 CMake 子进程检查 `captraw_rpc_stdio_probe_fail`（两代fit→4行 LF：resp1/error1/resp2/error2，gen1/2、jobId core-job-1/2、code/message/retryable，无CR/stderr/退出0）；MSVC/WSL GCC 均 **22/22、0 warnings**，checks 仍 **17,863**（探针无 CHECK）。Node `core-stdio-events.test.mjs` 增第4用例：无env 4 skip；真实探针 **4/4 pass**，parseRenderEventV2 校验两 error 字段。
- 2026-12-20 Round76：`captraw_rpc_stdio_probe` 增 `--simulate-terminal`（与 start/fail 三选一互斥，同时传2+ flag 退出2）：响应后 acquireNext 并 completeRenderJob 提交合成 2x2 RGBA base payload/布局/metadata，真实创建协调器租约并 `connection.writeEvent` 输出 `render.terminal`。新 CTest `captraw_rpc_stdio_probe_terminal` 对两代fit输出4行LF（resp1/terminal1/resp2/terminal2；session/generation1/2/jobId core-job-1/2、width/height2、rgba8、srgb、role base、leases数组，无CR/stderr/退出0）；MSVC/WSL GCC 均 **22/22、0 warnings**，checks仍 **17,863**。Node core-stdio-events 增第5用例：无env5 skip，设真实探针 **5/5 pass**，parseRenderEventV2 验证两条 terminal 及租约字段（leaseId非空、base/rgba8/srgb/2x2/rowBytes8）。
- 2026-12-20 Round77：`CoreRpcDispatcher` 新增 `kRenderEventCapacity=1024`、`pendingRenderEventCount()`（控制面透传）；同流 Superseded 事件将超限时在提交协调器前回滚调度器快照并返回 internal_error "render.intent: render event queue full"，协调器水位/运行作业/事件队列不变；排空后可重试。新 `testRenderEventQueueBackpressure` 生成 1024 条真实取代事件→第1025次拒绝→验证首/尾事件字段与状态→排空→同代重试成功。`scheduler_wiring` 179→**206 checks**；MSVC/WSL GCC **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round78：`CoreJsonlConnection` 增 `deferredEvents_`/`deferredRenderEventCount()`；`flushRenderEvents()` 写失败时只丢弃失败行，保留后续未写尾部；流修复后下次 flush 先补发旧尾部再写新取事件。新增 `testEventWriteFailureRetainsDeferredTail`：填3条 superseded 事件到可切换失败 ostream，首次 flush 0写出/失败/保留2条、协调器队列0；清除流失败后 flush 写2条（gen2→3、gen3→4，旧失败gen1→2不重试）且无 CR，后续 flush 0；`core_jsonl_connection` 113→**144 checks**；MSVC/WSL GCC **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round79：默认 `node --test tests/unit` 盘点 **189 tests：161 pass / 11 fail / 17 skipped**；11 文件全部因环境缺 `node_modules`（`esbuild`、`@captraw/contracts`、`@captraw/desktop-core`）模块解析失败，不是代码回归，完整前端/native测试未验。`art-ui-branding.test.mjs` 增第3 test：遍历 `apps/desktop` 的 ts/js/mjs/html/css（跳过 node_modules/dist/out/build），非注释行唯一允许命中为 `apps/desktop/electron/main.ts:315` 的许可对话框（含 CaptRAW 许可证与版权/CaptRAW 包含 ART、RawTherapee/type info），其他任何 ART/RawTherapee/artraweditor 命中失败；断言 allowed 恰为该行。首跑因 Windows `relative()` 反斜杠与期望 `/` 不符失败，归一 POSIX record 后 `art-ui-branding.test.mjs`+`license.test.mjs` **7/7 pass**、`node --check` 通过。tests/README 增无 node_modules 时能/不能直接跑哪些测试的环境限制说明。未改 Core/Lib，计数保持 Core22/22 17,863、Lib18/18 77,716。
- 2026-12-20 Round80：新增 `core/rpc/tests/data/stdio_probe_terminal_ack_input.jsonl`（intent1→frame.ack lease-1→intent2→frame.ack lease-2，均为 session probe-session、generation1/2）与 CTest `captraw_rpc_stdio_probe_terminal_ack`：无需改动探针源码，利用 `--simulate-terminal` 自动完成与 `LeaseTable` 确定性 ID，真实 stdio 产生6行LF（响应+terminal+ack）×2代，两次 acknowledged:true、包含 leaseId lease-1/lease-2、无 false/CR/stderr/退出0。Node `core-stdio-events.test.mjs` 第6用例使用 rfc/TS `parseFrameAckResultV2` 校验每代响应/terminal/ack响应及顺序；无env 6 skipped，设真实探针 **6/6 pass**。MSVC/WSL GCC 均 **22/22、0 warnings**，总 checks保持 **17,863 / 0 failures**（fixture/Node不计C++ CHECK）。
- 2026-12-20 Round81：`saturation_module` 非空参数的 finite 预扫每行调用 `captraw_cancel_requested`，取消可在预扫阶段无写中止；`saturation_module_smoke` 新增每行取消时点测试：预扫第1/2行/首写行前取消均CANCELLED且输出全sentinel；2行预扫+写第1行后第二次写前取消时 calls=4、首行已写、padding与第二行全sentinel。smoke 66→**92 checks**；MSVC静态与WSL GCC OFF/ON **18/18、0 warnings**，Lib总 **77,716 checks / 0 failures**。
- 2026-12-20 Round82：`.github/workflows/lib-kernel.yml` 增路径触发（`scripts/art-imports.mjs`、`docs/ART-IMPORTS.json`、`docs/DCP-ATTRIBUTION.json`、四个 unit 测试、`THIRD_PARTY.md`）及 `provenance` job（ubuntu-latest+Node24.22.2）：运行 `node scripts/art-imports.mjs validate` 与 `node --test art-imports/dcp-attribution/license/art-ui-branding`。本地等价：manifest rc0，9 imports/18 local/35 upstream、明确提示 upstream hashes not checked（无归档仅结构/固定 pin/本地来源头，发布仍需 `--upstream-root`）；Node **27 tests：25 pass / 2 skip / 0 fail**（skip 为无上游/160DCP资产树）。YAML 仅静态检查 LF/无tab/缩进结构，环境无 YAML 解析器；Actions 远端未运行。未改 Core/Lib，计数保持 Core22/22 17,863、Lib18/18 77,716。
- 2026-12-20 Round83：Round81 saturation 预扫取消轮询与92-check smoke 后补跑验证矩阵：Windows MSVC14.44 `BUILD_SHARED_LIBS=ON` 全量 **18/18、0 warnings**；Clang-cl23.1.7 静态 Release 全量 **18/18、0 warnings**（`captraw_saturation_module_smoke` 92 checks 与 `captraw_operator_family_smoke` 106 checks 均通过）。连同 MSVC 静态及 WSL GCC OFF/ON，Lib 当前五套配置全量通过；总 checks **77,716 / 0 failures**。未跑 macOS/sanitizers/真实像素oracle。
- 2026-12-20 Round84：修复 `CoreRpcDispatcher::failJob` 绕过 `kRenderEventCapacity=1024` 的缺口：新增 `JobFailureStatus::QueueFull=5`；运行作业校验后在编码/预留/completeJob 前判满，返回QueueFull且作业仍Running、cancelRequested false、不完成、不入队。扩 `testRenderEventQueueBackpressure`：满1024事件时对当前作业 failRenderJob("render_failed","queue full probe",true)→QueueFull、pending仍1024、isRunning true、cancelRequested false；后续 superseded拒绝/排空重试原断言仍过。`scheduler_wiring` 206→**210 checks**；MSVC/WSL GCC **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
- 2026-12-20 Round85：新增 Core Clang 验证：Clang-cl23.1.7 静态 Release（vcvars64+CC/CXX clang-cl）全量构建+Ctest。首次 22/22 通过但2告警：`core/tools/resource_probe.cpp` 的 `satMul(57)`、`readHexId(294)` 仅 `__linux__` 分支使用。按使用分支以 `#if defined(__linux__)` 包裹 `satMul`/`hexDigit`/`readHexId` 定义（不改变 Windows/Linux 行为，不用屏蔽告警）；复跑 Clang **22/22、0 warnings**。同步回归 MSVC14.44 **22/22、0 warnings**、WSL GCC15 **22/22、0 warnings**；总 checks保持 **17,863 /0 failures**。未跑 Core shared/macOS/sanitizers。
- 2026-12-20 Round86：首次 Core WSL ASan+UBSan 全量暴露 `BufferStore::add` 的 `SIZE_MAX-1` 测试分配 ASan abort；加分配前 `size > PTRDIFF_MAX -> AllocationFailed`（Cold/Hot/Warm 相应分支，预算可行性先行）。首版守卫在预算前误使 `SIZE_MAX` wrap 返回AllocationFailed而非BudgetExhausted，测试发现后移到正确顺序。ASan+UBSan+detect_leaks全量 **22/22、0 warnings**；MSVC14.44、Clang-cl23.1.7、WSL GCC15普通全量各 **22/22、0 warnings**，总checks保持 **17,863 /0 failures**。
- 2026-12-20 Round87：首次 Lib WSL GCC ASan+UBSan 全量（RelWithDebInfo，shared static，flags `-fsanitize=address,undefined -fno-omit-frame-pointer`）：build 0 warnings；**5 测试失败均为故意非法枚举夹具**被 UBSan enum 拦截：kernel_smoke（caption_status=9999）、module_loader_smoke（module_load_status=9999）、exposure/tonecurve/whitebalance module_smoke（pixel_format=999）。这是测试用越界枚举值验证拒绝路径的调用端 UB，不是库越界。保持夹具，仅加 `-fno-sanitize=enum` 重跑 ASan+UBSan（其余检查/leak）：**18/18通过**，总 **77,716 checks /0 failures**、无 ASan/UBSan/leak 报告、build 0 warnings。无库源码改动。未跑完整无排除UBSan/Lib shared sanitizer/macOS。
- 2026-12-20 Round88：Lib ASan+UBSan 扩到共享配置 `BUILD_SHARED_LIBS=ON`（RelWithDebInfo、`-fsanitize=address,undefined -fno-sanitize=enum -fno-omit-frame-pointer`、EXE/SHARED linker同sanitizer、ASAN leak/halt、UBSAN halt）：build0 warnings、CTest **18/18**、总77,716 checks/0 failures、无 ASan/UBSan/leak 报告。涵盖共享 exposure/tonecurve/whitebalance/softlight/chmixer 库、DCP/colortemp 等及六 DSO 加载。与 static OFF ASan 一起构成当前两配置通过；enum夹具仍未无排除验证。
- 2026-12-20 Round89：消除 Lib sanitizer 的全局枚举排除：先为 5 个测试 `enum_from_bits` 模板加函数级 `no_sanitize("enum")`（GCC/Clang 宏 guard），完整 ASan+UBSan 再暴露库校验入口加载故意非法枚举：`lib/src/cache_key.cpp` `prepare_spec` 的 format、`lib/src/buffer.cpp` `captraw_pixel_format_bytes_per_pixel` 与 `captraw_buffer_validate`。对这三个 ABI 边界函数加同样的最小属性（局部隔离，不排除整个库/测试），再次 `-fsanitize=address,undefined -fno-omit-frame-pointer` **无 `-fno-sanitize=enum`**：static OFF 与 shared ON 各 **18/18、0 warnings、无 ASan/UBSan/leak 报告**；MSVC14.44静态与Clang-cl23.1.7静态各 **18/18、0 warnings**。checks保持 **77,716 /0 failures**。未跑Clang UBSan（Clang仅普通编译验证属性）。
- 2026-12-20 Round90：CI 定义补 sanitizer job：`.github/workflows/lib-kernel.yml` 新增 `sanitizers`（ubuntu-latest GCC，RelWithDebInfo、`BUILD_SHARED_LIBS=OFF`、CXX `-fsanitize=address,undefined -fno-omit-frame-pointer`、EXE/SHARED linker同 flags；env ASAN detect_leaks/halt、UBSAN halt）对应本地 Round89 18/18 无 enum 排除；`.github/workflows/core-rpc.yml` 新增 `sanitizers`（ubuntu-latest GCC，RelWithDebInfo、CXX/EXE flags 同上，env 同上）对应本地 Round86 22/22。两文件经 WSL PyYAML 6.0.3 实际解析 jobs：lib-kernel [kernel,provenance,sanitizers]、core-rpc [core,sanitizers]，检查折叠 run 命令完整。Actions 远端未实跑；默认生成器/runner 资源与本地 WSL Ninja 不同，Windows job 未改。未改Core/Lib，计数保持 Core22/22 17,863、Lib18/18 77,716。
- 2026-12-20 Round91：sanitizer 局部 enum 属性加入后最终 Lib WSL GCC 普通静态 OFF/共享 ON 回归：build 各 0 warnings、CTest 各 **18/18、0 failures**（合计 checks按默认17 smoke/模块链为77,716，探针无）。至此最终状态 Lib：普通 MSVC/WSL OFF+ON/Clang 18/18 0 warnings；完整 ASan+UBSan 无enum排除 WSL OFF+ON 18/18 0 warnings。Core 未改，仍22/22 17,863。仅文档追加，无新特性，未跑macOS/Actions远端/真实像素。
- 2026-12-20 Round92：最终固定 ART 来源树复核：重新下载 `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 归档，SHA256 `cee0ccf7…a1855`匹配；`node scripts/art-imports.mjs validate --upstream-root <解压根>` 退出0，imports9/local18/upstream35、upstream hashes verified（35 files）。设 `CAPTRAW_ART_UPSTREAM_ROOT` 运行 art-imports/dcp-attribution/license/art-ui-branding 四测试 **27 tests /27 pass /0 fail /0 skipped**（含真实160 DCP树校验）；归档/树/临时env均已清除。无源码改动。
- 2026-12-20 Round93：补齐 `.github/workflows/lib-kernel.yml` 路径触发：provenance job 运行 license/art-ui-branding 会读 LICENSE、COPYRIGHT、四个 workspace package.json 与 apps/desktop 源，因此 push/pull paths 增 LICENSE、COPYRIGHT、package.json、apps/desktop/package.json、packages/{desktop-core,contracts}/package.json、apps/desktop/**。WSL PyYAML6 解析成功：push/pull 各17项且一致/无重复，jobs[kernel,provenance,sanitizers]，3452 bytes LF/cr0/tab0；Actions 远端仍未实跑。未改测试/源码/计数（Core22/22 17,863、Lib18/18 77,716）。
- 2026-12-20 Round94：最终卫生审计：core/lib 自有源码 TODO/FIXME/XXX/HACK=0；仅 vendored `core/rpc/third_party/nlohmann/json.hpp` 4处上游TODO未改。清理 TEMP 残留早期辅助脚本 `captraw-dcp-apply-static.cmd` 后 `captraw-*`=0、WSL `/tmp` clean；`git diff --check=0`。CMake 直接 add_test 文本计数不反映宏展开（Core实际22、Lib18以多次构建CTest为准）。无源码/测试改变，计数保持 Core22/22 17,863、Lib18/18 77,716。
- 2026-12-20 Round95：最终 Core 跨语言复验：MSVC14.44 Release 全量构建+CTest **22/22、0 warnings**；以同一临时构建的真实 `captraw_rpc_stdio_probe.exe` 设 `CAPTRAW_RPC_STDIO_PROBE` 跑 Node/TS `tests/unit/core-stdio-events.test.mjs` **6/6 pass、0 skip、0 fail**（响应/superseded/error/terminal/frame.ack）。临时构建/日志清理；无源码改动，Core checks17,863、Lib77,716保持；Actions远端仍未运行。
- 2026-12-20 Round97：交付树洁净审计：`core/` 66 文件、`lib/` 73 文件；扫描无 `.exe/.dll/.so/.a/.lib/.obj/.o/.pdb/.log`、CMakeCache 或 CMakeFiles 残留；TEMP `captraw-*`=0、WSL `/tmp` clean、`git diff --check=0`。未改源码/测试/计数（Core22/22 17,863、Lib18/18 77,716）。
- 2026-12-20 Round59：`captraw_rpc_stdio_probe` 新增 `--simulate-start` 诊断模式（每次响应后
  `acquireNext` 将排队作业标为运行，不渲染/不完成/不 ack），每次响应后调用
  `flushRenderEvents()` 写出事件；Windows/WSL 真 OS 子进程两代 fit intent 收到两行响应
  后跟一行 `render.superseded`（`generation=1, supersededBy=2, jobId=core-job-1, kind=fit`），
  共 3 行 LF、无 CR/stderr，默认模式仍 2 行。新增 CTest `captraw_rpc_stdio_probe_supersede`，
  Core **22/22、0 warnings**，checks 不变 **17,863**（无 CAPTRAW_CHECK）。
- 2026-12-20 Round60：`CoreControlPlane::failRenderJob`/`CoreRpcDispatcher::failJob` 对运行作业预编码
  `render.error`（含 retryable/kind/jobId=core-job-<id>）并预留事件队列后完成作业释放槽位；
  空参数/未知/非运行作业不改状态。`JobScheduler` 增只读 `job()/isRunning()`；
  `scheduler_wiring` 93→**206 checks**；MSVC/WSL GCC 均 **22/22、0 warnings**，总 **17,863 checks / 0 failures**。
  只由宿主显式失败触发，未自动生成错误。
- 2026-12-20 Round61：`CoreControlPlane::completeRenderJob` 将运行作业与终态绑定，校验
  session/kind/generation/jobId 后经 TerminalEventBridge 发布，仅 Published 才 completeJob；
  新增 `captraw_rpc_job_terminal` **54 checks**（含非法布局/身份拒绝保留运行作业、成功发布
  租约可读/可 ack、重复完成拒绝、协调器 DuplicateTerminal 保留运行作业）。MSVC/WSL GCC
  均 **22/22、0 warnings**，总 **17,863 checks / 0 failures**。真实 renderer 自动执行仍未接。
- 2026-12-20 Round53：`captraw_resource_probe` 增加可重复 `--electron-rss-pid PID`
  测量显式进程 RSS（Linux `/proc/<pid>/status VmRSS`，Windows
  `GetProcessMemoryInfo` WorkingSetSize），并入显式 Electron RSS。WSL GCC 15 目标
  0 warnings；实测当前 shell PID `3,817,472 bytes` + 显式 1 MiB，JSON 含
  `measuredElectronRssBytes`/`electronRssPids`，独立 Python 核对 reserved/budget/
  high/low 通过，坏 PID 退出 4。不枚举 Electron 进程树、不自动采集 GPU。
- 2026-12-20 Round54：`captraw_resource_probe` 增加 `--electron-process-tree ROOT_PID`
  （Linux 遍历 `/proc/<pid>/status` PPid；Windows Toolhelp32 父 PID）。WSL GCC 15
  目标 0 warnings；实测 shell 根 311 收集 2 个 PID（3,842,048 + 4,435,968 =
  8,278,016 bytes），独立 Python 核对根包含、PID 去重、求和与 budget/high/low
  全部通过，stderr 空。根必须由调用者指定，不按进程名自动识别 Electron。
- 2026-12-20 Round55：`captraw_resource_probe` 增加可重复 `--electron-process-name NAME`
  （Linux `/proc/<pid>/comm` 精确匹配，Windows Toolhelp32 `szExeFile` 大小写不敏感）。
  WSL GCC 15 目标 0 warnings；`--electron-process-name bash --electron-process-name
  no_such_captraw_proc` 命中 2 个 bash 进程（3,842,048 + 8,372,224 = 12,214,272 bytes），
  独立 Python 核对查询列表、PID 去重、求和、reserved/budget/high/low 通过，stderr 空。
  Linux comm 可能截断到 15 字符，不解析完整命令行；Windows 实测大小写不敏感匹配合并。
- 2026-12-20 Round62：`captraw_resource_probe` 新增显式 `--gpu-probe` 原始适配器容量
  报告（Windows DXGI `CreateDXGIFactory1/EnumAdapters1/GetDesc1` 过滤软件适配器并
  对相同条目去重，Linux 最佳努力读 `/sys/class/drm/card*/device/mem_info_vram_total`）。
  WSL GCC 15 目标构建 0 warnings，运行 `--gpu-probe --json` 得 `gpuProbeOk=true,
  gpuAdapters=[]`（环境无 vram_total 节点）、默认 JSON 无 gpu 字段，独立 Python 核对
  通过；Windows MSVC 实测去重得到 1 个 NVIDIA GeForce GTX 1070（vendor 4318/device
  7041，dedicated 8,458,862,592、shared 8,461,248,512 bytes）并通过 Python 检查。
  仅报告原始容量，不自动修改 `--gpu-shared`；Core CTest/checks 仍 22/22、17,863。
- 2026-12-20 Round63：新增 `tests/unit/core-stdio-events.test.mjs` 可选跨语言校验
  （`CAPTRAW_RPC_STDIO_PROBE` 指向构建的探针；未设则 3 tests skip）。Windows Node v26 +
  MSVC 探针真实 spawn **3/3 pass**：TS `parseRenderIntentResultV2` 校验两条响应，
  `parseRenderEventV2` 校验 `render.superseded`（无 lease 字段），默认模式无事件，
  未知方法错误行保持；无 node_modules/Electron。WSL 未运行 Node（有 CMake 探针子进程
  用例）；Core CTest/checks 不变 22/22、17,863。
- 2026-12-20 Round48：`BufferStore` 新增显式高/低水位滞回（默认两者=预算）；高水位触发
  温缓存 LRU 溢写/失败丢弃直至低水位或无温项，Hot 固定项不驱逐，支持 setter 立即执行与
  release 压力。`captraw_core_memory_smoke` 2308→**2603 checks**（+295）；WSL GCC 15 与
  MSVC 均 **14/14、0 warnings**，Core 总 **17,314 checks / 0 failures**。

### Lib 明细（18/18，OFF 与 ON 相同；加入 ART saturation DSO 后的复测）

kernel 292、module_loader 91、exposure 1929、tonecurve 2357、whitebalance 2721、dcp_metadata 2437、
dcp_tables 10438、dcp_color 932、colortemp 54080、dcp_apply 1220、softlight 169、softlight
模块 125、chmixer 218、chmixer 模块 265、operator family 106、blackwhite 197、saturation 47、saturation 模块 92。合计 **77,716 checks / 0**。

- 这是默认合成/常规运行；未设置真实 160 个 DCP 文件扫描环境变量，因此未重跑 77,716 之外的
  真实 DCP 扫描计数（前轮带扫描合计 77,629；叠加 218、265、87 与新增 197 的 78,199 仅为算术值）。
- `BUILD_SHARED_LIBS=ON` 同时验证 `.so` 模块加载、exposure/tonecurve/whitebalance/softlight/
  chmixer 五个实际动态模块与静态 DCP/ColorTemp/softlight/chmixer 依赖链；新
  `captraw_chmixer_module_smoke` 在 Linux 上也真实加载 `.so` 并通过 265 checks；
  `captraw_operator_family_smoke` 经 `.so` 串联 exposure→chmixer→whitebalance→softlight→tonecurve 并通过 87 checks。
- 2026-12-20 Round41：`captraw_vulkan_caps_probe`（无 SDK 头/不链接 loader 的动态能力探针）
  在 WSL GCC 15 0 warnings 构建并实际运行，枚举 `libvulkan.so.1` 1.4.341 与 lavapipe
  `llvmpipe (LLVM 21.1.8, 256 bits)`（CPU、compute queue、4,103,970,816 字节统一 heap）；
  `--require-hardware` 返回 5。该工具不注册 CTest、不是 compute 后端，未测 GPU 性能。
- 2026-12-20 Round42：条件目标 `captraw_vulkan_exposure_pilot` 使用临时解包官方头在 WSL
  GCC 15 构建 0 warnings；默认拒绝软件设备返回 5，`--allow-software` 在 lavapipe 上运行
  storage-buffer/push-constant compute pipeline，4096 floats 与 CPU 对照 0 mismatches、
  maxAbsError=0、PASS。仅为功能 pilot（无 staging/tiling/多阶段/硬件或性能门槛结论）。
- 2026-12-20 Round44：pilot 增基准参数（`--elements/--iterations/--require-threshold`）
  构建 0 warnings；lavapipe 1,048,576 floats × 21 样本下 CPU P50/P95 `0.456/0.759 ms`、
  GPU P50/P95 `0.764/1.038 ms`，speedup `0.597×/0.731×` 低于 1.5×，门槛正确退出 8；
  功能输出仍 0 mismatch。该合成 harness 不是产品端到端或硬件基准。
- 2026-12-20 Round46：新增第八个 ART 导入切片 `captraw_bw`（`blackwhite.hpp/cpp`，
  `computeBWMixerConstants` + 无 gamma/无色偏 RGB 混合）及独立冻结 smoke
  `captraw_blackwhite_smoke` **197 checks**（7 组 numpy float32 oracle、非法/非有限输入、
  NaN/Inf 传播）；`LIB` OFF/ON 各 **16/16、0 warnings**，合计 **77,558 checks / 0**。
  临时固定 ART tarball 解压树核对 **33 个上游 SHA** 全通过；只提供明确声明的子集，
  未移植 gamma/colorCast，也无 ART 运行时 oracle。
- 2026-12-20 Round49：`captraw_dcp_attribution` 在 WSL GCC 15 构建 0 warnings，
  对固定 ART 解压树的 160 个 DCP 重新生成清单，JSON 与 `docs/DCP-ATTRIBUTION.json`
  SHA-256 完全一致（160 路径/文件哈希独立 Python 也全部匹配）；不嵌入 DCP 数据。

### ASan + UBSan 组合运行（Round86 更新：22/22；旧 14 项例外已修复）

- 旧记录：Core 14 项时 13/14；`tests/buffer_store_smoke.cpp` 故意对 `SIZE_MAX - 1` 走到
  `new[]` 验证 `AllocationFailed`，ASan 直接报 `requested allocation size ... exceeds
  maximum supported size`（`allocator_may_return_null=1` 后仍 out of memory abort）。
- Round86 修复：`BufferStore::add` 在预算/可行性检查之后、Cold 写入或 Hot/Warm `new[]`
  之前，对 `size > PTRDIFF_MAX` 返回 `AllocationFailed`；`SIZE_MAX` 溢出仍先返回
  `BudgetExhausted`（首版守卫顺序错误导致该断言失败，已移后并复验）。未改公共枚举语义或放宽 sanitizer。
- 当前 WSL GCC 15 `-fsanitize=address,undefined -fno-omit-frame-pointer` RelWithDebInfo
  全量 **22/22 通过**（`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`、
  `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`），无 AddressSanitizer/UBSan/leak 报告，
  build warnings 0。MSVC/Clang-cl/WSL GCC 普通 Release 回归各 22/22、0 warnings，总 17,863 checks。
- 未完成独立 UBSan-only 或 Lib/真实像素 ASan 全量；本轮 ASan 同时启用了 ASan+UBSan+leak 检测。

## 已知环境注意事项

- WSL 内存约 3.9 GiB，默认并行构建时 `cc1plus` 曾两次被 OOM 杀死；使用
  `cmake --build <dir> --parallel 1` 后全部成功。这是构建环境限制，不是源码失败。
- `.github/workflows/core-rpc.yml` 与 `lib/kernel.yml` 的 GitHub Actions 本体尚未在远端
  实际运行；Ubuntu-latest runner 资源和共享库配置与本地 WSL 不完全等同。
- 未验证：Linux ASan 共享库、真实 160 DCP 扫描、macOS、Linux Electron/桌面打包、Linux GPU、
  原生 Core 渲染器或真实 RAW 管线。


### Round98 Windows 仓库拆分与 GTX 1070 Vulkan 硬件实测（2026-12-20）

- 解除限制后已 `git fetch` 同步、新建并推送 `feat/kernel-rpc-gpu-legacy`：提交 `8c31f7d`（215 文件，核心/库/协议/测试/文档），随后以 `git subtree split` 保留 core/lib 历史推送至公开 `He0xD4C0/captraw-core`（`c9121fc` + `3acf256` 加入 LICENSE/COPYRIGHT/STANDALONE）与 `He0xD4C0/captraw-libs`（`2bcd650` + `ad2fdf1` 加入 GPL/THIRD_PARTY/来源清单与校验器，独立 manifest 9/18/35 校验通过）。父仓提交 `ea64e6f` 将 `core/`、`lib/` 替换为子模块并推送；当前分支 pin core `3acf256`、lib `fee4f71`（含后续工具提交）。首次父仓/新库 commit 已实际推送，无 force；新库 CI 迁移与 captraw.lock 真实锁/干净递归 clone 仍未完成。
- 硬件 Vulkan 实测：驱动包未注册 `vulkan-1-x64.dll`/`nv-vk64.json`，用进程级 `--loader` 与 `VK_DRIVER_FILES` 加载；caps probe `--require-hardware --json` rc0 得 GTX1070、hardwareEligible=true、software=false、API1.4.312、compute queues、显存堆 8,458,862,592 bytes。
- pilot 用临时官方 Vulkan-Headers v1.4.341（SHA `8876aad…cf3f`）MSVC 编译，修 min/max 宏；新增显式 `--loader`/`--stages` 后真实硬件 1M/21：0 mismatch，单阶段 speedup P50/P95 约0.534×/0.531×；stages 1/4/8/16 结果均 <1×、exit8（详见 GPU-RESEARCH §6）。Lib 修改已提交推送 `fee4f71` 并更新父仓 pin；临时归档/头/构建/DLL副本清理。真实硬件像素正确，但性能门槛未通过，故 wp5 未完成/未启默认 GPU。


### Round100（2026-12-21）：D3D11 saturation pilot GTX1070 达到性能门槛

- 解除暂停后继续 GPU。新增 `lib/tools/d3d11_saturation_pilot.cpp` 及 WIN32 CMake 目标 `captraw_d3d11_saturation_pilot`（captraw_saturation+d3d11+d3dcompiler+dxgi）；无外部运行时依赖，MSVC Release 构建 0 warnings（临时目录已删）。CPU参照实际调用 `captraw::sat::apply`；GPU SM5.0 HLSL同公式，真实 hardware D3D11 FL11 + 1M Pixels StructuredBuffer/RWStructuredBuffer + staging readback，21样本。
- 实测 `--elements 1048576 --iterations 21 --require-threshold --json`：**0 mismatches / maxAbsError 0.025?→0.0234375**，CPU P50/P95 30.9175/43.8055 ms，GPU 1.6389/1.7534 ms，speedup **18.8648× / 24.9832×**，thresholdPassed=true、exit0。4096×5：0 mismatch/maxAbs0.015625、GPU优势1.641×/1.323× smoke（未要求threshold）。已commit lib `f179879` 并push，父仓pin更新推送；文档记录。边界：pilot仍非生产backend，未接VM/调度/取消预算/跨硬件/上传链路/ABI；不能据此宣称整套GPU后端或总验收完成。


### Goal Round 2：D3D11 backend 枚举 ABI 增量

- 新增 `CAPTRAW_BACKEND_D3D11=3`/`CAPTRAW_BACKEND_FLAG_D3D11=0x4`，更新 manifest/operator 校验；旧值不变。kernel smoke 292→295、Lib MSVC **18/18、0 warnings**、总 checks **77,719**。lib commit `bb6a26d`并push，父pin更新。仍是能力声明/校验，未实现 D3D11 产品模块/通用后端；Round1 的D3D11饱和度pilot实测18.86×/24.98×通过门槛保留。


### Goal Round 3：D3D11 硬件阈值固化为可选 CTest

- Lib 新增 `CAPTRAW_ENABLE_HARDWARE_GPU_TESTS`（默认 OFF）与 `tests/d3d11_saturation_threshold_check.cmake`：开启时注册 `captraw_d3d11_saturation_hardware`，验证 4097像素非对齐 smoke（0 mismatch）与 1M/21样本 thresholdPassed=true/rc0/backend d3d11/cs_5_0；修正target位置使MSVC警告选项生效。本机 MSVC开启实跑CTest 1/1通过1.14s、编译0 warnings；默认仍不注册硬件测试，防无GPU CI假通过。未改生产后端，未跑Actions远端。


### Goal Round 4：独立新库 GitHub Actions 远端实跑通过（2026-12-21）

- 使用 `gh workflow run ci.yml -R He0xD4C0/<repo> --ref main` 触发后查询 `gh run view` 确认全矩阵实际在 GitHub runners 完成且 `conclusion=success`：
  - captraw-core run [50723569429](https://github.com/He0xD4C0/captraw-core/actions/runs/50723569429)，head `2647c6af1f12fe0535421f8904bc6d363a87335f`：`ubuntu-latest Release` success；`windows-latest Release` success；`Ubuntu GCC ASan+UBSan` success。此前核心 push run也 success。
  - captraw-libs run [50723576065](https://github.com/He0xD4C0/captraw-libs/actions/runs/50723576065)，head `c56ee19cace51a605b33e754cbf74d5ab379c6ed`：`windows-latest shared=OFF/ON` success、`ubuntu-latest shared=OFF/ON` success、`Ubuntu GCC ASan+UBSan static` success、`ART provenance structural validation` success；三个 push run也 success（含 D3D11 pilot/ABI/硬件CTest commit）。
- 结束“Actions 远端未运行”的缺口（针对新库独立 CI；旧父仓历史 workflows 未跑）。仍缺：正式 captraw.lock/fetch:native、macOS runner、真实硬件 D3D11 在 CI（本机 opt-in 已测，CI 不注册硬件 CTest）、生产 GPU 后端与发布总验收。


### Goal Round 5：D3D11 门槛三连跑稳定

- 可选 CTest脚本扩为连续3次 1M/21阈值运行；本机GTX1070实跑全部通过，mismatch0/maxAbsError0.0234375，speedup P50/P95分别为18.3943×/16.3044×、18.4380×/16.3590×、18.8847×/17.9935×；build 0 warnings、CTest 1/1。仍无通用后端/上传/取消预算接入。


### Goal Round 6：D3D11 provider 静态库与硬件 smoke

- 新增 `captraw_d3d11`（header `captraw/d3d11.hpp`，src `d3d11_saturation.cpp`，C++17静态库，Windows真实D3D11硬件compute，其它平台stub UnsupportedPlatform）；函数校验null/空/非有限参数与基础重叠区间，alpha保留。`captraw_d3d11_saturation_provider_smoke`（仅WIN32硬件选项）4097像素对CPU参考bad=0、参数错误拒绝；MSVC0 warnings、CTest1/1通过。未接模块/取消/超时/预算/多算子链/生产性能；provider创建资源每次调用，pilot保留常驻测量。


### Goal Round 7：D3D11 provider 取消/超时边界验证

- `captraw_d3d11` 公开 `saturationRgbaf32Ex` 与 Cancelled/Timeout；边界检查（创建前/Dispatch前/Map后复制前），timeout0禁用，取消不复制部分输出但不强制preempt GPU。硬件smoke扩取消/超时用例通过、bad=0、MSVC /W4 0 warnings、CTest1/1。未做per-tile中断、状态化资源/预算/module。


### Goal Round 8：D3D11 provider 非 Windows stub

- 新增仅在非WIN32构建的 `captraw_d3d11_saturation_stub_smoke` 并注册CTest：验证静态库在Linux编译、InvalidArgument/预取消Cancelled/合法请求UnsupportedPlatform且不写输出。WSL GCC15 Release构建0 warnings、Lib CTest **19/19**（新增stub smoke无CAPTRAW_CHECK，总checks仍77,719）。未影响Windows硬件provider；生产后端/DSO仍未做。


### Goal Round 9：D3D11 provider 边界语义修复

- 与CPU sat::apply对齐：RGB非有限输入在设备/分配前拒绝InvalidArgument不写输出；全零settings在finite检查后memcpy位精确恒等（此前GPU会错误施加噪声floor）。扩展硬件provider smoke覆盖Inf拒绝、负/极小/alpha身份；MSVC0 warnings、CTest1/1通过、4097正常bad=0。Linux stub语义未回退（合法非零Unsupported）。


### 新 Goal Round28：D3D11 持久会话、显存预算与硬件回归

- `captraw_d3d11` 新增 Session/Options API 与 BudgetExceeded/AllocationFailed；复用 D3D11 hardware device/context/shader/动态 input/output staging/views，按请求容量翻倍分配且失败保留旧资源；上限默认256MiB、显式[16B,1GiB] 16倍数；会话串行、取消/超时边界不复制输出，全零 identity在预算检查前恒等复制。一次性API改走默认会话。
- 新测试覆盖容量0→增长、两次GPU结果对照CPU、预算64像素时65像素BudgetExceeded且容量/输出保持、identity仍可复制、取消/超时及非法参数；GTX1070硬件CTest通过bad=0、MSVC0 warnings；WSL GCC15全量19/19 0 warnings。总CHECK仍77,719未改旧测试。仍缺模块/通用后端/吞吐基准/跨硬件与上层接入。


### D3D11 Session 端到端硬件 gate

- `captraw_d3d11_session_bench` 用持久会话含每次输入上传/输出读回，可选CTest `captraw_d3d11_session_hardware` 按4097 smoke+1M/21三连门槛；GTX1070本机全过（0 mismatch/maxAbs0.0234375），CPU约29.5–29.6ms/GPU约7.85–8.31ms P50，speedup P503.56–3.76×/P952.80–3.72×，MSVC0warnings。已记录到GPU-RESEARCH §8。


### D3D11 saturation DSO 与全量硬件测试

- WIN32新增 `captraw_saturation_d3d11_module` 与可选 `captraw_d3d11_saturation_module_hardware`；前者backend D3D11且仅默认sRGB行，后者GTX1070硬件1585 checks/0failures。修复两处实测问题：静态析构在FreeLibrary loader lock释放COM导致挂起→改为进程生命周期会话（记录每副本泄漏限制）；错格式测试buffer stride使先报INVALID_BUFFER→用合法RGBA buffer验证UNSUPPORTED_FORMAT。全量ON CTest22/22 0warnings（4硬件门+18默认），显式CHECK 79,304；WSL非Windows19/19且DSO仅WIN32不构建。


### Round29：可选模块 shutdown 钩子与D3D11重载

- module_loader新增可选 `captraw_module_shutdown_v1`，unload在原生卸载前调用，旧模块无钩子兼容。D3D11模块导出shutdown，锁内销毁Session/SharedGpu；smoke加载→执行→卸载→重载→执行→卸载通过1591 checks/0fail。Win默认18/18、ON22/22、WSL19/19均0warnings；外部GPU97%占用时性能门瞬时失败、恢复到0%重跑22/22通过，门槛未放宽。CHECK总79,310。


### Round30：D3D11 自定义亮度行与全量回归

- SessionRow API/32B cbuffer支持任意有限luminance row；20B模块参数不再仅限默认sRGB行，与CPU `sat::apply`自定义行一致；非有限行/参数拒绝不写输出。Provider smoke扩充行灰度/NaN行；模块smoke通过1966 checks/0fail（+375）。MSVC ON全套22/22 0warnings、WSL GCC 19/19 0warnings；显式CHECK总79,685。仍opt-in单算子DSO，Shell/多算子链/默认启用/最终验收未做。


### Goal Round32：RenderV2ShellHost 组合层

- desktop-core 新增 RenderV2ShellHost（publish lease注册、discard仅自动ack未注册租约、consumer经 createFetchLeaseReadV2→protocol.handle、最终ack成功注销、dispose/close）。render-v2 shell-host 与 engine/lease/client 合并测试44/44通过；源 node --check通过。尚未在 Electron main实例化、无真实v2产品Core/真实租约文件reader、未执行tsc构建；原生产品仍v1。


### Goal Round33：Electron main v2 bridge / lease protocol / IPC

- 新增 apps/desktop/electron/render-v2-bridge.ts（安全文件 lease reader + engine/host创建/关闭）；main在同时配置CAPTRAW_RENDER_V2_BINARY与CAPTRAW_RENDER_V2_LEASE_DIR时启动，`captraw://lease`委派host、未配置503；IPC render-v2:status/intent；preload暴露独立captrawV2；退出dispose+terminate。测试bridge3项（父仓47/47合组）通过，源node --check通过，git diff --check0；未跑Electron GUI/bundle/tsc，无真实v2产品Core/像素。


### 新 Goal Round1（2026-12-21）：真实依赖 typecheck/Electron bundle/全量单测

- 用临时 pnpm 11.25.0 与 `pnpm install --frozen-lockfile` 安装318包（锁文件supply-chain通过；Node v26.13.1对package engines >=24.22.2 <25仅warning）。真实 `pnpm typecheck`：contracts/desktop-core/desktop共5/5 tasks成功，覆盖render-v2 ShellHost、Electron bridge、main/preload与window.captrawV2类型。真实 `pnpm build:ui`：Vite 1798 modules、renderer资产与esbuild main.cjs/preload.cjs生成，3/3 tasks成功（仅有既有chunk size提示）。
- 首次 `pnpm test:unit` 287 tests：261 pass/8 fail/18 skip；失败1项是art-ui-branding.branding测试硬编码main.ts许可证行号315因新增bridge移到342，7项brush-program为Windows直接spawn带shebang .mjs导致EFTYPE。已修：品牌测试仍断言零violations且唯一允许匹配位于main.ts任意真实行号；brush测试Windows用Node可执行硬链接worker.exe并传脚本路径（fake worker不读资源目录），POSIX保留原路径。重跑两文件13/13通过，全量 **269 pass / 0 fail / 18 skipped**（跳过为固定ART源码树或构建的Core probe二进制不可用）。验证后已清理node_modules、dist、.turbo、临时pnpm工具及失败遗留brush临时目录。


### 新 Goal Round2：远端 Windows/Linux Shell CI 与拆库后旧 workflows 修复

- `.github/workflows/ci.yml` 扩展为 Ubuntu-24.04 + windows-latest matrix、支持 `workflow_dispatch` 与 feature 分支 push、checkout 递归子模块；旧 `core-rpc.yml`/`lib-kernel.yml`/`macos-smoke.yml` 的 checkout 也改为 `submodules: recursive`（拆库后 gitlink 不拉子模块导致旧 CI failure）。
- 首次远端 Windows job 真实暴露 `LICENSE` canonical SHA-256 因 autocrlf CRLF 失配（268 pass/1 fail）；新增 `.gitattributes` 固定 `LICENSE text eol=lf`，不放宽哈希断言。重新推送后 runs：JavaScript checks `50738484660` success（Ubuntu + Windows）；Portable kernel `50738484618` success；Core RPC stack `50738484584` success（Windows Release、Ubuntu Release、Ubuntu GCC ASan+UBSan 全通过）。前面旧 run failure 属修复前证据已保留在 Actions 历史。


### 新 Goal Round3：D3D11 曝光第二算子

- 同Session新增exposure shader/provider API与WIN32 DSO `captraw_exposure_d3d11_module`；provider硬件smoke扩整数/分数EV、越界/NaN/Inf拒绝、预取消和一次性；exposure module smoke 2338 checks/0fail。Win ON全量23/23 0warnings、WSL19/19 0warnings、CHECK总82,023。仅算子级验证，未测exposure性能门槛与饱和+曝光常驻链。


### 新 Goal Round4：D3D11 常驻双算子链门槛

- Session增mid/output SRV/exposureCb，新增`saturationExposureSession`一次上传+saturation/exposure两次dispatch+一次读回；bench支持--chain、可选CTest `captraw_d3d11_chain_hardware`。GTX1070三连0mismatch/maxAbs0.046875、speedup P504.07×/3.03×/3.11×与P953.07×/6.69×/3.02×均过1.5×；Windows ON24/24 0warnings、WSL19/19 0warnings。显式opt-in链，未默认启用或产品集成。


### 新 Goal Round5：fetch-native 模型包与 notices 校验

- fetch-native 增 opt-in --with-model-packs（复用HTTPS/字节/SHA/缓存/离线/统一原子事务，安装models/<sha256>.bin）与 --notices 本地文件流式SHA核对noticesSha256（下载前拒绝不匹配且不安装）。新增3测试，fetch15+lock25=40/40通过，node --check/git diff --check0。无真实锁/真实远端下载/启动握手。


### 新 Goal Round6：模型包测试 Windows canonical 路径修复

- Round5 push触发的JS CI Windows job 290 tests中唯一失败：临时目录 `RUNNER~1` 8.3短路径 vs实现返回`realpath`后的`runneradmin`长路径，指向同一文件。修改测试用`realpath(modelFile)`对照（实现保留canonical安装路径输出），本地fetch15/15通过；远端run `50741171856` **Windows+Ubuntu均success**（Windows 271 pass/18 skip/0 fail）。未改产品取件逻辑/校验门槛。


### 新 Goal Round7：D3D11 DeviceLost 与CPU回退

- 新增DeviceLost/GetDeviceRemovedReason检测与saturation/exposure WithFallback API（恢复类错误回退CPU暂存一次提交；取消/超时/invalid不回退）。WSL nonWindows真实Unsupported→CPU fallback断言通过；Windows GTX1070验证GPU成功usedGpu=true；Win ON24/24、WSL19/19均0warnings。未注入真实设备移除/产品自动选择。


### 新 Goal Round8：链式CPU回退与远端libs矩阵

- saturationExposureWithFallback；WSL stub真实验证CPU链回退/预取消，Windows GTX1070验证GPU链auto。Win ON24/24、WSL19/19均0warnings；captraw-libs run50742158303 六jobs全部success。无真实设备移除故障注入/产品路由。


### 新 Goal Round9：Exposure 单算子负结果

- `d3d11_session_bench --exposure` 1M/21 GTX1070：0 mismatch/maxAbs0，GPU6.19/6.60ms vs CPU3.65/7.24ms，speedup P500.589×/P951.096× <1.5× exit8；smoke正确。--exposure仅研究模式，不注册门槛、不放宽标准；记录曝光独立不适合GPU与链收益归因。


### 新 Goal Round10：v2 publish终态事件桥

- bridge onPublished→main webContents.send('render-v2:event')→preload captrawV2.onEvent订阅/取消；类型契约与测试补齐（发布时host已注册lease）。typecheck5/5、build:ui3/3、unit290（272pass/0fail/18skip），产物清理。未做Electron GUI实机或真实renderer UI帧消费。


### 新 Goal Round11：renderer ack 闭环

- Consumer公开幂等retainLease；Host.ackLease单次retain/release+最终注销；main IPC render-v2:ack、preload captrawV2.ackLease、类型契约；bridge真实fake engine测试ack true/lease false/404。源46/46，真依赖typecheck5/5、build:ui、unit290(272pass/18skip)。产物清理，未做真实UI消费/Electron GUI。


### 新 Goal Round12：renderer v2 frame client

- 新增RenderV2FrameClient（订阅→submit→fetch captraw://lease→长度验证→ack）和8项fake测试；真实typecheck5/5、build:ui、unit298(280pass/0fail/18skip)。未接现有renderer组件/画布/真实产品Core/Electron GUI。


### 新 Goal Round13：FrameClient+Bridge 软件集成

- 客户端接真实bridge/fake engine/host.handle，fit+detail读字节→ack→404、registeredCount0、dispose退订，9/9通过。非Electron GUI/真实renderer UI/真实产品Core。


### 新 Goal Round14：renderer租约像素解码

- 新增decodeRenderV2Lease：rgba8 sRGB独立复制、display-p3 half-float小端→Float16Array、严格契约/长度、linear暂拒绝；5测试。真typecheck5/5、build:ui、unit304(286pass/0fail/18skip)。未接UI/ImageData/GPU上传。


### 新 Goal Round15：ImageData 构造适配

- createRenderV2ImageData适配rgba8/srgb与display-p3 float16并注入构造器测试；源6/6，真typecheck5/5、unit305(287pass/18skip)。未putImageData/真实Canvas/浏览器Float16支持验证或UI绘制。


### 新 Goal Round16：renderer RenderV2Preview UI

- 新增opt-in RenderV2Preview挂载App，status.available才显示；生成按钮走FrameClient→presentRenderV2Frame（decode→ImageData→ack→canvas put）。lease-image测试8/8、真typecheck5/5、build:ui、unit307(289pass/18skip)。未Electron实机/GUI视觉/E2E及真实Core像素。


### 新 Goal Round17：无文档挂载面板；Electron启动阻塞记录

- RenderV2Preview无条件挂载，无active文档按钮disabled；生产bundle含面板文案，真typecheck/build/unit307(289pass/18skip)。隐藏Electron启动尝试失败：electron.exe报告v24.22.0与锁定45不一致，Playwright Process failed to launch无诊断；未获得GUI验收证据，清理产物。


### 新 Goal Round18：Electron GUI 启动环境诊断

- 确认环境注入`ELECTRON_RUN_AS_NODE=1`导致Round17的electron.exe版本探测被当Node运行时（输出v24.22.0）；electron包与文件版本实为45.0.0。清除环境后直接调用electron.exe --version仍退出0x80000003崩溃，加`--no-sandbox --disable-gpu`后正常输出v45.0.0/exit0。Playwright带这两flag可启动主进程并连接inspector，但随后进程exit3221225477(0xC0000005 access violation)，无应用stderr。未取得欢迎页/可访问性/按钮/截图，GUI验收仍无证据；已清理重装产物/日志。该轮重跑typecheck5/5、build:ui成功，未改功能代码。


### 新 Goal Round19：Electron 最小运行时与 CaptRAW 隐藏启动

- 重新安装锁依赖/build成功后，最小Electron脚本（仅app.whenReady→quit）以`--no-sandbox --disable-gpu`运行输出`main-loaded`/`app-ready`并exit0（仅缓存路径权限错误），证明Electron运行时与flags可用。直接启动构建的CaptRAW(`CAPTRAW_E2E_BACKGROUND=1`, fake v2 env, flags, `.`)观察到实际electron.exe进程持续运行但无stdout；随后用`--remote-debugging-port=9333`二次启动，60s内CDP endpoint未就绪，启动命令卡住被取消。遗留测试进程PID20216以taskkill /F /T结束遭系统Access denied，无法确认窗口状态/内容，未取得任何visible/accessibility/screenshot/操作证据。再次重跑真实typecheck5/5与build:ui成功后清理仓库内node_modules/dist/.turbo/临时pnpm/日志；遗留测试进程如实保留为环境阻塞。未改功能代码。


### 新 Goal Round20：D3D11 chmixer provider

- 增加第三D3D11算子矩阵provider（有限3×3，负clamp/NaN/alpha）。修复HLSL cbuffer float[12]寄存器步长→float4 rows[3]；GTX1070 provider smoke 4097像素bad=0 rc0 0warnings。全量ON因外部GPU 97%占用性能门失败，未放宽/未宣称通过；无DSO/非Win测试新增。


### 新 Goal Round21：chmixer D3D11 DSO

- 新增captraw_chmixer_d3d11_module+smoke，GTX1070 37checks/0fail、build0warnings；WSL19/19 0warnings；总CHECK82,060。未测64字节primaries DSO路径/性能门/产品默认。


### 新 Goal Round22：chmixer DSO primaries/取消

- 64字节primaries CPU矩阵对照、非法tweak、预取消补测；smoke53checks/0fail build0warnings，总CHECK82,076。无新性能门。


### 新 Goal Round23：chmixer CPU fallback

- chmixerRgbaf32WithFallback新增，WSL stub真实Unsupported→CPU回退断言、WSL19/19 0warnings；Win provider smoke4097 bad=0 rc0 0warnings。总CHECK82,076，未接DSO/性能门。


### 新 Goal Round24：chmixer fallback Windows GPU路径

- provider smoke新增chmixerRgbaf32WithFallback GPU成功usedGpu=true对照直接结果及非法矩阵不写；4097 bad=0 rc0 0warnings。总CHECK82,076，未接性能/DSO自动回退。


### 新 Goal Round25：chmixer DSO 自动回退接线

- 模块遇恢复类GPU错误转chmixerRgbaf32WithFallback并重置DeviceLost/Error Session；正常GPU smoke53/0fail 0warnings，未注入真实GPU故障/未性能门。


### 新 Goal Round26：saturation→chmixer常驻链

- 新增saturationChmixerSession正确性；Win provider smoke4097 bad=0 rc0 0warnings，WSL19/19 0warnings。未性能门/DSO/fallback，总CHECK82,076。


### 新 Goal Round27：saturation→chmixer CPU fallback

- 新增链式fallback；WSL stub真实CPU回退断言（补include后）19/19 0warnings；Win provider4097 bad=0 rc0 0warnings。总CHECK82,076，未性能门/DSO。


### 新 Goal Round28：真实 Electron 隐藏窗口 GUI 验证

- 根因：Round19/25旧PID清理卡住导致新端口实例未启；本轮Node独立detached进程启动9335成功。先发现CAPTRAW_E2E_USER_DATA放系统TEMP时Electron报EPERM mkdir preview-cache导致whenReady未处理拒绝、无BrowserWindow；改用仓库工作区普通权限临时userData/lease后真实renderer加载成功。
- `chromium.connectOverCDP`连接真实CaptRAW Electron45隐藏窗口，目标`captraw://app/index.html` title CaptRAW，无`ELECTRON_RUN_AS_NODE`、带`--no-sandbox --disable-gpu --remote-debugging-port=9335`。Playwright可访问性/角色定位验证欢迎页`Render v2 预览`region可见、`生成 v2 预览`按钮可见且真实disabled、canvas可访问名`v2 租约帧预览`可见、面板boundingBox约321.6×207.4、`window.captrawV2`含ackLease/onEvent/status/submitIntent、`status()={available:true,leases:0}`、无pageerror/consoleerror。这为真实隐藏GUI窗口的DOM/可访问性/布局证据。隐藏窗口Playwright screenshot在fonts loaded后超时，未取得截图；无active文档所以不能点击按钮验证租约绘制/像素，不冒充active编辑/可见桌面/人工验收。新测试进程均清理，仅历史PID20216仍在；仓库node_modules/dist/.turbo/临时目录已清理。


### 新 Goal Round29：真实Electron renderer v2 IPC/租约协议全链

- 用工作区临时userData/lease、fake engine env、Electron45 flags与port9336真实隐藏窗口，CDP在页面执行`window.captrawV2`全流程：initial status `{available:true,leases:0}`→onEvent订阅→submitIntent fit(session-ui-1,generation1)→收到1条publish终态lease-fit-1→status leases1→renderer `fetch('captraw://lease/lease-fit-1')` 返回200、512字节全部为3→ackLease返回`{leaseId:'lease-fit-1',acknowledged:true}`→status leases0→故意再fetch返回404。pageErrors为空；consoleErrors仅有故意404探测产生的浏览器`Failed to load resource: ...404 (Not Found)`。自动化脚本因把预期404日志纳入consoleErrors断言返回1，所有业务协议字段正确，不篡改结果。验证了真实preload/main IPC/bridge/fake engine/renderer自定义scheme fetch全链；仍未通过活动文档UI按钮操作（无native engine/active doc），不是用户点击验收。测试进程taskkill清理，node_modules/dist/.turbo/临时目录清理；历史PID20216仍为前轮残留。


### 新 Goal Round30：真实Chromium/Electron Float16 ImageData 能力验证

- 真实Electron45/Chromium156隐藏窗口（工作区userData、flags no-sandbox/disable-gpu、CDP9337）在renderer中直接测试浏览器API，exit0：Float16Array/ImageData存在；`new ImageData(new Float16Array(16),2,2,{colorSpace:'display-p3',pixelFormat:'rgba-float16'})`成功，colorSpace display-p3、data `[object Float16Array]`、16元素、前四值[1,0.5,0,1]；2D context设置colorSpace/colorType=display-p3/float16有效，putImageData成功，getImageData指定同格式返回Float16Array，前8值[1,0.5,0,1,-1,0.25,0,1]保持负值分数。RGBA8 sRGB构造/put/get读回[255,128,0,255,0,64,255,128]精确。消除createRenderV2ImageData所用float16/sRGB构造的浏览器支持不确定性；仍未通过活动文档UI绘制到Viewport/像素截图。


### 新 Goal Round31：chmixer单算子负结果

- bench --chmixer 1M/21：0 mismatch/maxAbs0，外部GPU47%负载下CPU3.1509/3.9358ms vs GPU8.3065/12.8758ms，speedup P500.3793×/P950.3057× thresholdPassed=false；仅研究模式不注册门槛/不放宽。build0warnings。


### 新 Goal Round32：saturation→chmixer benchmark模式

- --chain-chmixer 1M/21正确性0mismatch maxAbs0.01171875 ok=true，build0warnings；外部GPU98%争用下GPU128.54/144.49ms vs CPU34.14/94.40ms，不能作空闲性能/门槛结论。


### 新 Goal Round33：D3D11 Session内存统计

- sessionDeviceBufferBytes/sessionStagingBufferBytes；Win provider精确断言4097 bad=0 rc0 0warnings；WSL19/19 0warnings。总CHECK82,076，未接自动调度。


### 新 Goal Round34：Session总预算

- maxTotalDeviceBytes/maxTotalHostBytes分配前检查；Win provider 4097 bad=0 rc0 0warnings覆盖扩容拒绝；WSL19/19 0warnings；总CHECK82,076。


### 新 Goal Round35：Windows ON全量25/25恢复通过

- 外部GPU36%时重跑：25/25 CTest、0warnings。pilot三连P50 speedup10.62–12.11×/P959.13–9.28×；session saturation三连3.27–3.31×/3.11–3.13×；saturation→exposure链三连3.37–3.44×/3.03–3.15×，全部0 mismatch且thresholdPassed=true。显式确认chmixer新增代码未回归既有硬件门槛；单算子chmixer/exposure仍不注册性能门。


### 新 Goal Round36：saturation→chmixer正式门与全量26/26

- 注册captraw_d3d11_chain_chmixer_hardware；独立三连P50speedup3.351–3.386×/P953.204–3.355×通过；全量ON26/26 0warnings，新门三连P50 2.491–2.979×/P952.372–3.630×，0mismatch maxAbs0.01171875全部通过。


### 新 Goal Round37：远端 CI 复核

- 连续新增chmixer provider/DSO/fallback、内存统计与总量预算后，captraw-libs main run50751771746六jobs全success：Windows/Ubuntu shared OFF/ON、Ubuntu GCC ASan+UBSan static、ART provenance structural validation。
- 父仓feat/kernel-rpc-gpu-legacy run50751779744 JavaScript checks Windows+Ubuntu均success。远端Ubuntu/Windows静态/共享矩阵全绿。ART-IMPORTS仍9项，没有固定版上游归档/新源码切片环境，不伪造新增import；其余macOS/真实产品Core仍待完成。


### 新 Goal Round38：可复现隐藏Electron验证脚本

- 新增`scripts/verify-render-v2-gui.mjs`与package脚本`verify:render-v2-gui`。脚本要求已装锁依赖/Electron并build:ui，使用仓库内临时userData/lease避免TEMP ACL EPERM，spawn隐藏Electron45(no-sandbox/disable-gpu/remote-debugging-port)，CDP连接后验证欢迎页Render v2预览区域/按钮disabled/canvas可见+非零布局，并在真实renderer执行captrawV2.status→onEvent→submitIntent→publish lease→fetch captraw://lease/lease-fit-1(512字节全3)→ackLease true→status leases0→故意404；只允许故意404对应浏览器日志，其他console/pageerror失败；finally taskkill进程并清理临时目录。
- 实际运行`node scripts/verify-render-v2-gui.mjs --port 9445` exit0：ok=true，panelVisible/buttonVisible/buttonDisabled/canvasVisible=true，box 321.6×207.4，flow initial leases0、eventCount1 lease-fit-1、beforeAck leases1、http200 bytes512 all3、ack acknowledged true、after leases0、after404 404、pageErrors=[]、expected404Console=[]。安装/Electron/build成功，验证后node_modules/dist/.turbo/temp工具日志清理。仍是隐藏窗口欢迎页/公开preload API，不是活动文档按钮点击/可见桌面截图。


### 新 Goal Round39：FrameClient dispose竞态修复

- status等待期dispose不再submit；lease读取期dispose拒bundle并尝试ack全部终态租约。新增2竞态测试源10/10，真typecheck5/5、build:ui、unit309(291pass/18skip)。清理产物。


### 新 Goal Round40：隐藏Electron v2 GUI/协议验证纳入远端CI

- `.github/workflows/ci.yml`新增独立Windows job `render-v2-gui`（display `Hidden Electron v2 preview and lease flow`）：checkout递归子模块、Node24.22.2、pnpm11.25.0、常规install（不跳过Electron下载）、prepare:electron、build:ui、`pnpm verify:render-v2-gui`；不替代既有Ubuntu/Windows JS checks。
- 远端run `50752881423` 三jobs全部success：JavaScript Ubuntu success、JavaScript Windows success、Hidden Electron job ID156613612120 success。job日志确认真实Windows runner：512字节/all3 true、acknowledged true、after leases0、after404404、pageErrors[]、expected404Console[]。这使隐藏窗口欢迎页面板/真实preload协议链可重复持续防回归；仍非活动RAW文档按钮点击/可见桌面截图/产品Core验收。


### 新 Goal Round41：chmixer DSO ROI/重叠/逐行取消

- smoke53→137checks/0fail build0warnings，总CHECK82,160；测试修复callback typedef/参考矩阵；未改功能。


### 新 Goal Round42：扩展测试后全量复测与CI

- GPU约29%下Win ON全量26/26 0warnings；sat→chmixer门三连P50speedup3.4898/3.0936/3.3628×、P953.1255/2.9047/3.1779×，均通过。captraw-libs run50753436874六jobs success；CaptRAW run50753443911三jobs success含Hidden Electron GUI。本轮仅复测与文档，无产品改动。


### 新 Goal Round43：CPU fallback超时边界

- WSL stub为chmixer/saturationChmixer回退增加超时不写断言；WSL19/19 0warnings。总CHECK82,160。


### 新 Goal Round44：三算子常驻链

- saturationChmixerExposureSession新增；Win provider4097 bad=0 rc0 0warnings；WSL19/19 0warnings；总CHECK82,160。无benchmark/性能门/fallback/DSO。


### 新 Goal Round45：三链CPU fallback

- saturationChmixerExposureWithFallback；WSL stub CPU路径与Win provider GPU成功均通过，Win4097 bad=0 rc0 0warnings/WSL19/19 0warnings，总CHECK82,160。


### 新 Goal Round46：三链benchmark与正式门

- --triple-chain独立三连P50speedup3.406–3.305–2.857×通过；注册captraw_d3d11_triple_chain_hardware，Win ON27/27 0warnings，新门三轮P503.3237/3.7094/3.7721×、P952.7024/3.5628/3.4798×，0mismatch maxAbs0.0234375全部通过。


### 新 Goal Round47：真实Electron中实际Bundle的FrameClient→Canvas绘制验证

- 使用esbuild将仓库真实RenderV2FrameClient/decodeRenderV2Lease/createRenderV2ImageData/presentRenderV2Frame打成8.3KB浏览器IIFE；首次通过page.addScriptTag注入被产品CSP `script-src 'self'`拒绝（安全策略正常，不绕过修改CSP或产品代码）；改用Playwright page.evaluate经CDP执行bundle文本。
- 真实隐藏Electron45 renderer中：fake公开API同步publish→真实RenderV2FrameClient解决事件/renderer fetch32字节RGBA8→真实presentRenderV2Frame→真实HTMLCanvas/2D putImageData；日志顺序严格 `submit → fetch:captraw://lease/lease-fit-1 → ack:lease-fit-1 → put`，ackCount1，canvas4×2，readImageData32字节与输入逐字节exact=true，decodedEncoding rgba8/srgb，listenersAfter=0；脚本exit0。验证的是实际模块代码在真实ChromiumCanvas的绘制/ack顺序/像素，仍使用fake公开API/fetch而非真实bridge/产品Core，也不是React UI按钮用户操作。清理node_modules/dist/.turbo/temp pnpm/日志及临时bundle/脚本。


### 新 Goal Round48：真实模块Canvas验证固化并纳入远端CI

- 新增`scripts/verify-render-v2-canvas.mjs`+package `verify:render-v2-canvas`；esbuild JS API内存bundle真实RenderV2FrameClient/decode/createImageData/present（stdin不落临时source），隐藏Electron/CDP page.evaluate执行（不触inline CSP），真实HTMLCanvas 2D put/get读回4×2 RGBA8 32字节，断言log=`submit,fetch:captraw://lease/lease-fit-1,ack:lease-fit-1,put`、ackCount1、exact=true、listenersAfter0并清理进程/目录。
- 本地`node scripts/verify-render-v2-canvas.mjs --port 9455` exit0 ok=true。`.github/workflows/ci.yml` render-v2-gui job新增该步骤；远端run `50755559555` 三jobs全success（Hidden Electron v2 preview and lease flow、Windows JS、Ubuntu JS），远程日志确认canvas断言通过。仍fake captrawV2/fetch+真实模块/Canvas，不是React UI按钮/真实bridge/真实产品Core。


### 新 Goal Round49：Float16 display-p3预览上下文修复

- presentRenderV2Frame按decoded encoding选2D上下文srgb vs display-p3/float16；新增单元P3上下文断言；租约/客户端源19/19、真typecheck5/5、build:ui、unit310(292pass/18skip)。真实Electron增强脚本实际presenter两分支exit0：RGBA8 32字节exact、Float16 P3 attributes与读回[1,-1,0.5,1,0.25,2,0,1]。


- Round49远端结果：run `50756115176` 三jobs success（Windows JS、Ubuntu JS、Hidden Electron preview/lease flow），增强canvas脚本在GitHub Windows runner真实通过Float16 display-p3上下文/像素断言。


### 新 Goal Round50：display-p3-linear Float16预览转换

- decodeRenderV2Lease支持display-p3-linear→display-p3 OETF RGB，alpha/NaN/Inf/负值/HDR；rec709-linear/非法srgb拒绝；源10/10、unit311(293pass/18skip)、typecheck5/5/build:ui；真实Electron Canvas脚本float16 linear ok=true读回half值符合期望，exit0。


- Round50远端：run `50756865557` 三jobs success；Windows runner真实Canvas脚本linear ok=true，读回0.7353515625/-0.7353515625/1.353515625等half值。


### 新 Goal Round51：rec709-linear Float16预览转换

- decodeRenderV2Lease完成rec709-linear→P3线性矩阵+OETF；源11/11、unit312(294pass/18skip)、typecheck5/5/build:ui；真实Electron Canvas脚本rec709四组all ok=true/exit0，RGBA8/direct P3/P3-linear/Rec709均通过。


- Round51远端：JavaScript checks run `50757350676` 三jobs success；Windows runner增强Canvas脚本rec709 ok=true，读回0.91748046875/0.2003173828125/0.70556640625等，linear/direct P3/RGBA8/exact均ok。


### 新 Goal Round52：复用Canvas错配保护

- presentRenderV2Frame在ack前验证实际context属性，mismatch抛fresh canvas；单测不ack不draw，源22/22、unit313(295pass/18skip)、真typecheck/build；真实Electron脚本reuse负测rejected true/ackfalse/7×7/srgb与四正向均exit0。


- Round52远端：JavaScript checks run `50757970272` 三jobs success；Windows隐藏Electron日志确认reuse.rejected=true、reuse.ack=false、srgb旧Canvas仅作负测且四正向/exact均通过。


### 新 Goal Round53：RenderV2Preview ack期间切换会话防旧帧回绘

- callback在ack完成后复查req，旧请求抛取消，presenter不putImageData；typecheck5/5/build:ui/unit313(295pass/18skip)。无活动文档按钮环境，未直接执行该竞态组件测试，仅代码审查+构建/回归，不冒充GUI E2E。


- Round53远端：JavaScript checks run `50758447912` 三jobs success（Ubuntu/Windows JS、Hidden Electron）。该远端仅证明构建/类型/既有回归，不等于活动文档组件竞态直接E2E。


### 新 Goal Round54：真实React预览组件按钮及ack挂起切会话竞态

- 可选api注入让真实RenderV2Preview挂载在隐藏Electron的独立容器，真实按钮click→fake提交/获取16字节→canvas4×1 exact/status；同root切session清canvas0×0后resolve旧ack不回绘不报错。脚本exit0/oktrue；typecheck/build/unit313(295pass/18skip)；CI新增verify:render-v2-preview步骤。非活动RAW整App/native engine。


- Round54远端：JavaScript checks run `50759540545` 三jobs success；Hidden Electron job新增React真实组件按钮/同root切会话步骤通过，成功绘制status/canvas exact与race旧ack不回绘断言。


### 新 Goal Round55：React预览ack失败与重试

- verify-render-v2-preview-component新增失败首次ack+cleanup成功→0×0/no status/alert聚合错误；重试清alert绘制4×1 exact exit0/oktrue四段。无产品代码修改；脚本由既有CI步骤执行。


- Round55远端：run `50760046291` 三jobs success；Windows Hidden Electron脚本failure/retry段通过并exit0。


### 新 Goal Round56：React预览显式display-p3路径

- 组件可选displayColorSpace默认srgb，canvas key/effect随空间重建清理；真实同root切P3，新canvas display-p3/float16，16个half读回exact，exit0；typecheck/build/unit313(295pass/18skip)。


- Round56远端：run `50760557673` 三jobs success；Windows hidden Electron真实React组件p3段确认display-p3/float16与exact，之前success/race/failure/retry与canvas脚本保持通过。


### 新 Goal Round57：React按钮四显示空间

- 组件脚本增加display-p3-linear与rec709-linear真React点击+canvas重建+期望/日志断言，exit0 oktrue；原success/race/failure/retry/direct p3通过。


### 新 Goal Round58：GPU空闲全量27项实测

- 本机nvidia-smi 0%时Windows ON 27/27 0warnings；sat→exposure三连P50speedup3.931–4.020×，sat→chmixer 4.189–4.327×，triple-chain 4.362–4.482×，P95最低3.778×，全部thresholdPassed/mismatch0。另将并行留下的4份状态文档按源码事实核对后独立提交（README/README_ZH/ARCHITECTURE/PROTOCOL-V2），未覆盖丢弃。


### 新 Goal Round59：Rec709非有限/HDR/负值边界单测

- lease-image新增NaN/+Inf/负值/HDR测试；源lease+frame-client23/23通过（仅Node源测试；无新依赖安装）。


### 新 Goal Round60：exposure DSO重叠/逐行取消

- smoke2338→2342checks/0fail 0warnings；重叠拒绝不改写+第2行取消sentinel；总CHECK82,164。


### 新 Goal Round61：saturation DSO重叠/逐行取消

- saturation module smoke1966→1970checks/0fail 0warnings；重叠不写+第2行取消sentinel，与exposure/chmixer覆盖对齐，总CHECK82,168。


### 新 Goal Round62：更新DSO测试后的GPU空闲全量27项

- nvidia-smi0%时Win ON 27/27 0warnings；三D3D11 DSO smoke saturation1970/exposure2342/chmixer137全0fail；三链门槛P50speedup4.419/4.442/4.389×、P954.402/4.043/4.231×，全部通过。


### 新 Goal Round63：独立captraw-core WSL回归

- WSL Ubuntu GCC Release临时独立构建submodule core（pin2647c6a）成功0warnings，CTest **22/22**通过、独立于Lib测试。近期Lib/Shell改动无需Core改动；证明当前提交两库可分别构建测试，但并非产品v2 Core渲染器/macOS验收。


### 新 Goal Round64：本地完整CI与三个隐藏Electron验证同轮通过

- 安装锁依赖后`pnpm ci:check` **7/7 tasks成功**，unit **314 tests：296 pass/0fail/18skip**（含Round59 Rec709非有限/HDR边界）。`pnpm prepare:electron`、`pnpm build:ui`成功；随后本机运行`pnpm verify:render-v2-gui =>0`、`node scripts/verify-render-v2-canvas.mjs =>0`、`node scripts/verify-render-v2-preview-component.mjs =>0`。真实模块Canvas四空间与真实React按钮success/race/failure/retry/p3/linear/rec709全通过。仍隐藏测试/fake transport，不是活动RAW App/macOS。清理依赖/dist/.turbo/临时日志。
