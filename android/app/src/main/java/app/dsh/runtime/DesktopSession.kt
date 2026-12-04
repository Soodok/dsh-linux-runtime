package app.dsh.runtime

import android.content.Context
import java.io.File
import java.security.SecureRandom
import java.util.concurrent.TimeUnit

class DesktopSession(
    private val context: Context,
    private val runtime: GuestRuntime,
    private val distro: Distro,
) : AutoCloseable {
    private val base = File(runtime.home(distro), ".dsh-desktop")
    private val guestBase = "/root/.dsh-desktop"
    private val compatibility = mapOf("LD_PRELOAD" to "$guestBase/desktop-compat.so")
    private val children = mutableListOf<Process>()
    val frame = File(base, "frame.bin")
    val input = File(base, "input.bin")

    fun start(progress: (String) -> Unit) {
        check(base.mkdirs() || base.isDirectory)
        val root = runtime.store.root(distro)
        for (name in listOf("tmp/.X11-unix", "var/lib/xkb")) File(root, name).mkdirs()
        val display = runtime.display(distro)
        val components = listOf("x11frsrv", "inputd", "desktop-compat.so")
        if (!File(base, "build-v4").isFile || components.any { !File(base, it).isFile }) {
            prepare(progress)
        }
        File(root, "tmp/.X${display.drop(1)}-lock").delete()
        File(root, "tmp/.X11-unix/X${display.drop(1)}").delete()
        frame.delete()
        input.delete()
        val cookie = ByteArray(16).also(SecureRandom()::nextBytes).joinToString("") { "%02x".format(it) }
        File(base, "Xauthority").writeBytes(byteArrayOf())
        checkCommand("/usr/bin/xauth", listOf("add", display, ".", cookie), progress)
        try {
            progress("Starting X11 display")
            val server = launch(
                "/usr/bin/Xvfb",
                listOf(display, "-screen", "0", "1024x640x24", "-nolisten", "tcp",
                    "-auth", "$guestBase/Xauthority"),
                "xvfb", compatibility,
            )
            await("X11 socket", server, File(base, "xvfb.log")) {
                File(root, "tmp/.X11-unix/X${display.drop(1)}").exists()
            }
            val manager = launch("/usr/bin/jwm", listOf("-f", "$guestBase/jwmrc"), "jwm", compatibility)
            val terminal = launch("/usr/bin/xterm", listOf("-title", "DSH Linux", "-fa", "monospace",
                "-fs", "13", "-geometry", "78x24+42+40", "-e", "/bin/sh", "-l"), "xterm", compatibility)
            val frames = launch("$guestBase/x11frsrv", listOf("$guestBase/frame.bin", "0", "0", "24"), "frames")
            val pointer = launch("$guestBase/inputd", listOf("$guestBase/input.bin", "4"), "input")
            await("desktop frame", frames, File(base, "frames.log")) { frame.length() > 64 }
            await("desktop input", pointer, File(base, "input.log")) { input.length() >= 4128 }
            check(manager.isAlive) { File(base, "jwm.log").diagnostic("Window manager exited") }
            check(terminal.isAlive) { File(base, "xterm.log").diagnostic("xterm exited") }
        } catch (failure: Exception) {
            close()
            throw failure
        }
    }

    private fun prepare(progress: (String) -> Unit) {
        progress("Installing desktop packages")
        if (distro == Distro.ALPINE) {
            val apk = if (File(runtime.store.root(distro), "sbin/apk").exists()) "/sbin/apk" else "/usr/sbin/apk"
            val packages = listOf(
                "xvfb", "xauth", "xterm", "jwm", "font-dejavu", "font-misc-misc",
                "gcc", "musl-dev", "libx11-dev", "libxext-dev", "libxtst-dev",
            )
            runCommand(apk, listOf("add", "--update-cache") + packages, progress, seconds = 1800)
            checkCommand(apk, listOf("info", "-e") + packages, progress)
        } else {
            val apt = listOf("-o", "APT::Sandbox::User=")
            val packages = listOf("xvfb", "xauth", "xterm", "jwm", "fonts-dejavu-core",
                "xfonts-base", "gcc", "libc6-dev", "libx11-dev", "libxext-dev", "libxtst-dev")
            checkCommand("/usr/bin/apt-get", apt + listOf(
                "-o", "Acquire::Languages=none", "update",
            ), progress, seconds = 1800)
            val install = apt + listOf("-y", "--no-install-recommends", "install") + packages
            if (runCommand("/usr/bin/apt-get", install, progress, seconds = 1800).first != 0) {
                checkCommand("/usr/bin/apt-get", apt + "-d" + install.drop(apt.size), progress, seconds = 1800)
                checkCommand("/bin/sh", listOf("-c", """
                    set -- /var/cache/apt/archives/*.deb
                    if [ -f "${'$'}1" ]; then
                        for pass in 1 2 3; do
                            dpkg --force-not-root -i "${'$'}@" && break
                            dpkg --force-not-root --configure -a || :
                        done
                    fi
                    dpkg --force-not-root --configure -a
                """.trimIndent()), progress)
            }
        }

        progress("Building desktop helpers")
        for (name in listOf("x11frsrv.c", "inputd.c", "desktop_compat.c")) {
            context.assets.open("desktop/$name").use { src -> File(base, name).outputStream().use(src::copyTo) }
        }
        checkCommand("/bin/sh", listOf("-c", """
            set -e
            cd $guestBase
            /usr/bin/gcc -O2 -o x11frsrv x11frsrv.c -lX11 -lXext
            /usr/bin/gcc -O2 -o inputd inputd.c -lXtst -lX11
            /usr/bin/gcc -O2 -shared -fPIC -o desktop-compat.so desktop_compat.c
        """.trimIndent()), progress)
        File(base, "jwmrc").writeText("""
            <JWM>
              <RootMenu onroot="123"><Program label="Terminal">xterm</Program></RootMenu>
              <Tray x="0" y="-1" height="30">
                <TrayButton label="Menu">root:1</TrayButton><TaskList/><Clock format="%H:%M"/>
              </Tray>
              <WindowStyle><Font>sans-12</Font></WindowStyle>
              <TrayStyle><Font>sans-12</Font></TrayStyle>
            </JWM>
        """.trimIndent())
        File(base, "build-v4").writeText("4\n")
    }

    private fun checkCommand(
        program: String, args: List<String>, progress: (String) -> Unit, seconds: Long = 600,
    ) {
        val (result, recent) = runCommand(program, args, progress, seconds)
        check(result == 0) { "$program exited with $result\n${recent.joinToString("\n")}".trim() }
    }

    private fun runCommand(
        program: String, args: List<String>, progress: (String) -> Unit, seconds: Long,
    ): Pair<Int, List<String>> {
        val log = File(base, "setup.log")
        val recent = ArrayDeque<String>(6)
        val result = runtime.run(distro, program, args, {
            if (it.isNotBlank()) {
                log.appendText("$it\n")
                if (recent.size == 6) recent.removeFirst()
                recent.addLast(it)
            }
            progress(it)
        }, seconds)
        return result to recent.toList()
    }

    private fun launch(
        program: String, args: List<String>, logName: String, extra: Map<String, String> = emptyMap(),
    ): Process = runtime.start(distro, program, args, extra, File(base, "$logName.log")).also(children::add)

    fun runApp(command: String) {
        val child = launch("/bin/sh", listOf("-c", command), "app", compatibility)
        if (child.waitFor(500, TimeUnit.MILLISECONDS)) {
            check(child.exitValue() == 0) { File(base, "app.log").diagnostic("Linux application exited") }
            children.remove(child)
        }
    }

    private fun await(name: String, process: Process, log: File, ready: () -> Boolean) {
        repeat(100) {
            check(process.isAlive) { log.diagnostic("$name exited") }
            if (ready()) return
            Thread.sleep(100)
        }
        error(log.diagnostic("$name did not start"))
    }

    private fun File.diagnostic(message: String): String =
        "$message\n${runCatching { useLines { it.take(12).joinToString("\n") } }.getOrDefault("")}".trim()

    override fun close() {
        children.asReversed().forEach(Process::destroy)
        children.asReversed().forEach {
            if (!it.waitFor(400, TimeUnit.MILLISECONDS)) it.destroyForcibly()
        }
        children.clear()
    }
}
