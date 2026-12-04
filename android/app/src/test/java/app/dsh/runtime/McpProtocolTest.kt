package app.dsh.runtime

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class McpProtocolTest {
    @Test
    fun initializeReturnsServerInfoAndCapabilities() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}"""
        ) ?: error("initialize must return a response")

        assertEquals(1, response.getInt("id"))
        assertEquals("2.0", response.getString("jsonrpc"))
        assertEquals(
            "dsh-linux-runtime",
            response.getJSONObject("result").getJSONObject("serverInfo").getString("name"),
        )
    }

    @Test
    fun toolsListContainsTheSixRuntimeTools() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":"tools","method":"tools/list","params":{}}"""
        ) ?: error("tools/list must return a response")

        val tools = response.getJSONObject("result").getJSONArray("tools")
        assertEquals(6, tools.length())
        assertTrue((0 until tools.length()).all {
            tools.getJSONObject(it).has("name")
        })
    }

    @Test
    fun everyToolExposesADeclarativeJsonSchema() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":"schema","method":"tools/list","params":{}}"""
        ) ?: error("tools/list must return a response")

        val tools = response.getJSONObject("result").getJSONArray("tools")
        for (index in 0 until tools.length()) {
            val definition = tools.getJSONObject(index)
            val schema = definition.getJSONObject("inputSchema")
            assertEquals("object", schema.getString("type"))
            val properties = schema.getJSONObject("properties")
            val required = schema.getJSONArray("required")
            // A property value must itself be a schema object, never the literal "object",
            // otherwise strict clients reject the whole tools/list response.
            for (key in properties.keys()) {
                val property = properties.get(key)
                assertTrue("$key must be an object schema", property is JSONObject)
                assertTrue(
                    "$key must declare a type",
                    (property as JSONObject).has("type"),
                )
            }
            for (i in 0 until required.length()) {
                assertTrue(
                    "required entries must exist in properties",
                    properties.has(required.getString(i)),
                )
            }
        }
    }

    @Test
    fun nonObjectParamsOrArgumentsReturnInvalidParams() {
        val badParams = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":21,"method":"tools/list","params":[]}"""
        ) ?: error("invalid params must return a response")
        assertEquals(-32602, badParams.getJSONObject("error").getInt("code"))

        val badArguments = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"runtime_info","arguments":"nope"}}"""
        ) ?: error("invalid arguments must return a response")
        assertEquals(-32602, badArguments.getJSONObject("error").getInt("code"))
    }

    @Test
    fun unknownMethodReturnsJsonRpcMethodNotFound() {
        val response = McpProtocol.dispatch(
            """{"jsonrpc":"2.0","id":9,"method":"missing","params":{}}"""
        ) ?: error("unknown method must return a response")

        assertEquals(-32601, response.getJSONObject("error").getInt("code"))
    }

    @Test
    fun notificationProducesNoResponse() {
        assertNull(
            McpProtocol.dispatch(
                """{"jsonrpc":"2.0","method":"notifications/initialized","params":{}}"""
            ),
        )
    }
}
