# DSH Linux Android 应用

`app.dsh.runtime` 是基于 DSH Mobile loader 的免 root Android 应用。APK 包含
`arm64-v8a` 和 `x86_64` 两种架构，最低系统版本为 Android 10。终端使用应用内
的 xterm.js 和 Android PTY。

## 下载与安装

最新调试 APK 见 [Releases](https://github.com/Soodok/dsh-linux-runtime/releases/latest)。
当前版本为 `0.1.28`（versionCode `29`），用 `adb install -r <apk>` 安装。校验和见发布页和
仓库的 [`dist/SHA256SUMS.txt`](../dist/SHA256SUMS.txt)。

## 使用

1. APK 内置 Alpine 3.24.4 和 Ubuntu Base 24.04.5 的 `arm64-v8a`、`x86_64` rootfs。首次启动只从 APK 资产解包到应用私有目录，不下载 rootfs；默认直接进入 Alpine 终端，另一个发行版在后台准备。
2. 终端采用 Termux 风格的全屏布局，顶部标题、发行版选择和模式选项默认隐藏。底部提供紧凑的 Ctrl、Alt、Esc、Tab、方向键、复制、粘贴和菜单快捷键；使用 Android 返回键退出终端。
3. 从底部菜单切换 Alpine/Ubuntu、启动 Linux 桌面或打开关于信息。桌面首次启动会从发行版软件源安装 X11 和编译依赖。
   桌面支持点击、拖动和基本 ASCII 键盘输入。通过 `Run app` 启动已安装的 X11 程序，例如 `xterm`。
桌面使用 Xvfb、JWM 和 XTEST。Android 读取 guest 导出的帧，X11 服务只监听本地 Unix
socket。首次准备桌面需要数百 MB 的可用空间，耗时取决于镜像速度。

## 构建

使用 JDK 17、Gradle 9.3.1、Android SDK 36 和 NDK `28.2.13676358`。在仓库根运行：

```sh
gradle -p android :app:assembleDebug :app:testDebugUnitTest
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

Gradle 从同仓源码构建两个 ABI 的 loader 和 PTY 库，并打包 xterm.js、FitAddon
及其 MIT 许可证。桌面首次准备时在所选发行版内编译帧、输入和 X11 兼容组件。
调试 APK 使用 `targetSdkVersion 28`，用于执行应用私有目录内的 guest 程序。
当前 UI 版本为 `0.1.28`（versionCode `29`）。调试 APK 约 73 MB，包含四个架构/发行版 rootfs 资产。

## MCP 服务

从终端底部的三点菜单打开 `MCP`，或长按桌面图标选择「启动或关闭 MCP 服务」。
服务默认只监听本机回环地址 `127.0.0.1:8765`。切换为局域网模式后前台服务监听
所有网卡，通知栏会常驻一条「DSH Linux MCP」通知（含 `Stop` 操作，点击通知正文
直接回到配置对话框）。每个请求都需要配置界面显示的 Bearer token。

首次启动 MCP 服务时，应用会显式请求通知权限；若系统通知权限或渠道被关闭，
前台服务仍在运行，但通知栏不可见——此时请到系统设置→应用→DSH Linux→通知里打开。
服务运行中重新打开 MCP 对话框会显示「通知已关闭 · 去设置」入口，可直接跳到该设置页。

客户端可以使用以下配置：

```json
{
  "mcpServers": {
    "dsh-linux-runtime": {
      "url": "http://127.0.0.1:8765/mcp",
      "headers": {
        "Authorization": "Bearer <token>"
      }
    }
  }
}
```

服务提供 `terminal_exec`、`runtime_info`、`filesystem_read`、`filesystem_write`、
`desktop_start` 和 `desktop_stop`。命令和文件操作均限制在所选发行版的应用私有 rootfs
内。局域网客户端应使用设备局域网地址、端口和 token。

### 桌面快捷方式

长按桌面图标可看到三条静态快捷方式（`res/xml/shortcuts.xml`）：

- 启动或关闭 MCP 服务 → 直接打开 MCP 配置对话框
- 打开 Alpine 终端 → 从桌面视图切回终端
- 打开 Linux 桌面 → 直接启动所选发行版的桌面

它们通过 `app.dsh.runtime.action.OPEN_MCP` / `OPEN_TERMINAL` / `OPEN_DESKTOP`
三个 activity intent 实现，不额外创建 launcher activity。

## 验证范围

- 在 Android 14 和 Android 16 x86_64 模拟器通过应用在线下载并部署了 Alpine 3.24.4 和 Ubuntu Base 24.04.5。
- `0.1.19` 在 ARM64 真机 `PLZ110` 安装成功；`run-as` 回读确认 Alpine 和 Ubuntu 均写入 `.dsh-installed`，截图确认顶部 UI 控件已隐藏、底部快捷栏保留。
- 0.1.16 在 Android 16 验证了两个发行版的 PTY 输入，在 Android 14 验证了 `1024×640` 桌面、xterm 键盘输入，以及从 `Run app` 打开第二个 xterm。
- Ubuntu 桌面首次装包的实测使用了按已签名 APT 索引校验的预取缓存。ARM64 产物已打包，设备运行尚未验证。
- 运行器和 guest 进程共用 Android 应用权限。设备日志和具体复现证据见 `AI_CONTEXT.md`。
- `0.1.19` 的内置 rootfs、紧凑终端 UI 已完成 JVM 测试、源码检查、APK 资产检查和 Gradle 构建。
