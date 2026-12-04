package app.dsh.runtime

import java.io.BufferedInputStream
import java.io.BufferedWriter
import java.io.InputStream
import java.io.OutputStream
import java.io.OutputStreamWriter
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketException
import java.nio.charset.StandardCharsets
import java.security.MessageDigest
import java.util.Locale
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import kotlin.concurrent.thread
import org.json.JSONObject

fun interface McpProtocolHandler {
    fun dispatch(body: String): JSONObject?
}

class McpServer(
    private val bindAddress: String,
    requestedPort: Int,
    private val token: String,
    private val protocol: McpProtocolHandler,
    private val workers: ExecutorService = Executors.newCachedThreadPool(),
) : AutoCloseable {
    private val requestedPort = requestedPort.also {
        require(it in 0..65535) { "Port must be between 0 and 65535" }
    }
    init {
        require(token.isNotBlank()) { "MCP token cannot be empty" }
    }
    private val socket = ServerSocket()
    @Volatile private var running = false
    private var acceptThread: Thread? = null

    @Volatile private var boundPort = -1

    val localPort: Int
        get() = if (boundPort > 0) boundPort else socket.localPort

    fun start() {
        check(!running) { "MCP server is already running" }
        socket.reuseAddress = true
        socket.bind(InetSocketAddress(InetAddress.getByName(bindAddress), requestedPort))
        boundPort = socket.localPort
        running = true
        acceptThread = thread(name = "mcp-accept", isDaemon = true) {
            while (running) {
                try {
                    val client = socket.accept()
                    workers.execute { handle(client) }
                } catch (failure: SocketException) {
                    if (running) throw failure
                }
            }
        }
    }

    override fun close() {
        if (!running) return
        running = false
        runCatching { socket.close() }
        acceptThread?.join(1000)
        workers.shutdownNow()
    }

    private fun handle(client: Socket) {
        client.use {
            it.soTimeout = REQUEST_TIMEOUT_MS
            val input = BufferedInputStream(it.getInputStream())
            val requestLine = readAsciiLine(input) ?: return
            val request = parseRequest(input, requestLine)
            if (request.error != null) {
                respond(it, request.error.code, request.error.message)
                return
            }
            val headers = request.headers
            if (!authorized(headers["authorization"])) {
                respond(it, 401, "Unauthorized", mapOf("WWW-Authenticate" to "Bearer"))
                return
            }
            if (!validOrigin(headers["origin"])) {
                respond(it, 403, "Forbidden")
                return
            }
            if (request.method == "GET") {
                respond(it, 405, "Method Not Allowed", mapOf("Allow" to "POST"))
                return
            }
            if (request.method != "POST") {
                respond(it, 405, "Method Not Allowed", mapOf("Allow" to "POST"))
                return
            }
            if (request.path != "/mcp") {
                respond(it, 404, "Not Found")
                return
            }
            if (!headers["content-type"].orEmpty().lowercase(Locale.US).startsWith("application/json")) {
                respond(it, 415, "Unsupported Media Type")
                return
            }
            val accept = headers["accept"].orEmpty().lowercase(Locale.US)
            if ("application/json" !in accept && "text/event-stream" !in accept) {
                respond(it, 406, "Not Acceptable")
                return
            }
            val response = runCatching { protocol.dispatch(request.body) }.getOrElse {
                respond(client, 500, "Internal Server Error")
                return
            }
            if (response == null) {
                respond(it, 202, null)
            } else {
                respond(it, 200, response.toString(), mapOf("Content-Type" to "application/json"))
            }
        }
    }

    private fun parseRequest(input: InputStream, requestLine: String): HttpRequest {
        val requestParts = requestLine.split(' ', limit = 3)
        if (requestParts.size != 3) return HttpRequest.error(400, "Bad Request")
        val headers = linkedMapOf<String, String>()
        while (true) {
            val line = readAsciiLine(input) ?: return HttpRequest.error(400, "Bad Request")
            if (line.isEmpty()) break
            val separator = line.indexOf(':')
            if (separator <= 0) return HttpRequest.error(400, "Bad Request")
            val key = line.substring(0, separator).trim().lowercase(Locale.US)
            val value = line.substring(separator + 1).trim()
            headers[key] = value
        }
        val length = headers["content-length"]?.toLongOrNull()
            ?: return HttpRequest.error(411, "Length Required")
        if (length < 0 || length > MAX_BODY_BYTES) {
            return HttpRequest.error(413, "Payload Too Large")
        }
        val bodyBytes = ByteArray(length.toInt())
        var offset = 0
        while (offset < bodyBytes.size) {
            val count = input.read(bodyBytes, offset, bodyBytes.size - offset)
            if (count <= 0) return HttpRequest.error(400, "Bad Request")
            offset += count
        }
        return HttpRequest(requestParts[0], requestParts[1], headers, String(bodyBytes, StandardCharsets.UTF_8), null)
    }

    private fun readAsciiLine(input: InputStream): String? {
        val bytes = ArrayList<Byte>(128)
        while (bytes.size <= MAX_HEADER_LINE_BYTES) {
            val value = input.read()
            if (value < 0) return if (bytes.isEmpty()) null else null
            if (value == '\n'.code) {
                if (bytes.lastOrNull() == '\r'.code.toByte()) bytes.removeAt(bytes.lastIndex)
                return String(bytes.toByteArray(), StandardCharsets.US_ASCII)
            }
            bytes.add(value.toByte())
        }
        return null
    }

    private fun authorized(value: String?): Boolean {
        val prefix = "Bearer "
        if (value == null || !value.startsWith(prefix)) return false
        return MessageDigest.isEqual(
            value.substring(prefix.length).toByteArray(StandardCharsets.UTF_8),
            token.toByteArray(StandardCharsets.UTF_8),
        )
    }

    private fun validOrigin(origin: String?): Boolean {
        if (origin == null) return true
        // CLI MCP clients send no Origin. Browsers always do, so anything beyond loopback is a
        // cross-site page and must be rejected even in LAN mode (DNS-rebinding defence).
        return origin == "http://127.0.0.1" ||
            origin == "http://localhost" ||
            origin == "http://[::1]"
    }

    private fun respond(
        client: Socket,
        code: Int,
        body: String?,
        extraHeaders: Map<String, String> = emptyMap(),
    ) {
        val payload = body?.toByteArray(StandardCharsets.UTF_8) ?: ByteArray(0)
        val output = client.getOutputStream()
        val writer = BufferedWriter(OutputStreamWriter(output, StandardCharsets.UTF_8))
        writer.write("HTTP/1.1 $code ${reason(code)}\r\n")
        writer.write("Connection: close\r\n")
        writer.write("Content-Length: ${payload.size}\r\n")
        for ((key, value) in extraHeaders) writer.write("$key: $value\r\n")
        writer.write("\r\n")
        writer.flush()
        if (payload.isNotEmpty()) output.write(payload)
        output.flush()
    }

    private fun reason(code: Int) = when (code) {
        200 -> "OK"
        202 -> "Accepted"
        400 -> "Bad Request"
        401 -> "Unauthorized"
        403 -> "Forbidden"
        404 -> "Not Found"
        405 -> "Method Not Allowed"
        406 -> "Not Acceptable"
        411 -> "Length Required"
        413 -> "Payload Too Large"
        415 -> "Unsupported Media Type"
        500 -> "Internal Server Error"
        else -> "Error"
    }

    private data class HttpRequest(
        val method: String,
        val path: String,
        val headers: Map<String, String>,
        val body: String,
        val error: Error?,
    ) {
        data class Error(val code: Int, val message: String)

        companion object {
            fun error(code: Int, message: String) = HttpRequest("", "", emptyMap(), "", Error(code, message))
        }
    }

    private companion object {
        const val MAX_BODY_BYTES = 1024 * 1024
        const val MAX_HEADER_LINE_BYTES = 8192
        const val REQUEST_TIMEOUT_MS = 30_000
    }
}
