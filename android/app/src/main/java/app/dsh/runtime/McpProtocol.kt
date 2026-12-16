package app.dsh.runtime

import org.json.JSONArray
import org.json.JSONObject

data class McpProtocolContext(
    val toolHandler: ((String, JSONObject) -> JSONObject)? = null,
)

object McpProtocol {
    const val PROTOCOL_VERSION = "2025-11-25"
    private const val JSON_RPC_VERSION = "2.0"
    private const val SERVER_NAME = "dsh-linux-runtime"
    private const val SERVER_VERSION = "0.1.28"

    fun dispatch(json: String, context: McpProtocolContext = McpProtocolContext()): JSONObject? {
        val request = runCatching { JSONObject(json) }.getOrNull()
            ?: return errorResponse(JSONObject.NULL, -32700, "Parse error")
        return dispatch(request, context)
    }

    fun dispatch(request: JSONObject, context: McpProtocolContext = McpProtocolContext()): JSONObject? {
        val id = request.opt("id").takeUnless { it == null } ?: JSONObject.NULL
        val notification = !request.has("id")
        if (request.optString("jsonrpc") != JSON_RPC_VERSION) {
            return errorResponse(id, -32600, "Invalid Request").takeUnless { notification }
        }
        val method = request.optString("method")
        if (method.isBlank()) {
            return errorResponse(id, -32600, "Invalid Request").takeUnless { notification }
        }
        val rawParams = request.opt("params")
        if (rawParams != null && rawParams != JSONObject.NULL && rawParams !is JSONObject) {
            return errorResponse(id, -32602, "Invalid params").takeUnless { notification }
        }
        val params = rawParams as? JSONObject ?: JSONObject()
        return when (method) {
            "initialize" -> success(
                id,
                JSONObject()
                    .put("protocolVersion", PROTOCOL_VERSION)
                    .put("capabilities", JSONObject().put("tools", JSONObject()))
                    .put(
                        "serverInfo",
                        JSONObject()
                            .put("name", SERVER_NAME)
                            .put("version", SERVER_VERSION),
                    )
                    .put(
                        "instructions",
                        "Use the runtime tools within the selected private Linux rootfs.",
                    ),
            ).takeUnless { notification }

            "notifications/initialized" -> null
            "ping" -> success(id, JSONObject()).takeUnless { notification }
            "tools/list" -> success(
                id,
                JSONObject().put("tools", toolDefinitions()),
            ).takeUnless { notification }

            "tools/call" -> {
                val name = params.optString("name")
                if (name.isBlank()) {
                    errorResponse(id, -32602, "Missing tool name").takeUnless { notification }
                } else {
                    val rawArguments = params.opt("arguments")
                    if (rawArguments != null && rawArguments != JSONObject.NULL && rawArguments !is JSONObject) {
                        return errorResponse(id, -32602, "Invalid arguments").takeUnless { notification }
                    }
                    val arguments = rawArguments as? JSONObject ?: JSONObject()
                    val result = context.toolHandler?.let { handler ->
                        runCatching { handler(name, arguments) }.getOrElse {
                            toolError(it.message ?: it.javaClass.simpleName)
                        }
                    } ?: toolError("MCP tools are unavailable")
                    success(id, result).takeUnless { notification }
                }
            }

            else -> errorResponse(id, -32601, "Method not found: $method").takeUnless { notification }
        }
    }

    private fun toolDefinitions(): JSONArray = JSONArray().apply {
        put(tool(
            "terminal_exec",
            "Run a non-interactive command inside an installed private Linux rootfs.",
            JSONObject()
                .put("distro", enumSchema("alpine", "ubuntu"))
                .put("command", stringSchema("Executable path inside the guest rootfs."))
                .put("args", arraySchema("Command arguments passed without shell interpolation."))
                .put("timeout_seconds", integerSchema("Timeout from 1 to 600 seconds.", 1, 600)),
            arrayOf("distro", "command"),
        ))
        put(
            tool(
                "runtime_info",
                "Return ABI, rootfs installation state, MCP state and desktop state.",
                JSONObject(),
                emptyArray(),
            ),
        )
        put(tool(
            "filesystem_read",
            "Read a file inside the selected private Linux rootfs.",
            JSONObject()
                .put("distro", enumSchema("alpine", "ubuntu"))
                .put("path", stringSchema("Absolute guest path under the selected rootfs."))
                .put("max_bytes", integerSchema("Maximum response size from 1 to 4194304.", 1, 4 * 1024 * 1024)),
            arrayOf("distro", "path"),
        ))
        put(tool(
            "filesystem_write",
            "Write UTF-8 text to a file inside the selected private Linux rootfs.",
            JSONObject()
                .put("distro", enumSchema("alpine", "ubuntu"))
                .put("path", stringSchema("Absolute guest path under the selected rootfs."))
                .put("content", stringSchema("UTF-8 file contents."))
                .put("mode", integerSchema("Unix mode from 0 to 511.", 0, 511)),
            arrayOf("distro", "path", "content"),
        ))
        put(tool(
            "desktop_start",
            "Start the selected Linux desktop session.",
            JSONObject().put("distro", enumSchema("alpine", "ubuntu")),
            arrayOf("distro"),
        ))
        put(tool(
            "desktop_stop",
            "Stop the selected Linux desktop session.",
            JSONObject().put("distro", enumSchema("alpine", "ubuntu")),
            arrayOf("distro"),
        ))
    }

    private fun tool(
        name: String,
        description: String,
        properties: JSONObject,
        required: Array<String>,
    ): JSONObject = JSONObject()
        .put("name", name)
        .put("description", description)
        .put(
            "inputSchema",
            JSONObject()
                .put("type", "object")
                .put("properties", properties)
                .put("required", JSONArray(required)),
        )

    private fun stringSchema(description: String): JSONObject =
        JSONObject().put("type", "string").put("description", description)

    private fun integerSchema(description: String, minimum: Int, maximum: Int): JSONObject =
        JSONObject()
            .put("type", "integer")
            .put("description", description)
            .put("minimum", minimum)
            .put("maximum", maximum)

    private fun arraySchema(description: String): JSONObject =
        JSONObject()
            .put("type", "array")
            .put("description", description)
            .put("items", JSONObject().put("type", "string"))

    private fun enumSchema(vararg values: String): JSONObject =
        JSONObject().put("type", "string").put("enum", JSONArray(values))

    private fun success(id: Any?, result: JSONObject): JSONObject =
        JSONObject().put("jsonrpc", JSON_RPC_VERSION).put("id", id ?: JSONObject.NULL).put("result", result)

    private fun errorResponse(id: Any?, code: Int, message: String): JSONObject =
        JSONObject()
            .put("jsonrpc", JSON_RPC_VERSION)
            .put("id", id ?: JSONObject.NULL)
            .put("error", JSONObject().put("code", code).put("message", message))

    private fun toolError(message: String): JSONObject =
        JSONObject()
            .put("content", JSONArray().put(JSONObject().put("type", "text").put("text", message)))
            .put("isError", true)
}
