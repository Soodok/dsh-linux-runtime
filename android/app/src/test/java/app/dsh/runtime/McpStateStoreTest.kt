package app.dsh.runtime

import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Test

class McpStateStoreTest {
    @Test
    fun stoppingClearsEnabledAndRunningState() {
        val store = McpStateStore(MemoryMcpPreferences())
        store.save(McpServiceState(enabled = true, running = true, lan = false, port = 8765, token = "secret"))

        store.markStopped()

        val state = store.load()
        assertFalse(state.enabled)
        assertFalse(state.running)
        assertEquals("secret", state.token)
    }

    private class MemoryMcpPreferences : McpPreferences {
        private val values = mutableMapOf<String, Any?>()

        override fun getBoolean(key: String, default: Boolean) = values[key] as? Boolean ?: default
        override fun getInt(key: String, default: Int) = values[key] as? Int ?: default
        override fun getLong(key: String, default: Long) = values[key] as? Long ?: default
        override fun getString(key: String, default: String?) = values[key] as? String ?: default
        override fun putBoolean(key: String, value: Boolean) { values[key] = value }
        override fun putInt(key: String, value: Int) { values[key] = value }
        override fun putLong(key: String, value: Long) { values[key] = value }
        override fun putString(key: String, value: String) { values[key] = value }
    }
}
