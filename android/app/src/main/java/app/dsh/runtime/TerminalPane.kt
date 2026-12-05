package app.dsh.runtime

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.graphics.drawable.StateListDrawable
import android.os.ParcelFileDescriptor
import android.util.Base64
import android.view.Gravity
import android.view.KeyEvent
import android.view.inputmethod.InputMethodManager
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.Semaphore
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/** One local xterm.js view connected to an Android pseudoterminal. */
class TerminalPane(
    context: Context,
    private val onClosed: () -> Unit,
    private val onMenu: () -> Unit,
) : LinearLayout(context) {
    var lastExitStatus = 0
        private set
    @Volatile private var session: Session? = null
    private var sequence = 0
    private var loaded = false
    private val keys = LinearLayout(context)
    private val modifiers = mutableMapOf<String, Button>()
    // 选择操作条：长按选中后从底部弹出，**在 WebView 之外**。
    //
    // 早先的 Copy 气泡是页面里的浮动 div，压在 xterm 画布上，触摸事件会和
    // xterm 自己的监听竞争 —— 实测点它时经常点不到（命中判定落在画布上），
    // 于是「Copy 按了没反应」。放到 WebView 外就没有层级问题。
    private val selectionBar = LinearLayout(context)
    private val web: WebView = object : WebView(context) {
        override fun dispatchKeyEventPreIme(event: KeyEvent): Boolean =
            handleTerminalKey(event) || super.dispatchKeyEventPreIme(event)

        override fun dispatchKeyEvent(event: KeyEvent): Boolean =
            handleTerminalKey(event) || super.dispatchKeyEvent(event)
    }.apply {
        setBackgroundColor(0xff000000.toInt())
        isFocusableInTouchMode = true
        // Long-press must not be swallowed by the WebView's own callout; the page
        // maps the long-press to xterm's selection and shows its own Copy chip.
        isLongClickable = false
        setOnLongClickListener { true }
        settings.javaScriptEnabled = true
        settings.allowFileAccess = false
        settings.allowContentAccess = false
        settings.blockNetworkLoads = true
        addJavascriptInterface(Bridge(), "Dsh")
        webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest) = true
            override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? {
                return if (request.url.toString() in ASSETS) null
                else WebResourceResponse("text/plain", "utf-8", 403, "Forbidden", emptyMap(), null)
            }
        }
        loadUrl(PAGE)
    }

    init {
        orientation = VERTICAL
        addView(web, LayoutParams(LayoutParams.MATCH_PARENT, 0, 1f))
        keys.orientation = HORIZONTAL
        keys.gravity = Gravity.CENTER_VERTICAL
        keys.setPadding(dp(4), dp(3), dp(4), dp(3))
        val toolbar = HorizontalScrollView(context).apply {
            isFillViewport = true
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(TOOLBAR_BACKGROUND)
            addView(keys)
        }
        addView(toolbar, LayoutParams(LayoutParams.MATCH_PARENT, dp(40)))

        selectionBar.orientation = HORIZONTAL
        selectionBar.gravity = Gravity.CENTER_VERTICAL
        selectionBar.setBackgroundColor(SELECTION_BACKGROUND)
        selectionBar.setPadding(dp(8), dp(4), dp(8), dp(4))
        selectionBar.visibility = GONE
        selectionBar.addView(TextView(context).apply {
            text = "Selection"
            setTextColor(KEY_TEXT)
            textSize = 12f
        }, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { gravity = Gravity.CENTER_VERTICAL })
        for ((label, desc, call) in listOf(
            Triple("Copy", "Copy selected text", "terminalCopy()"),
            Triple("All", "Select everything", "terminalSelectAll()"),
            Triple("\u2715", "Clear selection", "terminalClearSelection()"),
        )) {
            selectionBar.addView(createKey(label, desc) { js(call) },
                LayoutParams(LayoutParams.WRAP_CONTENT, dp(36)).apply {
                    marginStart = dp(2)
                    marginEnd = dp(2)
                })
        }
        addView(selectionBar, LayoutParams(LayoutParams.MATCH_PARENT, dp(44)))

        for ((label, key) in listOf(
            "Ctrl" to "ctrl",
            "Alt" to "alt",
            "Esc" to "Escape",
            "Tab" to "Tab",
            "\u2190" to "Left",
            "\u2191" to "Up",
            "\u2193" to "Down",
            "\u2192" to "Right",
        )) {
            val button = keyButton(label, keyDescription(label)) {
                if (session != null) js("terminalKey('$key')")
            }
            if (key == "ctrl" || key == "alt") modifiers[key] = button
        }
        keyButton("Copy", "Copy terminal selection") {
            if (session != null) js("terminalCopy()")
        }
        keyButton("Paste", "Paste clipboard text") {
            if (session == null) return@keyButton
            val clipboard = context.getSystemService(ClipboardManager::class.java)
            val clip = clipboard.primaryClip ?: return@keyButton
            val text = clip.getItemAt(0).coerceToText(context).take(32768).toString()
            js("terminalPaste(${JSONObject.quote(text)})")
        }
        keyButton("\u22ee", "Open runtime menu") { onMenu() }
    }

    fun start(executable: String, argv: Array<String>, env: Array<String>, cwd: File) {
        stop()
        val handle = Pty.open(arrayOf(executable, *argv), env, cwd.absolutePath, 24, 80)
        check(handle >= 0) { "PTY failed to open (errno ${-handle})" }
        val active = Session(++sequence, (handle ushr 32).toInt(), ParcelFileDescriptor.adoptFd(handle.toInt()))
        session = active
        if (loaded) js("terminalStart(${active.id})")
        try {
            active.start()
        } catch (failure: IOException) {
            stop()
            active.startReaper()
            throw failure
        }
    }

    fun stop() {
        val active = session ?: return
        session = null
        active.stop()
        hideKeyboard()
    }

    fun destroy() {
        stop()
        removeView(web)
        web.destroy()
    }

    fun showKeyboard() {
        if (session == null) return
        web.requestFocus()
        js("terminalFocus()")
        web.post {
            if (session != null && web.hasFocus()) {
                context.getSystemService(InputMethodManager::class.java)
                    .showSoftInput(web, InputMethodManager.SHOW_IMPLICIT)
            }
        }
    }

    private fun hideKeyboard() {
        if (web.hasFocus()) {
            context.getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(web.windowToken, 0)
            web.clearFocus()
        }
    }

    // ★默认把按钮挂到底部工具条；createKey() 只造不挂，供选择操作条复用。
    //   早先直接拿 keyButton() 的返回值去 addView(selectionBar)，按钮已经属于
    //   keys，于是抛 IllegalStateException: The specified child already has a parent
    //   —— 整个 Activity 起不来（实测崩溃栈指向本文件）。
    private fun keyButton(text: String, description: String, action: () -> Unit): Button =
        createKey(text, description, action).also {
            keys.addView(it, LayoutParams(LayoutParams.WRAP_CONTENT, dp(38)).apply {
                height = dp(32)
                marginStart = dp(2)
                marginEnd = dp(2)
            })
        }

    private fun createKey(text: String, description: String, action: () -> Unit): Button {
        val button = Button(context).apply {
            this.text = text
            contentDescription = description
            tooltipText = description
            isFocusable = false
            isAllCaps = false
            minWidth = 0
            minimumWidth = 0
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(7), 0, dp(7), 0)
            gravity = Gravity.CENTER
            setSingleLine(true)
            textSize = 11f
            typeface = Typeface.MONOSPACE
            setBackground(keyBackground())
            setTextColor(ColorStateList(
                arrayOf(
                    intArrayOf(android.R.attr.state_selected),
                    intArrayOf(),
                ),
                intArrayOf(KEY_SELECTED_TEXT, KEY_TEXT),
            ))
            setOnClickListener { action() }
        }
        return button
    }

    private fun keyBackground(): RippleDrawable {
        val states = StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_selected), keySurface(KEY_SELECTED, KEY_SELECTED_BORDER))
            addState(intArrayOf(), keySurface(KEY_SURFACE, KEY_BORDER))
        }
        return RippleDrawable(ColorStateList.valueOf(KEY_RIPPLE), states, null)
    }

    private fun keySurface(fill: Int, stroke: Int) = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        setColor(fill)
        setStroke(dp(1), stroke)
        cornerRadius = dp(5).toFloat()
    }

    private fun keyDescription(label: String) = when (label) {
        "\u2190" -> "Arrow left"
        "\u2191" -> "Arrow up"
        "\u2193" -> "Arrow down"
        "\u2192" -> "Arrow right"
        else -> "$label key"
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()

    private fun handleTerminalKey(event: KeyEvent): Boolean {
        if (session == null || event.isSystem || event.isMetaPressed) return false
        val named = when (event.keyCode) {
            KeyEvent.KEYCODE_DPAD_UP -> "Up"
            KeyEvent.KEYCODE_DPAD_DOWN -> "Down"
            KeyEvent.KEYCODE_DPAD_LEFT -> "Left"
            KeyEvent.KEYCODE_DPAD_RIGHT -> "Right"
            else -> null
        }
        val text = when (event.keyCode) {
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> "\r"
            KeyEvent.KEYCODE_DEL -> "\u007f"
            KeyEvent.KEYCODE_ESCAPE -> "\u001b"
            KeyEvent.KEYCODE_TAB -> if (event.isShiftPressed) "\u001b[Z" else "\t"
            else -> {
                val plain = event.metaState and (KeyEvent.META_SHIFT_MASK or KeyEvent.META_CAPS_LOCK_ON)
                val code = event.getUnicodeChar(plain)
                if (code > 0) String(Character.toChars(code)) else null
            }
        }
        if (named == null && text == null) return false
        if (event.action == KeyEvent.ACTION_DOWN) {
            val modifiers = "${event.isCtrlPressed},${event.isAltPressed},${event.isShiftPressed}"
            if (named != null) js("terminalKey('$named',$modifiers)")
            else js("terminalText(${JSONObject.quote(text)},$modifiers)")
        }
        return event.action == KeyEvent.ACTION_DOWN || event.action == KeyEvent.ACTION_UP
    }

    private fun js(script: String) = web.evaluateJavascript(script, null)

    private inner class Bridge {
        // 把复制结果回吐给页面：页面据此把气泡文字改成 Copied / Copy failed。
        // 走 evaluateJavascript 而不是 Toast —— Toast 在部分系统上会被输入法盖住，
        // 而且用户此刻的注意力就在手指旁边的气泡上。
        private fun reportCopied(ok: Boolean, length: Int) {
            js("terminalCopied($ok,$length)")
            post {
                // 复制成功后收起操作条：选区已消费掉，留着会挡住终端内容。
                if (ok) selectionBar.visibility = GONE
                else android.widget.Toast.makeText(context, "Copy failed", android.widget.Toast.LENGTH_SHORT).show()
            }
        }

        @JavascriptInterface fun ready() {
            post {
                loaded = true
                session?.let { js("terminalStart(${it.id})") }
            }
        }

        @JavascriptInterface fun modifiers(id: Int, ctrl: Boolean, alt: Boolean) {
            post {
                if (session?.id == id) {
                    modifiers.getValue("ctrl").isSelected = ctrl
                    modifiers.getValue("alt").isSelected = alt
                }
            }
        }

        // 选区变化时由页面回调：显示/隐藏原生操作条（v0.1.27）。
        @JavascriptInterface fun selectionChanged(has: Boolean) {
            post { selectionBar.visibility = if (has) VISIBLE else GONE }
        }

        @JavascriptInterface fun attached(id: Int) {
            session?.takeIf { it.id == id }?.ready?.release()
        }

        @JavascriptInterface fun rendered(id: Int) {
            session?.takeIf { it.id == id }?.rendered?.release()
        }

        @JavascriptInterface fun input(id: Int, text: String) {
            if (text.length <= 65536) session?.takeIf { it.id == id }?.messages?.offer(text)
        }

        @JavascriptInterface fun resize(id: Int, rows: Int, columns: Int) {
            session?.takeIf { it.id == id }?.resize(rows, columns)
        }

        // 长按进入选择模式时给一次短振动（v0.1.27）。
        // Android 上长按选择的标准反馈就是 haptic，用户靠它确认「已经进选择态了」，
        // 否则在纯黑背景上很难判断长按有没有生效。
        @JavascriptInterface fun vibrate(milliseconds: Int) {
            if (milliseconds !in 1..60) return
            val haptic = context.getSystemService(android.os.Vibrator::class.java) ?: return
            if (!haptic.hasVibrator()) return
            if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O) {
                haptic.vibrate(android.os.VibrationEffect.createOneShot(
                    milliseconds.toLong(), android.os.VibrationEffect.DEFAULT_AMPLITUDE))
            }
        }

        // 复制到系统剪贴板（v0.1.27 修）。
        //
        // 原实现要求 hasWindowFocus() 才写剪贴板，否则**静默丢弃** —— 用户看到
        // 点了 Copy 却什么也没复制，也没有任何提示。软键盘弹出、通知栏下拉、
        // 输入法切换的瞬间窗口都可能短暂失焦，这条守卫会随机吞掉复制。
        // 改为：不再看焦点，直接写；写完回吐结果给页面，由页面给出可见反馈。
        @JavascriptInterface fun copy(id: Int, text: String) {
            if (text.length > 262144) { reportCopied(false, text.length); return }
            post {
                if (session?.id != id) return@post
                val ok = runCatching {
                    context.getSystemService(ClipboardManager::class.java)
                        .setPrimaryClip(ClipData.newPlainText("Terminal", text))
                    true
                }.getOrDefault(false)
                reportCopied(ok, text.length)
            }
        }
    }

    private inner class Session(val id: Int, private val pid: Int, private val master: ParcelFileDescriptor) {
        val ready = Semaphore(0)
        val rendered = Semaphore(0)
        val messages = ArrayBlockingQueue<String>(128)
        @Volatile private var stopped = false
        private var exit = -1
        private var readerOpen = true
        private val input = ParcelFileDescriptor.AutoCloseInputStream(master)

        fun start() {
            val output = ParcelFileDescriptor.AutoCloseOutputStream(ParcelFileDescriptor.dup(master.fileDescriptor))
            val writer = thread(name = "pty-input", isDaemon = true) {
                output.use { stream ->
                    runCatching {
                        while (!stopped) stream.write(messages.take().toByteArray(Charsets.UTF_8))
                    }
                }
            }
            thread(name = "pty-output", isDaemon = true) {
                try {
                    if (!ready.tryAcquire(12, TimeUnit.SECONDS)) stop()
                    val bytes = ByteArray(8192)
                    while (!stopped) {
                        val length = input.read(bytes)
                        if (length <= 0) break
                        val chunk = Base64.encodeToString(bytes, 0, length, Base64.NO_WRAP)
                        web.post {
                            if (session === this) js("terminalWrite($id,'$chunk')")
                        }
                        while (!stopped && !rendered.tryAcquire(500, TimeUnit.MILLISECONDS)) Unit
                    }
                } catch (_: IOException) {
                    // Linux PTYs report EIO when the last slave closes.
                } finally {
                    closeReader()
                    writer.interrupt()
                    reap()
                }
            }
        }

        fun startReaper() {
            thread(name = "pty-reaper", isDaemon = true) { reap() }
        }

        private fun reap() {
            var status = checkExit()
            while (status < 0) {
                Thread.sleep(50)
                status = checkExit()
            }
            post {
                if (session === this) {
                    session = null
                    lastExitStatus = status
                    hideKeyboard()
                    onClosed()
                }
            }
        }

        @Synchronized private fun closeReader() {
            if (readerOpen) {
                readerOpen = false
                runCatching { input.close() }
            }
        }

        @Synchronized fun resize(rows: Int, columns: Int) {
            if (!stopped && readerOpen && rows in 1..1024 && columns in 1..1024) {
                Pty.resize(master.fd, rows, columns)
            }
        }

        @Synchronized fun stop() {
            stopped = true
            if (checkExit() < 0) android.os.Process.killProcess(pid)
            closeReader()
            ready.release()
            rendered.release()
        }

        @Synchronized private fun checkExit(): Int {
            if (exit < 0) exit = Pty.checkExit(pid)
            return exit
        }
    }

    private companion object {
        const val ROOT = "file:///android_asset/terminal/"
        const val PAGE = "${ROOT}index.html"
        val ASSETS = (
            listOf("index.html", "xterm.js", "xterm.css", "addon-fit.js", "terminal.js", "terminal.css") +
                listOf("fonts/CascadiaMono.ttf", "fonts/DejaVuSansMono.ttf")
            ).map { ROOT + it }.toSet()
        const val TOOLBAR_BACKGROUND = 0xff141a17.toInt()
        const val KEY_SURFACE = 0xff202822.toInt()
        const val KEY_SELECTED = 0xff2e5745.toInt()
        const val KEY_BORDER = 0xff39483f.toInt()
        const val KEY_SELECTED_BORDER = 0xff62bf96.toInt()
        const val KEY_TEXT = 0xffdce8e1.toInt()
        const val KEY_SELECTED_TEXT = 0xffa5f0c9.toInt()
        const val KEY_RIPPLE = 0x487cdfb4
        const val SELECTION_BACKGROUND = 0xff1b2a24.toInt()
    }
}

private object Pty {
    init { System.loadLibrary("dsh_pty") }
    external fun open(command: Array<String>, environment: Array<String>, cwd: String, rows: Int, columns: Int): Long
    external fun resize(fd: Int, rows: Int, columns: Int)
    external fun checkExit(pid: Int): Int
}
