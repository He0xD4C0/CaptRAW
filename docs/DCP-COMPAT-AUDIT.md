# DCP 兼容边界与回归资产审计

> 状态：2026-12-20 的只读审计与**建议**，未修改代码、测试、构建脚本或既有文档，未编译，也未运行原生 / Electron 测试。下文“应 / 建议”均未实施；不表示已达到完整 DNG 规范或 Adobe Camera Raw 的画质等效。
>
> 上游：ART 固定提交 [`1e0e12c62e4f329d30bb5624d62a23a663ffbe6b`](https://github.com/artraweditor/ART/tree/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b)，tarball SHA-256 `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855`。下载到系统临时目录并核对校验值；在临时副本上只应用 `patchInputProfileMetadata` / `patchWhiteBalanceAccess` 以核对补丁后的解析路径，读毕连同脚本删除。下文上游行号是**未打补丁**的固定源码行号；补丁后行为以补丁段为准。
>
> 覆盖结论来自源码和 `tests/suites.json` 的静态核对，不是本次实跑结果。范围只含 DCP 选择、解析、显影语义、回归资产与署名；不做 GPU / UI 调研。

### 方法与限制

- 上游事实来自对上述固定提交源码的逐行读取；160 个 DCP 的标签计数来自对该 tarball `data/dcpprofiles` 的只读解析，不是对工作区构建产物的扫描。
- 本地事实来自实际读取的 `native/`、`packages/desktop-core/`、`tests/` 与 `docs/` 文件。本次未构建 Windows 原生目标，也未运行任何测试；“现有测试覆盖”描述测试代码与 suite 接入，不宣称本次通过。
- 未验证其他 Adobe 版本、ACR 像素等效、完整 DNG 规范或跨平台浮点逐位一致；这些都不作为本审计的兼容承诺。

## 结论摘要

- **兼容基线是固定 ART 提交（`1e0e12c`）的可观察行为**；本审计为核对旧 native 还记录了“提交 + 补丁集”的历史对照，补丁集不是目标实现方式。兼容范围不是 DCP 所有作者、也不是 ACR 观感。ART 用自有 TIFF / DCP 解析器和矩阵 / HSV 表实现，不依赖 Adobe DNG SDK，只识别有限标签子集；`docs/ARCHITECTURE.md` 的兼容目标应按此狭义落地，DCP 源码导入重构时以这些语义为验收基线。
- CaptRAW 在普通校验、更新、导出、compose 和文档恢复路径上预检 DCP，避免原版 ART 的静默回退；但**严格的独立校验只发生在 `inspectInputProfile`**，真正渲染、自动嵌入和 `file:` 引用走的是 ART 的非严格解析与路径缓存。这是当前最大的边界缺口。
- 已有真实相机 RAW / 真实随包 DCP 的默认渲染回归，也有自产最小 DCP 的内容寻址、篡改和 `ProfileEmbedPolicy=2` 拒存测试；但**没有 LookTable、BaselineExposureOffset、非恒等色调曲线默认行为、不同温度间真实插值、ForwardMatrix 优先级或恶意输入的像素 / 稳定性 oracle**。
- DCP 相关原生、集成、E2E 套件均标为手动、要求 macOS 与 candidate，且不在 `tests/suites.json:3-6` 的 gate 中；本轮 Windows 环境既不能构建也不能执行它们。迁移前应先冻结 oracle 输出并把最小门禁接回自动流程。

## CaptRAW 现状（固定源码核对）

### 补丁与入口

- `native/patches/patch-art.mjs:19-145` 的 `patchInputProfileMetadata` 给 `DCPProfile` 增加默认关闭的 `strict_validation`，并增加 `ProfileName`、`UniqueCameraModel`、`ProfileEmbedPolicy` 访问器与 `validateProfile()`（`29-40`、`124-144`）。
- 同一补丁的解析加固对 `strict_` 开关外也生效：检查文件头、字节序、magic（`42` 或 `0x4352`）、IFD 偏移 / 数量、值区偏移与截断读取（`patch-art.mjs:41-67` 及 `68-116` 后段）。严格模式另拒绝重复标签、零 count、超 64 MiB 累计值区和未通过 `validateProfile()` 的标签；非严格路径保留 ART 的“后出现标签覆盖先出现标签”、零 count 当 1 等行为。
- `patchWhiteBalanceAccess`（同文件 `146-152`）只把既有的 `findXyztoCamera` 公开，供白平衡投影调用；不改 DCP 显影算法。补丁在 `scripts/build-native.mjs:52-54` 的应用顺序中先于目标构建。
- `native/src/input-profile.cc:15-52`：`inspectInputProfile` 对 DCP 新建临时 `DCPProfile(path, true)`（`37-39`，绕开 ART 路径缓存），检查 0 < 大小 ≤ 64 MiB、扩展名 `.dcp/.icc/.icm/.look` 与名称 / 机型的 UTF-8。
- 检查器返回名称、机型、`embedPolicy` 与 `toneCurve / lookTable / hueSatMap / baselineExposure / illuminants`。原生检查本身不判断相机是否匹配；匹配与“DCP 仅 RAW”在 `packages/desktop-core/src/profiles/input-profiles.ts:26-29`，机型按去空白、大写后完全相等比较，未声明机型则允许导入。
- `native/src/recipe.cc:168-222`：`colorProfile.mode` 只映射为 `auto → (cameraICC)`、`matrix → (camera)`、`embedded → (embedded)`，其余保留 `inherited` 的 `reference`（`168-184`）。`illuminant` 只检查为 0..2 的整数（`187`），不核对当前 DCP 是否真有第二光源。
- `validateInputProfile` 对 `inherited` 检查文件存在、64 位小写十六进制文件名前缀对应的 SHA-256，再依次要求 `DCPStore::getProfile` 或 `ICCStore::getProfile` 成功，否则抛出“输入配置文件不可用”（`195-222`）。`applyAdjustments` 在 `407` 应用输入配置、在末尾 `826` 调用该校验，因此 `validate` / `update` / `compose` 均经过它；`core.cc:1062` 另在导出前调用。`core.cc:553` 在 `colorProfile` 改变时标 `ALLNORAW`，`561` 在 ART 参数变化时标 `FIRST`。
- `packages/desktop-core/src/documents/mask-assets.ts:99-118`：`saveInputProfileAsset` 只对 `embedPolicy === 2` 拒绝复制到 XMP 旁车，其他取值（以及字段缺失）放行；`119-143` 的恢复只接受校验过 SHA-256 / 字节数的旁车资产。`docs/ENGINE.md:324-328` 与 `THIRD_PARTY.md:51` 已声明内容寻址、恢复校验与“嵌入声明不是许可”。

### 选择、嵌入与失败

- `native/src/core.cc:335-358` 的 `inputProfiles()`：RAW 的 `auto` 先调用 `DCPStore::getCameraProfile(camera)`，失败才试 `ICCStore::getCameraProfile(camera)`，再回退相机矩阵；显式 `matrix` 不使用 DCP / ICC。DNG 在无嵌入 ICC 时，只有 `.dng` 扩展名且 `DCPStore::getProfile(path)` 能解析出 DCP，才追加 `embedded`（`352-355`）。`open` 在 `core.cc:447-452` 对 `.dng` 用解析出的 DCP `UniqueCameraModel` 作为 `profileCamera`。
- `native/src/core.cc:145` 以 `loadAll=false` 初始化 ART；上游 `src/engine/init.cc:126-129` 据此初始化 `DCPStore(..., false)`，`src/engine/dcp.cc:2052-2063` 只登记 `{resources/dcpprofiles, user_config_dir/dcpprofiles}` 两个目录，不扫描目录、不加载 `camera_model_aliases.json`（别名仅在 `loadAll=true` 的 `2108-2117` 生效）。
- `getCameraProfile`（`src/engine/dcp.cc:2158-2184`）用**请求的相机名 + `.dcp` 精确拼路径**，没有按 DCP 的 `UniqueCameraModel` 内容做扫描。因此这里的 `auto` 是“ART 相机名到固定文件名的查找”，不是按 DCP 元数据匹配；用户导入库（用户数据目录 `input-profiles` / `captraw-profile:` 引用）不会进入 `auto`。`docs/ENGINE.md:45` 的“按 ART 原有顺序”在顺序上正确，但不应读成内容匹配或别名兼容。
- 生成 `embedded` 选择后，CAPTRAW 只是传 `(embedded)`。上游 `src/engine/rawimagesource.cc:4232-4237`：有嵌入 ICC 就用 ICC，否则 `DCPStore::getProfile(fileName)` 直接把源文件当 DCP / DNG 读取。因此**嵌入 ICC 优先于同文件 DCP**；`tests/integration/color/white-balance-reference.mjs:22-27` 覆盖了这一点。无嵌入 ICC 的 DNG 才会走 DNG IFD0 中 DCP 标签的路径；`tests/integration/color/input-profiles.mjs:57` 的 `synthetic.dng` 还表明 `auto` 仍回退矩阵，而 `embedded` 才是 DCP。
- 上游 `src/engine/rawimagesource.cc:4245-4278` 对任意 `file:` / 名称：剥掉 `file:` 后若扩展名是存在的 `.dcp` 或 `.dng`，试 DCP；失败再试 ICC；仍失败只通过 listener 打印错误，函数返回成功，随后 `colorSpaceConversion_`（`3741-3755`）以 `in == nullptr` 的默认相机矩阵继续。若 `wb.getTemp() <= 0`，即使拿到 DCP 也会跳过 DCP 分支（`3747`）。原版 ART 的失败是**静默回退**，不是拒绝。
- CaptRAW 用 `validateInputProfile` 在正常 RPC 路径上把缺失、无法加载或损坏的外部配置拦截为错误，而不是让 ART 回退；`tests/integration/color/input-profiles.mjs:44-50` 和 `profile-assets.mjs:26-33` 覆盖了缺失引用、删除缓存 ICC、内容寻址文件篡改。此保护依赖调用方走这些入口：直接的 `DCPStore` 渲染 / 自动选择仍沿用非严格解析；任意非 64 位哈希名的 `file:` 路径只检查存在与“曾成功加载”，不绑定内容哈希。

## ART 固定提交核实结果

上游文件均指上述固定提交的 `src/engine/`；行号是原版行号。

### 标签、矩阵、曲线与表

- `dcp.cc:772-790` 是全部 DCP 标签常量；`dcp.cc:991-1197` 逐项读取，标签存在但类型不符时 `toInt` / `toDouble` 多数只返回 0，而不是报错。`ColorMatrix1` 缺失直接使 profile 无效（`991-999`）；`ColorMatrix2` 只有在 `CalibrationIlluminant2` 存在（`light_source_2 != -1`）时才启用，缺少 `ColorMatrix2` 就复制主矩阵（`1078-1106`）。`ForwardMatrix1/2` 可独立存在，但在 `apply_hue_sat_map || apply_look_table` 为真且前向矩阵可用时**优先于** ColorMatrix 计算 `cam_xyz`（`1237-1239`、`1651-1761`）。除这些标签外，没有其他 DCP 标签参与解析 / 校验。
- `HueSatMap`：尺寸 50937、数据 50938 / 50939、编码 51107（`1044-1076`）；仅当 `deltas_1` 非空时 `getHasHueSatMap()` 为真（`1207`），只有 `apply_hue_sat_map` 为真才在相机到 ProPhoto 后应用（`1230-1236`、`1276-1343`）。色相插值用 `hue_interpolate`（`718-745`，注明改编自 dcamprof、GPLv3）处理跨 360° 的折返。
- `LookTable`：尺寸 50981、数据 50982、编码 51108（`1010-1042`）；`getHasLookTable()` 由非空 `look_table` 决定；只在 `setStep2ApplyState` / `step2ApplyTile` 中应用，先做 0..65535.5 与饱和 / 明度裁剪，再经 HSV 表与色调曲线（`1346-1505`）。`procparams.cc:2303-2306` 的默认值是 `toneCurve=false`、`applyLookTable=false`、`applyBaselineExposureOffset=true`、`applyHueSatMap=true`、`dcpIlluminant=0`，所以“profile 里有 LookTable / ToneCurve”不等于默认应用它们。
- `ToneCurve`（50940）按浮点 x/y 对读入，x 不等于 y 才启用（`1114-1141`）。没有 50940 时，如果 50942 字符串包含 `Adobe Systems`，ART 会注入内置的 Adobe Camera Raw 默认曲线并令 `has_tone_curve=true`（`1142-1163`）；50942 的 DNG 名称实际是 `ProfileCopyright`，ART 常量名 `PROFILE_TONE_COPYRIGHT` 只是历史命名（本次读取的 [ExifTool DNG/EXIF 标签表](https://exiftool.org/TagNames/EXIF.html) 列 0xc6fe 为 ProfileCopyright；该表仅作数据）。`BaselineExposureOffset`（51109）只读一个 SRATIONAL，启用时以 `powf(2, offset)` 缩放（`1108-1111`、`1363-1365`、`1403-1426`），没有范围校验。
- 本次只读扫描固定 tarball 的 `data/dcpprofiles` 共 160 个 `.dcp`：160 个有 `ColorMatrix1`、`CalibrationIlluminant1`、`UniqueCameraModel`、`ProfileName`、`ProfileEmbedPolicy`；124 个有 `ColorMatrix2` / `CalibrationIlluminant2`；127 个有 `ProfileToneCurve`；55 个有 `ProfileLookTableDims/Data`；0 个有 `BaselineExposureOffset`；策略取值为 `0`（34 个）和 `3`（126 个）。版权字段是混合值（如 `public domain`、`Copyright Maciej Dworak`、`RawTherapee CC0` 等），未发现 `Adobe Systems` 字符串；不能把随包 DCP 统称 CC0，也没有随包样本触发 Adobe 默认曲线分支。

### 双光源、偏好与嵌入规则

- 光源温度不是 DNG 的色温计算，而是 `calibrationIlluminantToTemperature` 的固定查表（`dcp.cc:183-269`）：已知枚举映射到 2850–7500 K 等常量，未知值返回 `0.0`；`getIlluminants()` 原样返回两个光源号、两个温度与 `will_interpolate`（`1214-1217`）。
- `will_interpolate` 只在以下情况为真：存在两个且不同的 ForwardMatrix；或有效两光源下有不同 ColorMatrix；或两套 HueSat 表均存在（`1166-1190`）。显式 `preferred_illuminant` 为 1 / 2 会禁用另一分支（`1514-1522`、`1656-1672`、`1824-1828`）；为 0 时按白平衡温度在两光源间插值：ColorMatrix / ForwardMatrix 使用预热温度的倒数线性权重（`1686-1696`、`1702-1716`、`1734-1743`），HueSat 表用同一权重混合且色相走 `hue_interpolate`（`1830-1876`）；两温度 ≤0、相等或表缺失时退回第一套表（`1831-1838`）。因此“光源 2 存在”或 `will_interpolate=true` 并不保证会做温度区间内插值；同一温度的两个光源只能离散选择或退化到一支。
- CaptRAW 已有真实 DCP 的默认回归（`NIKON D850.dcp`、`Canon EOS R5.dcp`、`FUJIFILM X-T4.dcp`）都是同一 CalibrationIlluminant 值 3 的双矩阵 / 双表配置，三个都无 `ProfileToneCurve`、`LookTable`、`BaselineExposureOffset`。它们验证了离散切光源、关闭 HueSatMap 和矩阵模式的实际像素变化；`tests/integration/color/input-profiles.mjs:25-33` 只断言“不同”和默认输出等于旧参考二进制，不是逐开关的 ART 数值 oracle。真正不同温度（2850 / 6500 K，含 4000 K 取值）的覆盖来自自产 DNG 测试，见下节。

### 严格校验实际覆盖到哪里

- `validateProfile()`（补丁 `patch-art.mjs:68-116`）校验的是：50921 必为 SRATIONAL×9；50922 / 50964 / 50965 若存在也须 SRATIONAL×9；50778 / 50779 若存在须 SHORT×1；50941 / 51107 / 51108 若存在须 LONG×1；51109 若存在须 SRATIONAL×1；50708 / 50936 / 50942 若存在须 ASCII 或 BYTE；50941 若存在必须在 0..3；HueSat / Look 表的 dims 必须为 LONG×3、数据必须 FLOAT×count，且 h、s、v 与数据 count 满足 h·s·v = count/3（s≥2，h·s·v ≤ 10,000,000），没有 dims 却有数据（HueSat 的 50939 也包括）拒绝；50940 若存在须 FLOAT×偶数 count≥4，且所有 x / y 有限、x 严格递增、x / y 在 [0,1]。
- 它**不**检查矩阵、ForwardMatrix、HueSat / Look 数据、BaselineExposureOffset 的数值有限性或范围，也不检查 50778 / 50779 光源号的合法性；只拒绝重复标签、零 count 等结构异常。`DCPStore::getProfile`（`dcp.cc:2132-2156`）调的是默认 `strict_validation=false` 的构造函数并永久缓存到进程级 `profile_cache`，所以 `validate` / `export` / `update` 的 `validateInputProfile` 不会执行上述结构化检查，嵌入式 DNG 的 `getProfile(path)` 同样不会。

## 已有测试与回归资产

| 资产 / 测试 | 实际覆盖 | 关键缺口 |
|---|---|---|
| `tests/fixtures/generators/profile-assets.py` | 自产 CC0 最小 DCP：单光源 D65、一个 ColorMatrix1、可选名称 / 机型 / `ProfileEmbedPolicy`、一个色调曲线；也有“错误机型 / 禁止随附 / 无机型 / 损坏”样本，magic 写成 `RC`（0x4352）。 | 无 HueSatMap、双光源、ForwardMatrix、LookTable、BaselineExposureOffset；不是真实相机数据。 |
| `tests/fixtures/generators/synthetic.py`、`white-balance-reference.py` | 自产 CC0 Bayer DNG；后者含三个双光源（2850 / 6500 K）DNG 与一个同时嵌入 ICC 和 DCP 的 DNG，矩阵为两条对角矩阵。 | 双光源 DNG 无 HueSat / Look / 曲线；sRGB PNG 的嵌入 ICC 只覆盖非 RAW 自动路径。 |
| `tests/integration/color/input-profiles.mjs` | 三台真实 CC0 RAW 的 `auto` 为 DCP（断言有 HueSatMap 与两光源）；默认 PNG SHA 与 `artProfile` 等于旧 `captraw-art-reference`；矩阵、关 HueSat、光源 1 / 2 各自改变 PNG SHA；Nikon 外部 `file:` 继承与 undo / 恢复；缺失外部配置、删缓存 ICC、非法 `colorProfile`（含 `embedded`、越界 illuminant）被拒；合成 DNG 的嵌入 DCP 与非 RAW PNG 的 ICC 路径。 | 不比较每个开关的数值 oracle；`matrix.tiff` 对 ART CLI 的逐值比较在 `tests/support/inspect/inspect-input-profiles.py:18-23`，该脚本没有被测试命令引用，需人工另跑。 |
| `tests/integration/color/white-balance-reference.mjs` | 双光源嵌入 DNG 在 2850 / 4000 / 6500 K 解出白平衡系数，与 Colour Science 参照最大误差 <1e-10；preview / compose 系数一致，两个独立进程的整幅 TIFF16 一致；嵌入 ICC 优先于 DCP 的白平衡测试。 | 只验证白平衡矩阵投影与中性灰片；不验证 HueSat / ForwardMatrix 在中间温度的内插，也无真实 DCP 的中间温度 oracle。 |
| `tests/integration/color/profile-assets.mjs` | 遍历随包 DCP 逐个要求严格检查器返回 `dcp`；自产 DCP 的导入、机型、去重、元数据；内容寻址文件被改写后 inspect / validate / export / 保存全部拒绝；外部绝对路径由 `restoreRecipeMasks` 先快照再使用；可移植 XMP + 旁车资产在删除原库、搬移、重命名、另存后 TIFF16 字节相等；清单缺失 / 路径穿越 / 字节数或哈希不符 / 符号链接 / 零点引用被拒；`ProfileEmbedPolicy=2` 不覆盖已有 XMP。 | 是“检查器接受 / 资产事务与拒绝”覆盖，不是随包 160 个配置的像素检验；只测策略 2，未测 0 / 1 / 3 / 缺失 / 非法值 / 其它合法但奇怪的字段。 |
| `tests/e2e/color/input-profiles-e2e.mjs` | 后台隐藏 Electron：实际控件出现与隐藏；矩阵、关 HueSat、光源 1 / 2 改变 canvas data URL；undo / redo 像素相等；保存重开恢复光源 2；缺配置报错且保留当前图；继承引用切换后仍保存为资产；DNG 嵌入选项；矩阵导出。 | 仍是 `manual:true`、`platform:darwin` 的 E2E，不是全平台门禁；测试所用配置不提供 LookTable、BaselineExposureOffset 等控件，故未覆盖这些分支。 |
| `tests/unit/enhanced-profiles.test.mjs:79-101` | 只验证 Look / profile 的同步分组、基础 DCP 必须唯一匹配相机、便携引用恢复契约；`core.call` 是伪造的。 | 不是 DCP 解析或实际像素测试。 |

`tests/suites.json:3-6` 的 `pr` / `macos-smoke` / `release` gate 只含 `unit` 与少数基础套件；`native.color`、`integration.color`、`e2e.color` 分别标为 `manual:true`、要求 `candidate` 与 `platform:darwin`（`77-86`、`125-134`、`173-182`）。`scripts/build-native.mjs:20` 在非 macOS ARM64 直接拒绝构建。因此当前新环境不能把这些“已有测试”当作持续生效的兼容门禁。

## 最大缺口（按回归风险排序）

1. **严格校验只覆盖检查器 / 导入，不覆盖真实渲染路径。** 重复标签、表中 dims 与数据 count 不匹配、零 count、畸形标签在 `inspectInputProfile` 会被拒，却可经旧 ARP 的 `file:` 引用、`validate` / `export` 或嵌入 DNG 进入 `DCPStore::getProfile` 的非严格解析；`hsdApply` 直接用 dims 算出的索引读取 `table_base[e00_index]` 等（`dcp.cc:1911-1934`、`1969-2018`），没有容量检查。现有`损坏.dcp` 只是 7 字节坏头，无法暴露这些情况。建议把“所有外部 / 嵌入 DCP 在进入显影前都过同一严格边界，否则明确失败”作为目标，并纳入模糊与越界回归；不要继续扩大宽松解析面。
2. **合法但歧义的 DCP 没有约定。** 例如 `CalibrationIlluminant2` 存在但 `ColorMatrix2` 缺失、光源号未知或两温度相等、`preferred_illuminant=2` 指向不存在的第二光源、存在 `HueSatMapData2` 但没有第二光源、ForwardMatrix 与 ColorMatrix 并存、50940 的 y 不单调、非恒等 50940 但默认不启用、50941 缺失。部分在严格检查器允许或忽略，部分在渲染时静默退化；“字段存在”不等于“会起作用”。这些需要一张写明的支持 / 拒绝 / 退化矩阵和对应回归，而不是依赖偶然解析顺序。
3. **ProfileEmbedPolicy 只实现了一个分支。** ExifTool 标签表给出 0=Allow Copying、1=Embed if Used、2=Never Embed、3=No Restrictions；CaptRAW 只在保存旁车时拒绝 `2`，上游 ART 完全不读该标签。当前测试只证明 2 会阻止保存且已有 XMP 字节不变；0 / 1 / 3 / 缺失 / 越界值、恢复后再保存、自动选择与嵌入 DNG 的差异都未覆盖。尤其应固定“技术嵌入策略不是版权许可”的文字与测试，避免把 Tag 值当成再分发授权。
4. **LookTable / BaselineExposureOffset / ToneCurve / ForwardMatrix 的像素语义没有 oracle。** 随包 55 个带 LookTable 的配置只在检查器循环中过一遍；127 个带 ProfileToneCurve，但三个默认真实 RAW 测试对象都不带；0 个随包配置带 BaselineExposureOffset；Adobe 默认曲线分支（50942 含 `Adobe Systems` 时注入内置表）也没有测试。不能从“inspector 接受 160 个”推导“这 160 个的 LookTable / 曲线输出与 ART 一致”。
5. **双光源插值覆盖偏窄。** 当前真实 DCP 测试只覆盖同温度两光源的离散偏好切换；自产 DNG 覆盖了不同温度矩阵的白平衡投影与导出，但没有带 HueSatMap / ForwardMatrix / 不同温度的完整显影 oracle，也未测逆序温度、相等温度、未知光源、温度区间端点与区间外外推。仅凭 `illuminants.length === 2` 不能证明内插正确。
6. **来源变化、缓存与自动选择的环境隔离仍有盲区。** 内容寻址（64 位十六进制）有测试覆盖，桌面恢复也会把外部 `file:` 引用复制成私有快照；但直接核心调用使用任意文件名时，`DCPStore` / `ICCStore` 按路径字符串永久缓存（`dcp.cc:2132-2156`），文件替换后可继续用旧对象，且校验先要求“存在”并有 64 位哈希名判定，普通外部文件名没有内容绑定。`DCPStore::isValidDCPFileName` 允许 `.dng`，而 `inspectInputProfile` 不接受 `.dng` 导入；`loadAll=false` 下相机名与文件名的大小写 / 别名也没有测试。`auto` 还可能被 `user_config_dir/dcpprofiles` 中的同名文件改变，测试必须隔离 settings 目录。
7. **回归没有自动门禁，且 oracle 生产链不完整。** 颜色套件是手动的 macOS 专用 suite；`inspect-input-profiles.py` 的 ART CLI 对比靠人工触发；测试夹具由 `profile-assets.py` 等预先生成在 `artifacts/`，测试本身只消费结果。ART 运行时移除后，现有 `captraw-art-reference` 不可再作为随手可得的验证器；不提前冻结二进制 / 输出 / 补丁清单，迁移就会把“相同”降级为口头约定。

## 建议的兼容回归夹具矩阵（冻结输入 + ART oracle）

以下均为**提案**，本次不创建文件。Oracle 建议由固定的旧 `captraw-art-reference`（同一 ART 提交与完整补丁集，记录二进制 SHA-256）在隔离的 settings / cache 下一次性生成，并冻结 16 位 TIFF（必要时附 8 位 sRGB 预览哈希）、参数文本、错误阶段与 SHA-256；测试运行时只比较冻结输入与 oracle，不重算、不读取用户 `dcpprofiles`。同平台 / 同构建先要求逐字节相等；若跨平台只差浮点末位，必须把最大 16 位码值差写入基线并公开说明，不默认静默放宽。图像类 fixture 优先使用已有 CC0 RAW 与自产 CC0 DNG / DCP；Adobe 配置文件只作**用户本地、不入库**的可选 oracle，仓库只记录其 SHA-256 与运行方式，不复制文件。

| ID | 冻结输入 | ART oracle / 预期 | 断言重点 |
|---|---|---|---|
| F01 | 现有 `nikon-d850.NEF`、`canon-r5.CR3`、`fuji-xt4.RAF` 的默认 `auto`、矩阵、关 HueSat、光源 1 / 2 的完整 ARP 与固定 settings | 各组合的固定 16 位 TIFF + 默认 8 位 PNG 哈希 | 首次迁移后基线不漂移；默认输出与旧 gate 一致；比现有“SHA 不同”更强。 |
| F02 | 自产单光源 DCP（现有 `有效 配置` 的字节）在固定 Bayer DNG 上，`toneCurve` 开 / 关、矩阵模式、`inherited` 与 `auto` 映射 | 每个组合的 TIFF 与参数文本 | 独立检查器元数据正确；曲线开与关改变像素；同一字节在搬移 / 重编码后哈希与像素一致。 |
| F03 | 自产“全功能”DCP：两个不同温度光源、ColorMatrix1/2、ForwardMatrix1/2、HueSatMap dims + data1/2 + encoding、LookTable dims + data + encoding、非恒等 ToneCurve、非零 BaselineExposureOffset、名称 / 机型 / 版权字段；分别保存为合法与故意缺字段的变体 | 每个开关组合的 TIFF；缺必需标签的变体在检查器与渲染入口均明确失败 | 覆盖默认关闭的 LookTable / ToneCurve；HueSat 开 / 关、前向矩阵切换、曲线 / 查表的实际像素贡献；环境的每个布尔字段都真正被断言。 |
| F04 | 同上，白平衡固定在低于 / 等于 / 位于 / 高于两温度之间的 5–7 个点（含反向排序与两温度相等变体），`illuminant=0/1/2` | 各点 TIFF、白平衡系数与参数文本 | 覆盖区间内插、端点、区间外、逆序、相等、偏好选择；区分“离散选表”与“按温度混表”；对矩阵与 HueSat 分别断言。 |
| F05 | 真实随包 LookTable / ToneCurve DCP（如本次扫描的 `Canon EOS 6D Mark II.dcp`，以构建产物为准并冻结其 SHA-256）作用在自产 Bayer 输入上，逐项开 / 关 | 各组合 TIFF 与 `job` 参数文本 | 至少一个真实 LookTable 与真实曲线走完整像素链路；若随包资源改变，夹具 SHA 变化必须使测试失败。 |
| F06 | 嵌入 DNG 四变体：仅 DCP、仅 ICC、ICC + DCP、有 DCP 标签的非 `.dng` 原始文件（或合法 `.nef` 别名）；另加 DNG 无法解析 | `inputProfiles` 选项 / 元数据；可渲染者的 TIFF；不可用分支的明确结果 | 固定“嵌入 ICC 优先”“仅 `.dng` 且可解析才提供 embedded DCP”“`auto` 仍可回退矩阵”；防止用扩展名开关误判。 |
| F07 | 自产 DCP：无 50940 且 50942 文本包含 / 不包含 `Adobe Systems`；`toneCurve` 开 / 关；另备用户本地真实 Adobe DCP 的可选运行表（不入库） | 内置默认曲线是否注入的元数据、两组合 TIFF；真实 Adobe 仅作本地对照 | 覆盖 ART 的默认曲线分支而不复制 Adobe 数据；明确 UI 显示能力与实际应用是两件事。 |
| F08 | ART 固定 tarball 的 160 个随包 DCP 的逐文件 SHA-256 清单 + 检查器 JSON（名称、机型、策略、能力、光源） | 冻结的 JSON 清单与所有检查器通过结果 | 迁移后同字节输入得到同元数据；策略 0 / 3、版权字段与来源可审计；不把该检查当成像素兼容证明。 |
| F09 | 同一自产 DCP 分别带 50941 = 0 / 1 / 2 / 3 / 缺失 / 越界（若检查器允许）；已有 XMP 与不存在 XMP 两种保存情形 | ART 像素相同（标签不参与渲染）；保存层：仅按公开规则拒绝 2，且拒绝时既有 XMP / 资产字节不变 | 固化策略语义、原子性和错误文本；检查“不把字段当许可”的文档与测试一致。 |
| F10 | 受控恶意 / 畸形 DCP 语料：错误字节序 / magic、IFD 越界 / 巨量 tags、重复 50921 或 50936、零 count、值偏移越界、截断值、每类标签错误 type / count、HueSat / Look dims 与 count 不匹配、h·s·v 溢出、ToneCurve 无序 / 越界 / NaN、50941 越界、未知光源号、50779 存在但 50722 缺失等 | 预期结果表：检查器接受或拒绝；渲染入口必须拒绝或按明示规则安全处理，禁止崩溃 / 越界；不把不合法输入写成“ART 像素” | 一次发现校验边界不一致即失败；语料由生成器 + 种子 / 每个文件 SHA 冻结，纳入回归而非一次性手工测试。 |
| F11 | 内容寻址文件改名 / 改字节 / 截断 / 符号链接；普通 `file:` 路径在首轮渲染后替换；原始外部文件在快照前后变化；删除后仅恢复旁车资产 | 正常输入与不篡改时 TIFF 相同；篡改后 inspect / validate / export / 保存均拒绝且无半成品 | 验证路径缓存的失效语义；将快照层与核心层分开断言，禁止仅靠 UI 缓存掩盖问题。 |
| F12 | 相机名大小写 / 空格 / `.DCP` 扩展名 / `camera_model_aliases.json` 别名 / 用户 `settings/dcpprofiles` 同名配置等自动选择输入 | `open.inputProfiles` 的自动 `kind` 与元数据；固定 TIFF 或明确错误 | 锁定 `loadAll=false` 的精确文件名匹配与隔离性；若决定支持别名则公开改契约并同时更新 oracle，不能受机器上已有文件影响。 |

夹具清单建议记录：输入的 SHA-256、来源 URL 与许可、原始 / 生成器版本与种子、相机标识、可见 DCP 标签摘要（含 50941、50942）、ART 提交与补丁集哈希、oracle 二进制 SHA-256、ART settings / cache 内容、命令、输出 TIFF / PNG / JSON 的 SHA-256、比较规则（逐字节或最大码值差）和错误阶段。新仓库的 `captraw.lock.json` 与 `captraw-libs` provider manifest 应能引用这份清单的摘要，避免“测试说一致”却找不到所用 oracle。

## 署名、许可与发布物

- **保留原头。** `src/engine/dcp.h:1-19` 与 `src/engine/dcp.cc:1-18` 均声明 RawTherapee、`Copyright (c) 2012 Oliver Duis` 与 GPL-3.0-or-later；`dcp.cc:720` 另保留 dcamprof / Anders Torger 的 GPLv3 来源注释，`dcp.cc:129`、`1605`、`1883` 保留来自 DNG SDK / Adobe 参考实现的改编说明。这些说明不是版权转让，也不能在移植时删去；ART 的 `LICENSE.txt`（含 GPLv3 全文）、`AUTHORS.txt` 与 `licenses/` 是上层发布资产。现有 `native/src/white-balance.cc:1-2` 已保留 “Copyright (c) 2012 Oliver Duis; GPL-3.0-or-later” 的来源注释，可作为迁移文本的正面样例；新写的包装文件也应补版权 / SPDX 记录（当前 `native/src/input-profile.cc` 顶部没有这类头，应在迁移清单中补记，不过本次审计不改它）。
- **上游来源清单逐文件记录：** 上游仓库 URL、固定 commit、上游路径、上游文件 SHA-256、原版权 / 许可头（或头文本哈希）、本地路径、本地文件 SHA-256、修改摘要（对应补丁 / 函数）；DCP 数据再记录 `ProfileName`、`UniqueCameraModel`、`ProfileCopyright`（50942）、`ProfileEmbedPolicy`（50941）、源 tarball 路径与哈希。对应 `docs/ARCHITECTURE.md:29,45`：`captraw-libs` manifest 至少包含 id、版本、ABI 主版本、后端、依赖、许可证、来源与产物哈希；根 `captraw.lock.json` 固定 Core / Libs 提交、协议 / ABI、预构建产物与第三方声明哈希。`docs/ARCHITECTURE.md:71` 还要求保留上游 `AUTHORS`、`THIRD_PARTY` 并由 CI 检查覆盖率和 SPDX 头。
- **发布物必须带：** GPL / 项目 `COPYRIGHT`、`THIRD_PARTY.md`、ART `LICENSE.txt`、`AUTHORS.txt` 与 `licenses/`；DCP 单独说明（随包 DCP 清单、各文件版权字段与策略、ART 上游与修改摘要）；如仍分发含 ART 派生代码的二进制与 DCP provider，按 GPL 提供对应源码、构建脚本、补丁与来源材料（`THIRD_PARTY.md:28,30,32,34` 列出的 legacy 应用包内许可目录与 ART / LibRaw / CaptRAW 源码归档）。目标架构下来源、许可和产物哈希应随 Libs provider 一起走，不要因为最终去掉 `rtengine` 或 GUI 就把 GPL 义务留在旧目录里。
- **不可默认捆绑的 Adobe 数据：** 随 Adobe Camera Raw / DNG Converter 等分发的相机 DCP（Adobe Standard、Camera Matching、Adobe 自制增强配置等）及从安装包、缓存、互联网提取的拷贝，若没有单独、可核验的再分发授权，不得放入安装包、仓库、源码归档或测试夹具。`ProfileEmbedPolicy` 只是 DNG / DCP 的嵌入偏好（本次 ExifTool 数据解释见上），不是 Adobe 或任何第三方的再分发许可；用户导入的 DCP 留在用户数据目录及其旁车资产，不随之进入发行物。当前 ART 随包 `data/dcpprofiles` 是 ART 上游资源且版权字段各异，应原样保留声明并列入清单，不能改标成 CC0；仓库测试使用自产 CC0 输入，真实 Adobe 只作可选本地对照。当前没有 Adobe DNG SDK 运行依赖；不要在迁移中为了“更兼容”默认引入其二进制 / 源码。
- **2026-12-20 Round49 署名清单进展：** 新增 CaptRAW 自写工具 `lib/tools/dcp_attribution.cpp`（`captraw_dcp_attribution`），从固定 ART 解压树的 `data/dcpprofiles` 生成 `docs/DCP-ATTRIBUTION.json`：160/160 DCP 解析成功，逐文件记录相对路径、完整 SHA-256、`ProfileName`、`UniqueCameraModel`、可选 `ProfileCopyright`（126 有值 / 34 null）、`ProfileEmbedPolicy` 及数值 code（`NoRestrictions` 126 / `AllowCopying` 34）。tarball/commit/URL 与固定上游一致；独立 Python 重算 160 文件哈希全匹配，WSL 重生成 JSON 与仓库文件逐字节哈希一致。`tests/unit/dcp-attribution.test.mjs` 覆盖 schema/唯一性/策略映射，并在固定解压树存在时校验每个文件 SHA。此清单仅记录归属元数据，不嵌入或重新分发 DCP 字节、不把策略解释成许可、也不替代发布物 license/AUTHORS 或像素兼容验收；仓库与打包接入仍按本节要求执行。

## 建议顺序与边界

> 2026-12-20 路线注：以下为审计时的旧迁移建议（历史记录）；新路线不在上游 DCP 源码上打补丁，而是在导入并精简重构新 DCP 模块时修复严格校验、路径缓存等缺口（见文末路线纠正与夹具矩阵）。

1. 在移除 ART 运行时前冻结 F01–F12 中最小集（至少 F01、F03、F04、F05、F09、F10、F11）的输入、oracle 输出、补丁集与许可清单；把最小集升级为有 candidate 身份的自动门禁，人工套件继续保留但不冒充门禁。
2. 为新 `captraw-libs` DCP provider 定义单一严格外围：外部引用、导入库、嵌入 DNG 都先做同一校验并产生稳定错误码；渲染核心不接受未经校验的 DCP 字节。把这作为新接口契约写进测试，而不是只在 UI 检查器里防。
3. 公开支持矩阵：列明可解析标签、哪些字段被忽略、默认开关、失败 / 退化行为、`ProfileEmbedPolicy` 的处置与“非许可”声明；选择“与固定 ART 兼容”还是“更严格但偏离 ART”时，两者都要有 oracle，不可混为“已兼容 ART”。
4. 本次未变更任何代码，也未创建上述夹具 / 清单 / oracle；以上均是审计建议，待任务负责人决定后另行实施。

## 2026-12-20 路线纠正（撤销 patch 修复）

用户明确要求：不要给 ART 打补丁、不维护大量补丁，而要直接把固定版 ART 的相关代码取下来，大幅精简、改写、重构为我们的 Core 和 Lib。因此此前通过 `native/patches/patch-art.mjs` 修补 `DCPStore::getProfile` 的改动，以及相关 fixture、集成测试和补丁单测均已回滚/删除；2026-12-20 的工作树**并未包含**该修复，本文指出的 DCP 校验缺口仍未修。**缺口的修复方式是：直接导入固定版 ART 的 DCP 相关源码并在新 DCP 模块中精简重构时修**——把严格校验不一致、路径缓存与自动选择边界等纳入自有实现和验收，不再给上游 `DCPStore::getProfile` 打补丁。本文的审计发现、兼容语义与夹具矩阵（含 F01–F12）原样保留为重构与验收输入；待新 DCP 模块实现时再在清单上补齐验证。针对已回滚补丁的复审文档已删除。
