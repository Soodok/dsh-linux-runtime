package app.dsh.runtime

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.nio.charset.StandardCharsets
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.attribute.PosixFilePermission
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread
import org.json.JSONArray
import org.json.JSONObject

fun interface DesktopProvider {
    fun call(distro: Distro, start: Boolean): String
}

fun interface McpStateProvider {
    fun current(): McpServiceState
}

data class McpLimitedOutput(val text: String, val truncated: Boolean)

class McpTools(
    private val store: RootfsStore,
    private val runtime: GuestRuntime,
    private val desktopProvider: DesktopProvider? = null,
    private val mcpStateProvider: McpStateProvider? = null,
) {
    fun call(name: String, arguments: JSONObject): JSONObject = when (name) {
        "terminal_exec" -> terminalExec(arguments)
        "runtime_info" -> runtimeInfo()
        "filesystem_read" -> filesystemRead(arguments)
        "filesystem_write" -> filesystemWrite(arguments)
        "desktop_start" -> desktop(arguments, true)
        "desktop_stop" -> desktop(arguments, false)
        else -> toolError("Unknown tool: $name")
    }

    private fun terminalExec(arguments: JSONObject): JSONObject {
        val distro = distro(arguments)
        val command = arguments.optString("command").takeIf(String::isNotBlank)
            ?: throw IllegalArgumentException("command is required")
        requireGuestCommand(command)
        val args = arguments.optJSONArray("args")?.let(::strings) ?: emptyList()
        val timeout = arguments.optLong("timeout_seconds", DEFAULT_TIMEOUT_SECONDS)
            .coerceIn(1, MAX_TIMEOUT_SECONDS)
        val process = runtime.start(distro, command, args, mergeError = false)
        val stdout = OutputCapture(process.inputStream)
        val stderr = OutputCapture(process.errorStream)
        val readers = listOf(
            thread(isDaemon = true, name = "mcp-guest-stdout") { stdout.read() },
            thread(isDaemon = true, name = "mcp-guest-stderr") { stderr.read() },
        )
        val completed = process.waitFor(timeout, TimeUnit.SECONDS)
        if (!completed) {
            terminate(process)
            readers.forEach { it.join(1500) }
            closeQuietly(process)
            return toolResult(
                "Command timed out after $timeout seconds",
                JSONObject()
                    .put("timed_out", true)
                    .put("truncated", stdout.truncated || stderr.truncated)
                    .put("stdout", stdout.result().text)
                    .put("stderr", stderr.result().text),
                isError = true,
            )
        }
        // The loader exits before its guest grandchildren finish writing; give the pipes a
        // short drain window, then stop waiting so a stray background child cannot pin a thread.
        readers.forEach { it.join(DRAIN_TIMEOUT_MS) }
        val out = stdout.result()
        val err = stderr.result()
        closeQuietly(process)
        val hint = describeFailure(err.text, command)
        return toolResult(
            out.text,
            JSONObject()
                .put("exit_code", process.exitValue())
                .put("stdout", out.text)
                .put("stderr", hint)
                .put("truncated", out.truncated || err.truncated)
                .put("timed_out", false),
        )
    }

    /**
     * The loader exits before its guest grandchildren finish writing, so a timeout must also
     * clear the whole guest process tree, otherwise stray children keep the pipes open and
     * the capture threads stay blocked forever.
     */
    private fun terminate(process: Process) {
        val pid = processPid(process)
        if (pid != null) {
            for (child in descendantPids(pid)) {
                runCatching { android.os.Process.killProcess(child) }
            }
        }
        process.destroyForcibly()
        runCatching { process.waitFor(2, TimeUnit.SECONDS) }
    }

    private fun processPid(process: Process): Int? {
        val byMethod = runCatching {
            val method = process.javaClass.getMethod("pid")
            method.isAccessible = true
            (method.invoke(process) as? Number)?.toInt()
        }.getOrNull()
        if (byMethod != null) return byMethod
        return runCatching {
            val field = process.javaClass.getDeclaredField("pid")
            field.isAccessible = true
            (field.get(process) as? Number)?.toInt()
        }.getOrNull()
    }

    private fun descendantPids(root: Int): List<Int> {
        val children = linkedMapOf<Int, List<Int>>()
        val proc = File("/proc")
        proc.list()?.forEach { name ->
            val pid = name.toIntOrNull() ?: return@forEach
            val stat = runCatching {
                File(proc, "$name/stat").readText()
            }.getOrNull() ?: return@forEach
            // Format: pid (comm) state ppid ... ; comm may contain spaces and parentheses.
            val parent = stat.substringAfterLast(')').trim().split(' ')
                .getOrNull(1)?.toIntOrNull() ?: return@forEach
            children[parent] = (children[parent] ?: emptyList()) + pid
        }
        val found = mutableListOf<Int>()
        val queue = ArrayDeque<Int>().apply { addAll(children[root] ?: emptyList()) }
        while (queue.isNotEmpty() && found.size < MAX_DESCENDANTS) {
            val next = queue.removeFirst()
            found += next
            queue.addAll(children[next] ?: emptyList())
        }
        return found
    }

    private fun closeQuietly(process: Process) {
        runCatching { process.inputStream.close() }
        runCatching { process.errorStream.close() }
    }

    private fun runtimeInfo(): JSONObject {
        val installedNames = Distro.values().filter(store::installed).map { it.id }
        val installed = JSONArray(installedNames)
        return toolResult(
            "ABI ${store.abi}; installed: ${installedNames.joinToString()}",
            JSONObject()
                .put("abi", store.abi)
                .put("installed_distros", installed)
                .put("desktop", JSONObject().put("available", desktopProvider != null))
                .put(
                    "mcp",
                    mcpStateProvider?.current()?.let { state ->
                        JSONObject()
                            .put("enabled", state.enabled)
                            .put("running", state.running)
                            .put("lan", state.lan)
                            .put("port", state.port)
                            .put("endpoint", state.endpoint)
                    } ?: JSONObject().put("available", false),
                ),
        )
    }

    private fun filesystemRead(arguments: JSONObject): JSONObject {
        val distro = distro(arguments)
        val guestPath = arguments.optString("path").takeIf(String::isNotBlank)
            ?: throw IllegalArgumentException("path is required")
        val maxBytes = arguments.optLong("max_bytes", DEFAULT_FILE_BYTES)
            .coerceIn(1, MAX_FILE_BYTES).toInt()
        val root = store.root(distro).toPath()
        GuestPath.resolve(root, guestPath)
        val output = readGuestFile(root, guestPath, maxBytes)
        return toolResult(
            output.text,
            JSONObject().put("path", guestPath).put("text", output.text)
                .put("truncated", output.truncated),
        )
    }

    private fun filesystemWrite(arguments: JSONObject): JSONObject {
        val distro = distro(arguments)
        val guestPath = arguments.optString("path").takeIf(String::isNotBlank)
            ?: throw IllegalArgumentException("path is required")
        val content = arguments.optString("content")
        val bytes = content.toByteArray(StandardCharsets.UTF_8)
        require(bytes.size <= MAX_FILE_BYTES) { "content exceeds $MAX_FILE_BYTES bytes" }
        val mode = arguments.optInt("mode", DEFAULT_FILE_MODE).coerceIn(0, MAX_FILE_MODE)
        val root = store.root(distro).toPath()
        val destination = GuestPath.resolve(root, guestPath)
        val parent = destination.parent ?: root
        Files.createDirectories(parent)
        Files.write(destination, bytes)
        setMode(destination, mode)
        return toolResult(
            "Wrote ${bytes.size} bytes",
            JSONObject().put("path", guestPath).put("bytes", bytes.size).put("mode", mode),
        )
    }

    private fun desktop(arguments: JSONObject, start: Boolean): JSONObject {
        val provider = desktopProvider ?: return toolError("Desktop control is unavailable")
        val message = provider.call(distro(arguments), start)
        return toolResult(message, JSONObject().put("started", start).put("message", message))
    }

    private fun distro(arguments: JSONObject): Distro = when (arguments.optString("distro")) {
        "alpine" -> Distro.ALPINE
        "ubuntu" -> Distro.UBUNTU
        else -> throw IllegalArgumentException("distro must be alpine or ubuntu")
    }

    companion object {
        const val DEFAULT_TIMEOUT_SECONDS = 60L
        const val MAX_TIMEOUT_SECONDS = 600L
        const val DEFAULT_FILE_BYTES = 4L * 1024 * 1024
        const val MAX_FILE_BYTES = 4L * 1024 * 1024
        const val DEFAULT_FILE_MODE = 0b110100100
        const val MAX_FILE_MODE = 0b111111111
        const val MAX_OUTPUT_BYTES = 64 * 1024

        /**
         * The loader only accepts guest-absolute paths. A relative name, or a host path that a
         * shell wrapper rewrote (e.g. `c:/program files/git/usr/bin/sh`), resolves to nothing and
         * surfaces as the loader's bare "preload FAIL", which reads exactly like a broken runtime.
         */
        fun requireGuestCommand(command: String) {
            require(command.startsWith('/')) {
                "command must be an absolute path inside the guest rootfs (got: $command)"
            }
            require(!command.contains('\\')) {
                "command must use '/' separators inside the guest rootfs (got: $command)"
            }
        }

        /** Appends an actionable hint when the loader could not find the guest executable. */
        fun describeFailure(stderr: String, command: String): String {
            if (!stderr.contains("preload FAIL") || command.startsWith('/')) return stderr
            return stderr +
                "[hint] the host path does not exist inside the guest rootfs; pass a guest-absolute " +
                "path such as /bin/sh (got: $command)\n"
        }
        private const val DRAIN_TIMEOUT_MS = 2_000L
        private const val MAX_DESCENDANTS = 64

        fun terminalArguments(arguments: JSONObject): List<String> = listOf(
            arguments.optString("command").takeIf(String::isNotBlank)
                ?: throw IllegalArgumentException("command is required"),
        ) + (arguments.optJSONArray("args")?.let(::strings) ?: emptyList())

        fun readGuestFile(root: Path, guestPath: String, maxBytes: Int): McpLimitedOutput {
            val path = GuestPath.resolve(root, guestPath)
            val bytes = Files.newInputStream(path, NOFOLLOW_LINKS).use { it.readLimited(maxBytes) }
            return McpLimitedOutput(String(bytes.first, StandardCharsets.UTF_8), bytes.second)
        }

        fun writeGuestFile(root: Path, guestPath: String, content: String, mode: Int) {
            val path = GuestPath.resolve(root, guestPath)
            Files.createDirectories(path.parent ?: root)
            Files.write(path, content.toByteArray(StandardCharsets.UTF_8))
            setMode(path, mode)
        }

        fun readGuestFileMode(root: Path, guestPath: String): Int =
            Files.getPosixFilePermissions(GuestPath.resolve(root, guestPath)).sumOf { permissionBits[it] ?: 0 }

        fun limitOutput(text: String): McpLimitedOutput {
            val bytes = text.toByteArray(StandardCharsets.UTF_8)
            return if (bytes.size <= MAX_OUTPUT_BYTES) {
                McpLimitedOutput(text, false)
            } else {
                McpLimitedOutput(decodeLimited(bytes, MAX_OUTPUT_BYTES), true)
            }
        }

        private fun strings(array: JSONArray): List<String> = List(array.length()) { index ->
            if (!array.isNull(index)) array.getString(index) else throw IllegalArgumentException("args must be strings")
        }

        private fun setMode(path: Path, mode: Int) {
            runCatching {
                Files.setPosixFilePermissions(path, permissionBits.filterValues { mode and it != 0 }.keys)
            }.onFailure { failure ->
                if (failure !is UnsupportedOperationException) throw failure
            }
        }

        private val permissionBits = linkedMapOf(
            PosixFilePermission.OWNER_READ to 0b100000000,
            PosixFilePermission.OWNER_WRITE to 0b010000000,
            PosixFilePermission.OWNER_EXECUTE to 0b001000000,
            PosixFilePermission.GROUP_READ to 0b000100000,
            PosixFilePermission.GROUP_WRITE to 0b000010000,
            PosixFilePermission.GROUP_EXECUTE to 0b000001000,
            PosixFilePermission.OTHERS_READ to 0b000000100,
            PosixFilePermission.OTHERS_WRITE to 0b000000010,
            PosixFilePermission.OTHERS_EXECUTE to 0b000000001,
        )

        private fun InputStream.readLimited(maxBytes: Int): Pair<ByteArray, Boolean> {
            val output = ByteArrayOutputStream(minOf(maxBytes, MAX_OUTPUT_BYTES))
            val buffer = ByteArray(8192)
            var truncated = false
            while (true) {
                val count = read(buffer)
                if (count < 0) break
                val remaining = maxBytes - output.size()
                if (remaining > 0) output.write(buffer, 0, minOf(count, remaining))
                if (count > remaining) truncated = true
                if (output.size() >= maxBytes && count > 0) {
                    if (read() >= 0) truncated = true
                    break
                }
            }
            return output.toByteArray() to truncated
        }

        private fun decodeLimited(bytes: ByteArray, maxBytes: Int): String {
            var text = String(bytes, 0, minOf(bytes.size, maxBytes), StandardCharsets.UTF_8)
            while (text.toByteArray(StandardCharsets.UTF_8).size > maxBytes) text = text.dropLast(1)
            return text
        }

        private fun toolResult(text: String, structured: JSONObject, isError: Boolean = false) =
            JSONObject().put("content", JSONArray().put(JSONObject().put("type", "text").put("text", text)))
                .put("structuredContent", structured).put("isError", isError)

        private fun toolError(message: String) = toolResult(message, JSONObject(), isError = true)
    }

    private class OutputCapture(private val input: InputStream) {
        private val buffer = ByteArrayOutputStream(MAX_OUTPUT_BYTES)
        var truncated = false
            private set

        fun read() {
            val chunk = ByteArray(8192)
            while (true) {
                val count = input.read(chunk)
                if (count < 0) break
                val remaining = MAX_OUTPUT_BYTES - buffer.size()
                if (remaining > 0) buffer.write(chunk, 0, minOf(count, remaining))
                if (count > remaining) truncated = true
            }
        }

        fun result() = McpLimitedOutput(
            decodeLimited(buffer.toByteArray(), MAX_OUTPUT_BYTES),
            truncated,
        )
    }
}
