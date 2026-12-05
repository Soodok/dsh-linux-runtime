package app.dsh.runtime

import android.content.Context
import java.io.File
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

class GuestRuntime(context: Context, val store: RootfsStore) : AutoCloseable {
    private val dns = GuestDns()
    private val appContext = context.applicationContext
    val executable = File(context.applicationInfo.nativeLibraryDir, "libdsh_alpine.so").absolutePath

    fun home(distro: Distro): File = File(store.root(distro), "root")

    fun display(distro: Distro): String = if (distro == Distro.ALPINE) ":621" else ":622"

    // ★共享存储（v0.1.22）。Termux 里 ~/storage/shared 就是 /sdcard；这里没有
    // root，也无法读整个 /storage/emulated/0（scoped storage，app 域直接 EACCES），
    // 但 Android 一定允许应用访问自己的外置目录，于是把 guest 的 /sdcard 绑到
    // 那里：用户能在文件管理器里看到 android/data/<pkg>/files，内容互通。
    private fun externalFiles(): File? =
        appContext.getExternalFilesDir(null)?.also { if (!it.isDirectory) it.mkdirs() }

    fun binds(distro: Distro): List<String> = buildList {
        externalFiles()?.let { dir ->
            add("/sdcard:" + dir.absolutePath)
            add("/root/storage:" + dir.absolutePath)
        }
    }

    fun args(distro: Distro, command: String, arguments: List<String>): List<String> =
        buildList {
            for (bind in binds(distro)) {
                add("-m")
                add(bind)
            }
            add(store.root(distro).absolutePath)
            add(distro.interpreter(store.abi))
            add(command)
            addAll(arguments)
        }

    fun env(distro: Distro, extra: Map<String, String> = emptyMap()): Map<String, String> =
        mapOf(
            // /usr/games 也要在 PATH 里：Debian/Ubuntu 把 sl、cowsay、fortune 这类命令
            // 装进 /usr/games 而不加进默认 PATH，用户 `pkg install sl` 之后敲 sl 会
            // command not found ，看起来像没装上。
            "PATH" to "/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin:/usr/games",
            "HOME" to "/root", "USER" to "dsh", "LOGNAME" to "dsh",
            "TMPDIR" to "/tmp", "TERM" to "xterm-256color", "LANG" to "C.UTF-8",
            "DSH_DNS_PORT" to dns.port.toString(), "DISPLAY" to display(distro),
            "XAUTHORITY" to "/root/.dsh-desktop/Xauthority",
            "DSH_BRIDGE_DIR" to BRIDGE_DIR,
        ) + extra

    fun start(
        distro: Distro,
        command: String,
        arguments: List<String>,
        extra: Map<String, String> = emptyMap(),
        log: File? = null,
        mergeError: Boolean = true,
    ): Process {
        store.ensureIdentity(distro)
        store.ensureHelpers(distro, appContext.assets)
        val builder = ProcessBuilder(listOf(executable) + args(distro, command, arguments))
            .directory(home(distro))
            .redirectErrorStream(mergeError || log != null)
        builder.environment().apply {
            clear()
            putAll(env(distro, extra))
        }
        if (log != null) builder.redirectOutput(log)
        return builder.start()
    }

    fun run(
        distro: Distro,
        command: String,
        arguments: List<String>,
        progress: (String) -> Unit,
        seconds: Long = 600,
    ): Int {
        val process = start(distro, command, arguments, mapOf("DEBIAN_FRONTEND" to "noninteractive"))
        val reader = thread(isDaemon = true, name = "guest-output") {
            runCatching { process.inputStream.bufferedReader().useLines { it.forEach(progress) } }
        }
        try {
            process.outputStream.close()
            check(process.waitFor(seconds, TimeUnit.SECONDS)) { "$command timed out" }
            reader.join(1500)
            return process.exitValue()
        } finally {
            if (process.isAlive) process.destroyForcibly()
        }
    }

    override fun close() = dns.close()

    companion object {
        // Inside the guest; the app reads and answers requests from here.
        const val BRIDGE_DIR = "/var/lib/dsh/bridge"
        const val HELPER_DIR = "/usr/local/bin"
        val HELPERS = listOf("pkg", "dsh-exec")
    }
}
