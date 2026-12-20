# CAPTRAW_TRACE 埋点审查（WP0）

> 审查基线：2026-12-20，`HEAD=8f1f230` 加未提交改动。  
> 范围：`native/src/core.cc`、`packages/contracts/index.ts`、`tests/bench/preview-trace.mjs`、`tests/unit/preview-bench.test.mjs`、`docs/ENGINE.md:29`，并对照 `docs/ARCHITECTURE.md:75-85` 与 `tests/README.md:54`。  
> 只做静态审查；Windows 无编译器/构建产物，未执行原生编译、类型检查或真实引擎。  
> 固定 ART `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 仅下载到临时目录核对签名与回调顺序，已删除。  
> 唯一实跑：`node --test tests/unit/preview-bench.test.mjs`（1 pass，假引擎协议自测，不代表原生结果）。未改任何源码或文档（本文件除外）。

## 1. C++ 编译正确性（静态）

- 包含：`<chrono>` 已在 `core.cc:34`，新增 `<cstdlib>`（`:45`）覆盖 `std::getenv`（`:129`）。  
  `Json` 是 `native/include/core.h:7` 的 `nlohmann::json` 别名，`core.h` 由 `core.cc:1` 引入；目标标准为 C++17（`native/cmake/targets.cmake:39`）。
- 类型/初始化器：`traceElapsedMs`（`:87-89`）的 `std::chrono::duration<double,std::milli>(to-from).count()` 合法。  
  `RequestTrace` 的类内成员初始化、`reset`、返回 `Json` 的 `json(double) const`（`:90-101`）合法。  
  `{{"key", value}, ...}` 与文件已有写法一致（如 `:255-260`），三元表达式两边都是 `double`，无窄化/歧义。  
  `Json frame={...}`（`:255-258`）与原先内联构造结构相同；`frame["trace"]=trace.json(elapsed)`（`:259`）合法。
- `PreviewImageListener::imageReady`：固定 ART 上游 `src/engine/rtengine.h:283` 的 `imageReady(const procparams::CropParams &)` 与 `core.cc:262` 精确匹配。
- `DetailedCropListener::setDetailedCrop`：上游 `rtengine.h:297-300` 的 `(IImage8*, IImage8*, const ColorManagementParams&, const CropParams&, int,int,int,int,int)` 与 `core.cc:289-290` 的 9 个参数精确匹配。
- `FloatPreviewListener`：不在上游头文件中，由本项目 `native/patches/patch-float-preview.mjs:10-19` 注入 `wantsFloatPreview() const` 与 `floatPreviewReady(Imagefloat &, int x, int y, int sx, int sy, int width, int height, bool detail)`；`core.cc:159`、`:172-173` 匹配，补丁锚点 `class PreviewImageListener {` 在上游头文件 262 行存在。
- `publish`：不是 override，是内部函数 `(IImage8*, const std::string&, int=0, int=0)`（`:239`）；调用点 `:275`、`:287`、`:296` 参数均匹配。
- 新增代码没有 lambda/捕获；没有新增 printf 风格格式串，错误信息仍是 `std::string` 拼接（原有 `:183` 等未改）。未发现会导致编译失败的变量捕获、初始化器或格式串问题。
- `trace.reset` 求值：实际写法先 `const bool tracing=trace.enabled;` 再 `trace.reset(tracing,stopWaitMs)`（`:481`、`:966`）。  
  即便直接写 `trace.reset(trace.enabled,...)`，实参也在进入 `reset` 前读取，不会因 `reset` 内改写 `enabled` 出错；`reset` 也不读其他旧字段。
- 结论：**未发现确定的编译错误；只靠静态核对，未编译、未链接、未标注任何运行期保证。**

## 2. 计时语义

### 2.1 时间线

```text
update:   入口校验 -> stopProcessing[stopWaitMs] -> reset(:481) -> 参数准备(未计入) -> started(:540) -> ART/回调[rtMs] -> PNG/直方图[pngMs/histMs] -> elapsed/totalMs(:252) -> 构造/emit(未计入)
viewport: 入口校验 -> stopProcessing[stopWaitMs] -> revision(:965) -> reset(:966) -> 缓存/裁切准备 -> started(:971；非缓存路径否则在 :980 再次覆盖) -> 缓存分支或 fullUpdate/startProcessing -> ... -> publish(:252)
```

- `started` 设置点：`open:365`（不产生 preview 帧，与 trace 无关）、`update:540`、`viewport:971` 与 `:980`；`before` 走 `update(p,true)`（`:1272`），同样在 `:540` 设置。
- `markReady`（`:236-238`）只在 `trace.enabled && readyMs<0` 时记录 `now-started`；`readyMs` 在 `reset` 置为 -1（`:94`），`json()` 中 `<0` 才回退到 `totalMs`（`:97`）。  
  由于 `publish` 在取 `elapsed` 前必先调用 `markReady`（`:251-252`），且此时 `trace.enabled` 为真，该回退分支当前实际不可达。
- 时序正确性：正常串行协议下，前一次处理的 updater 线程已被 `stopProcessing` 等待结束（上游 `improccoordinator.cc:1486-1494`），`reset` 到 `started` 之间不会启动新的 ART 处理（`update` 的处理在 `endUpdateParams:564` 之后，`viewport` 的处理在 `:982-984`）。  
  因此就绪时间不会拿旧的 `started` 计算；`reset` 到 `started` 的这段墙钟只是**不计入任何字段**，并非算错。  
  若存在未被 `stopProcessing` 覆盖的迟到回调，则可能用旧/未更新的 `started`，见第 4 节未验证项。

### 2.2 各字段实际含义（行号均指 `native/src/core.cc`）

| 字段 | 起点→终点 | 实际包含 | 不包含 / 注意 |
|---|---|---|---|
| `stopWaitMs` | `:478-480`（update）、`:962-964`（viewport） | 仅 `processor->stopProcessing()` 的等待 | 不计入 `totalMs`；入口到 `stopProcessing` 前的校验不计；`close/export/whiteBalance` 等自身的 stop 不计 |
| `rtMs` | `started`（`:540` / `:971` / `:980`）→ 首次 `markReady` | fit：到 `imageReady:262`，含 ART 处理及此前的 `floatPreviewReady` 色域转换与 `.rgba16f` 写出；detail：到 `setDetailedCrop:291` 入口；缓存 detail：到 `publish:251`，已含 PNG+直方图 | 不含 reset→started 的准备、`stopWaitMs`、帧 JSON/emit；**不是纯 rtengine 计算耗时** |
| `floatConvertMs` | `floatPreviewReady:173→176`，`+=` 于 `:177` | 每次回调内 `linearPixels(...)`（格式/色域转换与分配） | 不含 `linearWindow` 写文件；`linearPixels` 抛错时不累加；同一请求内多次回调累加 |
| `floatWriteMs` | `:176→182`（`+=`） | fullDetail 分支的 `make_unique/move` 与 `linearWindow`：`writeLinearPixels` 写 `.rgba16f`、可选 HDR 线性直方图、构造 JSON | 不含 `linearPixels`；mask/亮度/主预览 PNG 不在此字段；多次回调累加 |
| `pngMs` | `publish:245→247`，`+=` 于 `:247` | 仅 `writePreview`：`fopen`、libpng 建结构/IHDR/sRGB、逐行 `png_write_row`（压缩级别 0，默认行过滤）、`png_write_end`、`fclose` | 不含 mask PNG（`:211-233`）、亮度 PNG（`:204-206`）、`linearWindow`；直方图数组零初始化不在内 |
| `histMs` | `publish:247→250`，`+=` 于 `:250` | 仅三通道 256 档直方图的像素遍历（`width*height*3` 次自增） | 不含数组零初始化、`curveHistogram` 构造（`:274`）、JSON 构造；在图像互斥锁内 |
| `totalMs` | `started`→`publish:252`（与 `elapsedMs` 同一数值） | `rtMs` 窗口 + 至 publish 的间隔 + `pngMs` + `histMs`；fit 时含 `histogramChanged:274` 的曲线直方图构造及发布准备 | 不含 `stopWaitMs`、reset→started 的准备、帧构造/序列化/emit；`trace.totalMs === elapsedMs` |

- 关系：fit 普通路径近似 `totalMs ≈ rtMs + pngMs + histMs + 间隙`；**不能把 `floatConvertMs`/`floatWriteMs` 再加到 `rtMs` 上**（它们发生在就绪前，已落在 `rtMs` 内）。  
  `stopWaitMs` 在 `totalMs` 之外。缓存 full-detail 路径下 `rtMs ≈ totalMs`，再加 `pngMs`/`histMs` 会重复计算。
- 首次 `update`：`open` 复位 `initialized=false`（`:361`），首次 update 走 `flags=FIRST`（`:542-544`），冷启动的管线初始化/解码准备进入 `rtMs/totalMs`；基准第一行 `initial` 因此不是稳态。
- `before`：`Engine::call:1272`→`update(p,true)`，`reset`/`started` 与 update 相同，`linearEnabled=false`（`:535`）、`kind="before"`（`:482`），trace 同路径附带；基准脚本未覆盖 `before`。
- 重复 publish 与累加：`trace` 只在 `update:481` 和 `viewport:966` 复位；`floatConvertMs/floatWriteMs/pngMs/histMs` 都用 `+=`，`readyMs` 只记第一次。  
  若一次请求内产生多帧（例如 fit 更新时已有 detail crop 也触发回调，或取样高质路径触发 listener），后发布的帧会带上累加值并复用首次就绪时间，`rtMs` 不代表该帧自身就绪耗时。是否实际出现多帧需真实引擎验证。

## 3. 字段一致性

| 位置 | 字段数 | 字段/说明 |
|---|---|---|
| `core.cc:96-100` 产出 | 7 | `stopWaitMs, rtMs, floatConvertMs, floatWriteMs, pngMs, histMs, totalMs`；启用时 `:259` 总是附带全部 7 个数值 |
| `packages/contracts/index.ts:332-336` | 7 | `PreviewTrace` 7 个必填 `number`，`PreviewFrame.trace?: PreviewTrace`；名称、拼写、顺序一致 |
| `tests/bench/preview-trace.mjs:14` | 7 | `traceFields` 与 C++ 完全一致；`:23` 仅汇总有限数值字段 |
| `tests/unit/preview-bench.test.mjs:16` 假引擎 | 7 | 手写同名 `trace`，detail 覆盖 `totalMs:3`；测试断言 4 行、`rtMs.p95=2`、`pngMs.p95=.25` |
| `docs/ENGINE.md:29`、`docs/ARCHITECTURE.md:77-79` | 7 | 列出的 7 个名称一致；ENGINE 只列名，未定义语义 |
| 生产透传 | — | `apps/desktop/electron/main.ts:87`、`ipc/comparison.ts:31` 用 `{...frame}` 展开，`trace` 会保留到渲染端，但没有消费方 |

- 未发现字段名拼写或总数不一致（C++、TS、bench、假引擎、两份文档均为 7 个）。  
  基准脚本和假引擎直接使用原生命令的 `file` 字段（`EngineClient` 原始协议），不经过 `PreviewFrame.url` 的宿主映射；这是既有的 wire 层与渲染层差异，不是本次 trace 引入的。
- 缺口一：`tests/README.md:54` 写“字段定义见 `docs/ARCHITECTURE.md#测量与性能门槛`”，但该节只列名称，没有字段定义。
- 缺口二：`bench` 的 `update()`（`:38`）只检查 `frame.trace` 为真，不校验 7 个键齐全且有限；假引擎自测也不校验键集合，因此 C++ 与 TS 的键漂移不会被单测发现。

## 4. 确认的问题、疑似风险、未验证项与最小修复建议

### 确认（静态可证）

1. **文档计时口径错误**
   - 事实：`docs/ARCHITECTURE.md:81` 称“从收到 update/viewport 到帧发布”，实际 `totalMs/rtMs` 从 `started`（`core.cc:540/971/980`）起算，不含 `stopProcessing` 等待与 update 参数准备，也不含帧构造/emit；`stopWaitMs` 另计且不在 `totalMs` 内。
   - 最小建议：文档改为按 2.2 节逐字段定义，明确“不是纯 rtengine 计算耗时，也不是端到端延迟”，并注明排除项（Shell 防抖、IPC、fetch、解码、GPU、绘制）。
2. **缓存 full-detail 路径字段语义不同**
   - 事实：`viewport:971-977` 在 `fullDetailContext() && fullDetailImage` 时不经过 ART，依次执行 `linearWindow`、`maskReady`、`luminanceReady`、`publishDetailWindow`；这些 `.rgba16f`/mask/亮度文件写入计入 `rtMs/totalMs` 却不计入 `floatWriteMs/pngMs/histMs`。
   - 事实：`markReady` 直到 `publish:251` 才发生，导致该路径 `rtMs` 含 PNG+直方图（`rtMs≈totalMs`）。
   - 最小建议：该路径把就绪点前移并拆分缓存重编码字段，或在文档/类型注释中明确该路径语义。
3. **`started` 与 `reset` 间窗口未归属**
   - 事实：update 的 `:481→:540`、viewport 的 `:966→:971` 以及 `:971→:980` 的缓存检查/`createCrop`/边界计算均不在任何字段内；viewport 还把 `started` 赋值两次。
   - 最小建议：每个入口在 `reset` 后只设一次 `started`，或新增明确的 `prepMs`，并统一 update/viewport 的起点。
4. **计时开销未按开关门控**
   - 事实：`trace.enabled` 只控制输出（`:259`）与 `markReady`；`floatPreviewReady:173-182`、`publish:245-250`、`:478-480`、`:962-964` 的时钟读取/浮点累加在未设置环境变量时仍执行。
   - 最小建议：用 `if(trace.enabled)` 包住计时，或提供无操作 helper；文档“未设置时不改变帧结构”可以保留，但不要暗示零开销。
5. **基准汇总混合工作负载**
   - 事实：`preview-trace.mjs:20-27` 的 `summarize()` 对 `rows` 全部行求 P50/P95，混合了冷启动 `initial`、N 次曝光 fit、单次 detail viewport；fit 行没有 `kind` 字段，只有 detail 行有。当前默认 14 行样本中 detail 或冷启动会左右 P95。
   - 最小建议：按 `label/kind` 分组（至少将 initial、fit 稳态、detail 分开），并给 fit 行加 `kind:'fit'`。
6. **环境变量语义与文档不完全一致**
   - 事实：`core.cc:129` 用 `std::getenv("CAPTRAW_TRACE") != nullptr`，在 Impl 构造时读取一次；`CAPTRAW_TRACE=0` 或空字符串同样启用，进程运行中再设置无效。
   - 最小建议：`docs/ENGINE.md:29` 写明“存在任意值即启用、启动时读取”，或让代码按非零值判断。
7. **基准错误路径可能泄漏未处理的预览 Promise**
   - 事实：`preview-trace.mjs:34-37`、`:48-50` 先创建 `engine.preview(...)`，随后 `engine.call('update'/'viewport')`；若 RPC 拒绝，`pending` 不会被 await，其 120 秒定时器和监听器仍存活，超时后产生未处理的 rejection 并拖住进程退出。
   - 最小建议：异常路径对 pending 加 `catch(()=>{})` 并取消定时器，或改用可取消的请求/预览组合 helper。

### 疑似风险

- **多帧/非 reset 操作的 trace 污染**
  - `sampleCurve:1008`、`sampleLuminance:1038/1047`、`prepareBrush:994`、`whiteBalance:917` 等也会启动 ART 处理或调用 listener，但不复位 `trace` 或 `started`；若其触发 `imageReady`/`histogramChanged`/`floatPreviewReady`，可能给上一请求的 trace 累加数值，或发布带旧 `revision/kind` 与旧 `readyMs` 的帧。
  - `trace` 成员（`:127`）无锁；当前正常路径靠 `stopProcessing` 串行化，若将来有并行 crop/listener 需加锁或改为回调局部上下文。未在真实引擎确认这些操作实际触发多少回调。
- `linearPixels` 抛错时（`:175-183`）不累加 `floatConvertMs`，且 `linearFailure` 使 `publish:240` 直接返回，错误请求不可观测；基准因此只在成功帧上统计，可能漏掉失败成本。
- 基准 `rounds` 直接 `Number(env)`（`:9`），非法/负数会静默变成 0 次或 NaN；`report.executable`（`:54`）在 `CAPTRAW_ENGINE=node` 等覆盖时只报告覆盖值，不反映真实构建身份；`elapsedMs` 是帧内 `elapsedMs`（等于 `totalMs`），不是外部 RTT。样本量小（默认 1+12+1 行）、无预热丢弃、detail 仅 1 次，不能单独作为性能门槛证据。
- `emit({{"event","preview"},{"frame",frame}})`（`:260`）会把已构造的 `frame` 再拷贝进临时 `Json`（原实现是内联构造）；trace 关闭时也发生，属于轻微热路径拷贝开销，可用 `std::move(frame)` 或传引用构造消除。

### 未验证项

- 未编译 `captraw-engine`、未做 MSVC/Clang 编译或类型检查，不能证明存在可运行二进制；`node --test tests/unit/preview-bench.test.mjs` 只验证了假 JSONL 引擎下的脚本解析，不是原生实测。
- 未运行真实 ART/引擎，未实测 `imageReady`、`histogramChanged`、`floatPreviewReady`、`setDetailedCrop` 在实际更新中的调用次数与先后。
  2.1 节关于顺序的结论来自固定 commit 上游源码（`improccoordinator.cc:601` 的 `rgb2monitor` 后由补丁插入 `floatPreviewReady`；`:639` `imageReady`；`:659` `notifyHistogramChanged`；`dcrop.cc:502` 前插入 detail 的 `floatPreviewReady`）和静态阅读，补丁后的最终行号会偏移。
- 未验证多帧场景是否在当前真实流程出现、是否存在迟到回调/数据竞争、以及缓存 detail 路径与基准 detail 结果的性能差异；`tests/integration/*` 等真实引擎回归也未执行。

## 5. 结论

- 字段名与总数在 C++、TypeScript、基准脚本、假引擎自测和两份文档间一致（7 个），未发现确定的 C++ 编译错误或 TS 字段拼写错误。
- 但 `rtMs/totalMs` 的起止点与文档“从收到请求到帧发布”的描述不符，包含 CaptRAW 侧线性预览转换/文件写入及缓存 detail 重编码，不是纯 rtengine 计算耗时。
- 计时仅在输出处受开关控制，viewport 缓存路径语义特殊，基准汇总混合冷启动/fit/detail 且错误路径有 Promise 清理问题。
- 建议先修正文档口径与基准分组/断言，再按第 4 节的最小修复处理字段归属与副作用；所有编译与真实性能结论仍需在具备工具链和构建产物的环境验证。

## 6. 复审（wp0-trace-rereview，2026-12-20）

- 复审对象：`tests/bench/preview-trace.mjs`、`tests/unit/preview-bench.test.mjs`、`docs/ARCHITECTURE.md:75-98`、`docs/ENGINE.md` 的修订；`native/src/core.cc`、`packages/contracts/index.ts` 未变。
- 已消除/确认：
  - summary 已分 `initial`/`exposure`/`detail` 三组（`preview-trace.mjs:60-66`），测试覆盖三组（`preview-bench.test.mjs:39-42`）；字段仍为同名 7 项（`traceFields:14`、`checkedTrace:28-32`）。复跑 `node --test tests/unit/preview-bench.test.mjs`：1 pass；`node --check` 两个脚本 exit 0。
  - `checkedTrace` 校验 7 字段有限非负；fit 行加 `kind:'fit'`；detail 行同样校验。`bench` 的 `update()` 只检查 `trace` 为真导致的字段缺失风险已解决。
  - ARCHITECTURE 已说明 `totalMs`/`rtMs` 口径、float 在 `rtMs` 内不可重复相加、`stopWaitMs` 不并入 `totalMs`，并明确不是 rtengine 纯计算；`tests/README.md:54` 的字段定义链接现在有对应内容。
  - RPC reject 已对 pending 挂 `catch`，未处理 rejection 已消除。
  - ENGINE 版本“0.66.0-beta.1 写 32、读 20–32”与 `packages/contracts/index.ts:431`、`:436` 一致；移除 2048 截断与 `core.cc:969-977`（只按原图边界 clamp，无 2048 上限）一致。`docs/ARCHITECTURE.md:96-98` 引用的 GPU-RESEARCH §4.1、ACR-PARITY 379 ms/M4 Pro/48 GB/29 个 Nikon HE 样本、CLOSEOUT 530.39 ms 均能对上。
- 仍遗留（核心代码未变）：
  - trace `+=` 累加、`readyMs` 只记首次、仅 `update`/`viewport` reset → 多帧或 `sampleCurve`/`sampleLuminance` 等非 reset 操作污染 trace 的风险仍在（`core.cc:94,177,182,237,247,250,481,966`），需真实引擎验证。
  - 计时仍不受 `trace.enabled` 门控（`:173-182,245-250,478-480,962-964`）；`viewport` 的 `started` 双赋值与未归属窗口仍在（`:966→:971→:980`）；`emit` 多一次 frame 拷贝仍在（`:260`）。
  - `CAPTRAW_TRACE` 仍按环境变量是否存在判定（`:129`，`=0`/空也启用）；ARCHITECTURE:77 与 ENGINE:29 只写“设置”，未说明语义。
  - RPC reject 后 `EngineClient.preview` 的 120 秒定时器仍未清理（`preview-trace.mjs:42,57` 只挂 catch）；失败进程可能延迟退出。`checkedTrace` 无负向单测，也不拒绝多余键。
  - ARCHITECTURE:85 的“浮点回调…已包含 `floatConvertMs + floatWriteMs`”对缓存 full-detail 路径不成立：该路径不调用 `floatPreviewReady`，两字段经 reset 为 0，而 `rtMs` 仍含 `linearWindow`/mask/亮度重编码；建议限定为“经过 `floatPreviewReady` 的 update/非缓存 detail”。ARCHITECTURE:83 可写明 `totalMs` 含 ART 处理本身（不止“回调等待”），终点是 `publish` 计算 `elapsed` 处（帧 JSON 构造/emit 在其后，故不计入）。
- `elapsedMs` 仍等于 `totalMs`（`:252,259`），是帧内计时而非端到端/RTT；bench 行原样记录 `frame.elapsedMs`，UI 状态也用它显示；`before` 路径与真实原生性能仍无测试。

## 7. 文档收尾状态（2026-12-20，lead）

- 已修文档项：`docs/ARCHITECTURE.md` 的 `totalMs` 已写明含 ART 处理本身、终点在 `publish` 计算 `elapsed` 处（帧 JSON 构造/emit 在其后，不计入）；`rtMs` 的“已包含 `floatConvertMs + floatWriteMs`”已限定为经过 `floatPreviewReady` 的 `update`/非缓存 `detail` 路径。缓存 full-detail 路径不调用 `floatPreviewReady`，`floatConvertMs`/`floatWriteMs` 为 reset 后的 0，而 `rtMs` 仍含 `linearWindow`、mask 与亮度重编码（以及 PNG/直方图），不能把“浮点回调已包含”泛化到该路径；`rtMs ≈ totalMs` 口径未变。
- 未修/未变（`native/src/core.cc` 计时代码未改）：`CAPTRAW_TRACE` 仍按环境变量是否存在判定，`=0`/空值同样启用且只在进程启动时读取，`ENGINE.md`/`ARCHITECTURE.md` 仍未写明该语义；`preview-trace.mjs` 的 RPC reject 仅对 pending 挂 `catch`，`EngineClient.preview`（`tests/support/engine-client.mjs:32`）的 120 秒定时器仍未取消。`+=` 累加/`readyMs` 只记首次造成的多帧污染风险、计时未按 `trace.enabled` 门控、`viewport` 的 `started` 双赋值与 reset→started 未归属窗口、`emit` 的帧拷贝仍在；`checkedTrace` 不拒绝多余键、无负向单测；`elapsedMs === totalMs` 仍是帧内计时，不是端到端/RTT。
- 仍待真实验证：原生引擎构建产物、真实 ART 回调次数/顺序与迟到回调、缓存 detail 与基准 detail 的性能差异、UI 消费及任何性能门槛结论；本文件和 §6 的结论仍只基于静态阅读与假引擎协议自测。
