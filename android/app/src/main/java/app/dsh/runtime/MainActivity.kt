package app.dsh.runtime

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.os.Bundle
import android.os.SystemClock
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.PopupMenu
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.roundToInt

class MainActivity : Activity() {
    private val worker = Executors.newSingleThreadExecutor()
    private lateinit var store: RootfsStore
    private lateinit var runtime: GuestRuntime
    private lateinit var mcpStore: McpStateStore
    private lateinit var bridge: GuestBridge
    private var wakeLock: android.os.PowerManager.WakeLock? = null
    private lateinit var terminal: TerminalPane
    private lateinit var desktopView: DesktopPane
    private lateinit var status: TextView
    private lateinit var busyBar: ProgressBar
    private lateinit var empty: LinearLayout
    private lateinit var emptyTitle: TextView
    private lateinit var emptyDetail: TextView
    private lateinit var primary: TextView
    private lateinit var action: TextView
    private lateinit var keyboard: TextView
    private lateinit var launch: TextView
    private lateinit var tabTerminal: TextView
    private lateinit var tabDesktop: TextView
    private lateinit var header: LinearLayout
    private lateinit var distros: LinearLayout
    private lateinit var modes: LinearLayout
    private lateinit var divider: View
    private lateinit var distroButtons: Map<Distro, TextView>
    private lateinit var distro: Distro
    private var showingDesktop = false
    private var desktop: DesktopSession? = null
    private var mcpDialog: AlertDialog? = null
    private var mcpRefresh: (() -> Unit)? = null
    private var terminalOpen = false
    private var busy = false
    private var state = ""
    private var failure: String? = null
    private val progressTime = AtomicLong()

    override fun onStop() {
        // Backgrounded: stop pinning the CPU. onStart re-acquires if the shell is up.
        releaseWakeLock()
        super.onStop()
    }

    override fun onStart() {
        super.onStart()
        if (terminalOpen) acquireWakeLock()
    }

    override fun onResume() {
        super.onResume()
        mcpDialog?.let { if (it.isShowing) mcpRefresh?.invoke() }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        store = RootfsStore(this)
        runtime = GuestRuntime(this, store)
        mcpStore = McpStateStore(this)
        bridge = GuestBridge(this, store).also { it.start() }
        val saved = getPreferences(MODE_PRIVATE).getString("distro", Distro.ALPINE.name)
        distro = Distro.entries.firstOrNull { it.name == saved } ?: Distro.ALPINE
        bridge.track(distro)
        setContentView(workspace())
        bootstrap()
        handleShortcut(intent)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        handleShortcut(intent)
    }

    private fun handleShortcut(intent: Intent?) {
        when (intent?.action) {
            ACTION_OPEN_MCP -> terminal.post { showMcpDialog() }
            ACTION_OPEN_DESKTOP -> terminal.post { openDesktop() }
            ACTION_OPEN_TERMINAL -> terminal.post { if (showingDesktop) closeSession() }
        }
    }

    private var pendingMcpAction: String? = null

    private fun prepareNotificationChannel() {
        McpNotifications.ensureChannel(this)
    }

    /**
     * The app targets SDK 28 for the loader, and apps below 33 never get the automatic
     * POST_NOTIFICATIONS prompt — the permission simply starts denied. So ask explicitly, and
     * hold the service start until the answer arrives: starting the foreground service while
     * the permission activity is up dismisses that activity within ~1s (verified on Android 16).
     */
    private fun requestNotifications(action: String) {
        if (android.os.Build.VERSION.SDK_INT < 33 ||
            checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) ==
            android.content.pm.PackageManager.PERMISSION_GRANTED
        ) {
            sendMcpNow(action)
            return
        }
        pendingMcpAction = action
        requestPermissions(arrayOf(android.Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
    }

    @Suppress("DEPRECATION")
    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray,
    ) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode != REQUEST_NOTIFICATIONS) return
        val action = pendingMcpAction ?: return
        pendingMcpAction = null
        val granted = grantResults.firstOrNull() == android.content.pm.PackageManager.PERMISSION_GRANTED
        if (!granted) {
            setState("MCP 已启动，但通知被系统关闭。请在系统设置中允许通知以便从通知栏停止服务。")
        }
        sendMcpNow(action)
        refreshSoon { mcpRefresh?.invoke() }
    }

    private fun notificationsBlocked(): Boolean {
        val manager = getSystemService(android.app.NotificationManager::class.java) ?: return false
        return !manager.areNotificationsEnabled()
    }

    private fun openNotificationSettings() {
        val intent = Intent(android.provider.Settings.ACTION_APP_NOTIFICATION_SETTINGS)
            .putExtra(android.provider.Settings.EXTRA_APP_PACKAGE, packageName)
        runCatching { startActivity(intent) }
    }

    private fun workspace(): View {
        val root = column().apply { setBackgroundColor(BACKGROUND) }
        header = row().apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), 0, dp(12), 0)
            setBackgroundColor(PANEL)
        }
        val logo = ImageView(this).apply {
            setImageResource(R.drawable.ic_runtime)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        header.addView(logo, LinearLayout.LayoutParams(dp(34), dp(34)))
        header.addView(label("DSH Linux", 20, FG, bold = true).apply {
            setPadding(dp(9), 0, 0, 0)
        }, LinearLayout.LayoutParams(0, -2, 1f))
        keyboard = chip("\u2328") {
            if (showingDesktop) desktopView.showKeyboard() else terminal.showKeyboard()
        }.apply {
            contentDescription = "Show keyboard"
            tooltipText = contentDescription
            visibility = View.GONE
        }
        header.addView(keyboard, LinearLayout.LayoutParams(dp(48), dp(44)))
        action = chip("Close") { closeSession() }.apply { visibility = View.GONE }
        header.addView(action, LinearLayout.LayoutParams(-2, dp(44)))
        header.addView(chip("关于") { showAbout() }.apply {
            contentDescription = "About DSH Linux"
            tooltipText = contentDescription
        }, LinearLayout.LayoutParams(-2, dp(44)).apply {
            marginStart = dp(6)
        })
        root.addView(header, LinearLayout.LayoutParams(-1, dp(62)))

        distros = row().apply {
            setPadding(dp(12), 0, dp(12), 0)
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(PANEL)
        }
        distroButtons = Distro.entries.associateWith { entry -> chip(entry.label) { selectDistro(entry) } }
        for ((index, button) in distroButtons.values.withIndex()) {
            distros.addView(button, LinearLayout.LayoutParams(0, dp(44), 1f).apply {
                if (index > 0) marginStart = dp(6)
            })
        }
        root.addView(distros, LinearLayout.LayoutParams(-1, dp(50)))

        modes = row().apply {
            setPadding(dp(12), 0, dp(12), 0)
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(PANEL)
        }
        tabTerminal = chip("Terminal") { selectMode(false) }
        tabDesktop = chip("Desktop") { selectMode(true) }
        modes.addView(tabTerminal, LinearLayout.LayoutParams(0, dp(44), 1f))
        modes.addView(tabDesktop, LinearLayout.LayoutParams(0, dp(44), 1f))
        launch = chip("Run app") { runApp() }.apply { visibility = View.GONE }
        modes.addView(launch, LinearLayout.LayoutParams(-2, dp(44)).apply { marginStart = dp(6) })
        root.addView(modes, LinearLayout.LayoutParams(-1, dp(52)))
        divider = View(this).apply { setBackgroundColor(BORDER) }
        root.addView(divider, LinearLayout.LayoutParams(-1, dp(1)))

        val body = FrameLayout(this)
        terminal = TerminalPane(
            this,
            onClosed = {
                if (terminalOpen) {
                    terminalOpen = false
                    setState("Shell exited (${terminal.lastExitStatus})")
                    refresh()
                }
            },
            onMenu = ::showRuntimeMenu,
        ).apply { visibility = View.GONE }
        desktopView = DesktopPane(this).apply {
            visibility = View.GONE
            onFirstFrame = { if (showingDesktop && !busy) setState("Desktop running") }
        }
        body.addView(terminal, FrameLayout.LayoutParams(-1, -1))
        body.addView(desktopView, FrameLayout.LayoutParams(-1, -1))

        empty = column().apply {
            gravity = Gravity.CENTER
            setPadding(dp(22), dp(20), dp(22), dp(20))
        }
        emptyTitle = label("", 18, FG, bold = true).apply { gravity = Gravity.CENTER }
        empty.addView(emptyTitle)
        emptyDetail = label("", 12, MUTED).apply {
            gravity = Gravity.CENTER
            maxLines = 5
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, dp(14))
        }
        empty.addView(emptyDetail, LinearLayout.LayoutParams(-1, -2))
        primary = chip("") { activate() }
        primary.setTextColor(DARK_GREEN)
        primary.background = ink(ACCENT)
        empty.addView(primary, LinearLayout.LayoutParams(-2, dp(48)))
        busyBar = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = true
            indeterminateTintList = ColorStateList.valueOf(ACCENT)
        }
        empty.addView(busyBar, LinearLayout.LayoutParams(dp(144), dp(10)))
        body.addView(empty, FrameLayout.LayoutParams(-1, -1))
        root.addView(body, LinearLayout.LayoutParams(-1, 0, 1f))

        status = label("", 12, MUTED).apply {
            typeface = Typeface.MONOSPACE
            setSingleLine(true)
            ellipsize = TextUtils.TruncateAt.END
            setPadding(dp(13), 0, dp(13), 0)
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(PANEL)
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        root.addView(status, LinearLayout.LayoutParams(-1, dp(28)))
        updateChromeVisibility()
        return root
    }

    private fun bootstrap() {
        val selected = distro
        if (store.installed(selected)) {
            openTerminal()
            queueOtherDistro(selected)
            return
        }
        busy = true
        failure = null
        setState("Preparing ${selected.label}")
        refresh()
        worker.execute {
            val result = runCatching { store.install(selected, ::progress) }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                busy = false
                result.onSuccess {
                    openTerminal()
                    queueOtherDistro(selected)
                }.onFailure {
                    failure = it.message ?: it.javaClass.simpleName
                    setState("Unable to prepare ${selected.label}")
                }
                refresh()
            }
        }
    }

    private fun queueOtherDistro(selected: Distro) {
        val other = Distro.entries.firstOrNull { it != selected } ?: return
        if (store.installed(other)) return
        worker.execute {
            runCatching { store.install(other, ::progress) }
        }
    }

    // ★用对话框而不是 PopupMenu（v0.1.24）。
    //
    // 原实现是 PopupMenu(this, terminal)：锚点在整个终端视图的底部工具条上，
    // 菜单向下展开，7 个条目在手机上根本放不下 —— 实测 1080x2400 下只有
    // 第一项 "MCP" 露出半行，Ubuntu terminal 整个在屏幕外。
    // 用户要「换成 Ubuntu」时找不到入口，就是这个原因。
    // AlertDialog 的列表会自动滚动、永远在屏内，且不依赖锚点位置。
    private fun showRuntimeMenu() {
        val labels = arrayOf(
            "MCP service", "Alpine terminal", "Ubuntu terminal",
            "Linux desktop", "Package mirror", "Shared storage", "About", "Close terminal",
        )
        AlertDialog.Builder(this)
            .setTitle(distro.label)
            .setItems(labels) { _, index ->
                when (index) {
                    0 -> showMcpDialog()
                    1 -> switchDistro(Distro.ALPINE)
                    2 -> switchDistro(Distro.UBUNTU)
                    3 -> openDesktop()
                    4 -> showMirrorDialog()
                    5 -> requestAllFilesAccess()
                    6 -> showAbout()
                    else -> closeSession()
                }
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun showMcpDialog() {
        val state = mcpStore.load()
        val status = label("", 12, MUTED).apply {
            typeface = Typeface.MONOSPACE
            setPadding(0, 0, 0, dp(8))
        }
        val endpoint = label("", 12, MUTED).apply {
            typeface = Typeface.MONOSPACE
            setPadding(0, 0, 0, dp(8))
        }
        val lan = Switch(this).apply {
            text = "Allow LAN connections"
            textSize = 13f
            setTextColor(FG)
            isChecked = state.lan
        }
        val port = EditText(this).apply {
            hint = "8765"
            inputType = android.text.InputType.TYPE_CLASS_NUMBER
            setSingleLine(true)
            setText(state.port.toString())
            setSelectAllOnFocus(true)
        }
        val token = EditText(this).apply {
            setText(state.token)
            setSingleLine(true)
            setTextIsSelectable(true)
            typeface = Typeface.MONOSPACE
        }
        val controls = row().apply {
            gravity = Gravity.CENTER_VERTICAL
        }
        val copy = chip("Copy") {
            getSystemService(android.content.ClipboardManager::class.java)
                .setPrimaryClip(android.content.ClipData.newPlainText("MCP token", token.text))
            setState("MCP token copied")
        }
        val regenerate = chip("New token") {
            val next = McpToken.generate()
            val running = mcpStore.load().running
            token.setText(next)
            token.setSelection(0, next.length)
            mcpStore.save(mcpStore.load().copy(token = next, running = running))
            // Restart keeps the listener in step with the new token; a bare Stop would leave the
            // old token accepted until the service actually finishes shutting down.
            if (running) sendMcp(McpForegroundService.ACTION_RESTART)
            status.text = if (running) "Token regenerated. MCP restarted." else "Token regenerated. Start MCP again."
            mcpRefresh?.invoke()
        }
        controls.addView(copy, LinearLayout.LayoutParams(0, dp(40), 1f))
        controls.addView(regenerate, LinearLayout.LayoutParams(0, dp(40), 1f).apply {
            marginStart = dp(6)
        })
        val notifyHint = chip("通知已关闭 · 去设置") { openNotificationSettings() }.apply {
            visibility = View.GONE
        }
        val root = column().apply {
            setPadding(dp(18), dp(4), dp(18), 0)
            addView(status, LinearLayout.LayoutParams(-1, -2))
            addView(endpoint, LinearLayout.LayoutParams(-1, -2))
            addView(notifyHint, LinearLayout.LayoutParams(-2, dp(34)))
            addView(lan, LinearLayout.LayoutParams(-1, dp(42)))
            addView(port, LinearLayout.LayoutParams(-1, dp(48)))
            addView(token, LinearLayout.LayoutParams(-1, dp(48)))
            addView(controls, LinearLayout.LayoutParams(-1, dp(42)))
        }
        val dialog = AlertDialog.Builder(this)
            .setTitle("MCP")
            .setView(root)
            .setNegativeButton(android.R.string.cancel, null)
            .setNeutralButton("Stop", null)
            .setPositiveButton("Start", null)
            .create()

        fun update() {
            val current = mcpStore.load()
            status.text = when {
                current.running -> "Running"
                current.error != null -> "Stopped: ${current.error}"
                else -> "Stopped"
            }
            endpoint.text = if (current.lan) {
                "http://${lanAddress()}:${current.port}/mcp (LAN)"
            } else {
                "http://127.0.0.1:${current.port}/mcp"
            }
            notifyHint.visibility = if (notificationsBlocked()) View.VISIBLE else View.GONE
        }

        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val selectedPort = port.text.toString().toIntOrNull()
                if (selectedPort == null) {
                    port.error = "Enter a port"
                    return@setOnClickListener
                }
                runCatching { McpConfig.validatePort(selectedPort) }
                    .onFailure {
                        port.error = it.message
                        return@setOnClickListener
                    }
                val selectedToken = token.text.toString().trim()
                if (selectedToken.isEmpty()) {
                    token.error = "Token cannot be empty"
                    return@setOnClickListener
                }
                val running = mcpStore.load().running
                mcpStore.save(
                    mcpStore.load().copy(
                        enabled = true,
                        running = false,
                        lan = lan.isChecked,
                        port = selectedPort,
                        token = selectedToken,
                        error = null,
                    ),
                )
                val action = if (running) {
                    McpForegroundService.ACTION_RESTART
                } else {
                    McpForegroundService.ACTION_START
                }
                sendMcp(action)
                refreshSoon { update() }
            }
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                sendMcp(McpForegroundService.ACTION_STOP)
                refreshSoon { update() }
            }
            update()
        }
        dialog.setOnDismissListener {
            mcpDialog = null
            mcpRefresh = null
        }
        dialog.show()
        mcpDialog = dialog
        mcpRefresh = { update() }
    }

    /**
     * The service writes its state on a worker thread, so a single immediate read races the
     * start/stop and can report the previous status. Re-poll while the dialog is still open.
     */
    private fun refreshSoon(update: () -> Unit) {
        for (delay in longArrayOf(400L, 1_200L, 2_500L)) {
            terminal.postDelayed({
                if (mcpDialog?.isShowing == true) update()
            }, delay)
        }
    }

    private fun lanAddress(): String {
        return runCatching {
            java.net.NetworkInterface.getNetworkInterfaces().toList()
                .asSequence()
                .filter { it.isUp && !it.isLoopback }
                .flatMap { it.inetAddresses.toList().asSequence() }
                .filterIsInstance<java.net.Inet4Address>()
                .firstOrNull()
                ?.hostAddress
        }.getOrNull() ?: "device-ip"
    }

    private fun sendMcp(action: String) {
        if (action == McpForegroundService.ACTION_STOP) {
            sendMcpNow(action)
            return
        }
        prepareNotificationChannel()
        requestNotifications(action)
    }

    private fun sendMcpNow(action: String) {
        val intent = Intent(this, McpForegroundService::class.java).setAction(action)
        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O) {
            startForegroundService(intent)
        } else {
            startService(intent)
        }
    }

    private fun switchDistro(choice: Distro) {
        if (busy || choice == distro) return
        stopTerminal()
        stopDesktop()
        showingDesktop = false
        distro = choice
        bridge.track(distro)
        getPreferences(MODE_PRIVATE).edit().putString("distro", distro.name).apply()
        failure = null
        setState("")
        bootstrap()
    }

    private fun openDesktop() {
        if (busy) return
        stopTerminal()
        showingDesktop = true
        failure = null
        setState("")
        activate()
    }

    private fun selectDistro(choice: Distro) {
        if (busy || distro == choice) return
        stopTerminal()
        stopDesktop()
        distro = choice
        getPreferences(MODE_PRIVATE).edit().putString("distro", distro.name).apply()
        failure = null
        setState("")
        refresh()
    }

    private fun selectMode(desktopMode: Boolean) {
        if (busy || desktopMode == showingDesktop) return
        showingDesktop = desktopMode
        hideKeyboard()
        failure = null
        setState("")
        refresh()
    }

    private fun activate() {
        if (busy) return
        if (store.installed(distro) && !showingDesktop) {
            openTerminal()
            return
        }
        val selected = distro
        val wantsDesktop = showingDesktop
        busy = true
        failure = null
        setState(if (store.installed(selected)) "Preparing desktop" else "Installing ${selected.label}")
        refresh()
        worker.execute {
            val result = runCatching {
                store.install(selected, ::progress)
                if (wantsDesktop) {
                    DesktopSession(applicationContext, runtime, selected).also { it.start(::progress) }
                } else null
            }
            runOnUiThread {
                if (isDestroyed) {
                    result.getOrNull()?.let { Thread(it::close, "late-desktop-stop").start() }
                    return@runOnUiThread
                }
                busy = false
                result.onSuccess { session ->
                    if (session != null) {
                        desktop = session
                        desktopView.connect(session.frame, session.input)
                        setState("Desktop running")
                    } else openTerminal()
                }.onFailure {
                    failure = it.message ?: it.javaClass.simpleName
                    setState("Operation failed")
                }
                refresh()
            }
        }
    }

    private fun openTerminal() {
        failure = null
        acquireWakeLock()
        runCatching {
            // TerminalPane starts the loader itself, so the two helpers (pkg /
            // dsh-exec) and the bridge directory have to be prepared here.
            store.ensureIdentity(distro)
            store.ensureHelpers(distro, assets)
            val shell = if (File(store.root(distro), "bin/bash").canExecute()) "/bin/bash" else "/bin/sh"
            val env = runtime.env(distro).map { (key, value) -> "$key=$value" }.toTypedArray()
            terminal.visibility = View.VISIBLE
            terminalOpen = true
            val args = runtime.args(distro, "/bin/sh", listOf("-c", "cd /root && exec $shell -il"))
            terminal.start(runtime.executable, args.toTypedArray(), env, runtime.home(distro))
            setState("Shell running")
        }.onFailure {
            terminalOpen = false
            failure = it.message ?: it.javaClass.simpleName
            setState("Shell failed to start")
        }
        refresh()
    }

    private fun runApp() {
        val session = desktop ?: return
        val field = EditText(this).apply {
            hint = "xterm"
            isSingleLine = true
            setText("xterm")
            selectAll()
        }
        val dialog = AlertDialog.Builder(this).setTitle("Run Linux app").setView(field)
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton("Run") { _, _ ->
                val command = field.text.toString().trim()
                if (command.isBlank()) return@setPositiveButton
                worker.execute {
                    val result = runCatching { session.runApp(command) }
                    runOnUiThread {
                        result.onSuccess { setState("Application launched") }
                            .onFailure { setState(it.message ?: "Application failed to start") }
                    }
                }
            }.create()
        field.requestFocus()
        dialog.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE)
        dialog.show()
    }

    // ★镜像源切换（v0.1.22）：国内直连 archive.ubuntu.com 常年 20KB/s，
    // 一个 curl 要等几十秒。这里给出四个预设，落到 guest 里改 sources，
    // 与 Termux 的 `termux-change-repo` 是同一个诉求。
    private fun showMirrorDialog() {
        val presets = listOf(
            "default" to "Official (archive.ubuntu.com)",
            "tuna" to "Tsinghua TUNA",
            "aliyun" to "Aliyun",
            "ustc" to "USTC",
        )
        val labels = presets.map { it.second }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("Package mirror · ${distro.label}")
            .setItems(labels) { _, index ->
                val name = presets[index].first
                worker.execute {
                    val result = runCatching {
                        runtime.run(distro, "/bin/sh", listOf("-c", "pkg mirror " + name), {})
                    }
                    runOnUiThread {
                        val message = result.exceptionOrNull()?.message ?: "mirror switch failed"
                        setState(if (result.isSuccess) "Mirror set to " + name else message)
                    }
                }
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    // ★共享存储（v0.1.22）。/sdcard 默认绑到应用自己的外置目录（无需权限、
    // 一定能读写）；想直接读相册/下载目录那类文件，需要用户在系统设置里给
    // 「所有文件访问」。这里只做入口，不替用户决定。
    private fun requestAllFilesAccess() {
        if (android.os.Build.VERSION.SDK_INT < android.os.Build.VERSION_CODES.R) {
            setState("Shared storage is available at /sdcard")
            return
        }
        if (android.os.Environment.isExternalStorageManager()) {
            setState("All files access already granted")
            return
        }
        runCatching {
            startActivity(
                android.content.Intent(
                    android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    android.net.Uri.parse("package:" + packageName),
                ),
            )
        }.onFailure { setState("Cannot open storage settings") }
    }

    private fun showAbout() {
        val text = assets.open("licenses/AGPL-3.0.txt").bufferedReader().use { it.readText() }
        val body = TextView(this).apply {
            this.text = buildString {
                append("DSH Linux Runtime\n")
                append("Version ${packageManager.getPackageInfo(packageName, 0).versionName}\n\n")
                append("A Termux-style Linux runtime for Android.\n\n")
                append("Open source license\n")
                append("GNU Affero General Public License v3.0\n\n")
                append(text)
            }
            textSize = 12f
            setTextColor(FG)
            typeface = Typeface.MONOSPACE
            setPadding(dp(18), dp(12), dp(18), dp(12))
        }
        AlertDialog.Builder(this)
            .setTitle("DSH Linux")
            .setView(ScrollView(this).apply { addView(body) })
            .setPositiveButton(android.R.string.ok, null)
            .show()
    }

    // ★Termux 式 wakelock：终端/桌面在前台时让 CPU 保持醒着。
    // 没有它，长任务（apt install、编译、下载）一黑屏就被 Doze 掐断，
    // 用户看到的是「装到一半没了」。超时上限保证异常退出时也会自己松手。
    private fun acquireWakeLock() {
        if (wakeLock?.isHeld == true) return
        // Drop any previous object first: replacing the field without releasing
        // leaks a held lock per terminal reopen (observed twice on the emulator).
        releaseWakeLock()
        val manager = getSystemService(android.os.PowerManager::class.java) ?: return
        wakeLock = manager.newWakeLock(
            android.os.PowerManager.PARTIAL_WAKE_LOCK, "dsh:terminal",
        ).apply {
            setReferenceCounted(false)
            runCatching { acquire(30 * 60 * 1000L) }
        }
    }

    private fun releaseWakeLock() {
        wakeLock?.let { runCatching { if (it.isHeld) it.release() } }
        wakeLock = null
    }

    private fun stopTerminal() {
        releaseWakeLock()
        terminalOpen = false
        terminal.stop()
        hideKeyboard()
    }

    private fun stopDesktop() {
        if (showingDesktop) hideKeyboard()
        desktopView.disconnect()
        desktop?.let { session -> worker.execute { session.close() } }
        desktop = null
    }

    private fun closeSession() {
        if (showingDesktop) stopDesktop() else stopTerminal()
        setState("")
        refresh()
    }

    private fun refresh() {
        val installed = store.installed(distro)
        val active = if (showingDesktop) desktop != null else terminalOpen
        for ((item, button) in distroButtons) {
            button.text = if (store.installed(item)) "${item.label}  \u2022" else item.label
            styleChip(button, item == distro)
        }
        styleChip(tabTerminal, !showingDesktop)
        styleChip(tabDesktop, showingDesktop)
        action.text = if (showingDesktop) "Stop" else "Close"
        action.visibility = if (active && !busy) View.VISIBLE else View.GONE
        keyboard.visibility = if (active && !busy) View.VISIBLE else View.GONE
        launch.visibility = if (showingDesktop && active && !busy) View.VISIBLE else View.GONE
        terminal.visibility = if (active && !showingDesktop) View.VISIBLE else View.GONE
        desktopView.visibility = if (active && showingDesktop) View.VISIBLE else View.GONE
        empty.visibility = if (active) View.GONE else View.VISIBLE
        busyBar.visibility = if (busy) View.VISIBLE else View.GONE
        primary.visibility = if (busy) View.GONE else View.VISIBLE
        emptyTitle.text = when {
            busy && !installed -> "Installing ${distro.label}"
            busy -> "Preparing desktop"
            !installed -> distro.label
            showingDesktop -> "${distro.label} desktop"
            else -> "${distro.label} terminal"
        }
        emptyDetail.text = failure ?: when {
            busy -> state
            !installed -> if (distro == Distro.ALPINE) "musl \u00b7 Lightweight Linux" else "glibc \u00b7 Ubuntu LTS"
            showingDesktop -> "X11 \u00b7 ${store.abi}"
            else -> "Ready \u00b7 ${store.abi}"
        }
        primary.text = when {
            failure != null -> "Retry"
            !installed -> "Install ${distro.label}"
            showingDesktop -> "Start desktop"
            else -> "Open terminal"
        }
        updateChromeVisibility()
        updateStatus()
    }

    private fun updateChromeVisibility() {
        val visibility = View.GONE
        header.visibility = visibility
        distros.visibility = visibility
        modes.visibility = visibility
        divider.visibility = visibility
        status.visibility = visibility
    }

    private fun progress(line: String) {
        if (line.isBlank()) return
        val now = SystemClock.elapsedRealtime()
        val last = progressTime.get()
        if (now - last < 220 || !progressTime.compareAndSet(last, now)) return
        runOnUiThread { if (!isDestroyed && busy) setState(line.trim().take(240)) }
    }

    private fun setState(value: String) {
        state = value
        if (busy) emptyDetail.text = value
        updateStatus()
    }

    private fun updateStatus() {
        val message = state.ifBlank { if (store.installed(distro)) "Ready" else "Available" }
        status.text = "${distro.label.uppercase()}  /  ${store.abi}  /  $message"
    }

    private fun hideKeyboard() {
        (getSystemService(INPUT_METHOD_SERVICE) as InputMethodManager)
            .hideSoftInputFromWindow(terminal.windowToken, 0)
    }

    private fun label(text: String, size: Int, color: Int, bold: Boolean = false) =
        TextView(this).apply {
            this.text = text
            textSize = size.toFloat()
            setTextColor(color)
            if (bold) setTypeface(typeface, Typeface.BOLD)
        }

    private fun chip(text: String, command: () -> Unit): TextView = label(text, 14, FG, bold = true).apply {
        gravity = Gravity.CENTER
        setPadding(dp(12), 0, dp(12), 0)
        maxLines = 2
        isFocusable = true
        isClickable = true
        background = ink(PANEL)
        setOnClickListener { command() }
    }

    private fun styleChip(view: TextView, active: Boolean) {
        view.isSelected = active
        view.isEnabled = !busy
        view.setTextColor(if (active) ACCENT else MUTED)
        view.background = ink(if (active) ACTIVE else PANEL)
    }

    private fun ink(color: Int) = RippleDrawable(ColorStateList.valueOf(0x287CDFB4), GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(7).toFloat()
    }, null)

    private fun column() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    private fun row() = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
    private fun dp(value: Int) = (value * resources.displayMetrics.density).roundToInt()

    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        // ★返回键 / 右滑退出 = 回桌面，**不销毁会话**。
        //
        // 原先这里调 closeSession()，把 PTY 停掉、状态清空；用户看到的现象是
        // 「右滑退出之后，原本的东西都会没掉」——包括正在跑的 apt、正在编译的任务。
        // Termux 的语义是：退到后台进程继续跑，回来还在原处。
        // 这里改成 moveTaskToBack：Activity 走 onStop 释放 wakelock，
        // 前台服务（若已开启）继续持有 MCP；回到前台时 onStart 重新拿锁。
        // 真要结束会话用菜单里的 Close terminal。
        moveTaskToBack(true)
    }

    override fun onDestroy() {
        bridge.close()
        // 只有真正结束时才拆会话；isFinishing=false 的场景（系统回收重建）保留现场。
        if (isFinishing) stopTerminal()
        terminal.destroy()
        stopDesktop()
        worker.execute { runtime.close() }
        worker.shutdown()
        super.onDestroy()
    }

    companion object {
        private const val MENU_ALPINE = 1
        private const val MENU_UBUNTU = 2
        private const val MENU_DESKTOP = 3
        private const val MENU_ABOUT = 4
        private const val MENU_CLOSE = 5
        private const val MENU_MCP = 6
        private const val MENU_MIRROR = 7
        private const val MENU_STORAGE = 8
        private const val REQUEST_NOTIFICATIONS = 101
        private const val ACTION_OPEN_MCP = "app.dsh.runtime.action.OPEN_MCP"
        private const val ACTION_OPEN_TERMINAL = "app.dsh.runtime.action.OPEN_TERMINAL"
        private const val ACTION_OPEN_DESKTOP = "app.dsh.runtime.action.OPEN_DESKTOP"

        @JvmStatic
        fun shortcutActions() = listOf(ACTION_OPEN_MCP, ACTION_OPEN_TERMINAL, ACTION_OPEN_DESKTOP)
        private val BACKGROUND = Color.rgb(16, 20, 18)
        private val PANEL = Color.rgb(23, 29, 26)
        private val BORDER = Color.rgb(47, 57, 51)
        private val ACTIVE = Color.rgb(37, 57, 47)
        private val FG = Color.rgb(236, 244, 239)
        private val MUTED = Color.rgb(168, 184, 174)
        private val ACCENT = Color.rgb(124, 223, 180)
        private val DARK_GREEN = Color.rgb(12, 27, 20)
    }
}
