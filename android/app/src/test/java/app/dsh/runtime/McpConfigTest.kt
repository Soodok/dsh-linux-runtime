package app.dsh.runtime

import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class McpConfigTest {
    @Test
    fun defaultConfigBindsLoopbackAndUsesDefaultPort() {
        val config = McpConfig.default()

        assertEquals("127.0.0.1", config.bindAddress)
        assertEquals(8765, config.port)
        assertFalse(config.lan)
    }

    @Test
    fun tokenIsUrlSafeAndHasAtLeast256Bits() {
        val first = McpToken.generate()
        val second = McpToken.generate()

        assertNotEquals(first, second)
        assertEquals(43, first.length)
        assertTrue(first.matches(Regex("[A-Za-z0-9_-]+")))
        assertTrue(McpToken.matches(first, first))
        assertFalse(McpToken.matches(first, second))
    }

    @Test
    fun portValidationRejectsPortsOutsideUserRange() {
        McpConfig.validatePort(1024)
        McpConfig.validatePort(65535)
        assertThrows<IllegalArgumentException> { McpConfig.validatePort(1023) }
        assertThrows<IllegalArgumentException> { McpConfig.validatePort(65536) }
    }

    @Test
    fun guestPathRejectsTraversalAndHostEscape() {
        val root = Files.createTempDirectory("mcp-root-")

        assertEquals(root.resolve("root/file.txt"), GuestPath.resolve(root, "/root/file.txt"))
        assertThrows<IllegalArgumentException> {
            GuestPath.resolve(root, "/root/../etc/passwd")
        }
        assertThrows<IllegalArgumentException> {
            GuestPath.resolve(root, "C:\\Windows\\system32")
        }
    }

    private inline fun <reified T : Throwable> assertThrows(block: () -> Unit) {
        try {
            block()
        } catch (failure: Throwable) {
            if (failure is T) return
            throw failure
        }
        throw AssertionError("Expected ${T::class.java.name}")
    }
}
