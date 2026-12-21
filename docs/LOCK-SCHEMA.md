# `captraw.lock.json` 契约（schemaVersion 2）

> 状态（2026-12-21 更新）：[`scripts/captraw-lock.mjs`](../scripts/captraw-lock.mjs) 实现 **schemaVersion 2** 只读校验与本地产物核验；[`scripts/fetch-native.mjs`](../scripts/fetch-native.mjs) 与 `pnpm fetch:native` 现已实现按锁 HTTPS 取件、SHA-256/字节核验、内容寻址缓存、离线复用及 staging 原子安装。仓库仍**没有**真实 `captraw.lock.json`（需真实可复现发布产物与 notices 摘要），校验器也不生成锁；应用运行握手/真实发布验证仍未实现。本文定义字段与校验语义，本身不是一份锁。
>
> 纯 Node 边界：校验器只依赖 Node 内置模块，不 import TypeScript，不启动 Electron/原生进程，不联网。`validate` 只检查清单结构；`verify --target` 另外检查所选 target 的本地产物文件的字节数与 SHA-256。两者都不下载 `url`，也不读取 notices 或模型包的实际文件。

## 1. 示例（仅形状，不是可用锁）

> 下面的仓库 URL、`noticesSha256`、模型包和产物文件都只是示例或占位值，**不得**用来创建正式 `captraw.lock.json`。真实值必须来自实际的 Core/Libs 仓库与可复现构建产物；见 §5。

```json
{
  "schemaVersion": 2,
  "engineVersion": "CaptRAW-32_ART-1.26.10_LibRaw-3b20539",
  "protocolMajor": 2,
  "abiMajor": 1,
  "repositories": {
    "core": {
      "url": "https://example.invalid/captraw-core.git",
      "commit": "<40-character lowercase hex commit>"
    },
    "libs": {
      "url": "https://example.invalid/captraw-libs.git",
      "commit": "<40-character lowercase hex commit>"
    }
  },
  "upstream": {
    "art": {
      "url": "https://github.com/artraweditor/ART",
      "commit": "1e0e12c62e4f329d30bb5624d62a23a663ffbe6b"
    }
  },
  "artifacts": {
    "win32-x64": {
      "files": [
        {
          "path": "captraw-engine.exe",
          "url": "https://example.invalid/captraw/win32-x64/captraw-engine.exe",
          "bytes": 12345678,
          "sha256": "<64-character lowercase hex sha256>"
        }
      ]
    }
  },
  "noticesSha256": "<64-character lowercase hex sha256>",
  "modelPacks": [
    {
      "id": "segmentation-small",
      "url": "https://example.invalid/captraw/models/segmentation-small.tar.zst",
      "bytes": 12345678,
      "sha256": "<64-character lowercase hex sha256>"
    }
  ]
}
```

上面的 `upstream.art` 是 2026-12-20 核对到的 ART 真实固定值（见 §4）；其余带 `example.invalid` 或尖括号的值不是真实锁数据。`modelPacks` 可省略或为 `[]`（见 §3.5）。

## 2. 顶层字段

| 字段 | 类型 | 必填 | 规则 |
|---|---|---|---|
| `schemaVersion` | number | 是 | 必须为 `2`。`1` 旧锁会报 `schemaVersion 1 is no longer supported; migrate the lock to schemaVersion 2 (see docs/LOCK-SCHEMA.md)` 并以非 0 退出；其它值报 `schemaVersion must be 2 (got ...)`。再改字段格式必须继续升版。 |
| `engineVersion` | string | 是 | 非空、不含空白字符的 token；记录生成这些产物时的 canonical `ENGINE_VERSION`（处理引擎/配方兼容版本）。当前真实值为 `CaptRAW-32_ART-1.26.10_LibRaw-3b20539`，来源见 §4。校验器只检查“非空且无空白”，**不**硬编码比较某个引擎版本；它与协议、ABI、应用版本都无关。 |
| `protocolMajor` | number | 是 | 必须为 `2`，对应 [`packages/contracts/render-v2.ts`](../packages/contracts/render-v2.ts) 的 `PROTOCOL_MAJOR = 2`。这是 Shell–Core 控制面 major，目标 canonical 归 Core 的 `core/protocol/`；与 `engineVersion`、`abiMajor` 独立。 |
| `abiMajor` | number | 是 | 必须为 `1`，对应 [`lib/include/captraw/abi.h`](../lib/include/captraw/abi.h) 的 `CAPTRAW_KERNEL_ABI_MAJOR 1u`（当前内核 ABI 1.0.0）。它只表示 Core–Libs **内核 C ABI** major；各模块 manifest 自带的 `abi_version` 由 Libs 加载器另行校验，不在本锁内登记，单值 `abiMajor` 不替代模块 ABI 版本。 |
| `repositories` | object | 是 | 恰好 `core`、`libs` 两个键；各自恰好 `url`、`commit`。`url` 为非空、无空白的字符串（Git 仓库 URL）；`commit` 为 40 位小写十六进制完整提交 id。 |
| `upstream` | object | 是 | 恰好 `art` 一个键；`upstream.art` 恰好 `url`、`commit`，规则同 `repositories`。`url` 是上游源仓库地址。v2 只单列 ART 一个必填 pin；LibRaw、XMP SDK、libavif、增强 Look 等其它上游尚无独立字段，不能在锁里自行加键（未知字段会被拒绝），如需单独固定应升 schema。 |
| `artifacts` | object | 是 | 以 target 为键；target 为小写 `platform-arch` token（`^[a-z0-9]+(?:-[a-z0-9]+)+$`，如 `darwin-arm64`、`win32-x64`、`linux-x64`，不是固定枚举）。值恰好为 `{files}`，`files` 为非空数组。 |
| `noticesSha256` | string | 是 | 64 位小写十六进制 SHA-256。声明随发布物分发的第三方 notices 清单/包的摘要（详见 §3.4）。 |
| `modelPacks` | array | 否 | 省略或 `[]` 都表示不单独固定模型包；存在时必须为数组，每项形状见 §3.5。 |

**未知字段**：顶层、`repositories` 及其子项、`upstream` 及 `upstream.art`、`artifacts` 的 target/文件项、`modelPacks` 项都拒绝未知字段（`<field> is not a supported field`），避免拼写错误静默失效。任何字段增删或含义变化都要升 `schemaVersion`。

## 3. 嵌套字段与校验语义

### 3.1 `repositories.core` / `repositories.libs`

各为一个恰好 `{url, commit}` 的对象：`url` 为非空、无空白字符串；`commit` 必须匹配 `^[0-9a-f]{40}$`。v2 没有为两者新增字段。

### 3.2 `upstream.art`

恰好 `{url, commit}`；`url` 规则同仓库 URL，`commit` 必须为 40 位小写十六进制。当前真实固定值（2026-12-20 核对）：

- `url`: `https://github.com/artraweditor/ART`
- `commit`: `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b`

该 commit 与 [`scripts/build-native.mjs`](../scripts/build-native.mjs) 的 ART 源码 pin、[`THIRD_PARTY.md`](../THIRD_PARTY.md) 及来源审计文档一致；`upstream.art` 对真实锁文件是必填的，测试 fixture 也使用同一真实值。

### 3.3 `artifacts.<target>.files[]`

每个 target 的 `files` 是非空数组，数组内 `path` 不可重复；每个元素必须**恰好**包含以下四个字段：

| 字段 | 类型 | 规则 |
|---|---|---|
| `path` | string | 相对于 `<root>` 的文件路径，使用 `/` 分隔。不能为空、含控制字符、反斜杠、盘符（`C:`）、UNC 或前导 `/`、`\`，也不能含空段、`.`、`..` 段。`verify` 会先做词法边界检查，再解析实际路径（含 symlink/junction）并要求真实路径仍在 `<root>` 内；越界拒绝，即使内容哈希与锁一致。必须是普通文件，目录/设备等拒绝。同一 target 内重复 `path` 报错。 |
| `url` | string | 必须是以 `https://` 开头的绝对 URL，不能含空白，且能被标准 URL 解析并带 hostname。**只允许 HTTPS**：`http://`、`file:`、`ftp:`、相对路径等都拒绝。允许查询串（如签名/下载参数）。校验器**不会**访问该 URL；离线/本地镜像不应通过放宽锁内 URL 表达，若将来需要本地取件，由取件工具另行提供显式离线输入（尚未实现）。 |
| `bytes` | number | 非负安全整数（`0 <= bytes <= Number.MAX_SAFE_INTEGER`，允许 0 表示空文件）。`verify` 要求实际文件大小与它完全一致，不一致报 `byte size mismatch: expected N bytes, got M bytes`；流式读取时统计的已读字节数还会再核对一次。 |
| `sha256` | string | 64 位小写十六进制 SHA-256。`verify` 对文件内容做流式 SHA-256，不一致报 `SHA-256 mismatch: expected ..., got ...`。 |

`verify` 对所选 target 按 `files` 顺序逐项检查（路径越界 → 普通文件 → 字节数 → SHA-256），首项失败立即报错，不回退到其它 target 或其它版本。`validate` 只检查上述形状/格式，不读取任何产物文件。

### 3.4 `noticesSha256`

必填，64 位小写十六进制。它声明该发布物所附带**第三方 notices 清单/包**的 SHA-256，供未来取件/打包流程与发布清单核对。

- 这是锁内的**声明/固定摘要**，不是法务清单本身，也不替代实际随包分发的 `THIRD_PARTY.md`、`licenses/`、逐组件许可证文本与构建生成的 `dependency-manifest.json`；这些法务材料仍需由发布流程生成、审阅并随包保留。
- 校验器只验证字段格式；不下载、不读取 notices 文件，也不检查该摘要与某个本地文件的对应关系。`verify` 不因这个字段读取额外文件。
- 当前没有真实锁，因此没有已确定的 `noticesSha256` 值；示例中的占位符不是真实摘要。

### 3.5 `modelPacks`（可选）

省略该键或给 `[]` 都表示当前锁不单独固定模型包（与“锁定声明”不冲突：没有声明任何模型包）。若存在，必须是数组；每项必须**恰好**为：

| 字段 | 类型 | 规则 |
|---|---|---|
| `id` | string | 非空、无空白的 token（如 `segmentation-small`），同一数组内唯一；重复报错。 |
| `url` | string | 绝对 `https://` URL，规则同 §3.3 的 `url`。 |
| `bytes` | number | 非负安全整数。 |
| `sha256` | string | 64 位小写十六进制 SHA-256。 |

`modelPacks` 是**与引擎二进制分包的模型/模型包 pin**，供未来 `fetch:native` 按需下载与核对。校验器只检查形状，不下载 `url`，也不在 `verify` 中读取本地模型文件或比较其字节数/哈希；模型内容、转换和随包 manifest 的哈希仍由各自打包脚本负责（例如 [`tests/fixtures/segmentation-sources.json`](../tests/fixtures/segmentation-sources.json) 与 segmentation 打包脚本）。当前没有真实锁，也没有已确定的真实 `modelPacks` 取值。

## 4. 版本域与同步责任

这些版本各自独立，不能互相替代或派生。当前核对值（2026-12-20）如下：

| 版本域 | 当前真实值 / 权威来源 | 锁中的字段与规则 | 谁负责同步、与其它域的关系 |
|---|---|---|---|
| 锁格式 `schemaVersion` | `2`，[`scripts/captraw-lock.mjs`](../scripts/captraw-lock.mjs) 与本文 | 必须为 `2`；v1 拒绝 | 只表示锁清单字段格式；升级字段时由锁校验器/契约维护者同批更新脚本、测试、本文与真实锁。与其它版本无关。 |
| 处理引擎 `ENGINE_VERSION` | `CaptRAW-32_ART-1.26.10_LibRaw-3b20539`，[`packages/contracts/index.ts`](../packages/contracts/index.ts)（目标迁往 Core `core/protocol/`） | `engineVersion`，非空无空白字符串；只记录 | 校验器不做等值硬编码。真实锁的生产者应写入当时应用/核心的 canonical `ENGINE_VERSION`；未来 `fetch:native`/启动握手必须把它与消费者所用版本比对，不一致拒绝（握手尚未实现）。与协议/ABI 独立。 |
| Shell–Core 协议 major | `2`，[`packages/contracts/render-v2.ts`](../packages/contracts/render-v2.ts) 的 `PROTOCOL_MAJOR`（canonical 目标归 Core） | `protocolMajor`，必须为 `2` | 协议负责方修改 `PROTOCOL_MAJOR` 时，同批更新校验器常量 `EXPECTED_PROTOCOL_MAJOR`、测试、本文与真实锁。校验器不 import TS，所以必须人工同步常量。 |
| Core–Libs 内核 C ABI major | `1`（ABI 1.0.0），[`lib/include/captraw/abi.h`](../lib/include/captraw/abi.h) 的 `CAPTRAW_KERNEL_ABI_MAJOR`（Libs） | `abiMajor`，必须为 `1` | Libs/ABI 负责方修改 `CAPTRAW_KERNEL_ABI_MAJOR` 时，同批更新校验器常量 `EXPECTED_KERNEL_ABI_MAJOR`、测试、本文与真实锁。每模块 `abi_version` 由模块 manifest/加载器管理，不在本锁内。 |
| 应用版本 | `0.66.0-beta.1`，[`package.json`](../package.json) 的 `version` | 不在锁中 | 只是发行/打包标识；不能替代 `schemaVersion`、`engineVersion`、协议 major 或 ABI major 的校验。 |

与 [`ARCHITECTURE.md`](ARCHITECTURE.md)、[`REPO-SPLIT.md`](REPO-SPLIT.md)、[`PROTOCOL-V2.md`](PROTOCOL-V2.md) 和 [`INTEGRATION-NOTES.md`](INTEGRATION-NOTES.md) 的关系：这些文档描述目标架构、迁移映射与审查背景；锁字段以**本文与当前校验器**为准。运行时 `ready`/启动握手还没有补上 `protocolMajor`/`abiMajor`/`engineVersion` 与锁的比对（P0-6 的运行时部分仍待实现），本工具不能替代该握手。

## 5. 当前状态、未完成项与验证边界

- **真实锁仍待建**：截至 2026-12-20，仓库根没有 `captraw.lock.json`，本轮也未创建。校验器是只读的；`node scripts/captraw-lock.mjs validate --root .` 在无锁时会以退出码 1 报 `cannot read lock file ...`，这是预期行为。
- **`fetch:native` 已实现（2026-12-21）**：[`scripts/fetch-native.mjs`](../scripts/fetch-native.mjs) 按锁下载所选 target 的 `artifacts.<target>.files[]`：只接受锁内 HTTPS（手工跟随最多 5 次重定向，拒绝降级/凭据）、流式限制字节并核对 SHA-256、以 digest 为缓存键（默认 `~/.captraw/native-cache`，`CAPTRAW_NATIVE_CACHE` 可覆盖）、`--offline` 仅复用并重验缓存、验证后的文件暂存后原子 rename 安装至 `--out`（默认 `<root>/build/native`，失败回滚，新建目录逐级拒绝 symlink 逃逸）。`--root/--target/--cache/--out/--json` 可用；只取 native artifacts，尚未取 `modelPacks`、不验证 `noticesSha256` 对应文件、不做启动版本握手，也没有真实发布锁/真实 URL 实测。
- **真实锁的回填条件**：需要真实的 `captraw-core`/`captraw-libs` 仓库提交（`repositories` 的 `url`/`commit`）、实际可复现构建的预编译产物（`path`/`url`/`bytes`/`sha256`）、发布用的 notices 清单摘要（`noticesSha256`）以及确实要单列分发的模型包（`id`/`url`/`bytes`/`sha256`）。在这些值来自真实产物之前，不得用示例、测试 fixture 或猜测值创建正式锁。ART pin 与当前版本常量已在上文核对，但它们不是“锁已存在”的替代。
- **本轮验证边界**：[`tests/unit/captraw-lock.test.mjs`](../tests/unit/captraw-lock.test.mjs) 用 Node 内置 `node:test`/`node:assert` 在系统临时目录创建并清理 fixture，覆盖 v2 合法清单、v1 拒绝、所有新增字段的缺失/类型/路径/URL/字节数/SHA-256 错误、缺失文件、大小不符、哈希不符、平台缺失、symlink 逃逸与 CLI 成功/失败/用法错误。2026-12-20 本机 Windows + Node 26.13.1 运行 `node --test tests/unit/captraw-lock.test.mjs` 为 **25 pass / 0 fail / 0 skipped**，`node --check` 通过；这只是纯 Node 校验器自测，**没有**真实锁、真实产物、真实远端 URL/commit 可达性、不同文件系统/符号链接环境、Electron/原生握手或取件流程的验证。


### Goal Round5 更新：modelPacks 取件与 notices 本地摘要验证

- `scripts/fetch-native.mjs` 新增 opt-in `--with-model-packs`：按 `lock.modelPacks[]` 的 url/bytes/sha256 复用同一HTTPS手工重定向、字节+SHA、digest缓存/离线复用流程；安装到 `<out>/models/<sha256>.bin`（不使用可能含路径字符的 id 作文件名），与 native artifacts 同一 staging 原子安装/回滚事务。未指定该flag时不访问模型 URL、不安装模型。
- 新增 `--notices <file>`：在下载/安装前要求该路径为普通非symlink文件，流式计算 SHA-256 与 `noticesSha256` 比较，不匹配立即失败且不安装。无URL可下载notices，工具不会联网猜测来源；不验证notices内部内容或modelPacks与运行时的签名/许可关系。
- 测试：`fetch-native` 15项+原有lock 25项合计 **40/40 pass**；覆盖模型包在线/缓存/离线安装、不带flag不访问、模型SHA错回滚不安装native、notices匹配/篡改/缺失提前失败。仍无真实发布 `captraw.lock.json`/真实远端下载/运行时握手。
