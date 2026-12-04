package app.dsh.runtime

import android.content.Context
import java.io.File
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

class GuestRuntime(context: Context, val store: RootfsStore) : AutoCloseable {
    private val dns = GuestDns()
    val executable = File(context.applicationInfo.nativeLibraryDir, "libdsh_alpine.so").absolutePath

    fun home(distro: Distro): File = File(store.root(distro), "root")

    fun display(distro: Distro): String = if (distro == Distro.ALPINE) ":621" else ":622"

    fun args(distro: Distro, command: String, arguments: List<String>): List<String> =
        listOf(
            store.root(distro).absolutePath, distro.interpreter(store.abi), command,
        ) + arguments

    fun env(distro: Distro, extra: Map<String, String> = emptyMap()): Map<String, String> =
        mapOf(
            "PATH" to "/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin",
            "HOME" to "/root", "USER" to "dsh", "LOGNAME" to "dsh",
            "TMPDIR" to "/tmp", "TERM" to "xterm-256color", "LANG" to "C.UTF-8",
            "DSH_DNS_PORT" to dns.port.toString(), "DISPLAY" to display(distro),
            "XAUTHORITY" to "/root/.dsh-desktop/Xauthority",
        ) + extra

    fun start(
        distro: Distro,
        command: String,
        arguments: List<String>,
        extra: Map<String, String> = emptyMap(),
        log: File? = null,
        mergeError: Boolean = true,
    ): Process {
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
}
