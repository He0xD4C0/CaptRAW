# 测试目录

测试先按运行层级分组，再按主功能域分组。每个文件只放入一个主功能域；文件名保持不变。

| 目录 | 职责 |
|---|---|
| `unit/` | 不启动原生进程或 Electron 的纯 Node 单测。 |
| `support/` | EngineClient、Electron 启动器、XMP 与数值帮助器；`support/inspect/` 保存结果检查脚本。 |
| `fixtures/` | 固定清单与小型资源；`fixtures/generators/` 保存测试夹具生成器。 |
| `native/` | 需要原生核心、C++ probe 或原生专项构建的检查。 |
| `integration/` | 跨 package 服务、文件格式、像素与真实引擎集成检查，不操作 GUI。 |
| `e2e/` | 隐藏或可见 Electron/GUI 工作流；`e2e/workflows/smoke.mjs` 是根 E2E 入口。 |
| `bench/` | 可重跑的基线脚本，不是通过/失败门槛。预览 trace 见下。 |
| `probes/` | 研究、候选、诊断和性能探针，不作为默认 CI 门槛。 |

功能域统一为：

| 域 | 范围 |
|---|---|
| `geometry` | 坐标、裁切、旋转、拉直、透视、镜头和源画幅。 |
| `color` | 白平衡、效果、HDR、分级、曲线和配置文件。 |
| `masks` | 蒙版、画笔、修复、对象和分割。 |
| `documents` | XMP、原生文档、预设、同步、元数据和会话。 |
| `workflows` | 启动、视口、比较、批量、快捷键和窗口流程。 |
| `platform` | Nikon、源身份、平台进程和安装包检查。 |

## 迁移映射

| 原路径 | 当前路径 |
|---|---|
| `tests/*.test.mjs` | `tests/unit/` |
| `tests/*-e2e.mjs` | `tests/e2e/<domain>/` |
| `tests/*-native.mjs`、C++ probe | `tests/native/<domain>/` |
| `tests/inspect-*` | `tests/support/inspect/` |
| 夹具生成器与固定清单 | `tests/fixtures/` |
| 研究、候选和诊断脚本 | `tests/probes/<domain>/` |
| `native/tests/*.mjs` | `tests/native/<domain>/` |

常用入口：

```sh
pnpm test:unit
pnpm test:e2e
pnpm test:suite unit
pnpm test:gate macos-smoke
pnpm test:affected HEAD
node tests/native/geometry/geometry-reference-test.mjs
node tests/integration/documents/xmp-documents.mjs
pnpm bench:preview
```

`test:gate` 和所有 native/E2E suite 必须由有效 `CAPTRAW_CANDIDATE` 提供产物身份。直接调试可追加 `--dev-unverified`，此时结果会明确标记为不受信，且不会写入 candidate 的 `checks/`。`--manual` 允许执行未列入正式 gate 的领域 suite，`--fail-fast` 可关闭默认的继续收集失败模式。

`tests/unit/core-stdio-events.test.mjs` 是可选的跨语言 Core 协议校验：默认（未设 `CAPTRAW_RPC_STDIO_PROBE`）全部 skip（6 tests）；将变量设为已构建的 `captraw_rpc_stdio_probe(.exe)` 绝对路径后运行 `node --test tests/unit/core-stdio-events.test.mjs`，会真实 spawn 探针，并用 `packages/contracts/render-v2.ts` 的 `parseRenderIntentResultV2`/`parseRenderEventV2` 校验响应、`render.superseded`、`--simulate-fail` 的 `render.error`、`--simulate-terminal` 的 `render.terminal` 租约事件、按脚本 `frame.ack` 的 `acknowledged:true` 响应与错误行。不依赖 `node_modules` 或 Electron；默认 unit suite 不计作原生探针已运行。

`.github/workflows/core-rpc.yml` 在 Windows/Linux 构建并跑完 Core CTest 后，会定位构建出的 stdio 探针并设置 `CAPTRAW_RPC_STDIO_PROBE` 执行上述 Node 测试（本地已验证该命令；GitHub Actions 远端尚未实际运行）。

完整 `pnpm test:unit` / `pnpm ci:check` 需要先安装工作区依赖。未安装 `node_modules` 时仍可直接运行不依赖包的测试（如本文件提到的探针契约、`license.test.mjs`、`art-ui-branding.test.mjs`、纯 TS 合约源码测试）；其他引用 `esbuild`、`@captraw/contracts`、`@captraw/desktop-core` 的测试会因模块解析失败，不能把这种环境失败当作代码回归或验收通过。

`pnpm bench:preview` 需要已有当前源码构建的 `build/native/captraw-engine` 与 `build/samples/nikon-d850.NEF`（可用 `CAPTRAW_BENCH_SOURCE` 指定其它 RAW），顺序跑 fit 曝光更新与一个 detail 请求，输出 Core 内部分段耗时的 JSON rows/P50/P95。它不接受前端防抖、IPC、fetch 或 GPU 上传耗时；需要 `CAPTRAW_BENCH_OUT` 时把完整报告写到指定文件。字段定义见 [目标架构](../docs/ARCHITECTURE.md#测量与性能门槛)。

历史 `docs/ACCEPTANCE.md` 保留旧路径作为当时证据；当前测试、脚本和持续维护的文档使用本目录结构。
