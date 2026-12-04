# MCP 与 Termux 风格功能设计

## 目标

为 DSH Linux Runtime 增加可由本机或局域网客户端访问的 MCP 服务，并把服务控制、发行版切换、桌面启动和终端会话入口收进现有的极简 Termux 风格界面。

第一版交付内容如下：

- 使用 Streamable HTTP，在 `/mcp` 提供 JSON-RPC 2.0 MCP endpoint。
- 默认只监听 `127.0.0.1`。
- 用户在界面中显式开启局域网模式后监听 `0.0.0.0`。
- 所有请求要求 `Authorization: Bearer <token>`。
- 在 Android 状态栏显示服务运行状态、监听端口和停止操作。
- 服务在前台服务生命周期内运行，应用界面销毁不会停止已开启的服务。
- 通过终端底部菜单访问 MCP 配置、发行版切换、桌面和会话操作。

## 现有代码边界

`MainActivity` 负责界面状态和现有终端、桌面会话。`GuestRuntime` 负责在指定 rootfs 中启动 Linux 进程。`DesktopSession` 负责 X11 桌面进程。新功能会通过小型控制器复用这些组件，避免 MCP 服务直接修改终端 WebView 或桌面画面状态。

MCP 服务进程使用应用私有目录中的 rootfs 和应用 UID。它不获得 Android root 权限，不访问应用私有目录之外的宿主文件系统，也不把 Android `Context`、文件句柄或进程对象返回给客户端。

## MCP 协议

服务支持 MCP `2025-11-25` 的基础生命周期和工具能力。

### HTTP

- endpoint 为 `/mcp`。
- `POST /mcp` 接收单个 JSON-RPC 请求、通知或响应。
- `GET /mcp` 返回 `405 Method Not Allowed`，第一版不建立 SSE 推送流。
- 非 `/mcp` 路径返回 `404`。
- 请求必须包含 `Content-Type: application/json`。
- 请求必须包含 `Accept: application/json`。同时声明 `text/event-stream` 的客户端仍可获得 JSON 响应。
- JSON-RPC 请求返回 `200 application/json`。
- JSON-RPC 通知或响应返回 `202` 且无 body。
- 请求 body 限制为 1 MiB，单个 socket 的读取和处理有超时。
- 服务校验 `Origin`。缺少 `Origin` 的原生客户端请求允许通过，存在时只允许本机来源和无来源的局域网客户端，其他来源返回 `403`。

### 鉴权

- token 首次需要时使用 `SecureRandom` 生成 32 字节，并以 URL-safe Base64 保存到应用私有 `SharedPreferences`。
- 每个 HTTP 请求都校验 Bearer token，比较使用常量时间比较。
- token 不写入日志和通知正文。
- MCP 配置界面显示完整 token，并提供复制按钮和重新生成按钮。
- 重新生成 token 会停止服务，生成新 token，再按用户确认重新启动。

### JSON-RPC 方法

- `initialize`
  - 返回服务名称 `dsh-linux-runtime`、版本号和 `tools` 能力。
  - 返回服务支持的 `2025-11-25` 协议版本。
- `notifications/initialized`
  - 接受并返回 `202`。
- `ping`
  - 返回空 result。
- `tools/list`
  - 返回第一版的六个工具。
- `tools/call`
  - 根据工具名和参数调用对应控制器。
- 未知方法返回 `-32601`。
- 非法 JSON-RPC 请求返回 `-32600`。
- 参数错误返回 `-32602`。
- 工具内部失败返回 `isError: true`，同时保留 JSON-RPC 请求成功的外层结构。

工具名称使用 MCP 允许的下划线命名：

| 工具 | 参数 | 行为 |
| --- | --- | --- |
| `terminal_exec` | `distro`、`command`、`args`、`timeout_seconds` | 在选定 rootfs 中执行非交互命令，返回退出码和截断后的 stdout/stderr |
| `runtime_info` | 无 | 返回 ABI、已安装发行版、当前服务地址和桌面状态 |
| `filesystem_read` | `distro`、`path`、`max_bytes` | 读取 rootfs 内文件 |
| `filesystem_write` | `distro`、`path`、`content`、`mode` | 写入 rootfs 内文件，默认创建父目录并使用 `0644` |
| `desktop_start` | `distro` | 启动指定发行版的桌面会话 |
| `desktop_stop` | `distro` | 停止指定发行版的桌面会话 |

`terminal_exec` 使用参数数组启动程序，shell 由调用方明确传入为 `["/bin/sh", "-c", "..."]` 时才执行。服务不会把整段 HTTP 字符串拼进宿主 shell。

路径工具只接受相对 rootfs 路径或以 `/` 开头的 guest 路径。路径规范化后必须落在对应 rootfs 内，拒绝 `..` 穿越、符号链接逃逸和宿主绝对路径。单次读取和写入上限为 4 MiB。

命令默认超时 60 秒，允许范围为 1 到 600 秒。输出默认各保留 64 KiB，超出时返回 `truncated: true`。

桌面会话按发行版串行管理。第一版 MCP 控制面只返回桌面状态，不把桌面帧通过 MCP 传输。

## Android 服务与状态

新增 `McpForegroundService`：

- 创建 `dsh_mcp` 通知渠道。
- 启动后创建 `McpServer`，绑定配置中的地址和端口。
- 服务状态写入 `McpStateStore`，包括 `enabled`、`running`、`lan`、`port`、`error` 和 `last_started_at`。
- 端口占用、权限错误和 rootfs 未准备好会停止服务并写入可读错误。
- 通知内容显示监听模式、端口和运行状态。
- 通知操作提供“停止 MCP”。
- `START_STICKY` 允许系统回收进程后按已保存配置恢复服务。用户点击停止时清除 `enabled`，避免自动重启。
- `MainActivity` 通过显式 Intent 启停服务，并通过 `McpStateStore` 读取状态，不绑定服务。

服务控制使用明确的 action：

- `ACTION_START`
- `ACTION_STOP`
- `ACTION_RESTART`

端口默认 `8765`，允许范围 `1024..65535`。切换本机和局域网模式或修改端口会重启服务。

## Termux 风格界面

保持当前顶部控件隐藏，终端区域占满主体空间，底部快捷栏保持小尺寸。

底部菜单新增：

- MCP
- Alpine terminal
- Ubuntu terminal
- Linux desktop
- About
- Close terminal

MCP 对话框提供：

- 当前状态和 endpoint。
- 本机 / 局域网分段选择。
- 端口输入框。
- token 显示、复制和重新生成。
- 启动、重启、停止按钮。

状态栏通知是后台服务的可见入口：通知渠道 `dsh_mcp_status` 使用
`IMPORTANCE_DEFAULT`（`IMPORTANCE_LOW` 会把常驻通知归入系统「静默」分组，实际不可见），
并附带 `Stop` 操作和回到 MCP 对话框的 content intent。Android 13 及以上在首次启动
服务时请求 `POST_NOTIFICATIONS`。

桌面入口继续使用现有应用内桌面视图，并允许 MCP 工具启动和停止后台桌面会话。
第二版补充三条**静态** Launcher 快捷方式（`res/xml/shortcuts.xml`）：启动或关闭
MCP 服务、打开 Alpine 终端、打开 Linux 桌面。它们复用 `MainActivity` 的三个 action
intent，不新增 activity，也不做动态快捷方式的持久化 UI。

## 组件和文件

- `android/app/src/main/java/app/dsh/runtime/McpConfig.kt`
  - 配置、token、状态和安全路径辅助函数。
- `android/app/src/main/java/app/dsh/runtime/McpProtocol.kt`
  - JSON-RPC 请求解析、响应生成、生命周期方法和工具注册。
- `android/app/src/main/java/app/dsh/runtime/McpServer.kt`
  - `ServerSocket`、HTTP 解析、Origin 校验、Bearer 鉴权、请求超时和并发处理。
- `android/app/src/main/java/app/dsh/runtime/McpTools.kt`
  - 六个工具的 schema 和 handler，复用 `GuestRuntime`、`RootfsStore` 和 `DesktopSession`。
- `android/app/src/main/java/app/dsh/runtime/McpForegroundService.kt`
  - Android 前台服务、通知渠道、启停 action 和服务状态写入。
- `android/app/src/main/java/app/dsh/runtime/MainActivity.kt`
  - MCP 菜单入口、配置对话框、服务启停和状态刷新。
- `android/app/src/main/java/app/dsh/runtime/TerminalPane.kt`
  - 将 MCP 菜单项接入底部三点菜单。
- `android/app/src/main/AndroidManifest.xml`
  - 前台服务、通知和网络权限，以及服务声明。
- `android/app/build.gradle.kts`
  - 版本递增到 `0.1.20`、`versionCode=21`。
- `android/app/src/test/java/app/dsh/runtime/McpConfigTest.kt`
  - token、端口、监听地址和路径边界测试。
- `android/app/src/test/java/app/dsh/runtime/McpProtocolTest.kt`
  - JSON-RPC 生命周期、鉴权失败、工具列表和错误响应测试。
- `android/app/src/test/java/app/dsh/runtime/McpServerTest.kt`
  - HTTP endpoint、请求头、Origin、通知和并发请求测试。
- `android/app/src/test/MainActivityCompactModeTest.ps1`
  - MCP 菜单和极简终端入口静态检查。
- `docs/android-app.md`
  - MCP 配置、局域网访问、token 和 Termux 快捷入口说明。
- `AI_CONTEXT.md`
  - 里程碑、验证证据、版本和阻塞记录。

## 错误处理

网络层捕获每个连接和请求的异常，返回 HTTP 错误并关闭连接，不让 accept loop 退出。

工具层将 rootfs 不存在、发行版未安装、命令超时、桌面启动失败、路径越界和输出截断转换为明确的 MCP tool result。桌面启动失败会清理已经启动的子进程，并把错误写入服务状态。

服务停止时先关闭 `ServerSocket`，再等待连接 worker 结束，最后释放 `GuestRuntime` 的 DNS 资源和桌面会话。

## 测试与验收

实现顺序遵循 TDD：

1. 先添加配置、协议和服务器的失败测试，并确认失败原因是功能缺失。
2. 实现最小配置与协议逻辑，验证单元测试通过。
3. 实现 HTTP 服务器和前台服务，验证集成测试通过。
4. 接入界面和菜单，运行静态 UI 检查。
5. 运行现有 JVM 测试、Gradle debug 构建、APK 内容检查和 `git diff --check`。
6. 安装新 APK 到已连接的 Android 设备，验证通知、MCP 本机 endpoint、局域网 endpoint、Bearer token、`tools/list`、`runtime_info`、`terminal_exec` 和停止通知操作。

验收要求：

- 未开启服务时 `127.0.0.1:8765/mcp` 不监听。
- 本机模式只接受 loopback 连接。
- 局域网模式明确显示地址和 token，错误 token 得到 `401`。
- `initialize`、`tools/list` 和 `tools/call runtime_info` 返回合法 JSON-RPC。
- `terminal_exec` 的命令在 guest rootfs 中执行，不能读取宿主任意路径。
- 停止服务后端口释放，通知消失，服务状态为 stopped。
- 现有终端、桌面、rootfs 内置和关于入口测试继续通过。
