package app.dsh.runtime

import java.net.HttpURLConnection
import java.net.URL
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class McpServerTest {
    @Test
    fun validBearerRequestReturnsJsonRpcResponse() {
        val server = McpServer(
            "127.0.0.1",
            0,
            "secret",
            McpProtocolHandler { McpProtocol.dispatch(it) },
        )
        server.start()
        try {
            val response = post(
                server.localPort,
                "secret",
                """{"jsonrpc":"2.0","id":1,"method":"ping","params":{}}""",
            )
            assertEquals(200, response.code)
            assertEquals("2.0", JSONObject(response.body).getString("jsonrpc"))
        } finally {
            server.close()
        }
    }

    @Test
    fun invalidTokenReturnsUnauthorized() {
        val server = McpServer(
            "127.0.0.1",
            0,
            "secret",
            McpProtocolHandler { McpProtocol.dispatch(it) },
        )
        server.start()
        try {
            val response = post(
                server.localPort,
                "wrong",
                """{"jsonrpc":"2.0","id":1,"method":"ping","params":{}}""",
            )
            assertEquals(401, response.code)
        } finally {
            server.close()
        }
    }

    @Test
    fun notificationReturnsAcceptedWithoutBody() {
        val server = McpServer(
            "127.0.0.1",
            0,
            "secret",
            McpProtocolHandler { McpProtocol.dispatch(it) },
        )
        server.start()
        try {
            val response = post(
                server.localPort,
                "secret",
                """{"jsonrpc":"2.0","method":"notifications/initialized"}""",
            )
            assertEquals(202, response.code)
            assertTrue(response.body.isEmpty())
        } finally {
            server.close()
        }
    }

    private fun post(port: Int, token: String, body: String): HttpResponse {
        val connection = URL("http://127.0.0.1:$port/mcp").openConnection() as HttpURLConnection
        connection.requestMethod = "POST"
        connection.doOutput = true
        connection.setRequestProperty("Authorization", "Bearer $token")
        connection.setRequestProperty("Content-Type", "application/json")
        connection.setRequestProperty("Accept", "application/json")
        connection.outputStream.use { it.write(body.toByteArray(Charsets.UTF_8)) }
        val code = connection.responseCode
        val stream = if (code >= 400) connection.errorStream else connection.inputStream
        val text = stream?.bufferedReader()?.use { it.readText() } ?: ""
        connection.disconnect()
        return HttpResponse(code, text)
    }

    private data class HttpResponse(val code: Int, val body: String)
}
