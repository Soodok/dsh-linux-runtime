# AI_CONTEXT.md

## 2026-11-28 · 独立 Android 应用

- 已将 DSH Mobile `fc17bfa0` 的 loader 与过滤表生成逻辑移入本仓库，并新增 `android/` 工程（`app.dsh.runtime`）。Mobile 仓用于对照。
- `emulator-5554`（Android 14、x86_64）已通过应用在线安装 Alpine 3.24.4。Ubuntu Base 24.04.5 用官方镜像的本地预取缓存完成应用内校验、解包和 Bash 启动。
- `0.1.4` 的 Alpine UI 终端输入 `touch ok` 后，`adb -s emulator-5554 shell run-as app.dsh.runtime ls -l files/rootfs/alpine/root/ok` 返回目标文件。
- `0.1.5` 于 22:00（UTC+8）构建成功。设备日志显示 Android 原始 DNS 查询返回 `rcode=0`，114/182 字节，随后 UDP 写回在主线程失败。`0.1.6` 于 22:01 构建并将应答发送移到后台线程。模拟器收到完整的 TCP DNS 响应，Alpine `apk add` 下载索引并开始装包。默认 CDN 在模拟器首次准备桌面时触发了 600 秒时限；切换模拟器测试用软件源后，同一 APK 继续完成 GCC 安装。
- `emulator-5570`（Android 14、x86_64）从空应用数据在线下载并安装 Ubuntu Base 24.04.5。UI 执行 `touch ubuntu-ok` 后通过 `adb ... run-as` 读到该文件。Ubuntu 桌面安装中，App 启动的 APT 报签名失败；同设备的 `run-as` loader 运行 `gpgv` 返回 `Good signature`，带调试参数执行 APT 的四个源均返回 `apt-key succeeded`。App 与 `run-as` 行为差异的原因尚未验证。
- `0.1.8` 于 22:19（UTC+8）构建。Alpine 的 Openbox 实际退出 `SIGSEGV`，改用 JWM 后 Xvfb、JWM、xterm、帧和输入服务同时存活。`Run app` 打开第二个 xterm。已增加 XTEST 键盘事件和 Android 键盘入口。
- `0.1.9` 于 22:30（UTC+8）构建。Ubuntu App 域原先 `test -r` 返回 1，但 `sha256sum` 和直接 `gpgv` 均可读取同一密钥。`sh -x apt-key` 证实将密钥替换为 `/dev/null`。loader 增加 `faccessat2` 兼容回退后，App 域 `test -r` 和 `apt-key` 均返回 0。Ubuntu `apt-get update` 完成后开始下载桌面依赖，实测下载计划为 136 MB。
- `0.1.9` 的 Alpine 桌面由 App 打开，`frames.log` 报 `1024x640`。在 xterm 中执行 `touch xok19` 后，`adb -s emulator-5554 shell run-as app.dsh.runtime ls -l files/rootfs/alpine/root/xok19` 返回该文件，输入环形缓冲 head/tail 均为 14。
- `gradle -p android --offline :app:assembleDebug :app:testDebugUnitTest` 成功。Windows 上 12 个 JVM 用例中 11 个通过、1 个因软链接条件跳过，故障 0。`TerminalPaneTest.ps1` 18/18。两架构 loader 从当前源码重编，过滤表同步测试 2/2，ARM64 语义错误 0。
- Ubuntu 的常规 APT 安装报 `/tmp/apt-dpkg-install-*` 路径无法 stat。缓存回退的首次 dpkg 配置遇到 fontconfig 错误，后续轮次完成，`dpkg --audit` 无输出。该次桌面包依赖下载使用 APT 已签名索引匹配 SHA-256 后预取的 112 个包。
- Ubuntu 0.1.9 的桌面 helper 构建在 `cc: not found` 中止。相同 rootfs 通过 loader 探针复现 `command -v cc` 无结果，`/usr/bin/gcc` 可运行。0.1.10 于 22:53（UTC+8）构建，App 内三个 helper 已编译，Alpine 桌面输出 `1024x640`。
- Ubuntu 0.1.10 从 App 启动 Xvfb，日志持续报 `WaitForSomething(): poll: Operation not permitted`，帧和输入服务无法连接。`readelf` 确认 Xvfb 导入 `epoll_wait`。同一探针在 `run-as` 下通过，在 App 的 Ubuntu PTY 中 `epoll_pwait` 通过、`epoll_wait` 返回 `EPERM`。0.1.11 的 X11 兼容库将 x86_64 glibc 的 `epoll_wait` 改用 `epoll_pwait`。ARM64 运行尚未在设备验证。
- 0.1.11 于 22:58（UTC+8）构建。Alpine 桌面正常，Ubuntu Xvfb、帧服务和 XTEST 已连接。Ubuntu xterm 仍退出。App 内 `setsid -fw` 探针证明 `open("/dev/tty")` 返回 `ENXIO`，紧随其后的 `alarm(0)` 将 errno 改为 `EPERM`。0.1.12 的 x86_64 glibc 兼容库用 `setitimer` 实现 `alarm`，待验收。
- 0.1.12 于 23:04（UTC+8）构建。在两台模拟器点启动桌面，帧服务均报 `1024x640`。xterm 中写入 `/root/alx012`、`/root/ubx012`，ADB 回读成功。`Run app` 在两个系统各启动第二个 xterm。两个原失败的 Ubuntu native 探针随桌面兼容库通过。
- 0.1.13 于 23:17（UTC+8）构建。终端改用 MIT 许可的 xterm.js 5.5.0 和 FitAddon 0.10.0，PTY 基于 DSH Mobile 自有方案移植，在 Android 上用 `forkpty` 启动。`ApkContentsTest.ps1` 核对两 ABI PTY、xterm.js 许可和资产，包内无旧 `libtermux.so` 与旧桌面源码。两台模拟器终端分别写入 `/root/alterm013` 和 `/root/ubterm013`。Ubuntu `tty` 回报 `/dev/pts/0`，`stty size` 返回 `16 44`，`exit 7` 在 App 显示 `Shell exited (7)`。
- 0.1.14（versionCode 15）于 23:20（UTC+8）构建。`gradle -p android --offline :app:assembleDebug :app:testDebugUnitTest` 成功，JVM 11 通过、1 跳过、0 失败。`ApkContentsTest.ps1`、`node --check`、双 ABI 过滤表同步测试（2/2）、ARM64 过滤表语义检查（0 错误）、`git diff --check` 和 APK v2 签名均通过。
- 0.1.14 在 x86_64 模拟器的 App 终端执行 `touch alterm014` 和 `touch ubterm014`，分别回读到两个 rootfs 下对应文件。Ubuntu `exit 7` 显示 `Shell exited (7)`。Alpine 通过 `Close` 关闭 PTY 后可启动桌面。
- 0.1.14 两套桌面 `frames.log` 报 `1024x640 fps=24`，`input.log` 报 XTEST 2.2。从 xterm 执行 `touch alx014`、`touch ubx014` 并用 `adb shell run-as app.dsh.runtime ls` 回读确认。`Run app` 后两台模拟器各有第二个 `/usr/bin/xterm`。截图位于 `%TEMP%/dsh-alpine-0.1.14.png` 和 `%TEMP%/dsh-ubuntu-0.1.14.png`。
- x64 主机启动 `dsharm` 返回 `Avd's CPU Architecture 'arm64' is not supported ... on x86_64 host`。0.1.14 在隔离的 Android 16 x86_64 AVD 从空 App 数据完成两套 rootfs 在线下载并写入 `.dsh-installed`。PTY 中 `adb input text` 出现重复字符，0.1.15（23:37 UTC+8 构建）仅在 WebView 常规事件入口处理后仍可复现。
- 0.1.16（versionCode 17）于 23:45（UTC+8）构建，改用 WebView 的输入法前置入口消费 Android 按键。Android 16 上相同输入路径成功写入 `/root/alpine-fresh-016`、`/root/ubuntu-fresh-016`，屏幕键盘输入 `id` 成功。截图位于 `%TEMP%/dsh-api36-0.1.16.png`。
- 0.1.16 安装到两台 Android 14 模拟器。Alpine、Ubuntu 的帧服务均输出 `1024x640`，X11 xterm 写入 `/root/alx016`、`/root/ubx016` 后 ADB 回读成功。`Run app` 后进程列表各有两个 xterm。Ubuntu 截图位于 `%TEMP%/dsh-ubuntu-0.1.16.png`。
- 最终 APK 为 `android/app/build/outputs/apk/debug/app-debug.apk`，SHA-256 为 `49A40F3B4CCCD9AE43E35845296AE59912433B7BDAB862E9A9282930D92F6AD7`。0.1.16 Gradle 构建成功，JVM 11 通过、1 跳过，APK 资产检查与签名通过，双 ABI 过滤表同步 2/2，ARM64 过滤表语义错误 0。
- 当前验证边界与下一步：在 ARM64 真机验收两套 rootfs 和桌面，并在无预取缓存的 Ubuntu 环境重跑桌面依赖下载及安装。调试包使用 `targetSdkVersion 28`。

## 2026-11-28 · 工作区基线

- `dsh-linux-runtime` 是独立 Git 仓库，Public，采用 AGPL-3.0-only 许可（补丁前的历史版本曾采用专有许可）。`dsh_alpine` 是 DSH Mobile Linux 模式的执行层。它用 Android 宿主内核和 App 权限运行 Alpine（musl）或 Ubuntu（glibc）用户态，通过 ELF 装载与系统调用翻译提供 rootfs 视图。信任边界沿用 Android App 权限。
- 相邻的 `../dsh-android` 负责 rootfs 下载和部署、DNS、引擎与终端启动，以及画面和输入集成。App 从其自身的 `app/src/main/jniLibs/<abi>/libdsh_alpine.so` 打包。两仓的 `dsh_alpine.c` 当前内容不同，Android 仓的 loader 历史已包含 `fc17bfa0`（2026-11-26 的 Python 环境与 Linux Bash 修复）。
- Runtime 本地 `main` 为 `580ed8f`，`git rev-list --left-right --count origin/main...HEAD` 为 `0 1`。用 `git ls-remote` 独立核对 GitHub `main` 为 `c5b4e0f`。进入任务时 `src/dsh_alpine.c` 已修改（`228` 增、`27` 删），涉及启动诊断、路径翻译与 bind 路径存在性。`_t/`、`bench/coldstart/` 内的若干探针和 `scripts/gencache.sh` 为已有未跟踪文件。
- README 的「仅 aarch64」是过时信息。`build/build.sh` 提供 `aarch64` 与 `x86_64` 两个目标，`build/` 下分别有已入库的产物。

## 本轮核验

- `python tools/verify_bpf_semantics.py tools/bpf_tree.inc aarch64`，退出码 `0`，`161` 条指令、`语义错误: 0`。对象是独立 `.inc` 文件。
- NDK `28.2.13676358` 的 `llvm-readelf -h build/libdsh_alpine.so build/libdsh_alpine-x86_64.so`。两者均为 `ET_EXEC`，架构依次为 AArch64 与 x86-64，入口分别为 `0x2000025884` 与 `0x2000028200`。
- 在 `../dsh-android` 运行 `python scripts/probes/_test_dsh_alpine_source_sync.py`，退出码 `0`，`checks=156 failed=0`。对象为 Android 仓内部的源码和预编译产物。
- `adb devices -l` 列出 `PLZ110` 真机及 `emulator-5554`（x86_64）。本轮设备检查到连接状态。文档中的基准、图形流程和 Android App 域结果均为历史记录。

## 待核对

- 当前 Runtime 未提交源码是否已进入 `build/` 产物，及其真机行为，本轮未验证。
- 接到容器修复任务时，先确认复现入口运行的是独立 loader 还是 APK 内的 loader。已有未提交改动涉及同一功能时，先按功能对照两份源码和对应产物，再选验证对象。

## 关键文件

- `src/dsh_alpine.c`：ELF 装载、路径映射、系统调用翻译和进程启动。
- `build/build.sh`、`tools/gen_bpf_tree.py`、`tools/verify_bpf_semantics.py`：独立构建和过滤表检查。
- `docs/mechanism.md`、`docs/pitfalls.md`、`docs/benchmark.md`：机制、历史问题和实验记录。
- `scripts/verify_container.sh`：独立 root 域验证。`scripts/e2e_workstation.sh`：编译、GUI、截图和输入的端到端验证。
- `../dsh-android/app/src/main/java/app/dsh/mobile/engine/LinuxEnvironmentManager.kt`：部署。`LinuxEngineLauncher.kt`：引擎和终端启动参数。`LinuxContainerRunner.kt`：单次命令。后二者与部署文件同目录。
- `../dsh-android/scripts/build-loader.sh` 与 `../dsh-android/scripts/probes/_test_dsh_alpine_source_sync.py`：APK 运行器重编和一致性检查。

## 2026-12-03 · Android UI 0.1.18

- `android/app/src/main/java/app/dsh/runtime/MainActivity.kt`：活动终端进入紧凑模式，隐藏顶部品牌、发行版选择、模式切换、分隔线和底部状态栏；Android 返回键关闭活动终端或桌面。主界面的许可证入口改为小型「关于」按钮，关于对话框仍包含版本信息和 APK 内完整 AGPL-3.0 文本。
- `android/app/src/main/java/app/dsh/runtime/TerminalPane.kt`：快捷键栏高度改为 `40dp`，键帽高度改为 `32dp`，文字改为 `11sp`，保留横向滚动、Ctrl/Alt 选中态、方向键、复制和粘贴。
- 版本递增为 `versionName=0.1.18`、`versionCode=19`。
- 已执行 `gradle -p android --offline :app:assembleDebug :app:testDebugUnitTest`，结果为 `BUILD SUCCESSFUL`；构建输出保留既有警告：`minSdkVersion 29` 高于 `targetSdkVersion 28`，以及 `SOFT_INPUT_ADJUST_RESIZE`/`onBackPressed` 的 Android 弃用提示。
- 已执行 `android/app/src/test/TerminalPaneToolbarTest.ps1` 和 `android/app/src/test/MainActivityCompactModeTest.ps1`，两项均通过；`git diff --check` 通过。
- 本轮未重新进行真机或模拟器交互测试，原因是用户明确要求先停止测试；此前 `0.1.17` 已在 x86_64 AVD 完成 Alpine 终端和桌面流程验证，ARM64 真机仍只确认安装和 ABI 信息。
- 当前 APK 路径为 `android/app/build/outputs/apk/debug/app-debug.apk`，文件大小 `5747683` 字节，SHA-256 为 `08A365A3C05845B8F4C6556655E8152DAD96733F54FC178F19D60D144BFC5813`。分发副本为 `dist/dsh-linux-runtime-0.1.18-debug.apk`，哈希记录在 `dist/SHA256SUMS.txt`。

## 2026-12-04 · Android 内置 rootfs 与极简终端 0.1.19

- `android/app/src/main/assets/rootfs/` 新增四个官方 rootfs 资产：`arm64-v8a/alpine.tar`、`arm64-v8a/ubuntu.tar`、`x86_64/alpine.tar`、`x86_64/ubuntu.tar`。文件内容为官方 gzip tar，扩展名使用 `.tar` 以避免 Android 资源名折叠 `.gz` 后缀；SHA-256 分别为 `4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de`、`a91d5a93010193712d346d761372b7c9db6dfcf093893161c64ca107f05914f2`、`cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012`、`e77b6f10c2590cef872b33ee9f635a0e3fd1f57fb074c0e52b5c7f56147a0c86`。
- `RootfsStore` 的 Android 构造路径改为从 `AssetManager` 读取本地 rootfs；网络下载路径保留给单元测试/兼容构造，不再用于 APK 默认安装。
- `MainActivity` 版本为 `0.1.19`、`versionCode=20`。启动时自动准备已保存的发行版，默认进入 Alpine 终端，并在后台准备另一个发行版；顶部品牌、发行版、模式和状态控件永久隐藏，底部终端快捷栏增加三点菜单，可切换发行版、启动桌面、查看关于和关闭终端。
- `TerminalPane` 增加底部极小菜单快捷键；关于入口仍保留，但不再占用顶部空间。
- 已执行 `gradle-9.3.1 -p android :app:testDebugUnitTest :app:assembleDebug`，结果 `BUILD SUCCESSFUL`；Gradle 报告 13 个 JVM 用例中 12 个通过、1 个 Windows 符号链接条件跳过，0 失败。随后再次执行 `gradle-9.3.1 -p android :app:testDebugUnitTest`，结果 `BUILD SUCCESSFUL`。`MainActivityCompactModeTest.ps1`、`TerminalPaneToolbarTest.ps1`、`ApkContentsTest.ps1` 和 `git diff --check` 均通过。
- APK `android/app/build/outputs/apk/debug/app-debug.apk` 大小 `77936232` 字节，SHA-256 `9E16288B6AB47B6F541B603ABDFF89174A31E489D0CE7BBCF7171C326F55B6FD`。
- ARM64 真机 `192.168.101.21:9000` 安装 `0.1.19` 成功。`adb shell run-as app.dsh.runtime ls` 回读确认 `files/rootfs/alpine/.dsh-installed` 和 `files/rootfs/ubuntu/.dsh-installed` 均存在；截图位于 `%TEMP%/dsh-0.1.19-terminal.png`。后续命令回读期间设备前台被切换到微信，命令结果未作为终端输入验证证据。

## 2026-12-04 · MCP 与 Termux 风格功能设计阶段

- 已在分支 `feature/mcp-termux` 创建并提交设计文档 `docs/superpowers/specs/2026-12-04-mcp-termux-features-design.md`，提交为 `46d662f`。
- 已创建并提交实现计划 `docs/superpowers/plans/2026-12-04-mcp-termux-features.md`，同一提交包含 7 个任务，覆盖 MCP 配置、JSON-RPC、HTTP、前台服务、极简菜单、文档和设备验收。
- 已确认的协议范围为 `/mcp` Streamable HTTP、`127.0.0.1` 默认监听、显式局域网模式、Bearer token 和终端/运行时/文件/桌面工具。
- 当前尚未修改 MCP 生产代码，尚未开始本轮功能测试。
- 当前阻塞：无。
- 下一步首要任务：按计划为 `McpConfig`、token 和 guest 路径边界编写失败测试并实现最小安全边界。

## 2026-12-04 · MCP 功能实现交接

### 当前分支与版本

- 当前仓库：`E:\Deepeek harness\dsh-linux-runtime`
- 当前分支：`feature/mcp-termux`
- 相邻 `dsh-android` 仓库未修改。
- 版本已改为 `versionName=0.1.20`、`versionCode=21`，位置为 `android/app/build.gradle.kts`。
- 设计文档和实现计划已提交，提交为 `46d662f`。
- MCP 生产代码和 Android 工程改动尚未提交 Git。工作树原有修改和新增文件均保留。

### 已实现文件

- `android/app/src/main/java/app/dsh/runtime/McpConfig.kt`
  - 默认端口 `8765`。
  - 默认回环地址 `127.0.0.1`。
  - LAN 模式地址为 `0.0.0.0`。
  - `SecureRandom` 生成 32 字节 URL-safe Bearer token。
  - 端口范围校验为 `1024..65535`。
  - `McpStateStore` 保存启用状态、运行状态、LAN 模式、端口、token、错误和启动时间。
  - `GuestPath.resolve` 拒绝 `..`、反斜杠、空字节、Windows 盘符和符号链接逃逸。
- `android/app/src/main/java/app/dsh/runtime/McpProtocol.kt`
  - 实现 JSON-RPC 2.0。
  - 支持 `initialize`、`notifications/initialized`、`ping`、`tools/list`、`tools/call`。
  - 工具列表包含 `terminal_exec`、`runtime_info`、`filesystem_read`、`filesystem_write`、`desktop_start`、`desktop_stop`。
- `android/app/src/main/java/app/dsh/runtime/McpTools.kt`
  - 复用现有 `GuestRuntime`、`RootfsStore` 和 `DesktopSession` 回调。
  - 命令参数按数组传递，默认超时 60 秒，最大 600 秒。
  - 输出上限 64 KiB，文件读写上限 4 MiB。
  - 文件操作限制在对应 guest rootfs。
- `android/app/src/main/java/app/dsh/runtime/McpServer.kt`
  - 使用 `ServerSocket` 提供 `/mcp`。
  - 支持 Bearer token、JSON Content-Type、Accept、Origin 校验。
  - 默认请求 body 上限 1 MiB，socket 超时 30 秒。
  - 支持 HTTP `200`、`202`、`401`、`403`、`404`、`405`、`406`、`411`、`413`、`415` 和 `500`。
- `android/app/src/main/java/app/dsh/runtime/McpForegroundService.kt`
  - 新增 Android 前台服务。
  - action 为 `ACTION_START`、`ACTION_STOP`、`ACTION_RESTART`。
  - 使用 `dsh_mcp` 通知渠道。
  - 通知显示监听模式、端口和停止按钮。
  - 前台服务持有 MCP server、guest runtime 和后台桌面会话。
- `android/app/src/main/java/app/dsh/runtime/MainActivity.kt`
  - 底部三点菜单增加 `MCP`。
  - 增加 MCP 配置对话框。
  - 支持本机/LAN 模式、端口、token 复制、token 重生成、启动、重启和停止。
  - 顶部标题、发行版栏、模式栏和状态栏仍隐藏。
- `android/app/src/main/AndroidManifest.xml`
  - 增加 `FOREGROUND_SERVICE`、`FOREGROUND_SERVICE_DATA_SYNC`、`POST_NOTIFICATIONS`。
  - 声明 `.McpForegroundService`。
- `docs/android-app.md`
  - 已增加 MCP 客户端配置和工具说明。

### 测试文件

- `android/app/src/test/java/app/dsh/runtime/McpConfigTest.kt`
- `android/app/src/test/java/app/dsh/runtime/McpProtocolTest.kt`
- `android/app/src/test/java/app/dsh/runtime/McpServerTest.kt`
- `android/app/src/test/java/app/dsh/runtime/McpStateStoreTest.kt`
- `android/app/src/test/java/app/dsh/runtime/McpToolsTest.kt`
- `android/app/src/test/MainActivityCompactModeTest.ps1`
- `android/app/src/test/TerminalPaneToolbarTest.ps1`
- `android/app/src/test/ApkContentsTest.ps1`

### 已验证内容

- `gradle-9.3.1 -p android --offline :app:testDebugUnitTest` 执行成功。
  - Gradle 输出 `BUILD SUCCESSFUL`。
  - 本轮 JVM 测试共 28 个用例，0 失败。
- `gradle-9.3.1 -p android --offline :app:assembleDebug` 执行成功。
  - Gradle 输出 `BUILD SUCCESSFUL`。
- `powershell -ExecutionPolicy Bypass -File android/app/src/test/MainActivityCompactModeTest.ps1` 执行成功。
  - 输出 `MainActivity compact terminal checks passed`。
- `powershell -ExecutionPolicy Bypass -File android/app/src/test/TerminalPaneToolbarTest.ps1` 执行成功。
  - 输出 `Terminal toolbar source checks passed`。
- `powershell -ExecutionPolicy Bypass -File android/app/src/test/ApkContentsTest.ps1 -Apk android/app/build/outputs/apk/debug/app-debug.apk` 执行成功。
  - 输出 `APK terminal, desktop and native assets verified`。
- `git diff --check` 执行成功，无差异格式错误。
- 最终 debug APK：
  - 路径：`android/app/build/outputs/apk/debug/app-debug.apk`
  - 大小：`72385097` 字节
  - SHA-256：`8462536684A7B040E2F5EDD9F9AA085F09C003411C2F622402EE85A0C7D7D2B8`
- ARM64 真机 `192.168.101.21:9000` 可通过位于 `C:\Users\Qt\.aiot-ide\extensions\vela.aiot-emulator-1.7.22\dist\bin\win\adb.exe` 的 adb 访问。
- 已使用 `adb install -r` 安装当前 `0.1.20` APK，设备输出为 `Success`。
- 已使用 adb 启动 `app.dsh.runtime/.MainActivity`，设备前台 activity 为 `app.dsh.runtime/.MainActivity`。
- 设备 UI dump 确认终端 WebView 和底部 Ctrl、Alt、Esc、Tab、方向键、复制、粘贴快捷栏已显示。

### 未验证内容

- 尚未在设备上通过 UI 打开 MCP 对话框。
- 尚未通过真实设备端口转发调用 `/mcp`。
- 尚未验证真实设备上的 `initialize`、`tools/list`、`runtime_info`、Bearer 错误 token 和停止通知。
- 尚未验证 LAN 模式下局域网客户端访问。
- 尚未将最终 APK 复制为 `dist/dsh-linux-runtime-0.1.20-debug.apk`。
- 尚未更新 `dist/SHA256SUMS.txt`。
- `AI_CONTEXT.md` 本次交接记录尚未提交 Git。

### 当前首要任务

1. 复核 `McpForegroundService` 在 Android 设备上的通知和启动生命周期。
2. 通过设备 UI 或其它可控入口验证 MCP 本机 endpoint。
3. 复制最终 APK 到 `dist/` 并更新 SHA-256 文件。
4. 更新本文件的最终验证结果并提交 MCP 功能改动。

### 备注

- Gradle 仍输出已有警告：`minSdkVersion (29) is greater than targetSdkVersion (28)`。
- `MainActivity` 仍输出已有 `SOFT_INPUT_ADJUST_RESIZE` 和 `onBackPressed` 弃用警告。
- 设备验证因用户要求停止繁琐测试而在 MCP endpoint 调用前停止。以上未验证项必须保持为“未验证”，不要写成已完成。

## 2026-12-04 · 用户要求停止继续测试后的交接记录

### 当前结论

- 用户要求停止继续进行繁琐的设备端 MCP 测试，后续模型应直接基于本文件继续处理。
- 本轮没有执行新的设备操作、MCP endpoint 调用、LAN 访问验证、通知生命周期验证或 UI 点击验证。
- 不应把上一节“未验证内容”改写为已完成。

### 已完成且有记录的内容

- MCP 生产代码已经写入 Android 工程，版本为 `0.1.20`，`versionCode=21`。
- MCP 配置、JSON-RPC、HTTP 服务、Bearer token、回环/LAN 监听、终端/运行时/文件/桌面工具、前台服务和极简终端菜单均已实现。
- JVM 单元测试、Debug APK 构建、三个 PowerShell 源码/APK 检查和 `git diff --check` 已通过，具体证据见上一节。
- `0.1.20` Debug APK 已安装到 ARM64 设备 `192.168.101.21:9000`，设备已启动 `app.dsh.runtime/.MainActivity`，UI dump 已确认终端和底部快捷栏存在。

### 必须保留的未完成事项

- MCP 生产代码和 Android 工程改动尚未提交 Git。
- 未复制 `android/app/build/outputs/apk/debug/app-debug.apk` 到 `dist/dsh-linux-runtime-0.1.20-debug.apk`。
- 未更新 `dist/SHA256SUMS.txt`。
- 未验证真实设备上的 `/mcp`、`initialize`、`tools/list`、`runtime_info`、错误 token、停止通知释放端口和 LAN 模式。
- 未在设备 UI 中打开并操作 MCP 配置对话框。

### 继续工作时的首要入口

1. 先阅读本文件中“2026-12-04 · MCP 功能实现交接”和本节。
2. 只在用户重新要求测试、分发或提交时，继续处理上述未完成事项。
3. 任何新增验证必须记录实际命令、设备、结果和时间，不能用推测替代证据。

### 当前关键路径

- 仓库：`E:\Deepeek harness\dsh-linux-runtime`
- 分支：`feature/mcp-termux`
- MCP 源码：`android/app/src/main/java/app/dsh/runtime/Mcp*.kt`
- Android 入口：`android/app/src/main/java/app/dsh/runtime/MainActivity.kt`
- APK：`android/app/build/outputs/apk/debug/app-debug.apk`
- 交接记录：`AI_CONTEXT.md`

## 2026-12-04 · 0.1.21 · 通知栏与桌面快捷方式补齐（模拟器验证）

### 本轮分支与版本

- 仓库：`E:\Deepeek harness\dsh-linux-runtime`，分支 `feature/mcp-termux`，本轮开始前 HEAD 为 `46d662f`；本轮改动已在本地提交（提交号见下方「提交」小节）。
- 版本：`versionName=0.1.21`、`versionCode=22`（`android/app/build.gradle.kts`）。
- 验证设备改为 Android 模拟器 `emulator-5554`（Android 16 / SDK 36 / x86_64，AVD `dsh36`，Pixel 6，非 Play Store 镜像）；用户要求不再使用 ARM64 真机 `192.168.101.21:9000` 做交互测试。

### 新增功能

- 桌面快捷方式（静态，`android/app/src/main/res/xml/shortcuts.xml` + `res/values/strings.xml`）：
  - 「启动或关闭 MCP 服务」→ `app.dsh.runtime.action.OPEN_MCP`
  - 「打开 Alpine 终端」→ `app.dsh.runtime.action.OPEN_TERMINAL`
  - 「打开 Linux 桌面」→ `app.dsh.runtime.action.OPEN_DESKTOP`
  - 三个 action 都指向 `MainActivity`，由 `handleShortcut()` / `onNewIntent()` 分发；`AndroidManifest.xml` 增加对应 intent-filter 与 `android.app.shortcuts` meta-data。
- 通知栏：
  - 通知渠道从 `dsh_mcp`（IMPORTANCE_LOW，会被系统归入「静默」分组，实测完全不可见）改为 `dsh_mcp_status`（IMPORTANCE_DEFAULT，静音无振动），并在创建时删除旧渠道。
  - 通知新增 content intent，点击正文回到 MCP 配置对话框；`Stop` action 保留。
  - Android 13+ 在启动服务时请求 `POST_NOTIFICATIONS`（`MainActivity.ensureNotificationPermission()`）。

### 本轮修复的缺陷（均由交叉审查 + 模拟器实测确认）

1. `McpProtocol.tool()` 生成非法 JSON Schema：`runtime_info` 的 `properties` 退化成字符串 `"object"`，`desktop_start/desktop_stop` 缺 `required`。已改为始终输出 `{type:object, properties:{...}, required:[...]}`，并新增 `everyToolExposesADeclarativeJsonSchema` 断言（负向对照：还原旧写法后该用例确实 FAILED）。
2. `tools/call` 的 `arguments` / 请求的 `params` 为数组或字符串时被 `optJSONObject` 静默降级为空对象。现按 JSON-RPC 返回 `-32602`，新增 `nonObjectParamsOrArgumentsReturnInvalidParams`。
3. `MainActivity` 的 MCP 对话框先把 `running` 写 false 再读它决定 action，导致运行中改端口/局域网时永远发不出 `ACTION_RESTART`。现先暂存 `running` 再保存；`McpForegroundService` 同时记录 `activeConfig`，端口/局域网/token 漂移时自动重启监听，普通 `ACTION_START` 也不再早退。
4. `startForeground()` 原先在工作线程、排在 `ACTION_RESTART` 的资源拆除之后，可能超过系统前台服务时限。现改在 `onStartCommand`（主线程）先发通知，再投递耗时工作；`START_STICKY` 补的 `null` intent 只在 `enabled=true` 时恢复。
5. `terminal_exec` 超时只杀 loader，guest 子孙进程会继续持有管道。现按 `/proc/*/stat` 收集子孙 pid 逐个 `killProcess`，再 `destroyForcibly` + `waitFor(2s)`；stdout/stderr 拆成两路各自 64 KiB（`GuestRuntime.start(mergeError=false)`），`stderr` 字段不再恒为空。
6. `filesystem_write` 未在工具层校验 4 MiB；`McpServer` 允许空 token（`Bearer ` 会命中空串）；`GuestPath.resolve` 老路径可能返回未解析路径。均已修复（写入前按 UTF-8 字节数校验、构造时 `require(token.isNotBlank())`、已存在文件返回 realpath）。

### 已验证（命令 + 实际输出，均在 `emulator-5554`）

- `gradle-9.3.1 -p android --offline :app:testDebugUnitTest --rerun :app:assembleDebug` → `BUILD SUCCESSFUL`；测试 `tests=33 failures=0 errors=0 skipped=2`（两个 skip 均为 Windows 无符号链接权限的 `assumeTrue` 分支，其中符号链接越界用例已拆出单独方法，Linux 上执行）。
- 负向对照：临时移除 `GuestPath` 的 `..` 判定后，`McpConfigTest.guestPathRejectsTraversalAndHostEscape` 与 `McpToolsTest.filesystemPathsRejectTraversal` 同时 FAILED；还原后复跑 `BUILD SUCCESSFUL`。
- `powershell -File android/app/src/test/ApkContentsTest.ps1 -Apk dist/dsh-linux-runtime-0.1.21-debug.apk` → `APK terminal, desktop and native assets verified`。
- `MainActivityCompactModeTest.ps1` → `MainActivity compact terminal checks passed`；`TerminalPaneToolbarTest.ps1` → `Terminal toolbar source checks passed`；`git diff --check` 无输出。
- `adb -s emulator-5554 install -r dist/dsh-linux-runtime-0.1.21-debug.apk` → `Success`；`dumpsys package` 报 `versionName=0.1.21 versionCode=22`。
- 启动后终端进入 Alpine，底部快捷栏显示；长按桌面图标实测出现三条快捷方式（「启动或关闭 MCP 服务 / 打开 Alpine 终端 / 打开 Linux 桌面」）。
- 对话框路径：`am start -a app.dsh.runtime.action.OPEN_MCP` 直接弹出 MCP 对话框；点 `START` 后状态变为 `Running` 且 endpoint 显示 `http://127.0.0.1:8765/mcp`。
- MCP endpoint（`adb forward tcp:18765 tcp:8765` + curl）：
  - `initialize` → `protocolVersion=2025-11-25`、`serverInfo.version=0.1.21`。
  - `tools/list` → 六个工具名齐全。
  - `runtime_info` → `ABI x86_64; installed: alpine, ubuntu`，`mcp.running=true`。
  - `terminal_exec`（`/bin/sh -c "echo final-e2e; uname -m"`）→ `exit_code=0`、stdout `final-e2e\nx86_64`。
  - `filesystem_write` + `filesystem_read` `/root/mcp_e2e.txt` → 写入 10 字节、读回 `hello-e2e`。
  - `filesystem_read /root/../../etc/passwd` → `isError=true`，`Guest path escapes root`。
  - 错误 token → `401`。
- 局域网模式：对话框打开 LAN 后 `mcp_lan=true`，`/proc/net/tcp6` 出现 `0.0.0.0:223D` 通配监听；用 `toybox nc 10.0.2.15 8765` 从设备内部访问 eth0 地址 → `HTTP/1.1 200 OK` + `{"jsonrpc":"2.0","id":1,"result":{}}`；无 token → `401`；`Origin: http://evil.example` → `403`。对话框 endpoint 显示真实局域网地址 `http://10.0.2.15:8765/mcp (LAN)`。
- 通知栏：授权后通知出现在「通知」分组（不再落入「Silent」），标题 `DSH Linux MCP`、正文 `MCP listening on 127.0.0.1:8765`、带 `Stop`；点击正文回到 MCP 对话框；点 `Stop` 后服务记录为 0、`mcp_enabled=false`、`mcp_running=false`、通知消失、`curl` 返回 `000`（端口已释放）。

### 未验证 / 已知边界

- `POST_NOTIFICATIONS` 授权路径（本轮实测结论）：
  - 应用 `targetSdkVersion=28`，平台不会自动弹授权框；首次安装时系统把应用通知设为 `importance=NONE` / `POST_NOTIFICATION: ignore`，此时前台服务正常、端口正常，只是通知不可见。
  - 应用内调用 `requestPermissions(POST_NOTIFICATIONS)` 会拉起 `GrantPermissionsActivity`，但在该 targetSdk 下它不含可点的允许/拒绝按钮，约 1.4 秒后自行 finish（logcat `wm_finish_activity ... reason=app-request`），**授权不会成功**。已改为不调用它，避免弹一个一闪而过的空框。
  - 实测可用的授权入口是系统设置页（`Settings.ACTION_APP_NOTIFICATION_SETTINGS` + `EXTRA_APP_PACKAGE`）：把「All DSH Linux notifications」开关打开后，`dumpsys package` 变为 `granted=true, flags=[USER_SET|...]`，`AppSettings: importance=DEFAULT userSet=true`，通知立即出现。
  - 因此 MCP 对话框在 `NotificationManager.areNotificationsEnabled()==false` 时显示「通知已关闭 · 去设置」按钮，直达上面那页；这条路径已实测点开并成功打开开关。
  - 真机上该按钮是否同样直达正确页面，未验证。
- ARM64 真机本轮完全未测试（用户要求只用模拟器）；`0.1.21` 在 PLZ110 上的行为未知。
- 局域网仅在模拟器 `eth0 10.0.2.15` 自环验证，未用第二台真实局域网客户端连接。
- `McpServer` 仍有审查项未处理：无界 `newCachedThreadPool`、close() 不跟踪已 accept 的连接、写方向无超时、头数量无上限、`Content-Length` 非法值返回 411 而非 400。
- `McpToolsTest` 的符号链接用例在 Windows 上仍会 skip（`assumeTrue`），只在 Linux 执行。
- 桌面快捷方式只验证了「长按图标弹出三条条目」与 `OPEN_MCP`/`OPEN_DESKTOP` intent 生效；未逐个点击三条快捷方式条目本身。

### 本轮产物

- APK：`android/app/build/outputs/apk/debug/app-debug.apk`，大小 `72424460` 字节，SHA-256 `A7E759C4BD3BB17810D03E20D2A61346DC12AB540AF7B9DED236294182F2436B`。
- 分发副本：`dist/dsh-linux-runtime-0.1.21-debug.apk`，同一 SHA-256（`dist/SHA256SUMS.txt` 已更新并通过 `sha256sum -c`）。
- 通知渠道辅助类：`android/app/src/main/java/app/dsh/runtime/McpNotifications.kt`（Activity 与 Service 共用同一渠道 id）。
- 文档：`docs/android-app.md` 增补通知/快捷方式章节；`docs/superpowers/specs/2026-12-04-mcp-termux-features-design.md` 同步修正「不做快捷方式」的旧结论。

### 下一步首要任务

1. 在 Linux 或 CI 上跑一次完整 JVM 测试，让符号链接越界用例真正执行。
2. 处理 `McpServer` 的并发与连接清理审查项（有界线程池、close 关闭已 accept 的连接、写超时）。
3. 真机复测通知与快捷方式（若用户后续允许）。

### 提交

- 本地提交：提交信息为 `feat(android): MCP 服务、通知栏入口与桌面快捷方式 0.1.21`，47 个文件、+5529/-1，未推送远端。提交号以 `git log --oneline -1` 为准（amend 会改写哈希，故不在此写死）。
- `.gitignore` 新增 `/dist/*.apk`：分发包属于构建产物，不入库；`dist/SHA256SUMS.txt` 入库。`android/app/src/main/assets/rootfs/` 下的四个 rootfs 是 APK 运行时依赖，必须入库（单个最大约 30 MB）。
- 工作树仍有本轮之前就存在的未提交改动（`LICENSE`/`NOTICE`/`README.md`/`CONTRIBUTING.md` 的 AGPL 换证、`src/dsh_alpine.c` 与 `build/*.so`、`bench/inputd.c`、`tools/*`），本轮未触碰、未提交。


## 2026-12-04 深夜 · 真机安装与 `terminal_exec` 失效定位（未完成）

### 本轮操作与事实

- `dist/dsh-linux-runtime-0.1.21-debug.apk`（SHA-256 `A7E759C4…F2436B`）已用 `adb install -r` 装到 ARM64 真机 `PLZ110`（192.168.101.21:9000，Android 16 / SDK 36 / arm64-v8a），`dumpsys package` 报 `versionName=0.1.21 versionCode=22`。
- 真机上静态快捷方式已注册：`dumpsys shortcut` 里能看到 `MCP 服务` / `桌面` / 终端三条，intent 为 `OPEN_MCP` 等三个 action。
- 通知栏：真机 `appops POST_NOTIFICATION: allow`、`importance=DEFAULT`，通知按预期出现在通知列表（标题 `DSH Linux MCP`，副标题 `Localhost · 8765`，正文 `MCP listening on 127.0.0.1:8765`），点击标题能回到 MCP 对话框。
- MCP endpoint 在真机可用：`adb forward tcp:18766 tcp:8765` 后 `initialize` 返回 `protocolVersion=2025-11-25`、`serverInfo.version=0.1.21`；`tools/list` 六个工具齐全；`runtime_info` 返回 `ABI arm64-v8a; installed: alpine, ubuntu`。

### 已证实：命令能跑，但会失效

- 首次调用成功（真机）：`terminal_exec` `/bin/sh -c "uname -m; echo phone-ok"` → `exit_code=0`，stdout `aarch64\nphone-ok`。随后还验证过：管道/重定向（`echo hello-mcp | tr a-z A-Z` → `HELLO-MCP`）、退出码透传（`exit 42` → `exit_code=42`）、stdout/stderr 分离（`err-line` 落在 `stderr` 字段）。
- 之后同一台设备、同一进程里所有 `terminal_exec` 开始固定返回 `exit_code=5`，`stderr="LOADER: preload FAIL\n"`，stdout 为空；`/bin/busybox echo` 等静态 binary 同样失败。模拟器 `emulator-5554` 上也复现了相同现象。
- 对照实验：用 `run-as app.dsh.runtime` 手动执行同一个 loader、同一个 rootfs（`libdsh_alpine.so <rootfs> /lib/ld-musl-*.so.1 /bin/sh -c 'echo ok'`）→ 打印 `ok`，rc=0；stdout 接管道也正常（`| cat` 输出 `piped-ok`）。说明 loader 本身和 rootfs 都没坏。
- 对照实验：`env -i PATH=... loader ...` 会得到另一个错误 `env: exec <rootfs>: Permission denied`（rc=126），与 app 内的失败不同，说明 app 内失败不是"清空 env"导致的。
- 交互式终端（PTY 路径，`forkpty` + `execve`，`dsh_pty.c` 里有 `close_inherited_fds()`）在同一进程里始终正常，用户能在终端里正常出提示符。失效的只有 `ProcessBuilder` 这条路径。

### 推测（未验证）

- 两条路径的关键差异：PTY 子进程在 `execve` 前会把 fd > 2 全部关闭（`close_inherited_fds()`），而 `McpTools.terminalExec` 走 `ProcessBuilder`，子进程继承 app 进程的全部 fd（实测 app 进程 269 个 fd：ashmem、eventfd、epoll、dmabuf、`.apk` 映射等）。
- 因此怀疑 loader 在 fork 后的 `preload` 阶段被继承的 fd/映射干扰（loader 是固定基址 `0x2000000000` 的静态 ET_EXEC）。待验证的首选修法：在 `McpTools` 起子进程前按 PTY 的做法关闭继承 fd，或改用与 PTY 相同的 `forkpty`/`fork+closefds` 辅助。

### 未验证 / 缺口

- 上述推测未验证；本轮没有改代码（`McpTools` 未改动），也没有拿到 loader 内部的失败点（需要给 loader 加诊断输出或抓 `strace`）。
- 真机上的桌面启动、LAN 模式、长稳测试均未做。


## 2026-12-05 · 更正：`terminal_exec preload FAIL` 是测试脚本路径转义，不是 App 缺陷

### 结论更正

上一节记录的「命令跑几次后全部 `LOADER: preload FAIL`」**结论错误**，现予推翻：

- 真实原因：宿主机 Git Bash（MSYS）会把命令行/文本里的 `/bin/sh` 自动转换成
  `c:/program files/git/usr/bin/sh`。我用于发 MCP 请求的 JSON 载荷因此被写坏，
  guest 里当然找不到这个路径，loader 如实报 `preload FAIL`。
- 铁证：把当时写到磁盘的载荷 `cat` 出来，内容是
  `{"command":"c:/program files/git/usr/bin/sh", ...}` —— 我发出去的从来不是 `/bin/sh`。
- 修正做法：发送前把 JSON 编码成 hex 落盘、再用 `xxd -r -p` 解码，绕开所有路径转换。

### 修正后的实测（同一 APK、同一设备）

- 模拟器 `emulator-5554`（x86_64）：连续 5 次 `/bin/sh -c 'echo run-N; uname -m'` 全部 `exit=0`，输出 `run-N\nx86_64`。
- 真机 `PLZ110`（arm64）：`uname -srm` → `Linux 6.12.38-android16-...`；连续 5 次 `echo phone-N` 全部 `exit=0`；
  `apk info | wc -l` → `16`；`echo hello | tr a-z A-Z` → `HELLO`；`exit 42` → `exit_code=42`；
  `ls /` → `bin dev etc home lib media mnt opt proc root run sbin srv sys tmp usr var`。
- 结论：`terminal_exec` 在真机与模拟器上都**正常工作**，此前所谓"跑几次就废"不存在。

### 顺带加固（真实改进，已通过负对照）

- `McpTools.requireGuestCommand()`：`command` 必须是 guest 内绝对路径且用 `/` 分隔，
  否则直接返回明确错误，而不是让 loader 抛一句看不懂的 `preload FAIL`。
- `McpTools.describeFailure()`：若 stderr 含 `preload FAIL` 且命令不是绝对路径，
  追加 `[hint] the host path does not exist inside the guest rootfs ...`。
- 新增用例 `terminalCommandsMustBeGuestAbsolutePath` / `preloadFailureExplainsHostPathMismatch`；
  **负对照**：把 `requireGuestCommand` 改成直接 return 后，该用例确实 FAILED，还原后复绿。
- 当前测试：`tests=35 failures=0 errors=0 skipped=2`。

### 教训（写给后续接手者）

- 在 Windows + Git Bash 下调试 MCP/HTTP，**不要**把含 `/bin/...` 的 JSON 直接内联进命令；
  用 hex/base64 落盘再解码。否则会把宿主的路径转换误判成设备侧缺陷。


### 补记：0.1.21 最终产物与验证边界

- 最终 APK：`dist/dsh-linux-runtime-0.1.21-debug.apk`，72425472 字节，哈希以 `dist/SHA256SUMS.txt` 为准（`sha256sum -c` 通过）。
- 全量门禁：JVM `tests=35 failures=0 errors=0 skipped=2`；`ApkContentsTest` / `MainActivityCompactModeTest` / `TerminalPaneToolbarTest` 全过；`git diff --check` 无输出。
- 模拟器复验（x86_64，最终包）：` /bin/sh -c 'echo ok-N'` 连续 3 次 `exit=0`；
  不存在的 guest 路径 `/opt/nope` → `exit=5` 且 stderr 附带
  `[hint] the guest executable could not be opened; check that the path exists inside ...`；
  伪造的宿主路径 `c:/program files/git/usr/bin/sh` → 工具层直接拒绝，
  报 `command must be an absolute path inside the guest rootfs (got: ...)`，不再落到 loader。
- 真机（PLZ110）复验：最终包安装成功；此前用 hex 安全载荷已验证连续 5 次命令 `exit=0`、
  `apk info`/`tr`/`exit 42`/`ls /` 均正常。装最终包后设备被用户接管（前台切到 Telegram/微信，
  息屏），按团队规则**停手不再操作该设备**，因此最终包的手机端复跑留作待办。
- 未验证：最终 APK 在真机上的命令复跑（仅差一次重装后的复测）；桌面启动与局域网真机互访。


## 第一百六十二章 · 2026-12-05 · 0.1.22：Ubuntu 真正可用 + Termux 能力补齐

用户反馈原话：「你这个完全不行，很多地方都没有仿 termux，而且乌班图基本都用不了」。
本轮把这两件事当成两条独立缺陷分别定位，全部在模拟器（emulator-5554 / Android16 x86_64）实测。

### 1. 「Ubuntu 基本用不了」的根因：绝对软链接被写到宿主根

不是 `_apt`、不是 dpkg、也不是权限，而是**软链接目标的绝对路径**。

- apt 安装时把每个 deb **软链接**进 `/tmp/apt-dpkg-install-XXXX/<n>-<name>.deb`，
  再让 dpkg `--recursive` 处理。内核解析该链接时按**宿主根**去找
  `/var/cache/apt/archives/...` —— rootfs 之外根本没有这个路径，于是：
  `dpkg: error: cannot stat pathname '/tmp/apt-dpkg-install-XXXX/0-....deb': No such file or directory`
  → 任何包都装不上。这才是「Ubuntu 什么也做不了」的直接原因。
- **单变量对照**（同机、同 app、同目录、同 deb、同 dpkg 命令，只改目标写法）：
  - 目标绝对：`head /tmp/simabs/0-abs.deb` → ENOENT；`dpkg --unpack` → cannot stat
  - 目标相对：`head /tmp/simrel/0-rel.deb` → 读出 `21 3c 61 72`（`!<ar`）；`dpkg --unpack` 成功
- 修法（`src/dsh_alpine.c`）：新增 `ldr_rel_target()`，建链时若目标是绝对路径，
  按「链接所在目录」换算成相对路径再写进 inode；接在 `SYS_symlink` 与 `SYS_symlinkat` 两处。
  仅当链接与目标都不落在 bind 挂载点/伪文件系统时才改写（否则基准目录会算错）。
  与 `RootfsStore.symlinkTarget()` 解包时的相对化策略一致——那是同一个问题的两半。
- **踩到的坑（已修）**：`symlinkat` 的 target 在 `a0`，不是 `a1`；第一版用 a1（dirfd=-100）
  当地址解引用，`ln -s` 立刻 SIGSEGV（logcat: `segfault at ffffff9c ... in libdsh_alpine.so`）。

### 2. 「I have no name!」与 groups 报错：passwd/group 缺应用 UID

- 现象：切 Ubuntu 后提示符 `I have no name!@localhost:~$`，开屏刷 5 条
  `/usr/bin/groups: cannot find name for group ID 10218/3003/9997/20218/50218`，
  `whoami` 报 `cannot find name for user ID 10218`。
- 原因：guest 以 Android 应用 UID 运行，rootfs 的 passwd 里只有 root 与系统账号。
- 修法：`RootfsStore.writeIdentity()` 往 `/etc/passwd`、`/etc/group` **追加**当前 uid/gid 条目
  （放末尾，root 仍是第一条；已存在同 uid 则跳过）。已装好的 rootfs 由
  `ensureIdentity()` 在每次启动补一次（每 distro 每进程一次）。
  JVM 测试注入 uid（`uid = { 10218 }`），因为 `android.os.Process.myUid()` 在单测里未 mock。
- 实测：提示符变 `dsh@localhost:~$`，`id` → `uid=10218(dsh) gid=10218(android_10218) groups=...`，
  开屏 5 条报错全部消失。

### 3. Termux 仿制能力（新增）

| 能力 | 实现 | 实测 |
|---|---|---|
| `pkg` 前端 | `assets/shell/pkg`，自动识别 apt/apk；install/uninstall/update/upgrade/search/list-installed/mirror | Ubuntu 装 htop（`htop --version` → 3.3.0）；Alpine 装 nano（`/usr/bin/nano`） |
| 国内镜像一键换 | `pkg mirror [default\|tuna\|aliyun\|ustc]`，改 deb822 `URIs:` 或 apk repositories；菜单亦有入口 | tuna → `https://mirrors.tuna.tsinghua.edu.cn/ubuntu/`；restore 回 archive.ubuntu.com 均验证 |
| `dsh-exec` 手机桥 | 请求文件 + `resp.<id>`，App 侧 `GuestBridge` 400ms 轮询；toast / clipboard get,set / vibrate / notify / open | `dsh-exec clipboard get` 回读 `bridge-check`；toast 与 vibrate 已发出 |
| `/sdcard` 共享存储 | `GuestRuntime.binds()` 把 `/sdcard`、`/root/storage` 绑到 `getExternalFilesDir()` | `echo hello > /sdcard/probe.txt && cat` 回读 hello |
| wakelock | 终端打开时 `PARTIAL_WAKE_LOCK`（30 分钟上限），onStop 释放 / onStart 重取 | `dumpsys power` 中 ACQ/REL 成对，切后台释放、回前台重取 |
| 装包兼容 shim | `adduser`/`addgroup`/`chgrp` 替换 `/usr/sbin`、`/usr/bin` 原件（原程序留 `.real`） | `openssh-client` 从半配置装到 `ii` |

**为什么 shim 放 `/usr/sbin` 而不是 `/usr/local/bin`**：dpkg 跑 postinst 时把 PATH 重置成
`/usr/sbin:/usr/bin:/sbin:/bin`，`/usr/local/bin` 的 shim 根本不会被找到（第一版实测仍报
`Only root may add a user or group`）。另外 `/usr/sbin/addgroup` 在 Ubuntu 上是指向 adduser 的**软链接**，
备份时必须用 `Files.exists(..., NOFOLLOW_LINKS)` 判断并整体移走。

**已知残留**：`chgrp` 被拒时降级为「跳过 + 一行提示」，`openssh-client` 的 `ssh-agent` 属组仍是原值；
功能不受影响（该运行时里组权限不参与鉴权），但严格来说不是「完全等价的 root 行为」。

### 4. 门禁与产物

- `tests=36 failures=0 errors=0 skipped=2`（新增 `prepareAddsEntryForTheAppUidExactlyOnce`）；
  `MainActivityCompactModeTest` / `TerminalPaneToolbarTest` / `ApkContentsTest` 全过；`git diff --check` 干净。
- `dist/dsh-linux-runtime-0.1.22-debug.apk`（72478066 字节），哈希见 `dist/SHA256SUMS.txt`，`sha256sum -c` 通过。
- loader：`tools/test_mobile_loader.py` 两架构通过；`verify_bpf_semantics.py` 在 x86_64 上报 89 条
  「语义错误」，但 **HEAD 版本（161 指令）同样是 89 条**，属既存基线，本轮未触碰 BPF 过滤表。

### 5. 未验证 / 待办

- 真机（PLZ110）未跑本轮包：用户当时在用手机，按规则未占用；软链接与身份两条都是架构无关的路径逻辑，
  但仍应视为「模拟器已验证、真机未验证」。
- `dsh-exec open` 未验证（会拉起外部应用、打断自动化）。
- 桌面（Linux desktop）本轮未回归。
- Termux 仍缺：常驻 `sshd`、`termux-api` 全字段、`~/storage` 多目录映射、`do-release-upgrade`。

## 第一百六十三章 · 2026-12-05 · 0.1.23：修复「输入啥都提示 Stopped」+ 终端字体对齐 Termux

用户反馈：「它本身感觉显示字体和命令行跟 termux 很不一样，而且我现在实测，输入啥它都提示 Stopped」。

### 1. Stopped 的真因：作业收尾时 SIGTTOU 停住整条命令

不是命令本身的问题，也不是 PTY 输入通道坏了。**任何外部命令**执行完都会出现 `[1]+ Stopped`，
此后输入只回显不执行（看起来像终端死了）。

取证（模拟器 x86_64，0.1.22 最终包）：

- 被停进程 `/proc/<pid>/syscall` = `16(ioctl) 0xff 0x5410(TIOCSPGRP) ...`，
  `/proc/<pid>/wchan` = `do_signal_stop` → 是在把前台进程组交还 shell 时被 **SIGTTOU** 停住；
- `ps -o pid,pgid,tpgid,stat,comm`：bash 自身 `S<>s+`（前台），子作业 `T<`（已停）；
- 同一会话先 `set +m`（关作业控制）后连续 18 条外部命令 **0 次 Stopped**；
  恢复 `set -m` 立刻回到随机 Stopped。

原因：bash 在 TTY 上默认开启作业控制（`monitor on`），作业收尾要 `tcsetpgrp()` 把前台进程组交还。
本 runtime 里 guest 的进程组/会话关系与最终 PTY 不完全一致（loader 隔着 exec 重入与 fork），
内核判定它属于「后台进程组」，于是按 POSIX 用 SIGTTOU 停住它。

### 2. 三次失败的尝试（记录下来，避免后人重走）

| 尝试 | 结果 | 为什么不够 |
|---|---|---|
| PTY 子进程 `signal(SIGTTOU, SIG_IGN)`（`dsh_pty.c`） | 有改善但仍会停 | bash 为作业重置信号处置，一次性设置覆盖不到后续 fork |
| `/etc/profile.d/00-dsh-runtime.sh` 写 `set +m` | 无效 | bash 的 `-i` 在读取 profile **之前**已按 TTY 打开 monitor |
| `~/.bashrc` 写 `set +m` | 部分有效 | 只在登录交互 shell 生效，且 `bash -c`/`sh script` 等路径完全绕过 |

还踩过一次**引号丢失**：`adb shell run-as ... sh -c` 里 `trap '' TTOU TTIN TSTP` 的空引号被吃掉，
变成 `trap TTOU TTIN TSTP`（意思是把信号动作设回默认），反而更糟。改配置时用 base64 传文本最稳。

### 3. 最终修法：loader 层面忽略，并拒绝 guest 改回

`src/dsh_alpine.c` 新增 `ldr_ignore_job_signals()`，在 `ldr_main` 里（`g_dbg` 判定之后）调用：
把 **TSTP(20) / TTIN(21) / TTOU(22)** 全部设为 `SIG_IGN`；忽略态由 fork/exec 继承，
所以 guest 里再起多少子进程都保持忽略。

同时在 `SYS_rt_sigaction` 分支最前面拦截：`if (a0 == 20 || a0 == 21 || a0 == 22) { r[0] = 0; return; }`
—— guest 以为设置成功，实际永远是 `SIG_IGN`。与既有的 SIGSYS 处理完全同源。

代价（明确写出）：**Ctrl-Z 不再挂起作业**。本 runtime 没有真正的终端前台语义（前台/后台由 App 决定），
这个交换值得。

验证（最终 0.1.23 包，模拟器）：

- 先删掉 rootfs 里测试期写入的 `set +m`（确认 `~/.bashrc` 尾部只剩 `#fi`），**不依赖任何 profile**；
- `set -o | grep monitor` 仍是 `on`；
- 连续 20 条 `ls /usr/bin` 全部正常输出，`jobs` **输出为空**，无 `Stopped`；
- Alpine 侧连续 15 条 `ls /etc` 同样干净（同一份 loader，两发行版共享修复）；
- `cat /sdcard/cjk.txt` 正常显示中文与表格框线。

### 4. 终端字体与配色对齐 Termux

`.terminal/terminal.js` + `terminal.css`：

- 字体栈：JetBrains Mono → Fira Code → Roboto Mono → Droid Sans Mono → DejaVu Sans Mono → monospace
  （原来只有 `monospace`，落到系统默认，与 Termux 的等宽字形差别明显）；
- 背景纯黑 `#000000`、前景 `#e5e5e5`，补齐 Termux 风格的 16 色 ANSI 面板（原主题只给了 3 个颜色）；
- `lineHeight 1.15`、`cursorStyle: bar`、`drawBoldTextInBrightColors`、`scrollback 5000`；
- 去掉终端区多余内边距（原 `6px 4px 2px`），改成 `2px 0 0 2px`，字符贴边；细滚动条（6px，`#3a3a3a`）。

实测：`ls /usr/bin` 的目录蓝色、可执行绿色分层正确；中文渲染无缺字，「宽字符对齐检查」与
`┌─┬─┐` 表格框线均正常对齐。

### 5. 门禁与产物

- `tests=36 failures=0 errors=0 skipped=2`；`MainActivityCompactModeTest` / `TerminalPaneToolbarTest` /
  `ApkContentsTest` 全过；`git diff --check` 干净；`tools/test_mobile_loader.py` 两架构 OK。
- `dist/dsh-linux-runtime-0.1.23-debug.apk`（72196389 字节），哈希见 `dist/SHA256SUMS.txt`，`sha256sum -c` 通过。
- 版本 `0.1.23` / `versionCode 24`。

### 6. 未验证 / 待办

- 真机（PLZ110）未跑本轮包，结论均为模拟器 x86_64。
- `Ctrl-Z` 语义已主动放弃（见上）；若将来要做真正的作业控制，得先让 guest 的会话/进程组与 PTY 一致。
- Termux 观感还有差距：无 `Ctrl+V` 组合键菜单、无额外键盘行（Termux 有独立 `KEYCODE_*` 行）、无配色方案切换 UI。

### 7. 真机（PLZ110 / arm64）复验 —— 2026-12-05 11:31~11:50

**包身份核对（逐字节）**：

- 设备 `/data/app/.../base.apk` 的 sha256 = `6425b9a70b34fc38a29c5b94fbbcf44a7fdbea6907ddc4a71436be5ad6fd0083`，
  本地 `dist/dsh-linux-runtime-0.1.23-debug.apk` 同值；两者大小同为 `72196389` 字节。
  → 手机上跑的确实就是本轮产物，不是旧包。
- `dumpsys package app.dsh.runtime | grep versionName` = `0.1.23`；`ro.product.cpu.abi` = `arm64-v8a`。

**loader 信号修复在 arm64 上的独立取证**（不依赖界面，用 `/data/local/tmp/` 脚本 + `run-as`）：

- guest 内 `/proc/self/status` 的 `SigIgn: 0000002000380000`
  → bit19=SIGTSTP、bit20=SIGTTIN、bit21=SIGTTOU 三位（0x380000）全部置位，即三个作业控制信号均为忽略；
- guest 里执行 `trap - TTOU` 后 `SigIgn` 末尾变成 `…0004`，
  但 **0x380000 这三位仍然在** → `rt_sigaction` 拦截生效，guest 改不回默认处置。

**界面实测**（真机，Type 输入 → 回车）：

- `ls /etc`、`uname -m`（返回 `aarch64`）、`cat /etc/os-release`（`Alpine Linux v3.24`）全部正常输出；
- 连续 15 条 `ls /etc` + `cat` 之后 `jobs` 输出为空，**没有任何 `Stopped`**；
- 与模拟器结论一致；信号处置本身与 ABI 无关，现已在 x86_64 与 arm64 两架构实测。

**真机上两处与模拟器不同的观察（不是缺陷）**：

- 提示符是 `localhost:~$` 而不是 `dsh@localhost:~$`：Alpine 的 `/etc/profile` 里 PS1 定义为
  `\h:\w\$`（主机名，不含用户名），Ubuntu 那边才是 `\u@\h`。若要统一观感需改 PS1，属外观项。
- 手机版 Alpine rootfs 的 `/etc/passwd` 已含 `dsh:x:10338:10338:DSH runtime:/root:/bin/bash`，
  说明 `writeIdentity()` 在真机上也生效了（10338 是这台机器的应用 UID）。

**辅助脚本落点**（复验用，非产品代码）：`/data/local/tmp/ldrtest*.sh`，通过 `run-as app.dsh.runtime /system/bin/sh` 执行。
注意：在 Windows Git Bash 下给 adb 传含 `/data/...` 的命令要加 `MSYS2_ARG_CONV_EXCL='*'`，
否则 `/data/local/tmp/x.sh` 会被改写成 `C:/Program Files/Git/data/...`（本轮踩过一次）。

---

## 第一百六十五章 · 0.1.25：Termux 观感对齐与两处真缺陷（2026-12-05）

用户第三、四轮反馈集中在四点：切不到 Ubuntu、字体不像 Termux、长按不能选择复制、右滑退出丢现场。
全部落地，另外顺带查出两个**真缺陷**（不是观感问题）。

### 一、字体：重复的 @font-face 让 Cascadia 从未生效（真缺陷）

terminal.css 里两条 @font-face **同名 DshMono、同字重同字形**。按 CSS 规则后一条覆盖前一条，
所以 Cascadia 一直没被选中、终端实际渲染的是 DejaVu。

- 修法：两条改成独立 family 名 DshMonoCascadia / DshMonoDejaVu，terminal.js 的
  FONT_STACK = ['"DshMonoCascadia"', '"DshMonoDejaVu"', 'monospace']。
- **负对照（像素量测）**：同一行 25 字符（echo 0123456789 Il1O0 ggg）在 1080x2400 截图里量最左/最右亮像素：
  - 修复后（Cascadia）：x 7 → 905，宽 **898** px
  - 把 family 名改回同名（复现旧 bug）：x 7 → 930，宽 **923** px
  - 差 25px / 25 字符 = 每字符 1px，字形确实换了。还原后重新构建。

### 二、/usr/games 不在 PATH：App 侧改 PATH 其实无效（真缺陷）

pkg install cowsay 成功，但敲 cowsay 报 command not found。

- 初判是 App 侧 GuestRuntime.env 的 PATH 缺 /usr/games，在那里加了 —— **无效**。
- 真因：loader 的 ldr_main 一开始就把 g_force_container_path = 1，首次 exec 时
  loader_preload() **无条件**把 App 传来的 PATH 换成 DSH_DEFAULT_PATH 宏。App 侧那份 PATH 被丢弃。
- 取证：终端里 printenv PATH（不用 $PATH，避免被宿主/adb shell 展开）得到
  /eng/linux-bin:/opt/node/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
  —— 既没有 /usr/games，也不是 App 传的值。
- 修法：DSH_DEFAULT_PATH 末尾补 /usr/games（loader 里 4 处引用同一个宏，改一处全覆盖）。
  已验证：printenv PATH 末尾出现 /usr/games，which cowsay 返回 /usr/games/cowsay。
- **教训**：调用 echo $PATH / echo $VAR 取证时，$ 会先被宿主 bash 展开、再被 adb shell 展开。
  两次实测都因此得到假结果（一次 Windows 的 PATH、一次 Android 的 PATH），差点据此误判 guest 环境被污染。
  改用 printenv PATH / which 类命令才拿到真值。

### 三、提示符改成 Termux 风格

Termux 默认 PS1 是「绿色路径 + 亮白 $」，没有 user@host 前缀；本项目此前显示 dsh@localhost:~$，手机屏占掉小半行。

- 先放 /etc/profile.d/00-dsh-prompt.sh —— **无效**：Debian/Ubuntu 的 /root/.bashrc 第 53 行
  又设一遍 PS1（\\u@\\h:\\w\\$），把 profile.d 的覆盖冲掉。
- 最终做法：RootfsStore.ensureHelpers() 在 ~/.bashrc **末尾**追加带成对标记的块
  （# >>> dsh prompt >>>  /  # <<< dsh prompt <<<），重装时整块替换而不是重复追加；
  尊重 DSH_KEEP_PROMPT，非交互 shell 不动。
- 实现细节：Files.readString/writeString 是 Java 11 API，编译期直接 Unresolved reference，
  改用 Files.readAllBytes + newOutputStream。
- 实测：提示符变成 ~/bin $ 样式的绿路径，cd /usr/local/bin 后同步变化。

### 四、运行时菜单改成可滚动对话框

showRuntimeMenu() 原本是 PopupMenu(this, terminal)，锚点在底部工具条、菜单向下展开，
7 项在 1080x2400 下只有 MCP 露半行，**Ubuntu terminal 整个在屏幕外** —— 这就是用户
「怎么改成乌班图呢」一直找不到入口的真因。改成 AlertDialog.setItems 八项列表后完整可见。

### 五、返回键不再销毁会话

onBackPressed 原本调 closeSession() → stopTerminal()，直接停 PTY、清状态。
改成 moveTaskToBack(true)；onDestroy 里只有 isFinishing 才 stopTerminal()。
实测：连按两次返回后 app pid 不变，重新进入 scrollback 完整。

### 六、长按选择复制

WebView 长按被系统 callout 吃掉，xterm 选区没启动。改成 isLongClickable=false +
setOnLongClickListener { true }（交还页面），terminal.js 用 pointerdown 450ms 定时器 →
term.selectLines，右下角弹 #chip Copy。
实测：长按 400,220 约 900ms，该行高亮、右下出现绿色 Copy 气泡。

### 交付物与门禁

- 版本 0.1.25 / versionCode 26
- dist/dsh-linux-runtime-0.1.25-debug.apk，72581072 字节，
  sha256 e534e9ed1d6ed7cafdb437c7c97d627a508c7efd7a07fc96f3d76d61b3673312
- dist/SHA256SUMS.txt 三条记录全部 OK（注意必须 LF 换行，CRLF 会让 sha256sum -c 找不到文件）
- JVM 测试 tests=36 failures=0 skipped=2；git diff --check 干净；
  MainActivityCompactModeTest.ps1 / TerminalPaneToolbarTest.ps1 均通过
- 模拟器 dsh36（Android 16 x86_64）端到端：字体、提示符、PATH、pkg search、jobs 空、无 Stopped

### 未完成 / 待验证

- 真机（PLZ110 arm64）本轮改动**尚未复验**，只验证了模拟器；上机前需按上一章口径做包身份对账。
- pkg mirror 在终端里曾出现「报成功但文件未变」，本轮终测已正常（tuna 写入第 33/41 行）；
  怀疑是切换发行版瞬间 rootfs 仍在写导致的竞争，未复现，不算已修。
**真机复验受阻（记录事实）**：本轮结尾尝试把 0.1.25 装到 PLZ110 时，`adb devices` 里该设备已变成
`192.168.101.21:9000  offline`；`adb disconnect` + 重连均报 `failed to connect`，
宿主 `ping 192.168.101.21` 丢失率 100%。手机侧网络/休眠状态需用户确认后再上机，
因此 0.1.25 的真机结论为空，不写成已通过。

---

## 第一百六十六章 · 0.1.26：软链接相对化补上「相对链接名」分支（2026-12-05）

### 缺陷

真机（PLZ110 arm64）用 run-as 跑 guest loader 的探针里发现：

- 绝对链接名：`ln -sf /etc/passwd /tmp/pabs` → `readlink` = `../etc/passwd`（正确相对化）
- 相对链接名：`cd /tmp && ln -sf /etc/passwd p` → `readlink` = `/etc/passwd`（**未相对化**），
  且 `head -c 12 p` 读出 `system_ucent` —— 这是**安卓宿主的 /etc/passwd**，guest 自己的是 `root:x:0:0:`。

根因：`ldr_rel_target()` 开头是 `if (linkpath[0] != '/' || target[0] != '/') return 0;`，
**相对链接名直接放弃处理**，绝对目标被原样写进 inode，内核按宿主根解析。
dpkg / apt / update-alternatives 大量使用「cwd + 相对链接名」写法，所以这个问题的影响面比 ENOENT 更隐蔽 ——
容器里的软链接会静默指向宿主文件系统。

### 修法

`ldr_rel_target()` 增加前置补全：rel 链接名先用真实 `getcwd()` 拼出宿主绝对路径，
裁掉 `g_rootfs_host` 前缀得到 guest 视角绝对路径（清理开头的 `./`），再走原有相对化逻辑。
不在 rootfs 内（getcwd 前缀不匹配）时仍返回 0，保持原行为。

### 验证

- 模拟器 dsh36（Android 16 x86_64），交互终端实跑（同一 /tmp 目录、同一条命令）：
  - `readlink /tmp/pabs` = `../etc/passwd`
  - `readlink p` = `../etc/passwd`（修复前是 `/etc/passwd`）
  - `head -c 12 p` = `root:x:0:0:r`（guest passwd，修复前是宿主的 `system_ucent`）
- 真机 PLZ110 复验同口径：两分支均为 `../etc/passwd`。

### 交付物与门禁

- 版本 0.1.26 / versionCode 27
- `dist/dsh-linux-runtime-0.1.26-debug.apk`，`72581892` 字节，
  sha256 `026fdc80bf09fc0b9cc32e1a4a54f2e064ee60460344a27711d5f029d801da8c`
- `dist/SHA256SUMS.txt` 四条记录全部 OK
- JVM tests=36 failures=0 skipped=2；`git diff --check` 干净；两个 PS 检查通过

### 真机侧已完成的独立取证（run-as 直跑 loader，不依赖界面解锁）

本轮手机锁屏（需要密码/指纹），界面无法操作，改用 `run-as` + `/data/local/tmp` 脚本直跑 guest loader：

- Alpine：`printenv PATH` = `/eng/linux-bin:/opt/node/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:/usr/games`
  （末尾 `/usr/games` 已生效）；`SigIgn` = `0000002000380004`（0x380000 三位在，SIGQUIT 位另计）
- Ubuntu：`printenv PATH` 同上含 `/usr/games`；`SigIgn` = `0000002000380000`（TSTP/TTIN/TTOU 全忽略，
  SIGQUIT 未被误伤）；连续 5 条 `ls /usr` 输出 `LOOP-OK`，无 Stopped
- 包身份：设备 base.apk sha256 `e534e9ed…3312` 与本地 0.1.25 产物逐字节一致（0.1.26 安装后需重新对账）

### 待办

- 0.1.26 尚未在真机上安装与对账（手机锁屏且用户在忙），仅在模拟器验证。
- 提示符：模拟器 Ubuntu 已显示 `~ $` 绿路径；Alpine 的 `/root/.bashrc` 也被写入同一标记块，
  但 Alpine 走 `/etc/profile` 的 PS1，尚未在 UI 上确认最终形态。
**真机安装与逐字节对账（0.1.26，2026-12-05）**：手机重新上线后安装成功。

- 设备 `base.apk` sha256 = `026fdc80bf09fc0b9cc32e1a4a54f2e064ee60460344a27711d5f029d801da8c`，
  与本地 `dist/dsh-linux-runtime-0.1.26-debug.apk` 同值（72581892 字节）；`versionName=0.1.26`、
  `versionCode=27`、`arm64-v8a`。→ 手机上跑的就是本轮产物。
- 真机 run-as 直跑 guest loader 的复验结果（手机当时锁屏，界面不可操作，故走这条通道）：
  - Ubuntu 绝对链接名 `/tmp/pabs` → `readlink` = `../etc/passwd`
  - Ubuntu 相对链接名 `p` → `readlink` = `../etc/passwd`，`head -c 12 p` = `root:x:0:0:r`
    （修复前此处是宿主的 `system_ucent`，这正是 0.1.26 修掉的那个缺陷）
  - `printenv PATH` 末尾含 `/usr/games`；`SigIgn` = `0000002000380000`（TSTP/TTIN/TTOU 全忽略）
  - `/root/.bashrc` 中 prompt 标记块存在（`grep -c 'dsh prompt'` = 2）
- 诊断脚本用完已删（`/data/local/tmp/probe*.sh`、`diag.sh` 均已清理）。
  注：该目录下另有 1600+ 个历史遗留文件，非本轮产生，未动。

---

## 第一百六十七章 · 0.1.27：多行选择与复制（2026-12-05）

用户反馈：「复制太垃圾了，还是只能单行复制，而且缺陷也比较多」。逐条查下来是**四个独立缺陷**叠在一起。

### 一、只能选一行（根因 A：起始行 == 结束行）

原实现是 `term.selectLines(start, start)` —— 起止传同一个行号，所以只选中一行，拖动也不扩。
改成记录 `anchor`（长按处行首 → 行尾）与手指位置，按 `term.select(col,row,length)` 逐行累加长度。

### 二、长按完全没反应（根因 B：strict mode 下未声明变量）

我在重写手势时用了 `areaRect` / `pressX` / `pressY` 三个变量但**没有声明**。文件顶部是
`"use strict"`，给未声明变量赋值会抛 ReferenceError，整个 pointerdown 处理器直接抛错，
长按定时器根本没建立。

取证方法（有效，记下来）：在 pointerdown / 定时器回调 / pointermove / pointerup 各打一行
`console.log`，用 `adb logcat -d | grep CONSOLE` 看。正常应是 `down → timer fired → move → up`，
当时只有 `down → up`，`timer fired` 永远不出现 —— 一眼定位。

### 三、拖动时 pointermove 收不到（根因 C：touch-action）

Android WebView 把竖直拖动当滚动手势，手指一动就发 `pointercancel`。CSS 补：
`#terminal, .xterm, .xterm-screen, .xterm-viewport { touch-action: none; }`。

### 四、Copy 点了没反应 / 静默失败（根因 D：焦点守卫 + 事件竞争）

- 原生 `Bridge.copy()` 原本要求 `hasWindowFocus()` 才写剪贴板，否则**静默丢弃**。
  软键盘弹出、输入法切换瞬间窗口可能短暂失焦，复制就被吞掉。已去掉该守卫，
  并回吐结果：成功收起操作条，失败弹 Toast。
- 页面内的浮动 Copy 气泡压在 xterm 画布上，触摸事件与 xterm 监听竞争，实测经常点不中。
  改为**原生操作条**（`TerminalPane.selectionBar`，在 WebView 之外，长按后从底部出现），
  按钮：Copy / All / ✕。浮动气泡与其 CSS/JS 已全部删除。

### 实现过程中踩到的两个坑

1. `keyButton()` 内部已经把按钮 addView 进 `keys`，我又拿返回值 addView 到 selectionBar →
   `IllegalStateException: The specified child already has a parent`，**Activity 起不来**。
   拆成 `createKey()`（只造不挂）+ `keyButton()`（造完挂到工具条）。
2. 合成 `MouseEvent` 驱动 xterm 的 SelectionService 这条路**没走通**：xterm 只认第一下
   mousedown 的位置，mousemove 不扩选；且 clientX/clientY 与节点偏移两套基准混用会更偏。
   最终回到自算单元格 + `term.select()`，已在模拟器上稳定选中多行。

### 验证（模拟器 dsh36，用 dist 产物而非工作树 APK）

- `seq 1 8` 输出 8 行，长按第 1 行后向下拖 → 第 1~3 行整行高亮，操作条出现 Selection/Copy/All/✕
- 点原生 Copy → 选区清除、操作条收起、Gboard 弹出剪贴板提示
- `dsh-exec clipboard get | od -c` 读回内容确为所选中文本

### 交付物与门禁

- 版本 0.1.27 / versionCode 28
- `dist/dsh-linux-runtime-0.1.27-debug.apk`，`72589984` 字节，
  sha256 `83ed6cb4e5a630922a8719f4adfff6a69bb0e229397c8c6228d84c8a0f502171`
- `dist/SHA256SUMS.txt` 五条记录全部 OK
- JVM tests=36 failures=0 skipped=2；`git diff --check` 干净；两个 PS 检查通过

### 环境侧记录

- 该测试 AVD（dsh36）上 Play 商店的 "Checking info..." 流程会反复抢前台，导致脚本按键落到错误窗口。
  已在**该模拟器**上 `pm disable-user com.android.vending` 与 `com.google.android.gms`（可逆，
  `pm enable` 恢复），未动真机。
- 期间 system_server 崩溃过两次（`service list` = 0 services），重启模拟器即可恢复。

### 待办

- 真机（PLZ110）0.1.27 尚未安装验证，仅模拟器。
- 触屏手势在真机上的「长按阈值 450ms」是否合适，需真机实测后再调。
**真机安装与对账（0.1.27）**：手机重新上线后已安装，设备 `base.apk` sha256 =
`83ed6cb4e5a630922a8719f4adfff6a69bb0e229397c8c6228d84c8a0f502171`，与本地
`dist/dsh-linux-runtime-0.1.27-debug.apk` 同值（72589984 字节）；`versionName=0.1.27`、
`versionCode=28`。→ 手机上跑的就是本轮产物。
界面层（长按拖选手感、操作条位置）尚未在真机目视确认，仍以模拟器证据为准。

## 2026-12-16 · AGPL-3.0 换证与 v0.1.28 release

- 用户请求：将本仓库许可改为 AGPL-3.0、发布 release、修改 MD。
- 许可文件：LICENSE 换 GNU AGPL-3.0-only 全文 34523 B；LICENSE-NOTICE.txt、LICENSE.zh-CN.md、NOTICE、README.md、CONTRIBUTING.md 全部改为 AGPL-3.0-only 表述（替换原专有许可条款）；APK 构建脚本 stageLegalAssets 继续把 LICENSE→AGPL-3.0.txt、LICENSE-NOTICE.txt、NOTICE 打入 assets/licenses。
- 版本 0.1.28 / versionCode 29（android/app/build.gradle.kts），McpProtocol.SERVER_VERSION 由 0.1.21 同步为 0.1.28。
- 文档：README.md 增加下载段与 Releases 链接；docs/android-app.md 版本改 0.1.28/29、加下载段、MCP 通知权限说明改为「首次启动 MCP 服务时显式请求通知权限…运行中重开对话框有『通知已关闭·去设置』」；docs/README.md 补 android-app.md 索引；AI_CONTEXT.md 第 31 行「采用专有许可」改为 AGPL-3.0-only 并注明历史版本曾专有。
- 构建与验证：`gradle -p android --offline :app:assembleDebug :app:testDebugUnitTest` BUILD SUCCESSFUL；JVM tests=36 failures=0 errors=0 skipped=2；ApkContentsTest.ps1、MainActivityCompactModeTest.ps1、TerminalPaneToolbarTest.ps1 通过。APK 内 loader 为新产物：arm64 66152 B、x86_64 87288 B，含 DSH_RCACHE/WANTFD/CLEANER_SEND_FDS；licenses 三文件与仓库一致。
- 产物：`dist/dsh-linux-runtime-0.1.28-debug.apk` 72612520 B，sha256 77f8408134512c04459d6b95847d9943bf3b2bcf15a1fa759eff647a7fc2bd98；`dist/SHA256SUMS.txt` 追加该行，sha256sum -c 6 条全 OK。
- 模拟器：AVD dsh36（Android 16 x86_64）安装 0.1.28 成功（versionCode=29 versionName=0.1.28），冷启动 MainActivity 到 topResumed，进程存活，logcat 无 crash。
- Git：提交 76573c7「legal: relicense to AGPL-3.0-only and prepare 0.1.28 release」；feature/mcp-termux 与 main 均推送至 76573c7（本地 tag v0.1.28，remote tag v0.1.28 指向 76573c7）。
- Release：GitHub Release v0.1.28（id 484726319）已建，资产 dsh-linux-runtime-0.1.28-debug.apk（72612520 B，API digest sha256:77f84081… 与本地一致）与 SHA256SUMS.txt（606 B，sha256 bc74dfa6…）；仓库 description 更新为 "DSH Mobile Linux container runtime for Android (seccomp + hand-written ELF loader, no root required)"，GitHub 识别 license 为 AGPL-3.0。
- 未核：通过 release 下载链接完整回读 APK（下载限速，600s 内仅拉 11.5 MB 后中断；以 GitHub API digest 对账代替）。

