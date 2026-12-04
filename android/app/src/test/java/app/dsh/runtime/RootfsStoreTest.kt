package app.dsh.runtime

import java.io.ByteArrayOutputStream
import java.io.ByteArrayInputStream
import java.io.IOException
import java.net.URL
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.security.MessageDigest
import java.util.zip.GZIPOutputStream
import org.apache.commons.compress.archivers.tar.TarArchiveEntry
import org.apache.commons.compress.archivers.tar.TarArchiveOutputStream
import org.apache.commons.compress.archivers.tar.TarConstants
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Assume.assumeFalse
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class RootfsStoreTest {
    @get:Rule
    val temporary = TemporaryFolder()

@Test
    fun prepareAddsEntryForTheAppUidExactlyOnce() {
        val dir = temporary.newFolder("prepare").toPath()
        Files.createDirectory(dir.resolve("etc"))
        Files.write(dir.resolve("etc/passwd"), "root:x:0:0:root:/root:/bin/bash\n".toByteArray())
        val modes = mutableMapOf<Path, Int>()
        val uid = "10218"

        writeIdentity(dir, modes, uid)
        writeIdentity(dir, modes, uid)

        val lines = Files.readAllLines(dir.resolve("etc/passwd"))
        assertEquals("root must stay first", "root", lines.first().substringBefore(':'))
        assertEquals("exactly one entry for the app uid", 1, lines.count { it.split(':').getOrNull(2) == uid })
        assertTrue("rootfs entry must exist", Files.isRegularFile(dir.resolve("etc/group")))
    }

    @Test
    fun interpreterMatchesBothAbis() {
        assertEquals("/lib/ld-musl-aarch64.so.1", Distro.ALPINE.interpreter("arm64-v8a"))
        assertEquals("/lib/ld-musl-x86_64.so.1", Distro.ALPINE.interpreter("x86_64"))
        assertEquals("/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1", Distro.UBUNTU.interpreter("arm64-v8a"))
        assertEquals("/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2", Distro.UBUNTU.interpreter("x86_64"))
    }

    @Test
    fun rejectsTraversalInArchivePathsAndLinkTargets() {
        val badEntries = listOf(
            Entry("../outside"),
            Entry("safe/../../outside"),
            Entry("/outside"),
            Entry("etc/escape", TarConstants.LF_SYMLINK, "../../outside"),
            Entry("etc/escape", TarConstants.LF_SYMLINK, "alias/../../outside"),
            Entry("etc/escape", TarConstants.LF_LINK, "../outside"),
        )
        for ((index, bad) in badEntries.withIndex()) {
            val root = temporary.newFolder("extract-$index").toPath()
            rejects { extractRootfs(tar(bad).inputStream(), root) }
            assertFalse(Files.exists(root.resolve("etc/escape"), NOFOLLOW_LINKS))
            assertFalse(Files.exists(root.resolveSibling("outside"), NOFOLLOW_LINKS))
        }
    }

    @Test
    fun rejectsLinksUsedAsArchiveParentsInEitherOrder() {
        val link = Entry("alias", TarConstants.LF_SYMLINK, "data")
        val child = Entry("alias/unexpected")
        for ((index, entries) in listOf(arrayOf(link, child), arrayOf(child, link)).withIndex()) {
            val root = temporary.newFolder("conflict-$index").toPath()
            rejects { extractRootfs(tar(*entries).inputStream(), root) }
            assertFalse(Files.exists(root.resolve("data/unexpected"), NOFOLLOW_LINKS))
        }
    }

    @Test
    fun preservesPermissionBitsAndCopiesForwardHardLinks() {
        val root = temporary.newFolder().toPath()
        val modes = extractRootfs(
            tar(
                Entry("bin/copy", TarConstants.LF_LINK, "bin/second"),
                Entry("bin/second", TarConstants.LF_LINK, "bin/real"),
                Entry("bin/real", text = "payload", mode = 0x9ed),
            ).inputStream(),
            root,
        )
        val real = root.resolve("bin/real")
        val copy = root.resolve("bin/copy")
        assertEquals("payload", copy.toFile().readText())
        assertFalse(Files.isSameFile(real, copy))
        assertEquals(0x1ed, modes[real])
        assertEquals(modes[real], modes[copy])
    }

    @Test
    fun rewritesAbsoluteSymlinksRelativeToTheirParents() {
        assumeFalse(System.getProperty("os.name").startsWith("Windows", ignoreCase = true))
        val root = temporary.newFolder().toPath()
        extractRootfs(
            tar(
                Entry("usr/bin/real", text = "payload"),
                Entry("bin", TarConstants.LF_SYMLINK, "usr/bin"),
                Entry("etc/link", TarConstants.LF_SYMLINK, "/bin/real"),
            ).inputStream(),
            root,
        )
        assertEquals("../bin/real", Files.readSymbolicLink(root.resolve("etc/link")).toString())
        assertEquals("payload", root.resolve("etc/link").toFile().readText())
    }

    @Test
    fun checksumFailureAndAbortedStagingLeaveNoInstallationAndCanBeRetried() {
        val distro = Distro.UBUNTU
        val abi = "x86_64"
        val parent = temporary.newFolder()
        val archive = tar(
            Entry("bin/sh", text = "shell", mode = 0x1ed),
            Entry(distro.interpreter(abi).removePrefix("/"), text = "interpreter", mode = 0x1ed),
            Entry("etc/resolv.conf", text = "old resolver"),
        )
        val checksum = MessageDigest.getInstance("SHA-256").digest(archive).joinToString("") { "%02x".format(it) }
        var payload = byteArrayOf(1, 2, 3)
        var downloads = 0
        val modes = mutableMapOf<String, Int>()
        val store = RootfsStore(
            parent,
            abi,
            asset = { _, _ -> RootfsAsset(URL("https://example.invalid/rootfs.tar.gz"), checksum) },
            fetch = { _, destination ->
                downloads++
                Files.write(destination, payload)
            },
            chmod = { path, mode -> modes[path.fileName.toString()] = mode },
            uid = { 10218 },
        )

        rejects { store.install(distro) {} }
        assertFalse(store.installed(distro))
        assertFalse(store.root(distro).exists())
        assertFalse(parent.list()!!.any { it.endsWith(".stage") || it.endsWith(".part") })

        payload = archive
        rejects {
            store.install(distro) { message ->
                if (message.startsWith("Preparing ")) {
                    assertFalse(store.installed(distro))
                    assertFalse(store.root(distro).exists())
                    throw IOException("Interrupted after extraction")
                }
            }
        }
        assertFalse(parent.list()!!.any { it.endsWith(".stage") || it.endsWith(".part") })

        val root = store.install(distro) {}
        assertTrue(store.installed(distro))
        assertEquals("nameserver 127.0.0.1\n", root.resolve("etc/resolv.conf").readText())
        assertTrue(root.resolve("etc/apt/apt.conf.d/99dsh-runtime").readText().contains("--force-not-root"))
        assertTrue(root.resolve("dev/shm").isDirectory)
        assertEquals(0x3ff, modes["shm"])
        assertEquals(0x3ff, modes["tmp"])
        assertEquals(0x1c0, modes["root"])
        val downloadsAfterInstall = downloads
        assertEquals(root, store.install(distro) {})
        assertEquals(downloadsAfterInstall, downloads)
    }

    @Test
    fun installsFromBundledAssetWithoutCallingNetworkFetcher() {
        val distro = Distro.ALPINE
        val abi = "x86_64"
        val parent = temporary.newFolder()
        val archive = tar(
            Entry("bin/sh", text = "shell", mode = 0x1ed),
            Entry(distro.interpreter(abi).removePrefix("/"), text = "interpreter", mode = 0x1ed),
        )
        val checksum = MessageDigest.getInstance("SHA-256")
            .digest(archive)
            .joinToString("") { "%02x".format(it) }
        var networkCalls = 0
        val store = RootfsStore(
            parent,
            abi,
            asset = { _, _ -> RootfsAsset(null, checksum, "rootfs/alpine.tar") },
            assetStream = { path ->
                assertEquals("rootfs/alpine.tar", path)
                ByteArrayInputStream(archive)
            },
            uid = { 10218 },
            fetch = { _, _ ->
                networkCalls++
                throw AssertionError("bundled rootfs must not use the network")
            },
            chmod = { _, _ -> },
        )

        store.install(distro) {}

        assertTrue(store.installed(distro))
        assertEquals(0, networkCalls)
    }

    private data class Entry(
        val name: String,
        val type: Byte = TarConstants.LF_NORMAL,
        val target: String = "",
        val text: String = "",
        val mode: Int = 0x1a4,
    )

    private fun tar(vararg entries: Entry): ByteArray {
        val bytes = ByteArrayOutputStream()
        TarArchiveOutputStream(GZIPOutputStream(bytes)).use { tar ->
            for (spec in entries) {
                val body = spec.text.toByteArray()
                val entry = TarArchiveEntry(spec.name, spec.type, true)
                entry.linkName = spec.target
                entry.mode = spec.mode
                entry.size = body.size.toLong()
                tar.putArchiveEntry(entry)
                tar.write(body)
                tar.closeArchiveEntry()
            }
        }
        return bytes.toByteArray()
    }

    private fun rejects(block: () -> Unit) {
        try {
            block()
            fail("Expected IOException")
        } catch (_: IOException) {
            // Expected.
        }
    }
}
