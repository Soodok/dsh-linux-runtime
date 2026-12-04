package app.dsh.runtime

import java.nio.file.Files
import java.nio.file.Path
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test

class McpToolsTest {
    @Test
    fun filesystemReadAndWriteUseGuestRootfsBoundary() {
        val root = Files.createTempDirectory("mcp-tools-root")
        Files.createDirectories(root.resolve("root"))

        McpTools.writeGuestFile(root, "/root/hello.txt", "hello", 0b110100100)

        assertEquals("hello", McpTools.readGuestFile(root, "/root/hello.txt", 64).text)
    }

    @Test
    fun filesystemPathsRejectTraversal() {
        val root = Files.createTempDirectory("mcp-tools-root")
        Files.createDirectories(root.resolve("root"))

        // Assert the specific rejection, not merely "something failed": a missing file would
        // also fail and would hide a broken boundary check.
        val traversal = captureFailure { McpTools.readGuestFile(root, "/root/../etc/passwd", 64) }
        assertTrue(
            "unexpected: $traversal",
            traversal.contains("escapes root") || traversal.contains("Invalid guest path"),
        )
        val driveLetter = captureFailure { McpTools.readGuestFile(root, "C:\\Windows\\win.ini", 64) }
        assertTrue("unexpected: $driveLetter", driveLetter.contains("Invalid guest path"))
    }

    @Test
    fun filesystemPathsRejectSymlinkEscape() {
        val root = Files.createTempDirectory("mcp-tools-root")
        Files.createDirectories(root.resolve("root"))
        // Windows developer hosts usually cannot create symlinks; this case is covered on Linux.
        assumeTrue(runCatching {
            Files.createSymbolicLink(root.resolve("escape"), Path.of("/"))
        }.isSuccess)

        val symlink = captureFailure { McpTools.readGuestFile(root, "/escape/etc/passwd", 64) }
        assertTrue("unexpected: $symlink", symlink.contains("escapes root"))
    }

    @Test
    fun terminalCommandsMustBeGuestAbsolutePath() {
        val hostShaped = captureFailure { McpTools.requireGuestCommand("c:/program files/git/usr/bin/sh") }
        assertTrue("unexpected: $hostShaped", hostShaped.contains("absolute path"))
        val relative = captureFailure { McpTools.requireGuestCommand("bin/sh") }
        assertTrue("unexpected: $relative", relative.contains("absolute path"))
        val backslashes = captureFailure { McpTools.requireGuestCommand("/root\\sh") }
        assertTrue("unexpected: $backslashes", backslashes.contains("'/' separators"))

        McpTools.requireGuestCommand("/bin/sh")
        McpTools.requireGuestCommand("/usr/bin/env")
    }

    @Test
    fun preloadFailureExplainsHostPathMismatch() {
        val plain = McpTools.describeFailure("LOADER: preload FAIL\n", "/bin/sh")
        assertTrue(plain.contains("preload FAIL"))

        val hinted = McpTools.describeFailure("LOADER: preload FAIL\n", "c:/tools/sh")
        assertTrue("missing hint: $hinted", hinted.contains("[hint]"))
        assertTrue("missing path: $hinted", hinted.contains("c:/tools/sh"))
    }

    @Test
    fun guestPathReturnsTheResolvedTargetForExistingFiles() {
        val root = Files.createTempDirectory("mcp-tools-root")
        Files.createDirectories(root.resolve("root"))
        McpTools.writeGuestFile(root, "/root/link-target.txt", "x", 0b110100100)
        val resolved = GuestPath.resolve(root, "/root/link-target.txt")
        assertEquals(root.toRealPath().resolve("root/link-target.txt"), resolved)
    }

    @Test
    fun outputIsLimitedPerStreamAndReportsTruncation() {
        val output = McpTools.limitOutput("a".repeat(64 * 1024 + 10))

        assertEquals(64 * 1024, output.text.length)
        assertTrue(output.truncated)
    }

    @Test
    fun terminalArgumentsAreKeptAsSeparateGuestArguments() {
        val request = JSONObject("""{
            "distro":"alpine",
            "command":"/bin/echo",
            "args":["hello world", "$(touch /host-file)"]
        }""")

        assertEquals(
            listOf("/bin/echo", "hello world", "$(touch /host-file)"),
            McpTools.terminalArguments(request),
        )
        assertFalse(McpTools.terminalArguments(request).joinToString(" ").contains(";"))
    }

    private fun captureFailure(block: () -> Unit): String = try {
        block()
        throw AssertionError("expected the call to fail")
    } catch (failure: Throwable) {
        if (failure is AssertionError && failure.message == "expected the call to fail") throw failure
        failure.message ?: failure.javaClass.simpleName
    }
}
