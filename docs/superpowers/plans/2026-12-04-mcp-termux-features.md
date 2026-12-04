# MCP 与 Termux 风格功能实现计划

> **面向 AI 代理的工作者：** 必需子技能：使用 superpowers:subagent-driven-development（推荐）或 superpowers:executing-plans 逐任务实现此计划。步骤使用复选框（`- [ ]`）语法来跟踪进度。

**目标：** 在 Android 应用中增加可控的本机或局域网 MCP Streamable HTTP 服务，并把服务控制接入极简 Termux 风格终端菜单和状态栏通知。

**架构：** `McpConfig` 保存配置和 token，`McpProtocol` 负责 JSON-RPC 与工具协议，`McpServer` 负责 HTTP socket，`McpTools` 复用现有 `GuestRuntime`、`RootfsStore` 和 `DesktopSession`。`McpForegroundService` 管理后台生命周期和通知，`MainActivity` 只负责显示状态和发送启停 action。

**技术栈：** Kotlin、Android `Service`、`ServerSocket`、`org.json`、JUnit 4、现有 Gradle Android 工程。

---

## 文件清单

- 创建 `android/app/src/main/java/app/dsh/runtime/McpConfig.kt`，定义配置、token、监听地址、端口、状态和 guest 路径校验。
- 创建 `android/app/src/main/java/app/dsh/runtime/McpProtocol.kt`，定义 JSON-RPC 解析、错误、响应和六个工具描述。
- 创建 `android/app/src/main/java/app/dsh/runtime/McpTools.kt`，实现工具调用并复用现有运行时。
- 创建 `android/app/src/main/java/app/dsh/runtime/McpServer.kt`，实现 HTTP 请求解析、鉴权、Origin 校验和连接循环。
- 创建 `android/app/src/main/java/app/dsh/runtime/McpForegroundService.kt`，实现前台服务、通知渠道、启停 action 和状态更新。
- 修改 `android/app/src/main/java/app/dsh/runtime/MainActivity.kt`，增加 MCP 菜单入口、配置对话框和服务状态刷新。
- 修改 `android/app/src/main/java/app/dsh/runtime/TerminalPane.kt`，保留极小快捷栏并将 MCP 入口转给运行时菜单。
- 修改 `android/app/src/main/AndroidManifest.xml`，声明前台服务和通知所需权限。
- 修改 `android/app/build.gradle.kts`，将 `versionName` 改为 `0.1.20`，`versionCode` 改为 `21`。
- 创建 `android/app/src/test/java/app/dsh/runtime/McpConfigTest.kt`，覆盖配置、token、端口和路径边界。
- 创建 `android/app/src/test/java/app/dsh/runtime/McpProtocolTest.kt`，覆盖 JSON-RPC 生命周期、工具列表和错误响应。
- 创建 `android/app/src/test/java/app/dsh/runtime/McpServerTest.kt`，覆盖 HTTP 鉴权、Origin、通知和连接关闭。
- 修改 `android/app/src/test/MainActivityCompactModeTest.ps1`，检查 MCP 入口和控制 action。
- 修改 `docs/android-app.md`，补充 MCP 配置和客户端示例。
- 修改 `AI_CONTEXT.md`，记录版本、验证证据、未验证边界和 APK 哈希。
- 创建 `dist/dsh-linux-runtime-0.1.20-debug.apk` 和更新 `dist/SHA256SUMS.txt`，仅在构建验证完成后生成。

### 任务 1：建立 MCP 配置和安全边界

**文件：**
- 创建 `android/app/src/main/java/app/dsh/runtime/McpConfig.kt`
- 创建 `android/app/src/test/java/app/dsh/runtime/McpConfigTest.kt`

- [ ] **步骤 1：编写失败测试**

```kotlin
class McpConfigTest {
    @Test fun defaultConfigBindsLoopbackAndUsesDefaultPort() {
        val config = McpConfig.default()
        assertEquals("127.0.0.1", config.bindAddress)
        assertEquals(8765, config.port)
        assertFalse(config.lan)
    }

    @Test fun tokenIsUrlSafeAndHasAtLeast256Bits() {
        val first = McpToken.generate()
        val second = McpToken.generate()
        assertNotEquals(first, second)
        assertEquals(43, first.length)
        assertTrue(first.matches(Regex("[A-Za-z0-9_-]+")))
    }

    @Test fun guestPathRejectsTraversalAndHostEscape() {
        val root = createTempDir().toPath()
        assertEquals(root.resolve("root/file.txt"), GuestPath.resolve(root, "/root/file.txt"))
        assertThrows(IllegalArgumentException::class.java) {
            GuestPath.resolve(root, "/root/../etc/passwd")
        }
        assertThrows(IllegalArgumentException::class.java) {
            GuestPath.resolve(root, "C:\\Windows\\system32")
        }
    }
}
```

- [ ] **步骤 2：运行测试确认失败**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest --tests app.dsh.runtime.McpConfigTest
```

预期：FAIL，提示 `McpConfig`、`McpToken` 或 `GuestPath` 尚未定义。

- [ ] **步骤 3：实现最少配置代码**

实现以下固定接口：

```kotlin
data class McpConfig(
    val enabled: Boolean,
    val lan: Boolean,
    val port: Int,
    val token: String,
) {
    val bindAddress: String
        get() = if (lan) "0.0.0.0" else "127.0.0.1"

    companion object {
        fun default(): McpConfig = McpConfig(false, false, 8765, McpToken.generate())
        fun validatePort(port: Int) {
            require(port in 1024..65535) { "Port must be between 1024 and 65535" }
        }
    }
}

object McpToken {
    fun generate(): String
    fun matches(expected: String, actual: String): Boolean
}

object GuestPath {
    fun resolve(root: Path, guestPath: String): Path
}
```

`GuestPath.resolve` 使用 `toRealPath` 检查已经存在的父路径，拒绝 `..`、Windows 驱动器格式、符号链接逃逸和 root 外路径。不存在的最后一级允许由写操作创建。

- [ ] **步骤 4：运行测试确认通过**

运行同一命令，预期 `McpConfigTest` 全部通过。

- [ ] **步骤 5：提交**

```powershell
git add android/app/src/main/java/app/dsh/runtime/McpConfig.kt android/app/src/test/java/app/dsh/runtime/McpConfigTest.kt
git commit -m "feat: add MCP configuration boundaries"
```

### 任务 2：实现 JSON-RPC MCP 协议和工具描述

**文件：**
- 创建 `android/app/src/main/java/app/dsh/runtime/McpProtocol.kt`
- 创建 `android/app/src/test/java/app/dsh/runtime/McpProtocolTest.kt`

- [ ] **步骤 1：编写失败测试**

```kotlin
class McpProtocolTest {
    @Test fun initializeReturnsServerInfoAndCapabilities() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}"""
        )
        assertEquals(1, response.getInt("id"))
        assertEquals("2.0", response.getString("jsonrpc"))
        assertEquals("dsh-linux-runtime", response.getJSONObject("result")
            .getJSONObject("serverInfo").getString("name"))
    }

    @Test fun toolsListContainsTheSixRuntimeTools() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":"tools","method":"tools/list","params":{}}"""
        )
        val tools = response.getJSONObject("result").getJSONArray("tools")
        assertEquals(6, tools.length())
    }

    @Test fun unknownMethodReturnsJsonRpcMethodNotFound() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":9,"method":"missing","params":{}}"""
        )
        assertEquals(-32601, response.getJSONObject("error").getInt("code"))
    }

    @Test fun notificationProducesNoResponse() {
        assertNull(McpProtocol.dispatch(
            """{"jsonrpc":"2.0","method":"notifications/initialized","params":{}}"""
        ))
    }
}
```

- [ ] **步骤 2：运行测试确认失败**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest --tests app.dsh.runtime.McpProtocolTest
```

预期：FAIL，提示 `McpProtocol` 尚未定义或返回结构缺失。

- [ ] **步骤 3：实现协议最小骨架**

定义：

```kotlin
data class McpCallContext(
    val runtime: GuestRuntime? = null,
    val store: RootfsStore? = null,
    val desktopProvider: DesktopProvider? = null,
)

fun interface DesktopProvider {
    fun call(distro: Distro, start: Boolean): String
}

object McpProtocol {
    fun dispatch(json: String, context: McpCallContext = McpCallContext()): JSONObject?
}
```

`dispatch` 只接受 JSON-RPC 2.0 object，按 `method` 路由 `initialize`、`notifications/initialized`、`ping`、`tools/list` 和 `tools/call`。工具描述固定包含名称、用途、输入 schema 和输出说明。非法 JSON、缺失 method、非法 id 和缺少工具参数必须生成标准 JSON-RPC 错误。

- [ ] **步骤 4：运行测试确认通过**

运行同一命令，预期 `McpProtocolTest` 全部通过。

- [ ] **步骤 5：提交**

```powershell
git add android/app/src/main/java/app/dsh/runtime/McpProtocol.kt android/app/src/test/java/app/dsh/runtime/McpProtocolTest.kt
git commit -m "feat: add MCP JSON-RPC protocol"
```

### 任务 3：实现 MCP 工具处理器

**文件：**
- 创建 `android/app/src/main/java/app/dsh/runtime/McpTools.kt`
- 修改 `android/app/src/main/java/app/dsh/runtime/McpProtocol.kt`
- 创建 `android/app/src/test/java/app/dsh/runtime/McpToolsTest.kt`

- [ ] **步骤 1：编写失败测试**

```kotlin
class McpToolsTest {
    @Test fun runtimeInfoReportsInstalledDistros() {
        val store = fakeStore(installed = setOf(Distro.ALPINE))
        val result = McpTools(store, fakeRuntime()).call("runtime_info", JSONObject())
        assertTrue(result.getString("text").contains("alpine"))
    }

    @Test fun filesystemReadRejectsSymlinkEscape() {
        val store = fakeStore()
        createSymbolicLink(store.root(Distro.ALPINE).toPath().resolve("escape"), Path.of(".."))
        val error = assertThrows(IllegalArgumentException::class.java) {
            McpTools(store, fakeRuntime()).call(
                "filesystem_read",
                JSONObject("""{"distro":"alpine","path":"/escape/etc/passwd"}"""),
            )
        }
        assertTrue(error.message!!.contains("rootfs"))
    }

    @Test fun terminalExecReturnsExitCodeAndTruncatedOutput() {
        val result = McpTools(fakeStore(), fakeRuntimeReturning(exitCode = 7, output = "x".repeat(70000)))
            .call("terminal_exec", JSONObject("""{
                "distro":"alpine","command":"/bin/sh","args":["-c","printf x"],
                "timeout_seconds":1
            }"""))
        assertEquals(7, result.getJSONObject("structuredContent").getInt("exit_code"))
        assertTrue(result.getJSONObject("structuredContent").getBoolean("truncated"))
    }
}
```

- [ ] **步骤 2：运行测试确认失败**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest --tests app.dsh.runtime.McpToolsTest
```

预期：FAIL，提示工具处理器或固定测试依赖尚未定义。

- [ ] **步骤 3：实现工具处理器**

实现 `McpTools.call(name, arguments)`，固定六个工具：

```kotlin
class McpTools(
    private val store: RootfsStore,
    private val runtime: GuestRuntime,
    private val desktopProvider: DesktopProvider? = null,
) {
    fun call(name: String, arguments: JSONObject): JSONObject
}
```

`terminal_exec` 通过 `GuestRuntime.start` 启动参数数组并收集输出，默认 60 秒，最大 600 秒，stdout/stderr 各限制 64 KiB。`filesystem_read` 和 `filesystem_write` 使用 `GuestPath.resolve`，写入前创建父目录并检查实际路径仍在 rootfs。`runtime_info` 只返回 ABI、安装状态、MCP 运行状态和桌面状态。桌面工具通过 `DesktopProvider` 与 Activity 或服务持有的会话管理器交互。

- [ ] **步骤 4：运行测试确认通过**

运行同一命令，预期 `McpToolsTest` 全部通过。

- [ ] **步骤 5：提交**

```powershell
git add android/app/src/main/java/app/dsh/runtime/McpTools.kt android/app/src/main/java/app/dsh/runtime/McpProtocol.kt android/app/src/test/java/app/dsh/runtime/McpToolsTest.kt
git commit -m "feat: add MCP runtime tools"
```

### 任务 4：实现 Streamable HTTP 服务

**文件：**
- 创建 `android/app/src/main/java/app/dsh/runtime/McpServer.kt`
- 创建 `android/app/src/test/java/app/dsh/runtime/McpServerTest.kt`

- [ ] **步骤 1：编写失败测试**

```kotlin
class McpServerTest {
    @Test fun validBearerRequestReturnsJsonRpcResponse() {
        val server = McpServer("127.0.0.1", 0, "secret", protocol = fakeProtocol())
        server.start()
        val port = server.localPort
        val response = post(port, "/mcp", "secret",
            """{"jsonrpc":"2.0","id":1,"method":"ping","params":{}}""")
        assertEquals(200, response.code)
        assertEquals("2.0", JSONObject(response.body).getString("jsonrpc"))
        server.close()
    }

    @Test fun invalidTokenReturnsUnauthorized() {
        val server = McpServer("127.0.0.1", 0, "secret", protocol = fakeProtocol())
        server.start()
        val response = post(server.localPort, "/mcp", "wrong",
            """{"jsonrpc":"2.0","id":1,"method":"ping","params":{}}""")
        assertEquals(401, response.code)
        server.close()
    }

    @Test fun notificationReturnsAcceptedWithoutBody() {
        val server = McpServer("127.0.0.1", 0, "secret", protocol = fakeProtocol())
        server.start()
        val response = post(server.localPort, "/mcp", "secret",
            """{"jsonrpc":"2.0","method":"notifications/initialized"}""")
        assertEquals(202, response.code)
        assertTrue(response.body.isEmpty())
        server.close()
    }
}
```

- [ ] **步骤 2：运行测试确认失败**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest --tests app.dsh.runtime.McpServerTest
```

预期：FAIL，提示 `McpServer` 尚未定义。

- [ ] **步骤 3：实现 HTTP 服务**

实现：

```kotlin
class McpServer(
    private val bindAddress: String,
    requestedPort: Int,
    private val token: String,
    private val protocol: McpProtocolHandler,
) : AutoCloseable {
    val localPort: Int
    fun start()
    override fun close()
}

fun interface McpProtocolHandler {
    fun dispatch(body: String): JSONObject?
}
```

服务使用 `ServerSocket(InetAddress.getByName(bindAddress), requestedPort)`。每个连接最多读取 1 MiB header/body，校验 method、path、Content-Type、Accept、Origin 和 Bearer token。请求处理在线程池中执行，单请求读取和处理超时为 30 秒。`close()` 关闭监听 socket 并等待 worker 完成。响应按 `200 JSON`、`202 empty`、`401`、`403`、`404`、`405` 和 `413` 分类。

- [ ] **步骤 4：运行测试确认通过**

运行同一命令，预期 `McpServerTest` 全部通过。

- [ ] **步骤 5：提交**

```powershell
git add android/app/src/main/java/app/dsh/runtime/McpServer.kt android/app/src/test/java/app/dsh/runtime/McpServerTest.kt
git commit -m "feat: add authenticated MCP HTTP server"
```

### 任务 5：接入 Android 前台服务和通知

**文件：**
- 创建 `android/app/src/main/java/app/dsh/runtime/McpForegroundService.kt`
- 修改 `android/app/src/main/AndroidManifest.xml`
- 修改 `android/app/build.gradle.kts`
- 创建 `android/app/src/test/java/app/dsh/runtime/McpStateStoreTest.kt`

- [ ] **步骤 1：编写失败测试**

```kotlin
class McpStateStoreTest {
    @Test fun stoppingClearsEnabledState() {
        val store = McpStateStore(fakePreferences())
        store.save(McpServiceState(enabled = true, running = true, lan = false, port = 8765))
        store.markStopped()
        assertFalse(store.load().enabled)
        assertFalse(store.load().running)
    }
}
```

- [ ] **步骤 2：运行测试确认失败**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest --tests app.dsh.runtime.McpStateStoreTest
```

预期：FAIL，提示 `McpStateStore` 或 `McpServiceState` 尚未定义。

- [ ] **步骤 3：实现状态存储和服务**

在 `McpConfig.kt` 中实现 `McpStateStore`，键名固定为 `mcp_enabled`、`mcp_lan`、`mcp_port`、`mcp_token`、`mcp_running`、`mcp_error`、`mcp_started_at`。

服务定义：

```kotlin
class McpForegroundService : Service() {
    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int
    override fun onDestroy()
    override fun onBind(intent: Intent?): IBinder? = null
}
```

`ACTION_START` 保存启用配置、创建 `GuestRuntime`、创建 `McpTools`、启动 `McpServer`，然后调用 `startForeground`。`ACTION_STOP` 先清除 enabled，再关闭 server、桌面会话和 runtime。通知使用 `dsh_mcp` channel，显示本机或局域网模式、端口和停止 action。`START_STICKY` 只对 enabled 状态恢复。

Manifest 增加：

```xml
<uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
<uses-permission android:name="android.permission.POST_NOTIFICATIONS" />
<service
    android:name=".McpForegroundService"
    android:exported="false"
    android:foregroundServiceType="dataSync" />
```

版本更新为：

```kotlin
versionCode = 21
versionName = "0.1.20"
```

- [ ] **步骤 4：运行测试确认通过**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest
```

预期：现有测试和 `McpStateStoreTest` 全部通过。

- [ ] **步骤 5：提交**

```powershell
git add android/app/src/main/java/app/dsh/runtime/McpConfig.kt android/app/src/main/java/app/dsh/runtime/McpForegroundService.kt android/app/src/test/java/app/dsh/runtime/McpStateStoreTest.kt android/app/src/main/AndroidManifest.xml android/app/build.gradle.kts
git commit -m "feat: run MCP as an Android foreground service"
```

### 任务 6：接入极简终端菜单、状态栏和快捷入口

**文件：**
- 修改 `android/app/src/main/java/app/dsh/runtime/MainActivity.kt`
- 修改 `android/app/src/main/java/app/dsh/runtime/TerminalPane.kt`
- 修改 `android/app/src/test/MainActivityCompactModeTest.ps1`

- [ ] **步骤 1：编写失败静态检查**

在脚本中加入：

```powershell
Assert-Contains 'McpForegroundService.ACTION_START' 'MainActivity should start MCP through the foreground service'
Assert-Contains 'private fun showMcpDialog()' 'The compact runtime menu should expose MCP controls'
Assert-Contains 'MCP' 'The compact runtime menu should contain an MCP entry'
Assert-Contains 'setOnClickListener' 'MCP controls should be actionable'
```

- [ ] **步骤 2：运行脚本确认失败**

运行：

```powershell
powershell -ExecutionPolicy Bypass -File android/app/src/test/MainActivityCompactModeTest.ps1
```

预期：FAIL，提示 MCP action 和对话框尚未接入。

- [ ] **步骤 3：实现菜单和配置对话框**

在 `MainActivity.showRuntimeMenu()` 增加 `MCP` 菜单项，新增 `showMcpDialog()`，对话框显示状态、endpoint、局域网开关、端口、token、复制、重新生成、启动、重启和停止。

使用显式 service intent：

```kotlin
private fun sendMcp(action: String) {
    startService(Intent(this, McpForegroundService::class.java).setAction(action))
    refreshMcpState()
}
```

配置更新先写 `McpStateStore`，端口校验通过后发送 `ACTION_RESTART`。token 重生成要求先停止服务，再保存新 token。

在 `TerminalPane` 中继续使用现有三点按钮，不增加顶部栏，不增加大尺寸标题。`onMenu` 仍由 Activity 处理，MCP 入口只出现在弹出菜单。

- [ ] **步骤 4：运行脚本确认通过**

运行同一脚本，预期输出 `MainActivity compact terminal checks passed`。

- [ ] **步骤 5：提交**

```powershell
git add android/app/src/main/java/app/dsh/runtime/MainActivity.kt android/app/src/main/java/app/dsh/runtime/TerminalPane.kt android/app/src/test/MainActivityCompactModeTest.ps1
git commit -m "feat: add compact MCP controls"
```

### 任务 7：补齐文档、构建和设备验收

**文件：**
- 修改 `docs/android-app.md`
- 修改 `AI_CONTEXT.md`
- 创建 `dist/dsh-linux-runtime-0.1.20-debug.apk`
- 修改 `dist/SHA256SUMS.txt`

- [ ] **步骤 1：补充客户端配置文档**

在 `docs/android-app.md` 增加：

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

同时说明局域网模式需要在 App 中显式开启，客户端使用状态栏显示的地址和 token。

- [ ] **步骤 2：运行完整 JVM 测试和静态检查**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:testDebugUnitTest
powershell -ExecutionPolicy Bypass -File android/app/src/test/MainActivityCompactModeTest.ps1
powershell -ExecutionPolicy Bypass -File android/app/src/test/TerminalPaneToolbarTest.ps1
git diff --check
```

预期：Gradle `BUILD SUCCESSFUL`，脚本全部输出 passed，`git diff --check` 无输出。

- [ ] **步骤 3：构建 APK**

运行：

```powershell
gradle-9.3.1 -p android --offline :app:assembleDebug
```

预期：`BUILD SUCCESSFUL`，APK 位于 `android/app/build/outputs/apk/debug/app-debug.apk`，版本为 `0.1.20 (21)`。

- [ ] **步骤 4：执行 APK 内容和签名检查**

运行：

```powershell
powershell -ExecutionPolicy Bypass -File android/app/src/test/ApkContentsTest.ps1
Get-FileHash android/app/build/outputs/apk/debug/app-debug.apk -Algorithm SHA256
```

预期：APK 资源、终端和 rootfs 检查通过，得到新的 SHA-256。

- [ ] **步骤 5：安装到已连接设备并验证 MCP**

运行：

```powershell
adb devices
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
adb shell am start -n app.dsh.runtime/.MainActivity
```

在设备上打开底部三点菜单，启动 MCP 本机模式，然后从设备 shell 执行：

```powershell
adb shell run-as app.dsh.runtime sh -c 'cat files/shared_prefs/app.dsh.runtime_preferences.xml'
```

通过设备端口转发验证 JSON-RPC：

```powershell
adb forward tcp:18765 tcp:8765
curl.exe -i -H "Authorization: Bearer <token>" -H "Content-Type: application/json" -H "Accept: application/json" --data '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}' http://127.0.0.1:18765/mcp
curl.exe -i -H "Authorization: Bearer <token>" -H "Content-Type: application/json" -H "Accept: application/json" --data '{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}' http://127.0.0.1:18765/mcp
```

预期：两个请求返回 HTTP `200` 和合法 JSON-RPC。错误 token 返回 `401`。点击通知停止后再次请求必须连接失败。

- [ ] **步骤 6：更新交接文档和分发副本**

在 `AI_CONTEXT.md` 记录：

- `0.1.20`、`versionCode=21` 和构建时间。
- Gradle、静态脚本、APK 内容、签名和 `git diff --check` 输出。
- 设备型号、endpoint、`initialize`、`tools/list`、`runtime_info`、错误 token 和停止操作的实际结果。
- 未验证项目只写成“未验证”，不写推测。

复制 APK 并更新哈希：

```powershell
Copy-Item android/app/build/outputs/apk/debug/app-debug.apk dist/dsh-linux-runtime-0.1.20-debug.apk
Get-FileHash dist/dsh-linux-runtime-0.1.20-debug.apk -Algorithm SHA256
```

### 完成前检查

- [ ] 本机模式默认绑定 `127.0.0.1`。
- [ ] 局域网模式必须由用户显式开启。
- [ ] 所有 MCP 请求要求 Bearer token。
- [ ] rootfs 路径和命令参数限制在应用私有运行时边界内。
- [ ] MCP 停止操作释放端口和后台资源。
- [ ] 顶部标题和大控件仍保持隐藏。
- [ ] 现有终端、桌面、内置 rootfs 和关于入口回归测试通过。
- [ ] APK 已构建、哈希已记录、设备验证证据已写入 `AI_CONTEXT.md`。
