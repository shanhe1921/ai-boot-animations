# AuraStage · Windows / macOS

同一套 Qt Widgets 界面和播放逻辑，使用系统视频图层。应用只操作自己的浮层。桌面合并版不附带视频，原来的单应用目录和安装脚本保持独立。应用、窗口和菜单栏或托盘共用猫猫头像。

## 使用和迁移

1. 先从菜单栏或托盘退出旧动画工具，保留原有设置和视频。首次打开新版会显示设置。登录启动可以在托盘菜单中开关。请先把程序放到长期使用的位置再开启，登录项保存的是程序路径。已有 Mac 登录项如仍指向旧位置，可通过关闭再开启更新，下次登录生效。Windows 原独立版的登录项需单独关闭。
2. 选择 Codex、Antigravity 或“两者”，分别在“开屏视频”和“循环背景”行选择 MP4。“清除”只解除所选应用对应的文件引用，保留磁盘原文件。单独选中应用时可调整启动开关、失焦行为、背景不透明度和开屏音量。
3. **视频保存目录**显示两个应用共用的完整路径，可选中复制。点“更改目录”选择可读写的文件夹，或点“恢复默认”。保存后自动打开壁纸库，扫描该目录及子目录中的 MP4。切换目录保留原文件和已有背景。单独“选择 MP4”仍直接引用原路径。
4. 在“壁纸库”左侧选择视频，双击或在列表内按空格键可开始或停止静音预览。在右侧选择 Codex、Antigravity 或两者，再点“设为开屏”或“设为循环背景”。列表分别标出“使用中”和“待保存”。**点“完成”才会一起保存并应用**，也可按 ⌘+Return（Windows 为 Ctrl+Enter）。点“取消”、按 Esc 或关闭壁纸库会放弃本次待保存的选择，保留已设置的保存目录。**移到废纸篓会在单独确认后立即移动磁盘原文件**，取消壁纸库不会撤销删除。
5. “Steam 创意工坊”支持 Wallpaper Engine 的视频类作品。默认下载到当前视频目录的 `作品ID-更新时间` 子目录。打开“导入后设为当前所选应用的背景”可同步应用。新下载的子目录用 `.steam-workshop.json` 记录作品和文件名。默认目录兼容旧版缓存，自选目录遇到无标记的同名文件夹会保留原内容并提示冲突。

动画设置、壁纸库和 Steam 导入窗口共用深浅主题和高对比度支持。在支持的 Qt 和 AppKit 环境中，macOS 使用系统磨砂背景。使用 macOS 26 或更新 SDK 构建并在 macOS 26 及以上运行时，分段栏和主要操作使用分组的原生 Liquid Glass。开启“降低透明度”后使用不透明底色。Windows 以及无法承载原生材质的窗口使用 Qt 绘制玻璃外观。切换动画遵循系统减少动态效果设置。

启动目标应用时，只播放已经选择视频且开启对应启动开关的部分。只选开屏时播完退出浮层，只选背景时直接循环，两者都选时开屏结束或跳过后接续背景。两项均未设置时不播放。已运行的目标不会补播开屏，可手动点“开启循环背景”或“播放一次开屏”。

每个应用分别保存 `introVideoPath` 和 `loopVideoPath`。升级时保留原有自选背景，未设置的开屏留空。旧片的默认字幕和固定淡出点不会应用到自选视频。已下载的 Steam 视频也可在壁纸库里设为开屏。

| 平台 | 默认视频保存目录 |
|---|---|
| macOS | `~/Library/Application Support/CodexAntigravityBootAnimation/WorkshopVideos` |
| Windows | `%APPDATA%\CodexAntigravityBootAnimation\WorkshopVideos` |

`config.json` 始终在默认视频目录的上一级。自定义路径保存在顶层 `videoDirectory` 字段，未设置时沿用默认目录。自选目录离线时会提示，不在原挂载位置重建目录。首次找不到合并配置时从 `GPTBootAnimation` 和 `AntigravityBootAnimation` 读取旧配置。macOS 共用旧版的配置和单实例锁，切换版本前建议备份配置。旧版保存设置可能丢弃新增字段。

壁纸库打开时监听最多 128 个目录，合并 450 毫秒内的连续变动，关闭后停止监听。超出监听范围或磁盘重新连接时可点“刷新”，重新打开也会扫描。跳过隐藏项、链接、应用资源目录和 Steam 临时下载。一次扫描最多收录 5,000 个 MP4，遍历最多 4,096 个目录和 100,000 个条目，结果截断会提示。建议选择专门的视频目录。

Steam 下载器只在导入时启动。请使用本版配套的下载器，旧版辅助程序的通信协议不同。会话由 macOS 钥匙串或当前 Windows 账户的 DPAPI 保护，独立于视频目录。更换签名后系统可能再次请求钥匙串访问。

## 从 IntelliJ IDEA 一键运行（macOS）

用 IDEA 打开仓库根目录，先从菜单栏退出已安装的旧版。选择工具栏的 `AuraStage`，点击绿色 ▶。如果项目在添加配置前已经打开，可重新打开项目以加载运行配置。需要启用 IDEA 自带的 [Shell Script 插件](https://www.jetbrains.com/help/idea/run-debug-configuration-shell-script.html)。

运行配置调用 [idea-macos.sh](tool/idea-macos.sh)，需要本机的 Xcode、CMake 3.24+ 和 Git。脚本会查找 Qt 6.11 和 .NET 10 SDK，缺少时自动下载并校验 [Qt Base 6.11.3](https://download.qt.io/online/qtsdkrepository/mac_x64/desktop/qt6_6113/qt6_6113/qt.qt6.6113.clang_64/) 和 [微软 .NET 10 SDK](https://dotnet.microsoft.com/en-us/download/dotnet/10.0)。SDK 缓存在 `build/.aurastage.noindex/sdks/`，已校验的压缩包保留在其 `archives/` 子目录，解压失败后重试可复用。Steam 辅助程序首次构建还需访问 GitHub 和 NuGet。

如需指定本机 SDK，可在运行配置中设置 `QT_ROOT` 和 `DOTNET_ROOT`。`QT_ROOT` 应指向同时包含 `lib/cmake/Qt6/Qt6Config.cmake` 和 `bin/macdeployqt` 的目录。独立压缩包解压后直接使用 `build/.aurastage.noindex/sdks/qt-6.11.3/`，Qt 安装器安装的套件通常位于 `~/Qt/6.11.x/macos/`。

Spotlight 排除构建目录后，Finder 仍可能向 LaunchServices 注册以 `.app` 结尾的条目。打包脚本将 SDK 和中间产物放在隐藏目录中，保留 Qt 的 `Info.plist.app` 模板和 .NET 的 `Microsoft.NETCore.App`、`Microsoft.AspNetCore.App` 目录原名，并为它们设置隐藏标记。脚本退出时如有可用的 `lsregister`，会按确切路径注销项目 SDK 中这些条目和本次打包的临时应用。外部 SDK、已安装的应用和其他应用的注册记录不受影响。

每次点击 ▶ 时，脚本依次执行以下步骤。

1. 在 `build/.aurastage.noindex/cmake-<架构>/` 增量编译 Release 目标，复用未变化的目标文件和 Steam 辅助程序。
2. 在临时目录中用 CMake 和 `macdeployqt` 重新打包，检查应用图标、辅助程序、Qt 框架和 Cocoa 插件，完成本地临时签名及验签。此签名未公证。
3. 检查通过后更新 `build/.aurastage.noindex/ready/AuraStage.app`，启动包内主程序。可在 IDEA 运行台查看输出并用停止按钮结束进程。

编译、部署或验签失败时保留上一次的成品。此流程不会覆盖“应用程序”里的旧版。两个版本共用单实例锁和配置，修改设置会写入同一份文件。

## 本地构建说明

在仓库根目录操作。以下命令供手动验证使用。输出位于已忽略的 `build/` 下，安装步骤只写入指定的本地暂存目录，不替换已安装的应用。手动从带内置视频的旧版本升级时，可保留编译缓存，请将 `--prefix` 指向新的空目录，避免混入旧文件。IDEA 配置已自动使用空目录。

- 需要 CMake 3.24+、Git、Qt 6.11 的桌面开发套件以及 .NET 10 SDK。Qt 只使用 Core、Gui、Widgets、Network、Concurrent 等基础模块。使用 Qt 6.12 时 macOS 最低目标需提高至 14.4，详见 [Qt 6.11 支持平台](https://doc.qt.io/qt-6.11/supported-platforms.html) 和 [Qt 6.12 支持平台](https://doc.qt.io/qt-6.12/supported-platforms.html)。
- 下载组件沿用原合并版指定的 DepotDownloader 源码提交和 SHA-256 校验，先应用原补丁，再应用桌面版补丁。构建机需能访问 GitHub 和 NuGet，目标机无需另装 .NET。主程序最低版本与 .NET 下载组件支持的系统版本分开，老系统上需单独验证导入功能。
- 建议使用单配置生成器。切换 Qt 版本、目标架构或更换生成器后使用新构建目录。Visual Studio 和 Xcode 若只修改素材或下载器补丁，请做干净构建以重新拷贝资源。

### macOS

发布请运行 [`./desktop/tool/package-macos.sh`](tool/package-macos.sh)。默认只将安装镜像 `AuraStage-<版本>-macos-<架构>.dmg` 写入 `build/release/`，镜像里仍是可拖到“应用程序”的 `AuraStage.app`。脚本退出时清理临时应用。加 `--clean` 只清理当前架构的 CMake 构建目录，保留 SDK 和已下载的 SDK 压缩包。

常规打包在 `build/.aurastage.noindex/ready/` 中以 `AuraStage.payload` 保存最近一次签名成品。[`./desktop/tool/run-macos.sh --no-build`](tool/run-macos.sh) 会将其改回 `AuraStage.app` 后启动。IDEA 和 `--app-only` 直接生成同一位置的开发版应用。手动挂载镜像或启动开发版时，系统仍可能列出其中的应用。安装后请推出镜像，登录启动请在“应用程序”里的版本中设置。

如需手动使用 CMake，可按下面的示例操作。手动构建会保留编译和安装生成的两份应用。使用 Xcode 及对应架构的 Qt，下面以 Qt 6.11 和 macOS 13 部署目标为例。将 `QT_ROOT` 设为 Qt 的 macos 目录，目录中应有 `lib/cmake/Qt6`。默认只构建本机架构。需要两种架构时，Qt 本身也要支持两种架构，并在配置时指定 `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`。

```sh
build="$PWD/build/.aurastage.noindex/manual"
cmake -S desktop -B "$build" -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$QT_ROOT" -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
cmake --build "$build" --parallel
cmake --install "$build" --prefix "$build/stage"
```

手动安装的应用位于 `build/.aurastage.noindex/manual/stage/AuraStage.app`，本地临时签名，未公证。

### Windows

在 VS 2022 的 x64 Native Tools 环境下使用 PowerShell，安装 Windows SDK 10.0.22621 或更高版本以及 Ninja。设置环境变量 `QT_ROOT` 指向 Qt 的 msvc2022_64 目录。无需安装 ffmpeg，用户视频不会被转码。

```powershell
cmake -S desktop -B build/desktop-win -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$env:QT_ROOT"
cmake --build build/desktop-win --parallel
cmake --install build/desktop-win --prefix "$PWD/build/desktop-win/stage"
```

从 `build/desktop-win/stage/bin/AuraStage.exe` 启动，移动时保留完整 stage 目录。视频播放需要系统媒体组件及相应解码器。Qt 运行库和所需平台插件通过 [Qt 的部署脚本](https://doc.qt.io/qt-6.11/qt-generate-deploy-app-script.html) 收集。

## 性能对比与验收

下面是按定时器配置推算的**固定工作量**。条件为目标窗口已就绪、位置稳定、没有鼠标拖动、窗口事件、启动等待、开屏或过渡动画。macOS 基准为安装版合并程序 1.0.0 随附源码，Windows 基准为本仓库两个独立版。数字不包含用户操作、系统通知引发的额外检查、解码及合成开销。

| 场景 | 旧版每分钟 | 新版每分钟 | 口径 |
|---|---:|---:|---|
| macOS 单目标静止、可见或暂停留帧 | 3,600 | 120 | 获取屏幕窗口列表，约 1/30 |
| macOS 双目标，至少一个浮层可见 | 7,200 | 120 | 同一份列表供两个目标使用，约 1/60 |
| macOS 单目标最小化或失焦隐藏 | 3,600 | 30 | 约 1/120，激活事件仍可唤醒 |
| macOS 双目标均隐藏 | 7,200 | 30 | 约 1/240 |
| Windows 单目标稳定 | 150 | 30 | 全窗口枚举，约 1/5 |
| Windows 双目标稳定 | 300 | 30 | 全窗口枚举，约 1/10 |
| Windows 单目标稳定循环 | 约 4,000 | 0 | 旧版 15ms 的跟随、字幕、交接混合定时器，另算上行枚举 |
| 两端无目标、无等待任务 | macOS 0，Windows 每个进程 150 | 0 | 常规监听注册成功时。Windows 注册失败保留每 2 秒检查 |

- macOS 上表统计完整窗口列表查询。鼠标移入无遮挡的目标窗口时，程序核对实际点击位置和整个窗口的可见区域。并排的窗口即使尚未激活，已经显示的循环背景也可临时提高一级。鼠标移出或焦点切换时同步更新层级，并在约 16 毫秒后复核。目标位置不变且整窗无遮挡时，背景直接降回普通层并紧贴目标窗口，避免先隐藏再显示。失焦时设置为“暂停并隐藏”的背景仍保持隐藏。
- 拖动同一窗口时，背景在实际位移后保持普通层。窗口大小和层级不变时只跟随位置，不因每次移动重新排序。复核时如果窗口又移动了，只有已显示且整窗无遮挡的循环背景可以跟随新位置。重新显示、升层和使用裁剪区域时仍要求位置一致。松手后再核对一次最终位置。
- 临时提高层级期间，每 50 毫秒额外检查一次，持续一分钟约 1,200 次。目标在前台最前方时主要比对窗口编号和顺序。目标未激活、有其他窗口排在前面或顺序发生变化时，还会复核目标和上方窗口的位置，防止相邻窗口平移后出现遮挡。退出该状态就停表。
- 安装版会为内置循环先后拼接 300 和 5000 段，短时间线未就绪还可能同步再拼 300 段。新版应用层拼接段数为 0，只打开用户选择的视频。系统播放器仍会自行缓存和解码。
- 原版最近一次日志中，首帧为 210ms，5000 段后台准备耗时 6067ms。两者计时起点不同。删除后台拼接不能推算出首帧快了 6 秒。
- 开屏期间仅在字幕渐变时按约 30Hz 更新，其余时间按下一个时间点调度，开屏结束即停表。正常进入循环时只在片尾约 750ms 准备下一段。点击跳过时使用暂停的原生视频层做过渡，避免为此持续附加 CPU 读帧输出。
- 壁纸库一次只生成一张静态图，最多保留 48 张 144×80 缩略图和 1 张 700×394 海报。按 4 字节像素估算，图像有效载荷上限约 3.16 MiB，不含解码临时帧、控件缓存、Qt 和系统开销。
- 目标是保持视频原始帧率和画质。前台 4K60 的系统解码和透明图层合成仍有正常成本。Qt 运行库也会占用内存。以上比例不能当成 CPU、内存或耗电的实测降幅。

### 静态推演与实机检查点

| 操作 | 代码路径和预期 |
|---|---|
| 未设置视频、只选开屏或只选循环 | 无视频时不创建播放器。开屏不可用时跳过，循环不可用时提示并停止循环，保留已保存的路径 |
| 开屏打开，切换循环开关、跳过或首帧前关闭 | 开屏字幕、跳过按钮和音量跟随开屏。仅开屏时正常淡出，首帧前关闭释放播放器。跳过中途隐藏再恢复应使用设定透明度 |
| 两应用同时运行并交替激活 | 各自的继续播放、暂停留帧、暂停隐藏策略独立。暂停留帧仍跟随位置和遮挡。鼠标穿透、焦点、窗口层级需实机观察 |
| 两个窗口并排且无遮挡，从另一个窗口移入并点击 Codex，再连续点击空白处 | “暂停留帧”和“继续播放”下，第一次切回和后续点击都应保持画面连续。用 Antigravity 重复检查 |
| 相邻窗口拖到目标上方、打开同应用对话框或切换桌面 | 前置窗口上不应出现视频。移开遮挡后确认背景恢复 |
| 拖动、缩放、最小化、切空间、跨 DPI 屏幕、休眠恢复 | 检查跟随与隐藏，尤其是 macOS 系统动画、Windows 同进程销毁并重建主窗口 |
| 快速切换壁纸、关闭预览、删除使用中的文件 | 验证过期回调不会恢复旧视频。先清除匹配的引用再移到废纸篓，移除失败尝试恢复原设置 |
| 更改目录、恢复默认、重开设置 | 核对完整路径、目录变化自动更新、原视频未搬动、背景保持不变。替换同路径文件后重新应用应重新加载 |
| 自选目录和 Steam | 核对只下载、下载并应用、缓存命中、同名目录保护、磁盘离线及取消下载。半成品不进入壁纸库 |
| Steam 登录、取消、重试 | 检查二维码、Steam Guard、已保存登录、会话清除、导入缓存与取消时的子进程退出 |

实测时在相同显示器、窗口大小、壁纸、失焦策略和电源模式下串行比较两个版本。关闭设置面板，稳定 30 秒后分别观察 60 秒，记录 CPU 时间增量、内存占用和能耗。分别测无目标、前台播放、暂停留帧、最小化、双目标和连续切换壁纸。macOS 同时关注 WindowServer 和媒体服务，Windows 同时看桌面窗口管理器和 GPU 视频解码。系统共享进程的全部占用不能直接记到本程序名下。

## 来源

延续 wynneceles 的 [ai-boot-animations](https://github.com/wynneceles/ai-boot-animations) 与原合并版行为和协议。程序代码使用仓库 [GPL-3.0 许可证](../LICENSE)。两套素材分别遵循 [Codex 素材授权](../codex/assets/LICENSE.md) 和 [Antigravity 素材授权](../antigravity/assets/LICENSE.md)，发布前请保留各自署名并核对素材使用范围。
