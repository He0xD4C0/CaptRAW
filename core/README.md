# captraw-core 内存原型：BufferStore 热/温/冷

> 状态：2026-12-20 候选原型。本文只描述 `core/CMakeLists.txt` 定义的
> `captraw_core` 总项目中的内存部分（`core/memory/`、`core/tests/buffer_store_smoke.cpp`）；
> root 从 `core/` 根配置构建时 CTest **22/22、17,863 checks** 通过（MSVC 与 WSL
> GCC 15；其中本内存 smoke **2603 checks**）。`core/` 下协议/RPC 组件另有各自
> README；尚未接入 `native/`、Electron、打包脚本或真实 ART/内核，也不包含线程、
> GPU、真实解码。

## 定位

`BufferStore` 是 Core 资源预算的最小可编译、可测试原型：按 key 管理像素缓冲的
字节数，显式区分 `Hot` / `Warm` / `Cold` 三层，RAM 预算由构造参数给出，冷层只写入
调用者指定的 spill 目录。它回答的是“所有权、层级转换、预算压力、落盘/读回失败和
清理归零的语义能否被确定性地实现并验证”，不是性能组件。

- **无第三方依赖**：只用 C++17 标准库（含 `<filesystem>`、`<fstream>`），不包含
  ART、`lib/`、`native/` 或 Shell 的源码；不访问网络、注册表、临时目录默认值或
  当前目录。除调用者给出的 `spill_dir` 外不写任何路径。
- **单线程**：所有调用必须由调用者串行化，内部没有锁、原子量或线程。
- **测试故障注入**：`set_spill_fault_hook` 是唯一的测试接缝，生产调用者不需要它；
  不设置时只做真实文件 I/O。

## 构建与测试（Windows MSVC 已验证）

在已执行 `vcvars64.bat` 的 x64 Native Tools 命令提示符中，从 CaptRAW 仓库根目录：

```sh
cmake -S core -B <独立构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build <独立构建目录>
ctest --test-dir <独立构建目录> --output-on-failure
```

要求 CMake ≥ 3.20、支持 C++17 `<filesystem>` 的编译器；不使用 `find_package`、
不下载依赖。默认 `BUILD_TESTING=ON`，从 `core/` 根配置注册 16 个 CTest（memory、
protocol 与 rpc 子目录）；本文只验证并说明 `captraw_core_memory_smoke`。
构建目录必须放在仓库树之外（例如 `%TEMP%` 下的独立
目录），验证后删除；测试自身在系统临时目录下创建唯一
`captraw-buffer-store-smoke-<ticks>-<rnd>` 目录，所有 spill 文件都在其子目录内，
进程结束前（含测试失败时经析构）删除。拆成独立的 `captraw-core` 仓库后把 `-S core`
改为 `-S .`。在 PowerShell 中可从仓库根执行：

```powershell
cmd /c 'call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && "C:\Program Files\CMake\bin\cmake.exe" -S core -B <独立构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release && "C:\Program Files\CMake\bin\cmake.exe" --build <独立构建目录> && "C:\Program Files\CMake\bin\ctest.exe" --test-dir <独立构建目录> --output-on-failure'
```

`core/CMakeLists.txt` 还定义了 CMake 目标 `captraw_core_memory`（静态库，别名
`captraw::core_memory`）与测试可执行文件 `captraw_core_memory_smoke`；库的公共 include
目录为 `core/memory`，测试以 `#include "buffer_store.h"` 引入。CMake 项目名是
`captraw_core`；`core/protocol/` 也有独立工程入口（见其 README），可直接单独配置。
实现与测试需要开启 C++ 异常（MSVC `/EHsc` 默认开启；CMake 未加 `-fno-exceptions`）。

## 文件

| 路径 | 作用 |
|---|---|
| `core/CMakeLists.txt` | 独立 CMake 项目 `captraw_core`：内存静态库、C++17 设置、警告选项、smoke 可执行文件与 CTest 注册，以及 protocol/rpc 子目录 |
| `core/memory/buffer_store.h` | 公共接口、`Tier` / `Status` / `Metrics`、所有权与指针生命周期契约、策略与计数口径注释 |
| `core/memory/buffer_store.cpp` | 单线程 LRU 实现、RAM 预算与溢出保护、spill 写入/读回校验、删除失败报告与孤儿文件追踪 |
| `core/memory/resource_budget.hpp` | 纯 C++17 资源预算规划 API：`BudgetInput`/`BudgetPlan` 与显式百分比水位契约 |
| `core/memory/resource_budget.cpp` | 可用内存减 GPU 共享/Electron RSS/安全余量（饱和加法）并计算 budget/high/low 的纯函数实现 |
| `core/tests/buffer_store_smoke.cpp` | 无 gtest 的独立 `main`，CHECK 风格与 `lib/tests` 一致；13 组契约测试（含高低水位与故障）；`set_spill_fault_hook` 注入确定性写失败 |
| `core/tests/resource_budget_smoke.cpp` | 无 gtest 的独立 `main`：非法输入不改输出、饱和溢出、边界取整、与 BufferStore 水位联动；69 checks |
| `core/tools/resource_probe.cpp` | `captraw_resource_probe` 平台探针 CLI：Windows `GlobalMemoryStatusEx`/`GetProcessMemoryInfo`/Toolhelp32/DXGI、Linux `/proc/meminfo`（`sysinfo` 回退）、`/proc/<pid>/status` 与 `/sys/class/drm`；支持 `--gpu-shared/--electron-rss/--reserve/--high-percent/--low-percent`、可重复 `--electron-rss-pid`、`--electron-process-tree ROOT_PID`、`--electron-process-name NAME` 与显式 `--gpu-probe`，输出物理内存、测得 RSS、可选 GPU 原始容量与预算计划（text/JSON）；GPU 容量不自动扣减 `--gpu-shared` |
| `core/README.md` | 本文 |

## API 语义

命名空间 `captraw::core`，公共头 `core/memory/buffer_store.h`。

### key、字节与生命周期

- **key**：`std::string_view` 入参，store 复制保存。合法 key 为 **1..256 字节**，每个
  字节都在可打印非空格 ASCII 范围 `0x21..0x7E`；空串、超长、含空白/控制字符/NUL/
  非 ASCII 都返回 `Status::InvalidKey`。不对 key 做大小写或 Unicode 归一化。
- **add 的 `data`**：只在 `add()` 调用期间借用，store 立即复制（Cold 直接写入 spill
  文件）；调用返回后调用者可释放。`size_bytes == 0` 返回 `Status::EmptyBuffer`，
  非零长度但 `data == nullptr` 返回 `Status::InvalidArgument`。
- **get 的输出**：数据只经 `ReadVisitor` 回调以 `const std::uint8_t*` + 字节数借出，
  **指针仅在回调执行期间有效**，回调返回即失效，不得保存、不得在回调外解引用。
  回调内不得重入同一个 `BufferStore`（包括 `metrics()` 之外的任何修改操作；
  为简单起见一律禁止），否则后续操作可能触发淘汰而使借用失效。`visitor` 为空
  返回 `Status::InvalidArgument`。
- store 不可拷贝、不可移动。`release()`/`remove()`/`clear()` 只是释放或删除 store
  自有的 RAM 缓冲或 spill 文件，不释放调用者的 `data`。

### 层级与策略

| 层级 | 驻留位置 | 是否可被预算压力淘汰 | 说明 |
|---|---|---|---|
| `Hot` | RAM | 否（pinned / 正在使用） | 直到显式 `release()`、`remove()`、`clear()`；`add(..., Hot, ...)` 是“获取/占用”入口 |
| `Warm` | RAM | 是（LRU） | 可被显式 `demote()` 落盘，或在预算压力下被淘汰并尝试落盘 |
| `Cold` | 仅 spill 文件 | 不占 RAM 预算 | 读回后变成 `Warm`（`get` 自动读回，或 `promote(key, Warm)`）或 `Hot`（`promote(key, Hot)`，同时 pin） |

- **替换策略**：可证明正确的严格 LRU。每个条目有唯一单调递增的 `last_use` 序号
  （插入、`get` 命中、`release`、冷读回都更新；`get` 的冷读回在放入 RAM 时更新）；
  淘汰时选择 `last_use` 最小的 `Warm` 条目，序号唯一所以受害者无并列、选择确定。
  每次涉及新增 RAM 占用的 `add`/`promote`/冷 `get` 都先检查预算可行性，再决定
  受害者，因此同一操作序列在两个 store 上产生相同的受害者、指标和文件内容
  （见“确定性”测试）。
- **预算可行性（全有或全无）**：令 `used = hot_bytes + warm_bytes`，
  `available = budget - used`，新驻留字节为 `size`，则
  `need = size > available ? size - available : 0`；只有现存 `Warm` 字节总量
  `evictable >= need` 时才允许操作。否则立即返回 `Status::BudgetExhausted`，**不会**
  先淘汰一部分条目再失败。`Hot` 字节永远不计入 `evictable`。任何单条目
  `size > budget` 在所有层级都被拒绝（Cold 也拒绝，因为超过整个预算的条目不可能
  被读回）。
- **预算算术**：全部用 `budget - used` 的减法形式与“是否大于可用量”的比较，避免
  `used + size` 回绕；`used > budget` 的防御分支返回 `incoming_bytes` 而不是下溢。
  `size_t` 到 `uint64_t` 的转换在目标平台为值保持转换。
- **压力淘汰**：`add(Hot/Warm)`、`promote()` 和冷 `get` 需要空间时，按 LRU 依次
  处理 `Warm` 受害者：先尝试把受害者写成 spill 文件使其变为 `Cold`（`spills++`、
  `demotions++`）；若写失败，则该受害者被丢弃（`eviction_drops++`、`spill_failures++`），
  由于 `Warm` 只是缓存，触发本次内存需求的操作仍可成功。每次受害条目离开 RAM 都
  计一次 `evictions`。`Hot` 条目永不成为受害者；被本次操作保护的 key（新插入的条目
  或正在提升的条目）也不会被选中。
- **高低水位（滞回）**：构造时 `high = low = ram_budget_bytes`，与旧硬预算行为一致。
  `set_watermarks(high, low)` 仅在 `low <= high <= ram_budget_bytes` 时成功，否则返回
  `InvalidArgument` 且水位、条目均不变。在 `add(Hot/Warm)`、冷 `get`/`promote`、
  `release` 及成功的 `set_watermarks` 后：若 `hot+warm > high`，按 LRU 溢写或丢弃
  `Warm` 受害者，直到 `hot+warm <= low` 或没有更多可淘汰项；仅在 `<= high` 时不淘汰
  （中间区保持温缓存）。`Hot` 固定项与新插入/保护项不淘汰，所以固定 `Hot` 可能让占用
  持续高于 `high`/`low`，但硬预算 `<= ram_budget_bytes` 不放松；`release` 后原 Hot
  成为可淘汰项并可能立即（包括它自身）溢写。水位压力同样计 `evictions`，成功落盘还计
  `demotions`/`spills`，失败丢弃计 `eviction_drops`/`spill_failures`。`set_watermarks`
  本身可因降低水位触发淘汰，之后刷新峰值；`high/low_watermark_bytes()` 提供只读查询。
- **预算规划（显式输入）**：`planMemoryBudget(BudgetInput, BudgetPlan&)` 是纯函数：
  `usable = physical_available`（必须 `<= physical_total`，total 非 0）；
  `reserved = saturating(gpu_shared + electron_rss + safety_reserve)`；`budget =
  max(usable - reserved, 0)`；`high = floor(budget * high_pct / 100)`、
  `low = floor(budget * low_pct / 100)`（除法分解避免 `uint64` 溢出，整数百分比
  1..100 且 `low_pct <= high_pct`）。非法输入返回 `InvalidArgument` 且不改输出。
  默认 80/60 只是原型策略参数，不是批准的自动策略；函数不查询 OS/GPU/Electron，
  不创建 BufferStore；调用者可将结果传给 `BufferStore(budget, spill)` 与
  `set_watermarks(high,low)`。低于 100 字节的小预算按整数下取整可能得到 0 水位。
- **平台内存探针 CLI（`captraw_resource_probe`）**：`core/tools/resource_probe.cpp`
  链接本规划器与 `captraw_core_memory`。Windows 调用 `GlobalMemoryStatusEx`
  取物理总量/可用量；Linux 读取 `/proc/meminfo` 的 `MemTotal`/`MemAvailable`
  （缺失时回退 `sysinfo` 的 free+buffer，均饱和换算）。GPU 共享内存、Electron RSS、
  安全余量可由 CLI 参数显式传入（默认 0）；可重复的 `--electron-rss-pid PID`
  还会测量显式给定进程的 RSS（Windows `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION |
  PROCESS_VM_READ)` + `GetProcessMemoryInfo` 的 WorkingSetSize；Linux 读
  `/proc/<pid>/status` 的 `VmRSS`），饱和累加进 Electron RSS——**不自动发现 GPU 或
  枚举 Electron 进程树**，调用者需给出所有相关 PID。`--electron-process-tree ROOT_PID`
  可重复，收集根及其全部后代：Windows `CreateToolhelp32Snapshot` +
  `Process32FirstW/NextW` 的 `th32ProcessID/th32ParentProcessID`，Linux 遍历
  `/proc/<pid>/status` 的 `PPid`；根必测，树内（及已测 PID 列表内）去重，合并累加。
  枚举失败或任一树内 PID 不可读退出 4。JSON 增 `electronProcessTreeRootPids`。
  另有可重复 `--electron-process-name NAME` 按名称匹配进程：Windows 比较 Toolhelp32
  `szExeFile`（ASCII 大小写不敏感）；Linux 精确比较 `/proc/<pid>/comm`（注意内核
  comm 通常截断为 15 字符，不含路径/完整命令行）。空名称或超过 128 字节退出 2；
  枚举失败退出 4；匹配进程在测量前退出则跳过该瞬态项，未匹配贡献 0。结果与 PID/
  进程树按已测 PID 去重并累加，JSON 增 `electronProcessNameQueries`。
  显式 `--gpu-probe`（默认关闭，不改变原有 JSON 字段）只**报告原始适配器容量**，
  不自动赋给 `--gpu-shared`（共享上限不是实际占用）：Windows 使用
  `CreateDXGIFactory1` + `EnumAdapters1` + `GetDesc1`，过滤
  `DXGI_ADAPTER_FLAG_SOFTWARE`，对完全相同的适配器条目去重，报告
  `{name,vendorId,deviceId,dedicatedVideoMemoryBytes,sharedSystemMemoryBytes}`；
  Linux 尽力遍历 `/sys/class/drm/card*/device/mem_info_vram_total`（`card` 后无 `-`
  的节点），读取可选十六进制 `vendor/device`，shared 记 0。JSON 增
  `gpuProbeOk/gpuProbeError/gpuAdapters`，文本增 `gpuAdapterCount/gpuAdapterName` 等；
  探针失败只置 `gpuProbeOk=false` 并给出 `gpuProbeError`，不改变预算规划结果/退出码。
  百分比参数范围 1..100，文本/JSON 输出 `platform`、实测物理值、显式输入与
  `plan{usable,reserved,budget,high,low}`（含 `measuredElectronRssBytes` 与
  `electronRssPids[{pid,rssBytes}]`）；无效百分比/字节值/PID 退出 2，规划非法退出 1，
  不支持的平台退出 3，PID 不可读退出 4。Windows MSVC 与 WSL GCC 目标均 0 warnings；样例：
  Windows `physicalTotalBytes=16922497024`/`available=7263113216` 与 Linux
  `total=4103983104`/`available=3372941312`（运行时值，非固定门槛）；Round53 以
  Windows 当前 PowerShell PID 重复两次测得每进程 80,146,432 bytes（+显式 1 MiB）、
  Linux 当前 shell PID VmRSS 3,817,472 bytes（+显式 1 MiB），均与 `reserved`/budget
  公式一致，坏 PID 返回 4；Linux JSON 预算算式经独立 Python 核对。Round54 进程树：
  Windows 以 PowerShell 12916 为根实得 3 个 PID（79,810,560 + 10,858,496 + 4,882,432 =
  95,551,488 bytes）；Linux 以 shell 311 为根实得 2 个 PID（3,842,048 + 4,435,968 =
  8,278,016 bytes），独立 Python 校验根包含/去重/求和/reserved/budget/high/low 通过。
  Round55 名称查询：Windows `POWERSHELL.EXE`（大小写不敏感）命中 1 个进程 77,672,448
  bytes；Linux `bash` 命中 2 个进程 3,842,048 + 8,372,224 = 12,214,272 bytes，
  `no_such_captraw_proc` 无贡献，独立 Python 核对去重/求和/预算通过；空名称退出 2。
  Round62 GPU 探针：Windows 实测一条去重后的 `NVIDIA GeForce GTX 1070`
  （vendor 4318/device 7041，dedicated 8,458,862,592 bytes、shared 8,461,248,512
  bytes）；WSL `/sys/class/drm` 存在但无 `mem_info_vram_total` 节点，
  `gpuProbeOk=true, gpuAdapters=[]`；独立 Python 核对 JSON 结构与默认模式无 gpu 字段。
  均为运行时环境值。未纳入 CTest；当前 Core 全量已为 22/22、17,863 checks
  （Round56/60 增加 `captraw_rpc_scheduler_wiring` 179 checks，含 render.superseded 与 failRenderJob/render.error 断言）。
- **失败原子性**：Hot/Warm `add` 在任何受害者被改动之前完成校验、可行性判断、
  新缓冲区分配与 map 节点插入；`promote`/冷 `get` 在淘汰任何 Warm 受害者之前
  完成校验、新缓冲区分配与 spill 文件读回校验。因此这些步骤失败时，既有条目
  （除读回失败的那个损坏冷条目自身会被丢弃外）保持不变。新缓冲区与受害者在
  同一调用内的短暂共存不对外可见，计数峰值只在操作边界采样（见 Metrics）。
  压力淘汰失败只丢弃该受害者自身，当时仍在 RAM 的其他条目和已在磁盘的冷条目
  不被修改；`Cold` 条目的 spill 文件名为从未复用的
  `captraw-buffer-<n>.spill`，写入失败后删除部分文件，因此不会覆盖旧的冷文件。
- **spill 文件**：内容就是原始条目字节，没有额外头；每个冷条目恰有一个文件。
  文件大小与内存中保存的 FNV-1a 64 位校验和用于读回时检测缺失、截断、附加字节和
  内容损坏（只防意外损坏，不是密码学认证/加密）。目录缺失、不是目录或无法查询
  返回 `Status::SpillDirUnavailable`；打开/写入/flush/close 失败返回
  `Status::IoError`。构造函数**不会**创建 spill 目录；只有 RAM 负载时目录可以
  不存在，直到第一次 Cold 操作失败，调用者创建目录后重试即可恢复。
- **目录边界**：store 只在构造时给出的 `spill_dir` 内创建/删除自己的
  `captraw-buffer-<n>.spill` 与孤儿文件；不创建目录、不触碰目录中的其他文件，
  不使用系统临时目录或当前目录等默认位置。空 `spill_dir` 在构造时抛
  `std::invalid_argument`。

### 方法一览

校验顺序即下表/头文件注释给出的顺序；失败返回对应 `Status` 且不改变 store。

| 方法 | 行为与失败语义 |
|---|---|
| `BufferStore(ram_budget_bytes, spill_dir)` | 显式预算（任意 `uint64_t`，0 合法）与显式 spill 目录（非空路径）；不创建目录、不探测存在性 |
| `add(key, tier, data, size)` | 复制并新增条目。校验顺序：`InvalidKey` → `EmptyBuffer` → `InvalidArgument`（空 data 或未知 tier 值）→ `DuplicateKey` → `BudgetExhausted`（条目大于预算）→（Hot/Warm）`BudgetExhausted`（现有可淘汰 Warm 不足）→ 分配失败 `AllocationFailed` / 写入失败 `IoError`/`SpillDirUnavailable`。Cold 直接写盘；写失败不新增条目、不计为 Cold、不留部分文件 |
| `get(key, visitor)` | 命中：Hot/Warm 刷新 LRU 后调用 visitor；Cold 先读回为 Warm（必要时淘汰 Warm）再调用 visitor。返回 `Ok` 即命中并 `hits++`；key 不存在返回 `NotFound` 并 `misses++`；其余错误（`InvalidKey`、`InvalidArgument`、`BudgetExhausted`、`IoError`、`CleanupFailed` 不会在此出现、`AllocationFailed`）既不算命中也不算未命中。`BudgetExhausted` 时冷条目保持 Cold 且文件不动。读回失败（`IoError`）时该损坏/缺失的冷条目被删除（`readback_failures++`），若其文件还在则尽力删除，删除失败会进入孤儿列表并 `cleanup_failures++` |
| `promote(key, target)` | 显式把 Cold 条目读回为 `Warm` 或 `Hot`（Hot 即 pin）。校验：`InvalidKey` → `target` 非 Warm/Hot 为 `InvalidArgument` → `NotFound` → 条目不 Cold 为 `InvalidState` → `BudgetExhausted` → 读回失败 `IoError`。成功后 `promotions++`、`readbacks++`，旧 spill 文件删除（失败记为孤儿并 `cleanup_failures++`，不使提升失败） |
| `demote(key)` | 显式把 Warm 条目落盘为 Cold。校验：`InvalidKey` → `NotFound` → 非 Warm（Hot 被 pin，需先 `release`；已是 Cold）为 `InvalidState`。写失败返回 `SpillDirUnavailable`/`IoError`，条目保持 Warm 且数据不变，`spill_failures++`，不计 `spills`/`demotions`/`cold_bytes` |
| `release(key)` | 解除 Hot 的 pin 并改为 Warm（同时更新为最近使用），之后可被淘汰；若随后超过高水位，按 LRU 溢写/丢弃温项直至低水位或无温项（可能包含刚释放项）。校验：`InvalidKey` → `NotFound` → 非 Hot 为 `InvalidState`；水位淘汰仍返回 `Ok` 并计 `evictions` 等 |
| `remove(key)` | 取消/释放入口：删除任意层级条目，Hot/Warm 立即释放 RAM；Cold 先删 spill 文件，删除失败返回 `CleanupFailed`、`cleanup_failures++`，条目保持 Cold 且仍计入 `cold_bytes`。文件本已不存在算成功。`InvalidKey` / `NotFound` 规则同上 |
| `clear(undeleted_paths = nullptr)` | “会话关闭/清空”：释放全部 RAM 条目；删除所有自有冷条目文件和孤儿文件。`undeleted_paths` 非空时先清空它，再把删除失败的路径（`std::filesystem::path`）追加进去；这些冷条目留在 store 中并继续计入 `cold_bytes`，孤儿保留追踪。仅在既无条目也无孤儿时返回 `Ok`，否则返回 `CleanupFailed`（此时可能已有部分条目被成功清除）。不触碰非 store 创建的文件；不重置累计计数与峰值 |
| `contains(key)` / `tier_of(key)` | 只读查询，不改变 LRU、不计数；非法或不存在 key 分别返回 `false` / `std::nullopt` |
| `metrics()` / `ram_budget_bytes()` / `high_watermark_bytes()` / `low_watermark_bytes()` | 返回当前字节、历史峰值和累计计数快照与三个配置值；水位 getter 为只读 `noexcept` |
| `set_watermarks(high, low)` | 校验 `low <= high <= ram_budget_bytes`；非法返回 `InvalidArgument` 不变；成功后若当前 `hot+warm > high` 按 LRU 将温项溢写/丢弃直到 `<= low` 或无温项，刷新峰值并返回 `Ok` |
| `~BufferStore()` | 等价于尽力执行 `clear(nullptr)`：删除自有 spill 文件与孤儿，忽略删除失败（不产生异常）。需要观察失败必须显式调用 `clear()` |
| `status_name(status)` | 任意枚举值都返回非空静态字符串；未知值返回 `"Unknown"` |
| `set_spill_fault_hook(hook)` | 测试用写故障注入，详见下文；传空 `std::function` 可关闭 |

### Metrics 口径

`Metrics` 所有字段为 `uint64_t`。当前字节字段由条目表实时求和得到，计数为自构造以来
的累计值，**`clear()` 不重置累计计数与峰值**。

| 字段 | 含义 |
|---|---|
| `ram_budget_bytes` | 构造时给出的 RAM 预算 |
| `hot_bytes` / `warm_bytes` / `cold_bytes` | 当前各层条目字节总和；`cold_bytes` 是冷条目逻辑字节数，不含 `spill_dir` 中未被追踪的文件 |
| `peak_ram_bytes` | 历次操作边界上 `hot_bytes + warm_bytes` 的最大值（构造时为 0；只增不减） |
| `peak_cold_bytes` | 历次操作边界上 `cold_bytes` 的最大值 |
| `hits` | 成功调用 visitor 并返回 `Ok` 的 `get` 次数（冷 `get` 读回成功且 visitor 正常返回时计 1 次命中） |
| `misses` | 因 key 不存在而返回 `NotFound` 的 `get` 次数；`remove`/`promote` 等其他方法的 `NotFound` 与 `BudgetExhausted` 不计入 |
| `promotions` | 条目由 Cold 变为 Warm/Hot 的次数（成功 `promote` 或冷 `get` 自动读回） |
| `demotions` | 条目由 Warm 变为 Cold 的次数：成功显式 `demote` + 压力淘汰中成功落盘的受害者；写失败被丢弃的受害者不计 |
| `evictions` | 因硬预算或高低水位压力离开 RAM 的 Warm 受害者个数（成功落盘成 Cold 与被丢弃的都计 1）；显式 `demote`/`remove`/`clear` 不计 |
| `eviction_drops` | `evictions` 中因 spill 写失败而被丢弃（未成为 Cold）的子集 |
| `spills` | 成功写入 spill 文件的次数：Cold `add`、显式 `demote`、压力淘汰成功落盘；一次成功写计 1 |
| `spill_failures` | 失败的 spill 写尝试次数：目录不可用、打开/flush/close 失败、注入故障，各计 1；不包含读回失败或删除失败 |
| `readbacks` | 成功把 Cold 读入 RAM 的次数（`get` 自动读回或 `promote`），检查大小与校验和后计 1 |
| `readback_failures` | 失败的 Cold 读回次数（文件缺失、大小/校验和不符、读取失败）；每次失败都会丢弃该损坏冷条目；分配新缓冲失败（`AllocationFailed`）不计入，冷条目保持不动 |
| `cleanup_failures` | 删除自有 spill 文件失败的尝试次数（提升后删旧文件、`remove`、`clear`、读回失败后清损坏文件、删除孤儿、析构时的 `clear` 内部重试等，每次失败的 `remove` 计 1） |

**峰值采样口径**：单线程下只有调用返回后的状态对外可见，因此 `peak_ram_bytes` /
`peak_cold_bytes` 是对每次操作返回时以及构造后的当前字节取最大值；单次调用内部的
中间状态（例如先淘汰再提升、新缓冲先分配再淘汰）不单独采样。`evictions` 等计数
则逐步累计每次淘汰动作。

### 关键不变量（实现与测试共同验证）

1. 每个返回 `Ok` 的 `add`/`get`/`promote`/`release`/`demote`/`remove`/`clear` 之后，
   `hot_bytes + warm_bytes <= ram_budget_bytes`；`used` 从不超过预算，零预算拒绝一切
   新增。峰值只反映边界状态，故两个峰值可分别大于预算（冷层不受 RAM 预算限制），
   但任一时刻的 RAM 边界值都不超过预算。
2. RAM 条目（Hot/Warm）必有非空、互不共享的缓冲区且 `size_bytes > 0`；Cold 条目
   没有 RAM 缓冲，必有非空 `spill_file` 与校验和，并对应一个由 store 创建的同大小
   文件（读回失败时该条目立即被丢弃）。`hot_bytes`/`warm_bytes`/`cold_bytes` 是条目
   表的求和，不维护易漂移的镜像计数器。
3. 外部无法获得可悬垂的裸指针：`add` 的输入只在调用期借用；`get` 的输出只在
   visitor 回调期间借用；store 不提供“返回内部指针”的接口。
4. 失败不产生错误的完成记账：写失败不会增加 `spills`/`cold_bytes`/`demotions`，
   也不会把失败条目算作 Cold；`BudgetExhausted` 不改变条目表、层级、字节或计数；
   显式 `demote` 失败保留原 Warm 条目可读；压力写失败只淘汰失败的那个 Warm 受害者，
   不破坏其他 RAM/冷条目；读回失败只丢弃出错的冷条目。
5. `clear()` 成功返回后 `hot_bytes == warm_bytes == cold_bytes == 0`、无条目、无孤儿、
   spill 目录中不再有 store 的文件。删除失败时返回 `CleanupFailed`，失败路径通过
   `undeleted_paths` 报告，对应冷条目的字节仍在 `cold_bytes` 中且仍可查询/重试清理。
6. `Hot` 条目不会因预算压力离开 RAM；只有 `release`（变 Warm）、`remove`、`clear`
   或 `promote`/`get` 不会影响 Hot 的字节/层级。冷条目在 `BudgetExhausted` 时保持
   Cold 且文件不动，释放 RAM 后可再次读回。
7. 同一操作序列在相同初始状态下确定性：受害者由唯一 `last_use` 决定，spill 文件名
   由单调不复用序号决定，指标、层级、读回字节、文件内容与文件名一致。

### 测试故障注入接缝

`set_spill_fault_hook(hook)` 接收
`std::function<std::optional<std::uint64_t>(const path&, std::uint64_t)>`：每次真实
spill 写入前以最终路径和负载字节数调用。返回 `std::nullopt` 表示不注入，正常写；
返回数值 `n` 表示真的先写 `min(n, size)` 字节，然后按 `IoError` 报告失败并走与真实
写错误相同的清理路径（关闭、删除部分文件、`spill_failures++`、不插入 Cold 条目）。
hook 抛异常视为在任何字节写入前的注入故障（返回 0 的等价效果）。hook 在 store
调用栈内执行，不得重入 store。它是测试接缝，生产代码留空即可。

## 已验证范围（2026-12-20，Windows x64 / MSVC 原生）

- 工具链：MSVC 19.44.35230.0（`cl` 14.44.35207，BuildTools 的 `vcvars64.bat`）、
  CMake 4.5.2、Ninja 1.13.2、生成器 Ninja；x64 Release 与 Debug 两套独立静态构建
  （`BUILD_SHARED_LIBS` 未启用，库本身总是 `STATIC` 目标）均成功，`ctest
  --output-on-failure` 两套各 **1/1 通过**；smoke 可执行文件各输出
  `captraw_core_memory_smoke: 2603 checks, 0 failures`（Round48 新增水位测试前为
  2308；新增 295 checks）。Root 全量 18 个 CTest 在 MSVC 14.44 与 WSL GCC 15 均
  22/22、0 warnings，总 checks 17,863（含 job scheduler 137、resource_budget 69、
  scheduler_wiring 210、core_jsonl_connection 144、job_terminal 54；Round56/57/58/60/61/65 已由 `CoreControlPlane`/`CoreRpcDispatcher` 接入、默认 2 槽 fit+detail 并行并生成渲染取代事件，`CoreJsonlConnection::flushRenderEvents()` 可显式写为 JSONL，事件写失败仅丢弃失败行、保留未写尾部 `deferredEvents_`（`deferredRenderEventCount()`，流恢复后补发）；Round64 `serveNextLineAndFlushEvents()` 一步写响应并排空事件（事件写失败返回 WriteFailed）；Round59 `captraw_rpc_stdio_probe --simulate-start` 在真实 OS stdio 上输出两行响应+一行取代事件；Round75 `--simulate-fail`（与 start 互斥，同时传退出2）对每个启动作业调用 failRenderJob 并额外写出对应 `render.error`；Round76 `--simulate-terminal`（三模拟flag互斥）以 completeRenderJob 合成 2x2 RGBA base 终态、真实发布租约并写出 `render.terminal`（探针不 ack）；Round80 新 fixture `stdio_probe_terminal_ack_input.jsonl` 在两次自动完成后分别 `frame.ack` 确定租约 lease-1/lease-2，校验两响应 acknowledged:true 与 6 行 LF；Round77 待取渲染事件队列硬上限 `kRenderEventCapacity=1024`，满时 superseded intent 回滚快照并返回 internal_error "queue full"；Round84 `failRenderJob` 共用该上限，满时返回 `JobFailureStatus::QueueFull` 且保持运行作业/不完成、不入队，CTest 22/22 仍 17,863 checks；Round60 `failRenderJob` 对运行作业失败入队 `render.error` 并完成作业释放槽位；Round61 `completeRenderJob` 绑定运行作业身份发布 `render.terminal` 并仅在 Published 后释放槽位，job_terminal 54 checks）。
- 构建目录位于 `%TEMP%` 下的独立目录，验证后已按明确路径删除；测试自建的临时
  spill 现场在每个用例运行中被清理（截至验证结束 `%TEMP%` 下没有
  `captraw-buffer-store-smoke-*` 残留）。仓库树中不保留构建产物。
- 13 组测试（同一可执行文件内顺序运行）：
  1. **构造与参数校验**：空 spill 路径抛 `invalid_argument`；非法 key（空、>256、
     空格、NUL、控制字符、非 ASCII）、0 字节、空 data、未知 tier、重复 key、单条目
     大于预算（Hot/Warm/Cold）、空 visitor、缺失 key、无效 get key、无效 promote
     目标、错误状态下的 `demote`/`release`、缺失目录时 `demote` 不改变 Warm 条目、
     256 字节合法 key 与 `remove`。每步核对完整 `Metrics`。
  2. **显式提升/降级**：Warm → Cold（核对磁盘文件就是原始负载字节与文件数）→ 重复
     demote 报 `InvalidState` → 冷 `get` 读回 Warm 并删文件 → 再 demote → 读回 Hot
     （pin）→ 非法 promote 目标/状态 → Hot `get`、`release`、重复 `release` → 直接
     `add(Cold)` 再读回 Warm；核对每步完整指标与最终字节逐字节一致。
  3. **LRU 预算淘汰**：满预算 3 条 Warm，`get` 后新增触发最旧者落盘；连续新增、
     冷读回触发下一最旧 Warm 落盘；核对最终冷文件内容多重集、6 个原始 key 的逐字节
     读回、每次读回后 RAM 不超过预算、最终完整计数。
  4. **Hot pin 与全有或全无**：Hot + Warm 满预算时不能容纳更大请求时返回
     `BudgetExhausted` 且不淘汰 Warm；可满足时只淘汰 Warm，绝不动 Hot；不可行请求
     （即使把所有 Warm 都淘汰也不够）不产生任何副作用；`release` 后 Hot 变 Warm 且
     可按 LRU 被落盘；核对磁盘内容与全部原始字节读回。
  5. **spill 目录缺失与恢复**：不存在的目录下 RAM 读写正常；显式 demote 返回
     `SpillDirUnavailable`、Warm 条目不变；压力淘汰写失败只丢弃该受害者、新条目
     仍加入、`evictions`/`eviction_drops`/`spill_failures` 计数正确、无 Cold 记账；
     创建目录后重试成功，随后继续淘汰/读回并核对最终完整指标和字节。
  6. **写入故障注入**：Cold add 在写 4 字节后失败、写满全长后报告失败（都返回
     `IoError`、`spill_failures++`、无条目/无残留文件/无 Cold 记账），关闭注入后
     重试成功；显式 demote 写 5 字节后失败时 `w0` 保持 Warm 可读、既有冷条目 `c0`
     文件不变且可读、无新文件、重试成功；压力淘汰写 3 字节后失败只丢弃该 Warm
     受害者、新条目加入、随后恢复正常落盘与读回；核对每一步完整指标。
  7. **冷读回失败与预算阻塞**：翻转 1 个字节（校验和失败）、外部删除文件、截断到
     7 字节三种情况均返回 `IoError`，只丢弃出错冷条目（`readback_failures++`，损坏
     文件被删除，缺失文件不计删除失败），其余条目仍逐字节可读；Hot pin 占满预算时
     冷 `get`/`promote` 返回 `BudgetExhausted` 且条目、文件、计数不变；`release`
     后冷条目读回成功并只淘汰被释放的 Warm 条目；`promote(key, Hot)` 生效且 pin，
     再 `release` 后可读；核对每步完整指标。
  8. **remove/clear 与清理失败**：remove Hot 立即释放、remove Warm/Cold、缺失 key
     与非法 key、清理后目录为空；`clear` 清空旧输出、归零当前字节、保留峰值与累计
     计数、目录为空且 store 可复用；析构清理自有文件；空 store 的 `clear`；把某冷文件
     替换为含文件的非空目录制造确定性的删除失败——`remove`/`clear` 返回
     `CleanupFailed`，`undeleted_paths` 精确报告该路径，对应条目保持 Cold 且
     `cold_bytes` 仍记账，其他条目被清除，`cleanup_failures` 递增；解除障碍后再次
     `clear` 返回 `Ok`、报告为空、目录与记账归零。
  9. **溢出/零预算/分配失败**：零预算拒绝三种层级的 1 字节条目且不写盘；预算
     `UINT64_MAX` 且已有 1 字节 Hot 时，`size == SIZE_MAX` 会被朴素的 `used + size`
     误判为空闲，实际必须返回 `BudgetExhausted` 且不改变状态；随后
     `size == SIZE_MAX - 1`（等于预算减已用）先通过预算可行性检查，但因单对象超过
     `PTRDIFF_MAX` 不可表示，在分配前确定性返回 `AllocationFailed`，Hot 条目与计数不变。100 字节预算下 `SIZE_MAX-10`、101 字节 Warm/Cold 被拒绝
     无回绕；恰好等于预算的 100 字节条目淘汰 40 字节 Warm 后成功且可读；Hot 50 +
     Warm 50 时新增 60 字节 Warm 因只有 50 字节可淘汰而返回 `BudgetExhausted`，不
     淘汰 `Q`，`Q` 原样可读。
  10. **确定性**：两个独立的 store 在各自 spill 目录执行同一脚本（Warm 新增、命中、
     压力淘汰落盘、显式 Cold 新增、Hot/`release`、冷读回、缺失 key 的
     `promote`/`get`、`remove` 冷条目、`demote`、`promote`、再次冷读回），比较脚本
     结束时的完整指标、每个 key 的存在性/层级/读取状态与完整十六进制字节、每个
     spill 文件的文件名与内容，以及随后全部读取后的最终指标；两路完全一致，并用
     独立期望的完整 `Metrics` 锁定脚本的记账结果（如 `evictions=5`、`spills=7`、
     `cold_bytes=58` 等）。
  11. **取消/关闭语义**：模拟一次会话中的 Hot 正在使用缓冲、Warm 缓存、Cold 快照；
     `remove` 取消 Hot 后立即释放预算，可在不触发任何淘汰的情况下加入同等更大 Warm
     数据；保留的 Warm/Cold 数据仍逐字节可读；`clear` 作为会话关闭清空 RAM、文件与
     当前记账，累计计数/峰值保留；已关闭会话中 key 查询为不存在、读取返回
     `NotFound` 并记未命中；同一 store 可开始新会话并加入满预算条目。
  12. **高低水位滞回**：默认水位=预算；非法 `set_watermarks` 不改状态；high=60/low=30
     下 40+30 越过高水位后淘汰 LRU 至 30，30+20=50 处于中间区不淘汰，再越过高水位时
     连汰两项至 20；冷读回在边界内保留、越过边界时更新 LRU 并汰至低水位；逐步核对完整
     `Metrics` 与层级别。
  13. **固定 Hot、setter 与落盘失败**：Hot 60+Warm 20 在 `add` 时仅受保护/固定项故保持
     80；`release` 后两支（先温项后释放项、或释放项自身占满）均按 LRU 溢写到冷层；
     降低水位立即淘汰至低水位；故障注入下 spill 失败只丢弃温受害者，无 Cold 记账，
     受保护的新项仍可读。

## 未验证 / 未做 / 已知风险

- 已验证 Windows x64 MSVC 14.44 Release、Windows Clang-cl 23.1.7 静态 Release 与 WSL Ubuntu GCC 15 Release 静态构建（各 22/22、0 warnings）；
  macOS、32 位平台、共享库/DLL 构建与安装规则（无 `install()`/导出宏）未验证；Round85 将 `resource_probe.cpp` 仅 Linux 使用的 `satMul`/`hexDigit`/`readHexId` 用 `__linux__` 条件编译隔离以消除 Windows Clang 未使用函数告警；
  `std::filesystem` 在旧 GCC 上可能需要额外链接 `stdc++fs`，本 CMake 未做该兼容处理。
  Round86 WSL GCC ASan+UBSan（RelWithDebInfo，`-fsanitize=address,undefined -fno-omit-frame-pointer`，
  `detect_leaks=1`）Core **22/22 通过**；旧 `BufferStore` 超大分配 ASan abort 例外已由
  `size > PTRDIFF_MAX` 分配前 `AllocationFailed` 修复（先做预算/可行性检查）。
- **并发**：没有锁、原子量、线程安全或重入保护，也没有把 visitor/hook 的重入限制
  变成运行时检查；多线程同时访问属于未定义行为。
- **持久性与系统故障**：只使用 `std::ofstream` 的 write/flush/close 与
  `std::filesystem`，没有 `fsync`/`FlushFileBuffers`、目录项持久化、崩溃恢复、
  期刊、临时文件重命名协议或跨进程锁。spill 文件不是事务性快照，进程崩溃/断电时
  可能留下未追踪的部分文件；文件名按序号单调递增、不复用，因此不会误读旧文件，
  但遗留文件需调用者自行清理 spill 目录。未做加密、访问控制或抗恶意篡改
  （校验和是内存中的非密码学 FNV-1a，仅用于意外损坏检测）。
- **策略范围**：实现了严格 LRU 与显式高低水位（默认等于预算；水位由调用者配置，
  本原型不从物理/显存/Electron 自动推导），未实现基于重算成本的权重、按会话/多租户
  配额、冷层容量上限或冷层淘汰（冷条目只受磁盘容量影响）。没有真实 ART/内核、
  解码、GPU/显存、NUMA、内存映射冷文件或异步 I/O；冷层是普通文件 write/read，
  没有性能数据，不能据此判断实际像素工作负载的吞吐或延迟。不要求真实磁盘性能，
  测试文件都很小且位于系统临时目录/缓存文件系统上。
- **瞬时物理内存**：为让分配失败不破坏既有条目，新缓冲区在任何受害者被释放之前
  分配；一次需要淘汰的 `add`/`promote`/冷 `get` 在执行期间，进程实际驻留可能短暂
  高于预算。预算不变量与 `peak_*_bytes` 约束/记录的是对外可见的操作边界状态
  （见 Metrics），本原型不是硬性 RSS 上限或 cgroup 配额实现。
- **失败注入的覆盖**：`SpillFaultHook` 只覆盖 spill 写入前的确定性故障（含写部分
  字节后失败）；没有覆盖真实磁盘写满、权限拒绝、打开后权限变化、读回期间的 I/O
  错误、删除部分失败的孤儿路径（孤儿追踪/重试清理代码存在，但未用测试直接注入
  删除失败；测试通过“把冷文件替换为非空目录”覆盖了删除失败的报告与恢复），也没有
  故障注入下的并发或进程崩溃测试。超出 `PTRDIFF_MAX` 的单对象现在分配前确定性拒绝
  （Round86，保持 `BudgetExhausted` 对溢出的更高优先级）；其余真实 `bad_alloc` 路径
  仍由分配器行为决定，未模拟真实内存压力下的部分分配。
- **集成**：尚未接入 `core` 的其他组件、引擎进程、`lib/`、`native/`、Electron 或
  打包/CI；本原型不包含协议、会话调度、取消令牌、FrameLease，也不替代
  `docs/ARCHITECTURE.md` 中描述的完整 Core 资源管理器。

## 许可证

GPL-3.0-or-later，Copyright (C) 2026 CaptRAW Contributors。所有新增文件带
SPDX 版权/License 头；未复制 ART 或第三方源码。
