package app.dsh.runtime

import android.content.Context
import android.os.Build
import android.os.Process
import android.system.ErrnoException
import android.system.Os
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.net.URL
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.InvalidPathException
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardOpenOption.CREATE
import java.nio.file.StandardOpenOption.CREATE_NEW
import java.nio.file.StandardOpenOption.TRUNCATE_EXISTING
import java.nio.file.StandardOpenOption.WRITE
import java.security.MessageDigest
import java.util.zip.GZIPInputStream
import javax.net.ssl.HttpsURLConnection
import org.apache.commons.compress.archivers.tar.TarArchiveInputStream
import org.apache.commons.compress.archivers.tar.TarConstants

enum class Distro(val label: String, internal val id: String) {
    ALPINE("Alpine stable", "alpine"),
    UBUNTU("Ubuntu 24.04", "ubuntu");

    fun interpreter(abi: String): String = when (this) {
        ALPINE -> "/lib/ld-musl-${alpineArch(abi)}.so.1"
        UBUNTU -> when (abi) {
            "arm64-v8a" -> "/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1"
            "x86_64" -> "/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"
            else -> throw IllegalArgumentException("Unsupported ABI: $abi")
        }
    }
}

class RootfsStore internal constructor(
    private val baseDir: File,
    val abi: String,
    private val asset: (Distro, String) -> RootfsAsset = ::rootfsAsset,
    private val fetch: (URL, Path) -> Unit = ::downloadRootfs,
    private val chmod: (Path, Int) -> Unit = ::chmodRootfs,
    private val assetStream: ((String) -> InputStream)? = null,
    // Injected so JVM tests can run without android.os.Process (not mocked there).
    private val uid: () -> Int = { Process.myUid() },
) {
    constructor(context: Context) : this(
        File(context.filesDir, "rootfs"),
        Build.SUPPORTED_ABIS.firstOrNull { it == "arm64-v8a" || it == "x86_64" }
            ?: throw IllegalStateException("No supported 64-bit ABI on this device"),
        asset = ::bundledRootfsAsset,
        assetStream = { path -> context.assets.open(path) },
    )

    private val identityChecked = java.util.Collections.synchronizedSet(mutableSetOf<String>())
    private val helperChecked = java.util.Collections.synchronizedSet(mutableSetOf<String>())

    fun root(distro: Distro): File = File(baseDir, distro.id)

    fun installed(distro: Distro): Boolean {
        val directory = root(distro).toPath()
        return Files.isDirectory(baseDir.toPath(), NOFOLLOW_LINKS) &&
            Files.isDirectory(directory, NOFOLLOW_LINKS) &&
            Files.isRegularFile(directory.resolve(INSTALLED_MARKER), NOFOLLOW_LINKS) &&
            hasEntrypoints(directory, distro)
    }

    // ★升级路径：已装好的 rootfs 不会再走 prepareRootfs，身份条目要单独补一次。
    // 每个 distro 每个进程只做一次（一次 readLines + 可能的追加）。
    fun ensureIdentity(distro: Distro) {
        if (!identityChecked.add(distro.id)) return
        val root = root(distro).toPath()
        if (!installed(distro)) return
        runCatching { writeIdentity(root, mutableMapOf(), uid().toString()) }
    }

    // ★把 pkg / dsh-exec 这类 shell 助手装进 rootfs（v0.1.22）。
    //
    // 每次启动都覆盖写：升级后的版本要能替换旧助手，而用户手改的副本本来
    // 也不该当成配置保留。写失败不抛（rootfs 正在被别的进程用时也不该让
    // 终端起不来），只尽力保证文件存在且可执行。
    fun ensureHelpers(distro: Distro, assets: android.content.res.AssetManager) {
        if (!helperChecked.add(distro.id)) return
        if (!installed(distro)) return
        val root = root(distro).toPath()
        runCatching {
            val bin = root.resolve("usr/local/bin")
            if (!Files.isDirectory(bin, NOFOLLOW_LINKS)) Files.createDirectories(bin)
            for (name in HELPER_SCRIPTS) {
                installHelper(root, assets, bin.resolve(name), name)
            }
            // ★dpkg 跑 postinst 时把 PATH 重置成 /usr/sbin:/usr/bin:/sbin:/bin，
            //   所以 /usr/local/bin 里的 shim 根本不会被找到（实测 openssh-client
            //   仍然报 "Only root may add a user or group"）。真正要换的是 /usr/sbin
            //   里的原件：备份成 <name>.real，把 shim 放到原位置。
            if (distro == Distro.UBUNTU) {
                for (name in listOf("adduser", "addgroup", "chgrp")) {
                    // adduser/addgroup live in /usr/sbin, chgrp in /usr/bin.
                    val dirName = if (name == "chgrp") "usr/bin" else "usr/sbin"
                    val real = root.resolve(dirName + "/" + name)
                    val backup = root.resolve(dirName + "/" + name + ".real")
                    // /usr/sbin/addgroup is a **symlink** to adduser on Ubuntu, so the
                    // check must follow neither links nor assume a regular file: move
                    // whatever is there (link included) and put a real file in place.
                    if (Files.exists(real, NOFOLLOW_LINKS) && !Files.exists(backup, NOFOLLOW_LINKS)) {
                        Files.move(real, backup)
                    }
                    if (Files.exists(backup, NOFOLLOW_LINKS)) installHelper(root, assets, real, name)
                }
            }
            // ★Termux 风格提示符（v0.1.25）。
            //   发行版自带的 /etc/profile 会拼出 dsh@localhost:~$ 这种长提示符，
            //   手机屏幕上占掉小半行，观感与 Termux 差得远。丢一个 profile.d
            //   片段覆盖 PS1；文件名用 00- 前缀保证先执行，后面若有人再设仍然生效。
            //   内容只在交互式 shell 里动手，且尊重 DSH_KEEP_PROMPT。
            val profileDir = root.resolve("etc/profile.d")
            if (Files.isDirectory(root.resolve("etc"), NOFOLLOW_LINKS)) {
                if (!Files.isDirectory(profileDir, NOFOLLOW_LINKS)) Files.createDirectories(profileDir)
                installHelper(root, assets, profileDir.resolve("00-dsh-prompt.sh"), "prompt")
            }
            // ★Termux 风格提示符（v0.1.25），必须写到 ~/.bashrc 末尾。
            //
            //   只放 /etc/profile.d 是不够的：Debian/Ubuntu 的 /root/.bashrc 在
            //   53 行左右**又设一遍** PS1（\u@\h:\w\$），把 profile.d 里的
            //   覆盖冲掉 —— 实测改完仍显示 dsh@localhost:~$。.bashrc 是登录交互
            //   shell 最后执行的，追加在末尾才是真正生效的位置。
            //   用成对标记包住，重装时整块替换而不是重复追加。
            runCatching {
                val bashrc = root.resolve("root/.bashrc")
                val marker = "# >>> dsh prompt >>>"
                val tail = "# <<< dsh prompt <<<"
                // Files.readString/writeString 是 Java 11 API，minSdk 上不可用（编译期直接
                // Unresolved reference），改走 readAllBytes + newOutputStream。
                val current = if (Files.exists(bashrc, NOFOLLOW_LINKS))
                    String(Files.readAllBytes(bashrc), Charsets.UTF_8) else ""
                var base = current
                if (base.contains(marker) && base.contains(tail)) {
                    base = base.substring(0, base.indexOf(marker)) +
                        base.substring(base.indexOf(tail) + tail.length).trimStart('\n')
                }
                if (base.isNotEmpty() && !base.endsWith("\n")) base += "\n"
                val block = listOf(
                    marker,
                    "if [ -z \"\${DSH_KEEP_PROMPT:-}\" ]; then",
                    "    PS1='\\[\\e[0;32m\\]\\w\\[\\e[0m\\] \\[\\e[0;97m\\]\$\\[\\e[0m\\] '",
                    "fi",
                    tail,
                    "",
                ).joinToString("\n")
                Files.newOutputStream(bashrc, CREATE, WRITE, TRUNCATE_EXISTING).use {
                    it.write((base + block).toByteArray(Charsets.UTF_8))
                }
            }
            Files.createDirectories(root.resolve("var/lib/dsh/bridge"))
        }
    }

    private fun installHelper(
        root: Path, assets: android.content.res.AssetManager, path: Path, name: String,
    ) {
        assets.open("shell/" + name).use { src ->
            Files.newOutputStream(path, CREATE, WRITE, TRUNCATE_EXISTING).use { src.copyTo(it) }
        }
        Os.chmod(path.toString(), 0x1ed) // 0755
    }
    fun install(distro: Distro, progress: (String) -> Unit): File = synchronized(INSTALL_MUTEX) {
        val base = baseDir.toPath()
        Files.createDirectories(base)
        if (!Files.isDirectory(base, NOFOLLOW_LINKS)) throw IOException("Invalid rootfs store: $base")

        val lockPath = base.resolve(".${distro.id}.lock")
        FileChannel.open(lockPath, CREATE, WRITE, NOFOLLOW_LINKS).use { channel ->
            channel.lock().use { installLocked(distro, progress) }
        }
    }

    private fun installLocked(distro: Distro, progress: (String) -> Unit): File {
        val destination = root(distro)
        val finalPath = destination.toPath()
        if (installed(distro)) return destination
        if (Files.exists(finalPath, NOFOLLOW_LINKS)) {
            throw IOException("Existing rootfs is incomplete: $destination")
        }

        val stage = finalPath.resolveSibling(".${distro.id}.stage")
        val archive = finalPath.resolveSibling(".${distro.id}.tar.gz.part")
        deleteStage(stage)

        try {
            fetchVerified(asset(distro, abi), archive, distro.label, progress)
            progress("Extracting ${distro.label}")
            Files.createDirectory(stage)
            val modes = Files.newInputStream(archive).use { extractRootfs(it, stage) }
            Files.delete(archive)

            progress("Preparing ${distro.label}")
            prepareRootfs(stage, distro, modes, uid().toString())
            if (!hasEntrypoints(stage, distro)) {
                throw IOException("Rootfs is missing /bin/sh or ${distro.interpreter(abi)}")
            }
            Files.write(stage.resolve(INSTALLED_MARKER), byteArrayOf(), CREATE_NEW, WRITE)
            for ((path, mode) in modes.entries.sortedByDescending { it.key.nameCount }) {
                chmod(path, mode)
            }
            Files.move(stage, finalPath, ATOMIC_MOVE)
            return destination
        } catch (failure: Exception) {
            runCatching { deleteStage(stage) }.exceptionOrNull()?.let(failure::addSuppressed)
            runCatching { Files.deleteIfExists(archive) }.exceptionOrNull()?.let(failure::addSuppressed)
            throw failure
        }
    }

    private fun hasEntrypoints(directory: Path, distro: Distro): Boolean {
        return try {
            val realRoot = directory.toRealPath()
            listOf("bin/sh", distro.interpreter(abi).removePrefix("/")).all { name ->
                val entry = directory.resolve(name).toRealPath()
                entry.startsWith(realRoot) && Files.isRegularFile(entry, NOFOLLOW_LINKS)
            }
        } catch (_: IOException) {
            false
        }
    }

    private fun fetchVerified(
        source: RootfsAsset,
        archive: Path,
        label: String,
        progress: (String) -> Unit,
    ) {
        source.assetPath?.let { path ->
            Files.deleteIfExists(archive)
            progress("Loading bundled $label")
            val open = assetStream ?: throw IOException("Bundled rootfs asset is unavailable: $path")
            open(path).use { input ->
                Files.newOutputStream(archive, CREATE_NEW, WRITE).use { output ->
                    input.copyTo(output)
                }
            }
            progress("Verifying $label")
            if (sha256(archive) != source.sha256) {
                throw IOException("Bundled rootfs checksum mismatch: $path")
            }
            return
        }
        if (Files.isRegularFile(archive, NOFOLLOW_LINKS)) {
            progress("Checking cached $label")
            if (sha256(archive) == source.sha256) return
        }
        for (attempt in 1..DOWNLOAD_ATTEMPTS) {
            Files.deleteIfExists(archive)
            progress("Downloading $label ($attempt/$DOWNLOAD_ATTEMPTS)")
            try {
                fetch(source.url ?: throw IOException("Rootfs URL is missing for $label"), archive)
                progress("Verifying $label")
                if (sha256(archive) != source.sha256) {
                    throw IOException("SHA-256 mismatch for ${source.url}")
                }
                return
            } catch (failure: IOException) {
                if (attempt == DOWNLOAD_ATTEMPTS) throw failure
            }
        }
    }

    private fun deleteStage(path: Path) {
        if (Files.isDirectory(path, NOFOLLOW_LINKS)) {
            chmod(path, MODE_PRIVATE)
            Files.newDirectoryStream(path).use { children -> children.forEach(::deleteStage) }
        }
        Files.deleteIfExists(path)
    }

    private companion object {
        const val INSTALLED_MARKER = ".dsh-installed"
        const val DOWNLOAD_ATTEMPTS = 3
        val INSTALL_MUTEX = Any()
    }
}

internal data class RootfsAsset(
    val url: URL?,
    val sha256: String,
    val assetPath: String? = null,
)

private fun alpineArch(abi: String): String = when (abi) {
    "arm64-v8a" -> "aarch64"
    "x86_64" -> "x86_64"
    else -> throw IllegalArgumentException("Unsupported ABI: $abi")
}

private fun rootfsAsset(distro: Distro, abi: String): RootfsAsset = when (distro) {
    Distro.ALPINE -> {
        val arch = alpineArch(abi)
        // Pins from each release asset's official .sha256 file.
        val url = "https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/$arch/alpine-minirootfs-3.24.4-$arch.tar.gz"
        val hash = when (arch) {
            "aarch64" -> "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de"
            else -> "cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012"
        }
        RootfsAsset(URL(url), hash)
    }
    Distro.UBUNTU -> {
        // Pins from Ubuntu Base 24.04 release/SHA256SUMS.
        val (arch, hash) = when (abi) {
            "arm64-v8a" -> "arm64" to "a91d5a93010193712d346d761372b7c9db6dfcf093893161c64ca107f05914f2"
            "x86_64" -> "amd64" to "e77b6f10c2590cef872b33ee9f635a0e3fd1f57fb074c0e52b5c7f56147a0c86"
            else -> throw IllegalArgumentException("Unsupported ABI: $abi")
        }
        val url = "https://cdimage.ubuntu.com/ubuntu-base/releases/24.04/release/ubuntu-base-24.04.5-base-$arch.tar.gz"
        RootfsAsset(URL(url), hash)
    }
}

private fun bundledRootfsAsset(distro: Distro, abi: String): RootfsAsset {
    val hash = when (abi to distro) {
        "arm64-v8a" to Distro.ALPINE ->
            "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de"
        "x86_64" to Distro.ALPINE ->
            "cdaa38cb8de3537967ee5b6c9b6cd00cc962da2b018e6eea48696bb274923012"
        "arm64-v8a" to Distro.UBUNTU ->
            "a91d5a93010193712d346d761372b7c9db6dfcf093893161c64ca107f05914f2"
        "x86_64" to Distro.UBUNTU ->
            "e77b6f10c2590cef872b33ee9f635a0e3fd1f57fb074c0e52b5c7f56147a0c86"
        else -> throw IllegalArgumentException("Unsupported ABI: $abi")
    }
    return RootfsAsset(
        url = null,
        sha256 = hash,
        assetPath = "rootfs/$abi/${distro.id}.tar",
    )
}

private fun downloadRootfs(url: URL, destination: Path) {
    if (url.protocol != "https") throw IOException("Rootfs downloads require HTTPS")
    val connection = url.openConnection() as HttpsURLConnection
    try {
        connection.connectTimeout = 15_000
        connection.readTimeout = 30_000
        connection.instanceFollowRedirects = false
        val status = connection.responseCode
        if (status != 200) throw IOException("HTTP $status for $url")
        connection.inputStream.use { input ->
            Files.newOutputStream(destination, CREATE_NEW, WRITE).use { output ->
                var total = 0L
                val buffer = ByteArray(64 * 1024)
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    total += count
                    if (total > 128L * 1024 * 1024) throw IOException("Rootfs archive is too large")
                    output.write(buffer, 0, count)
                }
            }
        }
    } finally {
        connection.disconnect()
    }
}

private fun sha256(path: Path): String {
    val hash = MessageDigest.getInstance("SHA-256")
    Files.newInputStream(path).use { input ->
        val buffer = ByteArray(64 * 1024)
        while (true) {
            val count = input.read(buffer)
            if (count < 0) break
            hash.update(buffer, 0, count)
        }
    }
    return hash.digest().joinToString("") { "%02x".format(it) }
}

private const val MODE_MASK = 0x3ff // 01777, including the sticky bit
private const val MODE_DIRECTORY = 0x1ed // 0755
private const val MODE_PRIVATE = 0x1c0 // 0700
private const val MODE_CONFIG = 0x1a4 // 0644

internal fun extractRootfs(archive: InputStream, root: Path): MutableMap<Path, Int> {
    val modes = mutableMapOf<Path, Int>()
    val entries = mutableSetOf<Path>()
    val symlinks = mutableMapOf<Path, String>()
    val hardLinks = mutableMapOf<Path, Path>()
    TarArchiveInputStream(GZIPInputStream(archive.buffered())).use { tar ->
        while (true) {
            val entry = tar.nextEntry ?: break
            val path = archivePath(root, entry.name)
            if (!entry.isCheckSumOK || entry.isSparse || !entries.add(path)) {
                throw IOException("Invalid or duplicate tar entry: ${entry.name}")
            }
            if (path == root && entry.linkFlag != TarConstants.LF_DIR) {
                throw IOException("Archive root must be a directory")
            }
            val mode = entry.mode and MODE_MASK
            if (path != root) ensureDirectory(root, path.parent, modes)
            when (entry.linkFlag) {
                TarConstants.LF_DIR -> {
                    ensureDirectory(root, path, modes)
                    modes[path] = mode
                }
                TarConstants.LF_NORMAL, TarConstants.LF_OLDNORM -> {
                    Files.newOutputStream(path, CREATE_NEW, WRITE).use { tar.copyTo(it) }
                    modes[path] = mode
                }
                TarConstants.LF_SYMLINK -> symlinks[path] = symlinkTarget(root, path, entry.linkName)
                TarConstants.LF_LINK -> hardLinks[path] = archivePath(root, entry.linkName)
                else -> throw IOException("Unsupported tar entry: ${entry.name}")
            }
        }
    }

    // No archive-created symlink may participate in a write or hard-link source lookup.
    for ((path, target) in hardLinks) {
        var source = target
        val visited = mutableSetOf(path)
        while (source in hardLinks) {
            if (!visited.add(source)) throw IOException("Cyclic tar hard link: $path")
            source = hardLinks.getValue(source)
        }
        val mode = modes[source]
        if (mode == null || !Files.isRegularFile(source, NOFOLLOW_LINKS)) {
            throw IOException("Tar hard link has no regular file target: $path")
        }
        Files.copy(source, path)
        modes[path] = mode
    }
    for ((path, target) in symlinks) {
        Files.createSymbolicLink(path, root.fileSystem.getPath(target))
    }
    return modes
}

private fun archivePath(root: Path, name: String): Path {
    val parts = tarParts(name)
    if (name.startsWith('/') || ".." in parts) throw IOException("Unsafe tar path: $name")
    return try {
        root.resolve(parts.joinToString("/")).also {
            if (!it.startsWith(root)) throw IOException("Unsafe tar path: $name")
        }
    } catch (failure: InvalidPathException) {
        throw IOException("Invalid tar path: $name", failure)
    }
}

private fun symlinkTarget(root: Path, link: Path, target: String): String {
    val parts = tarParts(target)
    val depth = link.parent.nameCount - root.nameCount
    val parents = parts.takeWhile { it == ".." }.size
    // An embedded ".." could run after traversing another symlink, at a different depth.
    if (parts.drop(parents).contains("..") || parents > if (target.startsWith('/')) 0 else depth) {
        throw IOException("Unsafe tar symlink: $link -> $target")
    }
    val relative = if (target.startsWith('/')) List(depth) { ".." } + parts else parts
    return relative.joinToString("/").ifEmpty { "." }
}

private fun tarParts(name: String): List<String> {
    if (name.isEmpty() || name.length > 4096 || '\\' in name || '\u0000' in name ||
        (name.length >= 2 && name[0].isLetter() && name[1] == ':')
    ) {
        throw IOException("Invalid tar path: $name")
    }
    return name.split('/').filter { it.isNotEmpty() && it != "." }.also {
        if (it.size > 128) throw IOException("Tar path is too deep: $name")
    }
}

private fun ensureDirectory(root: Path, path: Path, modes: MutableMap<Path, Int>) {
    if (path != root) ensureDirectory(root, path.parent, modes)
    if (!Files.isDirectory(path, NOFOLLOW_LINKS)) Files.createDirectory(path)
    modes.putIfAbsent(path, MODE_DIRECTORY)
}

private fun prepareRootfs(root: Path, distro: Distro, modes: MutableMap<Path, Int>, uid: String) {
    for ((name, mode) in listOf("dev/shm" to MODE_MASK, "tmp" to MODE_MASK, "root" to MODE_PRIVATE)) {
        val path = root.resolve(name)
        ensureDirectory(root, path, modes)
        modes[path] = mode
    }

    fun writeConfig(name: String, content: String) {
        val path = root.resolve(name)
        ensureDirectory(root, path.parent, modes)
        if (Files.isDirectory(path, NOFOLLOW_LINKS)) throw IOException("Config is a directory: $path")
        Files.deleteIfExists(path)
        Files.write(path, content.toByteArray(Charsets.UTF_8), CREATE_NEW, WRITE)
        modes[path] = MODE_CONFIG
    }

    writeConfig("etc/resolv.conf", "nameserver 127.0.0.1\n")
    if (distro == Distro.UBUNTU) {
        // Files belong to the Android app UID. Avoid switching to _apt or requiring real root.
        writeConfig(
            "etc/apt/apt.conf.d/99dsh-runtime",
            "APT::Sandbox::User \"\";\nAcquire::ForceIPv4 \"true\";\nDPkg::Options {\"--force-not-root\";};\n",
        )
    }
    writeIdentity(root, modes, uid)
}

// ★给 guest 补上「当前 uid 是谁」的身份条目（v0.1.22，模拟器 2026-12-05 取证）。
//
// 症状：切到 Ubuntu 后提示符是 `I have no name!@localhost:~$`，开屏刷 5 条
//   `/usr/bin/groups: cannot find name for group ID 10218/3003/9997/20218/50218`，
//   `whoami` 直接报 cannot find name for user ID 10218。
//
// 原因：guest 进程以 Android 应用 UID（10xxx）运行，而 rootfs 的 /etc/passwd
//   里只有 root 与系统账号。bash 取不到用户名就退化成 "I have no name!"，
//   groups/whoami 跟着报错，装包脚本里任何 `id -u`/`getent` 判断也会失真。
//
// 修法：把当前 uid/gid 的条目**追加**到 passwd/group 末尾（root 仍是第一条，
//   避免影响 uid 0 的匹配）。名字沿用 GuestRuntime.env 里的 USER=dsh。
//
// 幂等：已经存在同 uid 的条目就不再追加 —— 升级后的版本会对既有 rootfs
//   再跑一次 prepareRootfs。
internal fun writeIdentity(root: Path, modes: MutableMap<Path, Int>, uid: String) {
    // The app UID is also its primary GID on Android, so one value serves both files.
    val gid = uid
    appendIdentity(root, "etc/passwd", modes, "dsh:x:" + uid + ":" + gid + ":DSH runtime:/root:/bin/bash", uid)
    appendIdentity(root, "etc/group", modes, "dsh:x:" + gid + ":", gid)
}

private fun appendIdentity(
    root: Path,
    name: String,
    modes: MutableMap<Path, Int>,
    entry: String,
    id: String,
) {
    val path = root.resolve(name)
    val current = if (Files.isRegularFile(path, NOFOLLOW_LINKS)) {
        Files.readAllLines(path, Charsets.UTF_8)
    } else {
        emptyList()
    }
    if (current.any { it.split(':').getOrNull(2) == id }) return
    ensureDirectory(root, path.parent, modes)
    val lines = if (current.isEmpty()) listOf(entry) else current + entry
    Files.deleteIfExists(path)
    Files.write(path, (lines.joinToString("\n") + "\n").toByteArray(Charsets.UTF_8), CREATE_NEW, WRITE)
    modes[path] = MODE_CONFIG
}

private fun chmodRootfs(path: Path, mode: Int) {
    try {
        Os.chmod(path.toString(), mode)
    } catch (failure: ErrnoException) {
        throw IOException("Cannot chmod $path", failure)
    }
}
internal val HELPER_SCRIPTS = listOf("pkg", "dsh-exec", "adduser", "addgroup", "chgrp")
