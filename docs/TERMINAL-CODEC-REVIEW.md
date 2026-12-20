# render.terminal / FrameLeaseV2 Codec 独立复审（`wp2-rpc-terminal-review`，tree-052443e3cb82dfae）

- 日期：2026-12-20；只读复审，仅新增本报告，未改源码/测试/CMake/README，未 commit/push。
- 范围：`core/rpc/{include/captraw/rpc/terminal_codec.hpp,src/terminal_codec.cpp,tests/terminal_codec_test.cpp}`、`core/rpc/README.md` terminal 节、`docs/PROTOCOL-V2.md` terminal/租约/字段/终态顺序相关段、`packages/contracts/render-v2.ts` 的 `validateFrameLease` / `validateHistogram` / `validateTrace` / `validateCurveHistogram` / `parseRenderEventV2` terminal 分支、`tests/unit/render-v2.test.mjs` 对应用例。未审 `terminal_bridge.*`。
- 快照：`terminal_codec.hpp` SHA-256 前缀 `667269B3910B0D00`、`terminal_codec.cpp` `03E57A4773E4152E`、`terminal_codec_test.cpp` `E43D52B22741A623`、复审期间 `core/rpc/README.md` 为 14:23:30 版本（`966C57B8BEE2D5C3`，terminal 字段与计数未变）。并行改动说明：复审末尾 `terminal_bridge.*` 出现、`core/rpc/CMakeLists.txt` 于 14:31:23 增加 `captraw_rpc_terminal_bridge` 目标；本报告的构建在 14:31:19（根工程配置）及此前完成，只覆盖原 8 个/独立 7 个测试，**不评价 bridge/CMake 新目标**；若 README 随后合并 bridge 段落，以 terminal 编解码字段为准。
- 方法：逐行静态比对 TS/PROTOCOL-V2 与 C++；在 `%TEMP%\captraw-terminal-review-20261220` 独立目录用 MSVC 14.44 (`/std:c++17 /EHsc /MD /utf-8`) + CMake 4.5.2 + Ninja 重建 `core/rpc` 与 `core/`，实跑 CTest；临时 C++ 探针 + 1169 条 JSON 文本用例对 TS `parseFrameLeaseV2`/`parseRenderEventV2` 做差分（接受性、错误路径、编码后 `JSON.parse` 结构等价），并专测手构非法 UTF-8/NUL/overlong。构建与探针目录在本报告完成后清理；未跑 Clang/ASan/UBSan/fuzz。
- 结论：**协议语义、字段顺序、边界/溢出与编码安全性通过，未发现功能性 bug、越界/UB、异常泄漏或可攻击的协议输入差异，可接受为 v2 terminal/租约纯值编解码原型。** 发现 2 个仅涉及文档/手构非法 UTF-8 注释的低优先不一致、1 个测试文档计数笔误，以及少量测试盲区；均不阻塞接入。

## 低优先问题与差异

### P3-1（低 / 文档与互操作边界）README 声称“孤立代理项转义…请求均被拒绝”，实际 TS 接受孤立代理项的合法 JSON 字符串，C++ nlohmann 解析拒绝整行

- 位置：`core/rpc/README.md:481-483`、`:666-667`；TS 侧 `packages/contracts/render-v2.ts:37-39`（`nonEmptyString` 只看 `typeof`/`trim()`）与 `:464-471`（`trace` 键开放）；C++ 侧是 nlohmann 解析层，不是 `terminal_codec.cpp` 字段逻辑。
- 最小复现（实测）：合法 JSON 文本
  `{"leaseId":"\ud800","sessionId":"s","generation":1,"kind":"fit","role":"base","x":0,"y":0,"width":1,"height":1,"rowBytes":4,"encoding":"rgba8","colorSpace":"srgb"}`
  - Node 26 + TS `JSON.parse` + `parseFrameLeaseV2`：**接受**，`leaseId.length == 1`、码元 `d800`；`JSON.stringify(leaseId)` 仍为 `"\ud800"`。同样，`trace` 中键 `"\ud800"` 被 `parseRenderEventV2` 接受。
  - C++ `nlohmann::json::parse`：抛 `parse_error.101`（surrogate U+D800..U+DBFF must be followed by U+DC00..U+DFFF），整行无法解码（探针 `parse_error`）。
- 影响：仅文本解析边界。合法 UTF-8 JSON（含 `\uD800` 转义）由 JS 产物发出时可能被 C++ 整行拒绝；`terminal_codec` 本身只消费 nlohmann 值，无法表示孤立代理项。数值 `1e309` 等溢出字面量在 terminal 的必填/数值字段中确为 TS 拒绝、C++ `parse_error`，两者都拒绝；错误只在代理项字符串结论上。
- 期望/建议：把 README 措辞改为“nlohmann 拒绝非法 UTF-8/孤立代理项转义；TS 对孤立代理项在非空字符串或开放 `trace` 键中会接受，仅对超出 double 的受校验数值字段拒绝”。若未来要求与 JS 互操作，应在传输解析层明确拒绝或转义替换策略，并加回归；纯 codec 无需改。

### P3-2（低 / 仅手构非法 UTF-8 注释不一致）overlong 编码的 JS 空白被当作空白拒绝，而非按注释当作“有内容”

- 位置：`core/rpc/include/captraw/rpc/terminal_codec.hpp:74-76`（“malformed bytes ... count as content”）、`core/rpc/src/terminal_codec.cpp:77-112`（`hasNonTrimmedContent` 不校验 overlong/代理项/范围，只按首字节算长度并检查续字节位）。
- 复现（实测）：以 `nlohmann::json` 手构合法形状但 `leaseId` 为原始字节 `std::string("\xC0\xA0", 2)`（overlong U+0020）的租约，`decodeFrameLeaseV2` 返回 `InvalidRequest` @ `frame.lease.leaseId: must be a non-empty string`；`\xC0\x89`（overlong TAB）、`\xE0\x82\xA0`（overlong NBSP）同样被当空白拒绝。相反 `x\xFF`、`\xC0\xAF`、`\xC2`、`\x80` 解码接受，随后 `encodeFrameLeaseV2`/`encodeRenderTerminalV2` 由 nlohmann `dump()` 抛 `nlohmann::json::type_error.316`（非 `std::invalid_argument`），与 `README.md:439-440,663-664` 的编码器说明一致。
- 影响：仅能由调用方手构含非法 UTF-8 的 `nlohmann::json` 触发；合法 UTF-8/合法 JSON 输入不受影响。与头文件“malformed bytes 视为内容”的注释不一致，也不属于协议合法输入。
- 建议二选一：将 `hasNonTrimmedContent` 改为严格 UTF-8 解码（overlong/代理项/超范围/截断任一非法即返回 true 视为内容，交给编码器 dump 拒绝），或把注释/README 精确为“仅普通畸形字节视为内容；overlong 空白形式按解码码点判空”。低优先。

### P3-3（低 / 文档计数笔误）README 写“26 个 JS trim 空白字符逐个 + 组合”，实际为 25 个单码点 + 空串 + 组合

- 位置：`core/rpc/README.md:621-622`；`core/rpc/tests/terminal_codec_test.cpp:343-357` 的 `blankStrings()` 列出 25 个单码点（U+0009–000D、0020、00A0、1680、2000–200A、2028、2029、202F、205F、3000、FEFF）外加 `""` 与混合空白串。
- 实测：Node 对全部 Unicode 标量枚举 `trim()===''` 恰为 25 个码点；C++ 测试 token 数组也是 25 个。测试覆盖本身完整，仅计数文字应改为“25 个单字符空白 + 空串 + 组合”。

## 宽松差异 / 非缺陷说明

- 裸 `-0` 整数 token 的零符号不保留：原始 JSON `"elapsedMs":-0`、`"curveHistogram":[0,-0]`、`"trace":{"m":-0}` 被 nlohmann 解析成整数 `0`，C++ 编码为 `0.0`；TS `JSON.parse` 保留 `-0`。原始 `-0.0` 浮点形式及手构 `double(-0.0)` 则保留符号（测试 `:2342,2371-2372,2658` 验证）。`x/y` 与直方图计数本就落入 `int64_t`，必然归一为 `0`。`-0` 与 `0` 在协议“有限非负数/非负安全整数”语义上等价，README `:451-452` 声明的是数值等价而非逐字节保留，故不构成契约缺陷；仅提示不要用字节/`Object.is` 比较 `-0`。
- 溢出数字字面量 `1e309`/`-1e309`：TS `JSON.parse` 得 ±Infinity 后由终端字段校验拒绝（`render.terminal.fullWidth`/`trace.m` 等路径）；C++ nlohmann 在解析阶段抛 `parse_error`，差分 18 例均仅错误码/路径层级不同，两边都拒绝，README `:470,666-667` 已记录。
- `elapsedMs`/`curveHistogram`/`trace` 接受有限但非整数的极大值（如 `1e308`、`double::max()`）与任意非负小数，`x/y/width/height/rowBytes/generation/直方图计数`则严格要求安全整数（允许 `7.0`、`1e3`、`9007199254740991.0` 等整值浮点）；与 TS 逐条一致，差分无接受性差异。
- 手构非法 UTF-8 字符串传入编码器时抛 `nlohmann::json::type_error` 而非 `std::invalid_argument`（仅 `raw` 被忽略时不触发）；README `:663-664` 已明示，头文件 `:148-157` 的“protocol-invalid programmer input throws std::invalid_argument”宜理解为解码器可表达的协议非法值 + 非法 UTF-8 例外。

## 已核实通过项

- **RenderTerminalV2 字段与顺序**：只允许 11 个键；形状/`event` 检查先于未知键，未知键先于必填；顺序 `sessionId → generation → jobId → kind → fullWidth → fullHeight → leases`（逐项租约校验 → 身份一致性 → 角色唯一性/计数）`→ elapsedMs → curveHistogram → trace` 与 TS terminal 分支逐项一致。缺字段/显式 `null`/错类型拒绝，`leases` 非数组或空报 `render.terminal.leases`，非对象根报 `render.terminal`；`event` 必须恰为 `"render.terminal"`，专用解码器在缺失/错误 `event` 报 `render.terminal.event`，与 README `:448` 记录的通用 `parseRenderEventV2` 根/事件路径差异一致。 leases 顺序自由且解码保留原顺序。
- **身份与角色**：事件与每个 lease 的 `sessionId/generation/kind` 逐项比对在角色唯一性之前，与 TS 顺序一致；`base` 恰一，`mask/luminance/linear` 各至多一；缺 base 报 `render.terminal.leases`，第二个 base 或重复其他角色报对应 `leases[i].role`；所有角色 `histogram` 均可携带（TS 实际规则，PROTOCOL 未限制角色），`maskId` 只在 `role=mask`、`outputProfile` 只在 `role=linear`，对错角色先报角色错误，再做枚举/非空检查。
- **标识符/JS trim**：25 个 ECMAScript 空白码点（含 U+FEFF、U+2028/2029、U+00A0/U+3000 等）组成的空白-only 串和空串拒绝，原值不裁剪；U+0085/U+180E/U+200B/U+2060 视为内容接受；`\u0000` 及 NUL-only 字符串按 JS `length>0` 接受，编码转义为 `\u0000`（探针）。与前缀含真实 Unicode/引号/换行文本均可保存并往返。
- **FrameLeaseV2 数值/几何/兼容表**：`generation` 正安全整数，`x/y` 非负安全整数，`width/height/rowBytes` 正安全整数；`rgba8→srgb`、`rgba16float-le→display-p3/display-p3-linear/rec709-linear`；`rowBytes` 必须等于 `width×4/8`。`width > kMax/bpp` 与 `rowBytes > kMax/height` 的整数除法工作于 `int64_t`，在乘法前拦截，与 TS 的 `Number.isSafeInteger(product)` 等价且无溢出/UB；合法最大宽度 `2^51-1`(rgba8)/`2^50-1`(rgba16float-le) 与边界拒绝均一致。`encoding/colorSpace` 在 `rowBytes` 前校验；`width*bytesPerPixel` 溢出在紧致 `rowBytes` 比较前报 `.width`；`rowBytes*height` 溢出在紧致检查后报 `.height`，顺序与 TS 完全一致。
- **直方图**：仅数组、3 通道、每通道数组且恰 256 个、每项非负安全整数（拒负/小数/NaN/Inf/2^53/字符串/null/布尔/容器/uint64 越界，接受 `5.0`/`1e3`/`-0`）；错误路径 `.histogram`/`.histogram[c]`/`.histogram[c][b]` 精确。
- **elapsedMs / curveHistogram / trace**：`elapsedMs` 有限非负（`0`、`-0`、小数、`1e-300`、`1e308`、`DBL_MAX` 接受；负数/NaN/±Inf/非数字拒绝）；`curveHistogram` 区分省略/`null`/`[]`/非空数组，成员有限非负、无长度上限（5000 项实测），显式 `null` 编为 `"curveHistogram":null`、空数组合法且保留 `[]`；`trace` 必须对象、键开放（空键、点号、引号、换行、NUL、Unicode），值有限非负，空对象合法并编为 `{}`。解析/编码往返三态与结构等价（除上述零符号）。
- **FrameLeaseV2 额外键/raw 注入**：两对象均拒绝 `pixels/pixelData/data/bytes/buffer/base64/imageUrl/url/extra/lease/Lease` 等所有未知键并精确报子路径；`raw` 仅解码时保存原对象副本，编码时完全忽略并由类型字段重建。探针把顶层 `raw` 改成 `render.error`/`pixels`/`leases:[]`、嵌套 `raw` 加 `pixels`，编码输出保持原样且仍单行合法；未发现 `raw` 注入路径。
- **编码器**：输出 nlohmann 紧凑单行 UTF-8 JSON（无缩进/无结构空白/无尾随 `\n`/无结构外 CR/LF），只含契约键，`nullopt` 省略、外层 engaged 内层空 optional 输出 `null`、空 vector 输出 `[]`、空 map 输出 `{}`；字符串引号/反斜线/控制字符/中文由 nlohmann 转义，不能注入字段或换行。重建对象后用同一解码器复验：非法枚举强转（映射空串后校验失败）、身份不一致、缺/多 base、重复角色、几何/行字节溢出、直方图错误、非有限/负数指标全部抛 `std::invalid_argument` 且携带 `encode*: <decoder path>:`；`NaN/±Inf` 在 `dump()` 前即被解码器拒绝，不会变成 JSON `null`；分配失败按 `bad_alloc`。`toWire`/`frameBytesPerPixel`/兼容表对越界强转返回值安全（空串/0/false）。
- **测试质量**：`terminal_codec_test.cpp` 4712 checks 以字面期望/手算边界/独立路径前缀断言，不以实现输出当 oracle；覆盖 PROTOCOL-V2 四附件示例逐字符串嵌入（`:165-168`）、最小 fit 精确紧凑编码（`:604-610`）、可选三态、组合/顺序、所有枚举与不兼容表、历史最全的坏形状/null/类型/顺序/身份/重复角色/几何溢出、直方图形状与计数边界、长曲线数组、转义/注入、`raw` 忽略、手构结构体往返和编码器非法入参。`nlohmann::json` 比较为结构/数值等价，键集合另以显式期望断言。TS 自带 27 用例本轮实跑全过。
- **测试盲区（非阻塞）**：未覆盖 P3-1 孤立代理项文本用例（当前实现就是整行解析拒绝，宜在传输层还是 README 定稿后补回归）；未覆盖 P3-2 hand-built overlong 非法 UTF-8 的预期异常/拒绝分支；未测裸 `-0` token 的零符号；未显式测 `\u0000` ID/trace 键（本轮探针确认接受并转义，建议补回归）；未显式测“错角色 + 非法 `outputProfile` 枚举”同时出现时的报错顺序（实现先角色后枚举，与 TS 一致，探针差分通过）；未测超大 `trace` 键集合/对象字段数，但无长度契约限制且 nlohmann 排序为 O(n log n)，不作为安全上限承诺。
- **README/计数核对**：独立 `core/rpc` 实跑 **7/7**、0 warnings、**9693 checks/0 failures**（3603+97+40+4712+150+393+698）；根 `core/` 实跑 **8/8**、0 warnings、**12001 checks/0 failures**（另 memory 2308）。与 `core/rpc/README.md:10-16,102-127,608-667` 的计数、CTest 名称（构建时快照）及“无真实传输/渲染/事件投递/超时/桥接/未跑 Clang/ASan/fuzz”未验证声明一致；除 P3-1/P3-2/P3-3 所述三处文字外，未发现过度声明。`core/rpc/README.md` 的本地链接与代码围栏本轮抽查未发现失效（全文件链接未逐一重跑）。

## 建议处理顺序

1. 无需为编解码实现修功能缺陷；接入传输层前补 **P3-1** 文档更正 + 按选定的代理项策略补解析层回归，确认与 JS 发送端一致。
2. 修正 **P3-2** 注释或 `hasNonTrimmedContent` 严格 UTF-8 处理；修正 **P3-3** 空白字符计数为 25。
3. 有余力补 `\u0000`、裸 `-0`、错角色+非法枚举、手构非法 UTF-8 的回归断言；其余可接受。


## Lead 后续处理（2026-12-20）

结论通过；本次为低优先文档/手构输入备注，无协议合法输入功能 bug。P3-2 已改 `core/rpc/src/terminal_codec.cpp` 的 `hasNonTrimmedContent` 注释：说明手构非法 UTF-8 字节按宽松方式解码，多数算内容但 overlong 空白码点会被当空白；该行为未指定、编码器 dump 会拒绝非法 UTF8，不应依赖。P3-1/P3-3 的 README 措辞与计数（25 个 JS trim 单码点，不是 26）由 root 在桥接/计数同步时修正。并行 terminal_bridge 已落盘并由 root MSVC core **9/9 CTest** 实跑通过：terminal_bridge **4059 checks/0**、总 **16060 checks**；本复审的 8/8 12001 为 bridge 前快照。


## Round 21 后续（2026-12-20）

`terminal_codec.hpp/.cpp` 追加 `RenderErrorV2` / `RenderSupersededV2` / `RenderEventV2` 与 `decodeRenderErrorV2` / `decodeRenderSupersededV2` / `decodeRenderEventV2` / `encodeRenderErrorV2` / `encodeRenderSupersededV2`；原 `RenderTerminalV2` 解码/编码行为与路径未改，原 4712 checks 仍通过；新增 `tests/render_event_test.cpp` 650 checks（error/superseded 合法/非法/边界、聚合分派、编码器非法入参）；root MSVC core 12/12、16892 checks。此扩展不在原 terminal_codec 复审快照范围，未单独复审。
