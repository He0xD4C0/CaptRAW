# Headless ART GUI 耦合审计（ART 1e0e12c）

> 审计日期：2026-12-20。范围：固定 ART commit `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 的 `src/engine`、`src/utils`、`src/gui` 与 CaptRAW `native/`。**本审计只读源码；没有在 Windows 或任何平台配置、编译、链接或运行。** 文中的验证命令都是待执行的步骤。
>
> 上游来源：按 `scripts/build-native.mjs:24,32-35` 从 `https://codeload.github.com/artraweditor/ART/tar.gz/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 实际下载到系统临时目录；tarball SHA-256 为 `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855`（与 `scripts/build-native.mjs:34` 期望值一致），根目录为 `ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b/`，布局是 `src/engine`、`src/gui`、`src/utils`（没有 `rtengine/`）。读完后已删除临时目录。
>
> 行号约定：`ART:<path>:<line>` 指未打 CaptRAW 补丁的上游文件；`native/...`、`scripts/...`、`docs/...` 指本仓库工作树。
>
> **2026-12-20 路线纠正（用户要求）**：下文 §1.1/§1.3 表格中的旧 headless 处置列、§2 的最小 `native/compat` 层、§3 的阶段 1–5 及 §4 中关于 compat/混链的处置均为**历史方案（已废弃，不再按此实施）**；§1 的 GUI 耦合文件、依赖清单与 §4 的依赖/默认值/GPL 事实保留，作为直接把固定版 ART 所需源码导入 `core/` 或 `lib/` 后精简重构的输入。新实现不建同名 compat 类型、不维护上游 patch/compat 层，也不把 `captraw-art-reference` 与新核心混链。

## 结论摘要

- `captraw-core` 目前直接编入 5 个 `src/gui/*.cc`，并把 GTKmm/CairoMM/GIO/RSVG/Exiv2 作为 PUBLIC 依赖传染给 `captraw-engine`；`captraw-art-reference` 还用同组源码外加 3 个 GUI 入口。
- 引擎直接引用的 GUI 头只有 3 个：`gui/options.h`（15 个文件直接 include）、`gui/paramsedited.h`（2 个文件）、`gui/edit.h`（1 个文件）。按 include 文本做传递闭包，83/118/74 个 `src/engine/*.cc` 可达它们（未展开 `#if`，仅示影响面）。
- 引擎里直接带 `<gtkmm.h>`/`<cairomm>` 的只有 `alpha.h`、`clutstore.h`、`previewimage.h`、`slicer.cc` 四个文件（另两个 `.cc` 经各自头文件）；只有 `previewimage.h/cc` 真用 Cairo 做图像，`clutstore.h`、`slicer.cc` 的 `#include <gtkmm.h>` 是死 include，`alpha.h/cc` 当前无调用者。旧 headless 方案据此不把 `previewimage.cc`、`alpha.cc` 编入并删除 `clutstore.h`、`slicer.cc` 的死 include；直接导入重构时按自有模块所需源码裁剪，不保留 GUI 文件。
- 审计事实：必须保留的是纯数据的 `ParamsEdited`、被引擎读取字段的 `Options`、以及只负责 pipette 记账的 `EditDataProvider/EditSubscriber`。它们不含必须的 GTK 类型；旧建议是收敛为 `native/compat/art/gui/` 下的小型 GPL 兼容层（历史方案，已废弃）。新路线在导入重构时只保留所需数据/行为语义，改为自有类型与显式参数。
- glibmm/giomm 依赖面：引擎 40 个文件包含 glibmm、10 个包含 giomm；`Glib::ustring` 贯穿 `ProcParams`/`Settings`。旧路线建议先保留它们、最终另立任务移除；直接导入重构时按实际需要的功能改写为自有类型或显式接口，不把保留 glibmm/giomm 当作新模块的约束。

## 1. 当前编译与链接事实

### 1.1 `CAPTRAW_SUPPORT` 与链接库

`native/cmake/targets.cmake:29-34` 的 `CAPTRAW_SUPPORT` 列出 5 个 GUI 文件；它同时进入 `captraw-core`（`:35-38`）和 `captraw-art-reference`（`:70-76`）。`captraw-engine` 只链接 `captraw-core`（`:43,56`），而 `captraw-core` 的 GTKmm/rsvg 等是 `PUBLIC`（`:40-42`），所以可执行文件的目标链接行必然带上它们。

| `src/gui` 编译单元 | 直接 GUI 依赖 | 内容/作用 | 旧 headless 处置（历史建议，已作废） |
|---|---|---|---|
| `alignedmalloc.cc` | `#include "../utils/config.h"`（`:20`）；`HAVE_UNALIGNED_MALLOC` 时覆盖 `malloc→memalign`（`:22-28`） | 不是 GUI；在 x64 MSVC 与 arm64 macOS 上 `FindUnalignedMalloc.cmake` 不触发 `__linux && __i386` 分支，通常为空 TU | 移到 compat/公共工具层（保留条件编译）或确认该宏不成立后删除 |
| `edit.cc` | `#include "edit.h"`（`:20`）→ `gtkmm.h` 等 | `EditSubscriber`/`EditDataProvider` 成员函数（`edit.cc:1177-1285`），以及纯 UI 的 `ObjectMOBuffer`/几何对象 | 由 compat `edit.cc` 替代，只保留 2.3 的类 |
| `options.cc` | `#include "options.h"`（`:19`）→ `gtkmm.h`；另含 `guiutils.h`/`addsetids.h`（`:21-22`） | `art::gui::options` 全局、静态目录、`Options::setDefaults()`、配置读写、档位查找 | 由 compat `options.cc` 替代，只保留 2.1 的字段/函数 |
| `paramsedited.cc` | 仅 `paramsedited.h`（`:19`），后者只 include `glibmm.h` | `ParamsEdited` 数据与 `set`/`set_append` | 由 compat `paramsedited.cc` 替代；纯数据、无 GTK |
| `exiffiltersettings.cc` | `exiffiltersettings.h`（`:19`）→ `glibmm/date.h`、`keyfile.h` | 仅供 `Options::last_exif_filter_settings` | 引擎/native 无引用；**可直接不编** |

链接与 include 变量：

- `native/cmake/targets.cmake:22-28` 全局注入 `${GTKMM_INCLUDE_DIRS} ${GTK_INCLUDE_DIRS} ${CAIROMM_INCLUDE_DIRS} ${GIOMM_INCLUDE_DIRS} ${GIO_INCLUDE_DIRS} ${GLIBMM_INCLUDE_DIRS} ${GLIB2_INCLUDE_DIRS}` 等 include/link 目录。
- `captraw-core` 链接 `${CAIROMM_LIBRARIES} ${GIOMM_LIBRARIES} ${GIO_LIBRARIES} ${GTKMM_LIBRARIES} ${RSVG_LIBRARIES} ${EXIV2_LIBRARIES}`（`:40-42`）；`captraw-art-reference` 同样链接（`:74-76`）。`CAIRO_LIBRARIES` 没有单独出现，Cairo 经 cairoMM/GTKmm 传递。
- `art_engine` 自己的 `src/engine/CMakeLists.txt` 也列了 GTKMM/GTK/RSVG 的 include 目录（`:3-14`）并链接 `${RSVG_LIBRARIES}`（`:313`），还链接 GLIB2/GLIBMM/GIOMM/GOBJECT/GTHREAD（`:298-315`）。`BUILD_SHARED_LIBS` 在 `scripts/build-native.mjs` 中未设置，`add_library(art_engine ...)`（`src/engine/CMakeLists.txt:288`）默认是静态库。
- 上游 `CMakeLists.txt:383-410` 用 `pkg_check_modules(... REQUIRED ...)` 强制要求 GTK/GTKmm/CairoMM/RSVG。**即使源码已不再 include，它们仍会卡住 CMake configure**；CaptRAW 用 `scripts/build-native.mjs:70-71` 删掉 `add_subdirectory(src/gui)`，但没有删这些检查。
- `scripts/build-native.mjs:96` 默认同时构建 `captraw-engine` 和 `captraw-art-reference`；候选校验把它当必需产物（`scripts/candidate.mjs:24`、`scripts/verify-app-build.mjs:11`），测试里还有 15 个文件引用它。

### 1.2 `art_engine` 中引用 GUI 头的文件

**`gui/options.h`（直接 include 15 个文件）**：`ART:src/engine/clutstore.cc:21`、`ctl.cc:40`、`dfmanager.cc:20`、`dynamicprofile.h:21`、`extclut.cc:26`、`ffmanager.cc:20`、`iccstore.cc:39`、`imageio.cc:21`、`ipdehaze.cc:31`、`iprgb2out.cc:19`、`ipsmoothing.cc:21`、`procparams.cc:43`、`profilestore.cc:22`、`rtthumbnail.cc:20`、`simpleprocess.cc:20`。其中 `ctl.cc`/`extclut.cc` 只在 OCIO/CTL 打开时编译（本构建均为 OFF）。

实际成员访问（`options.` / `art::gui::options`）：

- 目录与缓存：`ART_base_dir`、`user_config_dir`、`cacheBaseDir`、`clutsDir`、`clutCacheSize`、`maxCacheEntries`、`paramFileExtension`（`clutstore.cc:382,502,556,598,601`；`iccstore.cc:444`；`imgiomanager.cc:67,89,569`；`procparams.cc:466-468,513-516`；`profilestore.cc:127-130,173-189,472,538,541,549`；`rtthumbnail.cc:307,1840-1912`）。
- 扩展名/默认档位：`fbShowHidden`、`is_extention_enabled(ext)`（`dfmanager.cc:380,403`、`ffmanager.cc:328,351`）、`defProfRaw`/`defProfImg`/`useBundledProfiles`、`findProfilePath`/`getUserProfilePath`/`getGlobalProfilePath`、`setDefProfRawMissing`/`setDefProfImgMissing`（`profilestore.cc:127-130,173-189,472,538`）。
- 处理策略：`prevdemo`/`wb_preview_mode`（`improccoordinator.cc:192,201,244,249,584,1648-1649`，枚举 `Options::WB_AFTER/WB_BEFORE/WB_BEFORE_HIGH_DETAIL`）、`denoiseZoomedOut`（`dcrop.cc:201`）、`rgbDenoiseThreadLimit`（`ipdenoise.cc:3843-3845`）、`serializeTiffRead`（`imageio.cc:775`）、`thumbnail_rating_mode`/`Options::ThumbnailRatingMode`（`simpleprocess.cc:509-510`）。
- 诊断：`rtSettings.verbose`（`dcp.cc:2148`、`dynamicprofile.cc:273,292,325`、`imageio.cc:831`、`ipchmixer.cc:161`、`ipdehaze.cc:178,296,407,417,472`、`rtthumbnail.cc:307` 等）。
- 仅 include/`using` 而无成员使用：`iprgb2out.cc:19`、`ipsmoothing.cc:21,51` 可改为不依赖 compat。
- 依赖传递：未直接 include 但通过头文件可见并使用 `art::gui::options` 的还有 `dcp.cc`、`dcrop.cc`、`dynamicprofile.cc`、`imgiomanager.cc`、`improccoordinator.cc`、`ipchmixer.cc`、`ipdenoise.cc`。直接/间接出现 `art::gui::options`（含仅 `using`）的 `.cc` 共 20 个；传递闭包含 83 个 `.cc`。

**`gui/paramsedited.h`（直接 include 2 个文件）**：`ART:src/engine/procparams.h:32`、`procparams.cc:44`。`procparams.cc:4166-4169` 的 `RELEVANT_`/`APPEND_` 宏访问了全部 48 个 bool 和 4 个 unsigned 字段（`procparams.cc:4155-4195,6300-6445`）；`profilestore.cc:562` 还构造 `ParamsEdited(true)`，`PEditedPartialProfile` 按值保存它（`procparams.h:1742-1750`）。CaptRAW 补丁额外加入 `captrawGrading`（`native/patches/patch-art.mjs:567-568`）、`captrawEffects`、`captrawGlow`（`native/patches/patch-effects.mjs:7-8,36-37`），并让 `procparams.cc` 用 `RELEVANT_(captrawGrading/captrawEffects/captrawGlow)` 读取（`patch-art.mjs:593`、`patch-effects.mjs:13,40`）。传递闭包含 118 个 `.cc`（几乎全是经 `procparams.h`）。

**`gui/edit.h`（直接 include 1 个文件）**：`ART:src/engine/pipettebuffer.h:21`；它把 `art::gui::EditDataProvider*`、`EditSubscriber*` 存进 `PipetteBuffer`（`pipettebuffer.h:34-37,50,55,66`）。真正调用其成员的是 `pipettebuffer.cc:54-160`、`dcrop.cc:96-137,684-728`、`improccoordinator.cc:131-135`；`rtengine.h:47,561` 只需前向声明。`curves.h:30` 包含 `pipettebuffer.h`，所以 74 个 `.cc` 传递可达 `edit.h`。引擎不用 `Geometry`、`ObjectMOBuffer`、`RGBColor`、`EditCoordSystem`、`CursorShape` 或任何鼠标/绘制类型。

**CaptRAW 自身与补丁的 GUI 接触面**：

- `native/src/core.cc:28` `#include "gui/options.h"`；`:131-145` 设置 `art::gui::options` 的目录、`rtSettings.*`、默认档位，并传 `&o.rtSettings` 给 `ae::init`（`:145`）。`:32` 另含 `glibmm/checksum.h`，`:130` 调 `Gio::init()`。
- `native/src/tat-sample.cc:4` `#include "gui/edit.h"`；`:12-16` 定义 `Provider : art::gui::EditDataProvider`（实现 `getImageSize`）和 `EditSubscriber subscriber{au::ET_PIPETTE}`；`:22,24` 调 `setEditProvider`/`unsubscribe`，`:37` 调 `setEditID`/`subscribe`，`:38` 调 `createCrop(&provider, true)`，随后用 `buffer->getPipetteData`。
- `native/src/recipe.cc` **没有**直接的 gui include，但在 `:440,451-452` 写 `art::gui::DCT_Spline`；它经 `recipe.cc:9 → ART:src/engine/curves.h:30 → pipettebuffer.h:21 → edit.h` 获得，而 `edit.h:35` 在 `art::gui` 里 `using namespace utils;` 才让 `art::gui::DCT_Spline` 成立（真实定义是 `ART:src/utils/curvetypes.h:28` 的 `art::utils::DCT_Spline`）。
- `native/patches/` 只改 `gui/paramsedited.h/.cc` 两处（上述 `patch-art.mjs`、`patch-effects.mjs`）；`patch-art.mjs` 其余改动都在 `src/engine`。

### 1.3 带 `<gtkmm.h>`/`<cairomm>` 的引擎文件是否必须

引擎全树只有 4 个文件、5 行 include 直接包含 GTKmm/CairoMM 头：`alpha.h:23`、`clutstore.h:24`、`previewimage.h:23-24`、`slicer.cc:22`（`previewimage.cc`/`alpha.cc` 经各自头文件间接受影响）。

| 文件 | 实际用到的 GUI/Cairo 类型 | 旧 headless 评估（历史建议，已作废） | 旧 headless 处置（历史建议，已作废） |
|---|---|---|---|
| `ART:src/engine/alpha.h` / `alpha.cc` | `Cairo::RefPtr<Cairo::ImageSurface>`（`alpha.h:30,41`；`alpha.cc:29,53,77-95`） | **否**。唯一 include 者 `ipspot.cc:20` 没有任何 `Alpha` 使用；native 也无引用 | 从 `src/engine/CMakeLists.txt:67` 去掉 `alpha.cc`，去掉 `ipspot.cc:20` 的 include；如需保留类型则另写无 Cairo 缓冲，当前不需要 |
| `ART:src/engine/clutstore.h` / `clutstore.cc` | 头文件只用 `Glib::ustring`（`clutstore.h:48-107`）；`gtkmm.h` 是死 include。`.cc` 用 giomm（`clutstore.cc:15`）和 glibmm | **是**（被 `improcfun.cc`、`ipcolorcorrection.cc`、`ipfilmsim.cc`、`procparams.cc`、`rawimagesource.cc`、`rtthumbnail.cc`、`simpleprocess.cc`、`stdimagesource.cc` 使用） | 删 `clutstore.h:24`；保留 glibmm/giomm 依赖 |
| `ART:src/engine/previewimage.h` / `previewimage.cc` | 真用 `Cairo::ImageSurface::create`（`previewimage.cc:150-151`）与 `Cairo::RefPtr` 返回值；仅 `gui/inspector.cc` 和自身使用 | **否**。引擎和 `native/src` 均不引用 `PreviewImage` 类（`core.cc` 的 `PreviewImageListener` 是另一接口） | 从 `src/engine/CMakeLists.txt:124` 去掉 `previewimage.cc`；头文件留作上游源码不再编译 |
| `ART:src/engine/slicer.cc` | 只用 `rt_math.h`/`cmath`/OMP；`gtkmm.h` 无任何符号使用 | **是**（`slicer.h` 被流水线使用） | 删 `slicer.cc:22` 的 `#include <gtkmm.h>` |

`utils.h:27-32` 只把 Cairo 写在注释里；`Gtk::` 在引擎里只剩 `profilestore.h:134,140` 的注释。RSVG 在 `src/engine`、`src/utils`、`native/` 源码中没有任何符号或头文件引用，只有 CMake 变量。

## 直接导入时应如何处理（2026-12-20 路线）

- 按目标 Core/Lib 模块选择固定版 ART 的所需文件，直接导入 `core/` 或 `lib/` 后精简、改写、重构为自有结构；保留原版权/许可证/SPDX 与上游 commit、文件 SHA-256、修改摘要，不要求保留上游目录结构或 GUI。
- 在自有模块内删掉不需要的 `gtkmm`/`cairomm`/GTK 类型、`art::gui` 全局 `options` 与上游 UI 入口。§1 列出的 `Options` 实际字段、`ParamsEdited` 纯数据语义和 pipette 记账需求只作为取舍清单：需要的改成显式参数、自有配置或自有接口/类型，不需要的随源码裁剪；不新建 `native/compat/art/gui/*` 或同名 `art::gui` compat 类型，不做同名类型混链。
- 上游 `src/gui/*` 不进入新 Core/Libs 构建，也不在构建期给上游树打补丁；旧 `native/patches`、`CAPTRAW_SUPPORT` 及旧 `captraw-art-reference` 仅留旧 native 作临时参考或旧运行路径，随 legacy 退场删除。兼容回归使用冻结输入/基线与新模块测试（见 §4 的依赖、默认值和 GPL 原则），不把旧参考目标链接进新产物。

## 2. 历史方案（已废弃，不再按此实施）：最小 headless compat 层

> 以下 §2 是旧 compat 方案记录（已废弃，不执行）：不再新建 `native/compat/art/gui/*`，不保留 `art::gui` 同名类型，也不通过上游 patch 迁移 `ParamsEdited`。下面的字段与行为清单仅作为直接导入重构时的取舍参考。

建议新建 `native/compat/art/gui/`，放 `options.h/.cc`、`paramsedited.h/.cc`、`edit.h/.cc`，并在 `native/cmake/targets.cmake` 增加 `${CAPTRAW_SOURCE_DIR}/compat` 于 ART `src` 之前的 include 路径。保留 `namespace art::gui` 仅作兼容名（注释写明不是 GTK GUI）；每个引擎与 native 文件改用显式 `#include "art/gui/..."`。**不要靠 include 顺序去遮蔽 `../gui/...`**：`src/engine` 里的 `../gui/...` 是相对包括文件解析的，`-I` 改不了，必须改源码 include。

### 2.1 `options.h` → compat `art/gui/options.h`

- 保留：`namespace art { namespace gui {`；`class Options`；静态 `Glib::ustring ART_base_dir, user_config_dir, cacheBaseDir`（`ART:src/gui/options.h:142-143,249`）；实例字段 `defProfRaw, defProfImg, clutsDir`、`bool fbShowHidden, serializeTiffRead, denoiseZoomedOut, useBundledProfiles`、`int clutCacheSize, rgbDenoiseThreadLimit`、`std::size_t maxCacheEntries`、`prevdemo_t prevdemo`（枚举 `PD_Sidecar/PD_Fast`，`:75`）、`WBPreviewMode wb_preview_mode`（`WB_AFTER/WB_BEFORE/WB_BEFORE_HIGH_DETAIL`，`:362-367`）、`ThumbnailRatingMode thumbnail_rating_mode`（`:402-406`）、`art::engine::Settings rtSettings`（`:291`，需完整定义，include `engine/settings.h`）；常量 `DEFPROFILE_INTERNAL="Neutral"`、`DEFPROFILE_DYNAMIC="Dynamic"`（`:90-92`）；`glibmm` 的 `Glib::ustring`。
- 保留签名：`Options()`；`bool is_extention_enabled(const Glib::ustring&)`；`void setDefProfRawMissing(bool)`、`void setDefProfImgMissing(bool)`；`Glib::ustring getGlobalProfilePath()`、`getUserProfilePath()`、`findProfilePath(Glib::ustring&)`；`extern Options options;`（`:529`）；`extern Glib::ustring paramFileExtension;`（`.arp`，`options.cc:59`，`profilestore.cc:245,337,541` 使用）。可选保留 `is_defProf*Missing()` 以便 GUI 侧代码共享。
- 可删（UI/配置持久化，引擎与 native 都不读）：`SaveFormat`、`ThFileType`、`PPLoadLocation`、`CPBKeyType`、`Error`、`NavigatorUnit`、`ScopeType`、`ThumbnailOrder`、`RenameOptions`、`ExportProfileInfo` 等嵌套类型；`Gtk::SortType dirBrowserSortType`（`:179`）；所有窗口/字体/主题/直方图/文件浏览器/快捷键/对话框字段（`:168-301, 305-495` 中除上面列出的项）；`ExifFilterSettings last_exif_filter_settings`（`:460`，因此不需要 `exiffiltersettings.h/.cc`）；`Glib::KeyFile` 相关函数（`readFromFile/saveToFile/load/save/safeDirGet` 等）和 `updatePaths/checkProfilePath` 等只为 UI 服务的方法。
- 实现（`options.cc` 来源）：只需照搬 `ART:src/gui/options.cc:48-59` 的静态/全局定义、`Options::Options()`（`:139-143`）、`Options::setDefaults()` 中上述保留字段的默认值（`:429-436, 468-470, 503, 568-580, 595, 654-697`）、`getUserProfilePath/getGlobalProfilePath`（`:3063-3065`）、`is_extention_enabled`（`:3057-3061`）、`findProfilePath`（`:333-389`，仅需 glibmm `Glib::build_filename/file_test/path_get_dirname`）及 missing 标志 setter（`:3077-3093`）。
- 默认值注意：当前 core 只显式设了部分字段，其余靠 `Options::setDefaults()`；compat 必须复现 `rtSettings.printerIntent=RI_RELATIVE`、`printerBPC=true`、`monitorIntent=RI_RELATIVE`、`monitorBPC=true`、`monitorIccDirectory=iccDirectory`、`ctl_scripts_fast_preview=true`、`exiftool_path="exiftool"`、`imgio_raw_cache_size=10` 等（`options.cc:634-697`），或把这些显式移入 `core.cc`；`printerIntent` 在 `Settings()` 构造器里未初始化（`src/engine/init.cc:212-223`），不能悬空。
- `is_extention_enabled` 语义：当前 `setDefaults()` 清空 `parsedExtensionsSet`（`options.cc:530-534`），`core.cc` 从不调 `options.load()`，所以现在恒为 false；compat 若改成“一律允许”会改变 DF/FF 管理器行为。保持现状就实现为空集查找/false；要 allow-list 需在 core 显式设定并补回归。

### 2.2 `paramsedited.h` → compat

- 保留全部内容：`namespace art::gui`、`class ParamsEdited`、`enum { False=0, True, Undef }`、48 个 bool、4 个 unsigned（`ART:src/gui/paramsedited.h:28-90`）、`explicit ParamsEdited(bool value=false)`、`set(bool)`、`set_append(bool)`。**另加 CaptRAW 的 `bool captrawGrading, captrawEffects, captrawGlow`**，并在 `set(bool)` 里赋同一 `v`（上游补丁所做的事）。
- 删：`#include <glibmm.h>`（头文件只用 `bool/unsigned`；`<vector>` 也不必要）。实现照搬 `ART:src/gui/paramsedited.cc:24-111`，把 `cpp` 放进 compat 并加入 `captraw-core`。
- 删除/改写 `native/patches/patch-art.mjs:567-568` 与 `patch-effects.mjs:7-8,36-37` 对 `gui/paramsedited.*` 的 patch；`procparams.cc` 上的 CaptRAW 补丁保持不变。

### 2.3 `edit.h` → compat

- 保留：`namespace art::gui`（建议保留 `using namespace utils;` 或同时把 `recipe.cc:440,451-452` 改为 `art::utils::DCT_Spline` 以去掉该隐式依赖）；`EditSubscriber`（`ART:src/gui/edit.h:595-788`）的成员 `ID/editingType/bufferType/provider`、`explicit EditSubscriber(EditType)`、`setEditProvider/getEditProvider`、`setEditID/getEditID/getEditingType/getPipetteBufferType`、虚 `subscribe/unsubscribe/switchOffEditMode`；`EditDataProvider`（`:797-837`）的成员 `currSubscriber/object/pipetteVal/pos*/delta*`、构造/析构、虚 `subscribe/unsubscribe/switchOffEditMode`、`getCurrSubscriber()`、`getObject/setObject`、纯虚 `getImageSize(int&,int&)`。`EditUniqueID`、`EditType`、`BufferType` 来自 `ART:src/utils/editid.h:25-119`，继续 include 它（不属于 GUI）。
- 只需保留引擎实际调用的方法语义；可直接照搬 `ART:src/gui/edit.cc:1177-1285`：构造 `EditSubscriber` 时 `ID=EUID_None, bufferType=BT_SINGLEPLANE_FLOAT, provider=nullptr`；`subscribe` 先对旧订阅者 `switchOffEditMode()` 再替换；`EditDataProvider` 析构时把当前订阅者的 provider 清空。
- 可删：`Geometry`/`Circle`/`Line`/`PolyLine`/`Rectangle`/`OPIcon`/`OPAdjuster`（`edit.h:352-590`）、`ObjectMOBuffer`、`RGBColor/RGBAColor`、`EditCoordSystem`、`CursorShape` 与所有 `getCursor/mouseOver/button*/drag*/pick*/scroll` UI 回调、`#include <gtkmm.h>`、`guiutils.h`、`cursormanager.h`、`rtsurface.h`、`options.h`（`edit.h:21-32`）。旧 `edit.cc` 中 `ObjectMOBuffer`（`:26-132`）一并删除。

### 2.4 其他

- `exiffiltersettings.*`：无引擎/native 引用，除 `Options` 字段外无用途，compat 不保留。
- `alignedmalloc.cc`：若不保留为独立源，需确认构建配置没有定义 `HAVE_UNALIGNED_MALLOC`（由 `ART:cmake/modules/FindUnalignedMalloc.cmake:23-44` 探测）；MSVC x64 与 macOS arm64 应走 `HAVE_ALIGNED_MALLOC`，但不能把该 malloc 覆盖当作 GUI 代码随意丢弃。
- 一个目标里只能有一份实现：`captraw-core`/`captraw-engine` 用 compat `.cc`，绝不能同时链接上游 `gui/edit.cc`、`gui/options.cc`、`gui/paramsedited.cc`；`captraw-art-reference` 若保留则继续用真实 GUI 实现（见 3.4）。

### 2.5 GPL 头与来源

- 所有 compat 头/源文件保留上游版权头（如 `options.h:1-19`、`edit.h:1-19`、`paramsedited.h:1-19` 的 RawTherapee/ART 声明），并追加 `SPDX-License-Identifier: GPL-3.0-or-later`、`Adapted from ART <commit> src/gui/<file>`、改动摘要（“仅保留 …，删除 GTK/UI 部分”）与上游文件 SHA-256（下表）。
- 这些文件是 CaptRAW 新树内派生文件，不在上游源码树里；`scripts/art-provenance.mjs` 只对比 upstream/patched ART 树，所以 compat 的来源不能自动被它覆盖，另需在 `THIRD_PARTY.md` 与自有来源清单/README 登记“上游 URL、commit、原路径、上游 SHA-256、修改摘要”，继续随包分发 `LICENSE`、`COPYRIGHT`、上游许可证文本与源码。非 compat 的 ART 补丁来源由现有 provenance 机制记录。

| 上游文件 | 未修改时 SHA-256 |
|---|---|
| `src/gui/options.h` | `34b6a77d8c32caf73b2738dfeac63cd99303e5bdb4f0e1a51648fdf9cf4fc515` |
| `src/gui/paramsedited.h` | `c058a8dcf22829db4bbd64c25e8d1847b90d16e88c41424673a3110f9b1ce6a5` |
| `src/gui/paramsedited.cc` | `4d89dfc8dcd3ef37debd36be31885c0c88679083c6acd47d277c30a5ec80eb03` |
| `src/gui/edit.h` | `db2b8c992b39ef97761b6691399614852d84a5d8bb840f70dafbcee490c2bc6e` |
| `src/gui/edit.cc` | `65c3b118903f9d0ca7ea2672168ced42a30946b09bfb45964e3f674ec8016292` |
| `src/gui/options.cc` | `04b901876201d02ca829df7daf339d3778d4bd3245ff256c17c575766b2e5c81` |

## 3. 历史方案（已废弃，不再按此实施）：推荐分阶段移除顺序

> 以下阶段 1–5 是旧 patch/compat 路线的历史记录（已废弃，不执行）：不落地 compat 层、不改旧 `targets.cmake`/上游 include、不维护阶段 1–4 的旧目标/oracle 开关，也不做 `captraw-art-reference` 混链。阶段 3 的 GTK/Cairo/rsvg 依赖清理清单可改作导入重构时的检查项；阶段 5 的检查思路只用于核验新 Core/Libs 产物。

以下是顺序约束：1→2→3→4 完成并过 5 的静态/闭包检查后，才进入 Windows 原生构建尝试；**不要一边保留 GUI 依赖一边开 MSVC 构建**。

### 阶段 1：落地 headless compat 层（不改 GUI 行为）

1. 新建 `native/compat/art/gui/{options,paramsedited,edit}.{h,cc}`（GPL 头+来源说明），实现第 2 节最小集合；`paramsedited` 含 3 个 CaptRAW 字段。
2. 把 `core.cc:28`、`tat-sample.cc:4` 和引擎中 15 处 `../gui/options.h`、2 处 `../gui/paramsedited.h`、1 处 `../gui/edit.h` 改成 `#include "art/gui/..."`；同时改 `recipe.cc` 的 `DCT_Spline`（或保留 `using` 但显式说明）。
3. 把 compat `.cc` 注册到 `captraw-core`，停用针对 `gui/paramsedited.*` 的两个 patch 并移除它们（字段迁入 compat）。
4. 保持 `captraw-art-reference` 仍使用真实 `CAPTRAW_SUPPORT`；把 `CAPTRAW_SUPPORT` 改名为仅 oracle 用的 `CAPTRAW_ART_GUI`，避免 core 误用。

### 阶段 2：从 `captraw-core` 去掉 GUI `.cc`

1. `native/cmake/targets.cmake:29-38`：`captraw-core` 源列表移除全部 `src/gui/*.cc`，换为 compat 的 3 个 `.cc`；`edit/options/paramsedited` 不再由上游 `src/gui` 提供。
2. `exiffiltersettings.cc` 直接删除；`alignedmalloc.cc` 移到公共/compat 源或确认宏不成立后删除。
3. `captraw-art-reference`（`:70-76`）保留自己的真实 GUI 源列表，不与 compat 混链。
4. 检查静态库成员：`ar -t build/native/libcaptraw-core.a` 不应出现 `edit.cc.o`/`options.cc.o`/`paramsedited.cc.o`/`exiffiltersettings.cc.o`（对象名以 CMake 实际为准）；compat 对象应定义 `art::gui::options`、`art::gui::ParamsEdited::set`、`art::gui::EditDataProvider...`。

### 阶段 3：清理 gtkmm/cairo/rsvg include 与链接

1. 引擎源码：删 `clutstore.h:24`、`slicer.cc:22` 的 `<gtkmm.h>`；删 `ipspot.cc:20` 的 `alpha.h` 并从 `src/engine/CMakeLists.txt:67` 移除 `alpha.cc`；从 `:124` 移除 `previewimage.cc`。若将来需要 `Alpha`/`PreviewImage`，用自有缓冲重写，不要重新引入 cairo。
2. 引擎/工具 CMake：从 `src/engine/CMakeLists.txt:3-14,26,313` 去掉 GTKMM/GTK/RSVG 的 include/link 项（保留 GLIB2/GLIBMM/GIO/GIOMM/GOBJECT/GTHREAD）；`src/utils/CMakeLists.txt` 只依赖 glib 系列，可保留。
3. `native/cmake/targets.cmake`：从 `:22-28` 去掉 `${GTKMM_*} ${GTK_*} ${CAIROMM_*}`（保留 GIOMM/GIO/GLIBMM/GLIB2/SIGC）；从 `captraw-core`（`:41-42`）和 `captraw-art-reference`（`:75-76`）去掉 `${CAIROMM_LIBRARIES} ${GTKMM_LIBRARIES} ${RSVG_LIBRARIES}` 等；`art_engine` 仍会自动带入 GLIB/EXIV2 等真实引擎依赖。
4. 顶层 configure：必须处理 `CMakeLists.txt:385-390,403,410` 的 REQUIRED pkg-config 检查。最小做法是构建脚本/补丁用一个 CaptRAW 自有 wrapper 或改写这些检查为可选（仅 oracle 真正需要）；否则没有 GTK/CairoMM/RSVG 的机器（包括目标 Windows）在 configure 就失败。对应地在 `scripts/build-native.mjs` 中让这些检查由 `CAPTRAW_ART_REFERENCE` 开关控制。
5. 此时 `captraw-engine` 的依赖面仅剩 glib 家族 + 图像/RAW 库（libraw、lcms2、libpng、libtiff、libjpeg、exiv2、fftw、lensfun、expat 等由 ART 本身带），没有 GTK/Cairo/RSVG。

### 阶段 4：处理 `captraw-art-reference` GUI CLI

- `captraw-art-reference` 的 3 个入口 `main-cli.cc`、`fastexport.cc`、`makeicc.cc`（`targets.cmake:71-73`）依赖 `options.h`（`main-cli.cc:34`）、`gtkmm.h`（`:43`）、`giomm.h`（`:42`）和完整 `CAPTRAW_ART_GUI`。它是 GUI 参考 oracle，不应成为 `captraw-engine` 或 Windows 产品的依赖。
- 建议加 CMake 选项（如 `CAPTRAW_BUILD_ART_REFERENCE`，默认 OFF；仅 macOS + GUI 工具链可 ON），把 `scripts/build-native.mjs:96` 默认目标改为只构建 `captraw-engine`；从 `scripts/candidate.mjs:24`、`scripts/verify-app-build.mjs:11` 的必需产物中移除它；15 个引用它的集成测试在没有 oracle 时应显式 skip（记录原因），或改用已归档的 oracle 产物/单独的 macOS 参考 CI。
- 在 oracle 保留期间，它仍可以使用真实 `CAPTRAW_ART_GUI`，但绝不能出现在 `captraw-engine` 的链接闭包里。

### 阶段 5：编译/链接闭包检查

以下命令在 macOS 上于完成阶段 1-4 后执行（本轮未执行）；Windows 原生构建完成后做对应 `dumpbin` 检查。

```sh
# Mac：先重新 configure（-DCMAKE_EXPORT_COMPILE_COMMANDS=ON），再构建 headless 目标
cmake --build build/native --target captraw-engine -j
# 编译输入中不应再有 src/gui、gtkmm/cairomm/rsvg 头
ninja -C build/native -t inputs captraw-engine | grep -E 'src/gui/|/(gtkmm|cairomm|rsvg|gdkmm|pangomm|atkmm)/' && echo FAIL || echo OK
ninja -C build/native -t commands captraw-engine | grep -Ei 'gtkmm|gtk-3|gdkmm|cairomm|cairo|rsvg' && echo FAIL || echo OK
# 直接链接的 dylib：不应有 gtk/gdk/cairo/rsvg；glibmm/giomm/sigc 可留
otool -L build/native/captraw-engine | grep -Ei 'gtk|gdk|cairo|rsvg|pango|atk' && echo FAIL || echo OK
# 未定义符号：不应有 Gtk::/Gdk::/Cairo::/Rsvg 或 UI 专属 art::gui 符号
nm -C -u build/native/captraw-engine | grep -E '(Gtk|Gdk|Cairo|Rsvg)::|art::gui::(ObjectMOBuffer|EditCoordinator|Geometry)' && echo FAIL || echo OK
# 静态库成员与符号
ar -t build/native/src/engine/libart_engine.a | grep -E '^(alpha|previewimage)\.o$' && echo FAIL || echo OK
nm -C build/native/libcaptraw-core.a | grep -E 'art::gui::(options|ParamsEdited|EditDataProvider)' | head
nm -C -u build/native/src/engine/libart_engine.a | grep -E '(Gtk|Gdk|Cairo|Rsvg)::' && echo FAIL || echo OK
```

Windows 对应（后续在 MSVC 构建产物上执行，不在本审计中运行）：

```bat
dumpbin /dependents captraw-engine.exe | findstr /I "gtk gdk cairo rsvg pango atk" & rem 期望无匹配
dumpbin /symbols captraw-engine.exe | findstr /I "Gtk:: Gdk:: Cairo:: Rsvg art::gui::ObjectMOBuffer" & rem 期望无匹配
dumpbin /imports captraw-engine.exe | findstr /I "GTK GDK CAIRO RSVG" & rem 期望无匹配
```

源码快速检查（在仓库根，预期只剩 oracle 目标使用的真实 GUI 文件）：

```sh
rg -n '#\s*include\s*[<"](gtkmm|cairomm|gdkmm|pangomm|atkmm|rsvg)|(Gtk|Gdk|Cairo|Rsvg)::' \
  native/src native/include native/compat
```

**必须先于 Windows 原生构建的事项**：阶段 1（compat 层）、2（`captraw-core` 无 GUI `.cc`）、3（源码/引擎/targets CMake 去掉 GTK/Cairo/RSVG include 与链接，且 configure 的 REQUIRED 检查可按 headless 关闭）、4（oracle 不进入默认构建/链接闭包）。glibmm/giomm 按当前约束可以保留，但 Windows MSVC 侧必须有它们（及 sigc++/glib）的可用构建；做不到的话要先另立任务移植第 4 节列出的用法。

## 4. 风险与未决

> 2026-12-20 路线注：以下关于 compat 层、混链与上游 patch 的处置均为历史方案（已废弃）；`glibmm/giomm` 依赖清单、ABI/ODR、默认值与策略、GPL 来源等审计事实仍作为直接导入重构的输入，具体实现改为在自有模块内删去 UI/GTK 类型并重写不需要的依赖。

- **glibmm/giomm 仍必需**：引擎 40 个文件直接 include glibmm，10 个直接 include giomm（`clutstore.cc`、`compress.cc`、`ctl.cc`、`dfmanager.cc`、`extclut.cc`、`metadata.cc`、`procparams.cc`、`rtetest.cc`、`subprocess.cc`、`utils.cc`）；`Glib::KeyFile` 在 5 个文件、`Glib::Regex` 在 3 个文件、`Gio::File` 在 7 个文件出现；`Glib::ustring` 还是 `Settings`、`ProcParams`、`ICCStore` 等公共类型的成员类型。`core.cc` 另用 `Gio::init()`、`Glib::Checksum`。因此“去掉 GTK/Cairo/rsvg”完成不等于“去掉 glib”。Windows 上 glibmm/giomm 的 MSVC 获取（如 vcpkg 构建 glibmm/glib）与目标 ABI 仍是未决项。
- **静态判定边界**：`art_engine` 把上述所有 `.cc` 都编成对象，即使最终静态链接只拉取被引用的对象；是否有调用者取决于链接器。`rtthumbnail.cc`、`simpleprocess.cc`、`dcp.cc`、`dynamicprofile.cc`、`dfmanager.cc`、`ffmanager.cc`、`clutstore.cc`、`procparams.cc` 等仍会因 `art_engine` 源列表而参与编译，不能只凭“可能没人调用”就跳过 compat include 改造。反过来 `previewimage.cc`/`alpha.cc` 目前静态 grep 无调用者，但若改成共享库或全归档链接，它们会重新进入链接闭包——所以要从引擎源列表移除，而不是只依赖不链接。
- **ABI/ODR/命名冲突**：compat 与上游 GUI 声明同一 `art::gui` 名字。若同一链接单元混入真实 `gui/edit.cc` 与 compat `edit.cc`，`EditSubscriber` 的 vtable/布局和 `art::gui::options` 符号会冲突；`ParamsEdited` 多出的 3 个字段也要求 engine 与 compat 头、`paramsedited.cc` 完全同版本。禁止两套头共存；在 `native/compat` 加入 include 路径时要确认所有 `../gui/...` 相对 include 已改写，否则会静默编译到上游带 gtkmm 的头。`recipe.cc` 依赖 `edit.h` 的 `using namespace utils` 取 `DCT_Spline`，compat 一旦删掉它就会断，必须在阶段 1 同步改 `recipe.cc`（或保留该 using 并加注释/测试）。
- **默认值与策略漂移**：`Options` 构造器会执行 `setDefaults()`，core 依赖它设定 `rtSettings` 的打印/监视器/缓存默认值；只创建 `art::engine::Settings` 不够（`printerIntent` 在构造器未初始化，`monitorBPC` 等值不同）。另 `is_extention_enabled` 当前实际恒 false（`parsedExtensionsSet` 被清空且 core 不读配置）；兼容实现必须明确是保持 false 还是引入 headless allow-list，并补对应 DF/FF/输出测试。
- **CMake 的 REQUIRED 检查**：即使阶段 3 删完源码 include，上游顶层 `CMakeLists.txt:385-390,403,410` 仍要求 GTK/GTKmm/CairoMM/RSVG 的 pkg-config；不改这一点，Windows 原生 configure 会在找到任何源文件前失败。需要决定是给 `scripts/build-native.mjs` 打补丁把检查变可选，还是让 CaptRAW 自有 CMake 只引用 engine 源码子集；同时注意 `src/engine/CMakeLists.txt` 仍会加载这些变量的空值。
- **GPL 来源与分发**：compat 是从 GPL 文件派生并可能逐字复制实现（如 `ParamsEdited::set`、`EditDataProvider` 成员），必须保留 GPL-3.0-or-later 声明、版权人与来源 commit/SHA；`scripts/art-provenance.mjs` 仅跟踪 ART 树内改动，不覆盖 `native/compat` 文件。发布时同步更新 `THIRD_PARTY.md`、来源清单和源码包，避免只留下编译后的二进制。
- **发布/测试未决**：`captraw-art-reference` 目前是 15 个测试文件的必需 oracle，并出现在候选校验清单和 `build-native.mjs` 默认目标里；先移除会破坏这些门禁，需要与 oracle 归档/跳过策略一起决定。Windows 构建入口本身还不存在（`scripts/build-native.mjs:20` 仅 darwin/arm64，路径写死 `/opt/homebrew`），属后续平台任务。
- **本次未验证**：未编译、未链接、未跑任何 otool/ninja 命令；所有“应无/应有”均为源码推论，须由阶段 5 在 macOS（以及之后 MSVC 构建机上）的实际产物核验。

## 2026-12-20 路线纠正（撤销阶段 1 补丁实现）

用户明确要求：**不要给 ART 打补丁、不维护大量补丁；应直接把固定版 ART 的相关代码取下来，大幅精简、改写、重构为我们的 Core 和 Lib。** 因此此前通过 `native/compat/art/gui/*` + `native/patches/patch-headless-compat.mjs` + `build-native.mjs` / `targets.cmake` 接线落地的“阶段 1”已整体回滚，工作树不再包含这些文件或改动；`patch-art.mjs` / `patch-effects.mjs` 原有的 paramsedited 补丁也已恢复。本审计仍作为**导入哪些上游源码、如何去掉 GUI/全局状态**的事实清单，但 §2 的 compat 类型方案、§3 的兼容层/补丁阶段和 §4 的混链方案不再是执行路线；实施时应把所选 ART 源码直接纳入 `core/` 或 `lib/` 并重写为自有结构，保留上游版权/许可/来源哈希记录。截至 2026-12-20 尚未开始具体导入重构；2026-12-20 的工作树不包含已回滚的 compat/headless patch 文件与接线。
