buildscript {
    repositories { mavenCentral() }
    dependencies { classpath("org.jetbrains.kotlin:kotlin-gradle-plugin:2.2.21") }
}

plugins {
    id("com.android.application") version "9.1.1"
}

android {
    namespace = "app.dsh.runtime"
    compileSdk = 36
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "app.dsh.runtime"
        minSdk = 29
        // The loader re-executes guest programs from the app-owned rootfs.
        targetSdk = 28
        versionCode = 27
        versionName = "0.1.26"
        ndk { abiFilters += setOf("arm64-v8a", "x86_64") }
    }

    packaging {
        jniLibs.useLegacyPackaging = true
    }
}

val runtimeRoot = rootProject.layout.projectDirectory.dir("..")
val loaderSource = runtimeRoot.file("src/dsh_alpine.c")
val shimSource = layout.projectDirectory.file("src/main/cpp/desktop_compat.c")
val ptySource = layout.projectDirectory.file("src/main/cpp/dsh_pty.c")
val jniOutput = layout.buildDirectory.dir("generated/runtime/abi")
val assetsOutput = layout.buildDirectory.dir("generated/runtime/assets")
val terminalWebjars = configurations.create("terminalWebjars")
val ndkDir = androidComponents.sdkComponents.ndkDirectory
val nativeTask = tasks.register("buildRuntimeLoader") {
    inputs.files(loaderSource, ptySource)
    inputs.property("ndkVersion", android.ndkVersion)
    outputs.dir(jniOutput)
    doLast {
        val host = System.getProperty("os.name").lowercase()
        val tag = when {
            host.startsWith("windows") -> "windows-x86_64"
            host.startsWith("mac") -> "darwin-x86_64"
            else -> "linux-x86_64"
        }
        val compiler = ndkDir.get().file(
            "toolchains/llvm/prebuilt/$tag/bin/clang" + if (host.startsWith("windows")) ".exe" else ""
        ).asFile
        for ((abi, arch) in mapOf("arm64-v8a" to "aarch64", "x86_64" to "x86_64")) {
            val dir = jniOutput.get().dir(abi).asFile.apply { mkdirs() }
            val args = mutableListOf(
                "--target=$arch-linux-android28", "-O1", "-ffreestanding", "-fno-builtin",
                "-fno-pie", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=0", "-fno-stack-protector",
                "-DPATH_MAX=4096", "-static", "-nostdlib", "-no-pie", "-Wl,-e,_start",
                "-Wl,--image-base=0x2000000000", "-Wl,-z,max-page-size=0x20000", "-Wl,-s",
            )
            if (arch == "x86_64") args += "-mcmodel=large"
            fun compile(arguments: List<String>) {
                val child = ProcessBuilder(listOf(compiler.absolutePath) + arguments).inheritIO().start()
                check(child.waitFor() == 0) { "NDK clang failed for $abi" }
            }
            compile(args + listOf("-o", dir.resolve("libdsh_alpine.so").path, loaderSource.asFile.path))
            compile(listOf(
                "--target=$arch-linux-android28", "-shared", "-fPIC", "-O2", "-Wl,-z,max-page-size=16384",
                "-Wl,-soname,libdsh_pty.so", "-o", dir.resolve("libdsh_pty.so").path, ptySource.asFile.path,
            ))
        }
    }
}

val desktopSources = tasks.register<Sync>("stageDesktopSources") {
    from(runtimeRoot.dir("bench")) { include("x11frsrv.c", "inputd.c") }
    from(shimSource)
    into(assetsOutput.map { it.dir("desktop") })
}

val terminalAssets = tasks.register<Sync>("stageTerminalAssets") {
    from({ terminalWebjars.map { zipTree(it) } }) {
        include("**/lib/xterm.js", "**/lib/addon-fit.js", "**/css/xterm.css", "**/LICENSE")
        eachFile {
            path = when {
                name != "LICENSE" -> name
                "xterm__addon-fit" in relativePath.segments -> "addon-fit-LICENSE"
                else -> "xterm-LICENSE"
            }
        }
        includeEmptyDirs = false
    }
    into(assetsOutput.map { it.dir("terminal") })
}

val legalAssets = tasks.register<Sync>("stageLegalAssets") {
    from(runtimeRoot.file("LICENSE")) { rename { "AGPL-3.0.txt" } }
    from(runtimeRoot.file("LICENSE-NOTICE.txt"))
    from(runtimeRoot.file("NOTICE"))
    into(assetsOutput.map { it.dir("licenses") })
}

android.sourceSets.getByName("main") {
    jniLibs.directories.add(jniOutput.get().asFile.toString())
    assets.directories.add(assetsOutput.get().asFile.toString())
}
tasks.named("preBuild") { dependsOn(nativeTask, desktopSources, terminalAssets, legalAssets) }

dependencies {
    add(terminalWebjars.name, "org.webjars.npm:xterm__xterm:5.5.0@jar")
    add(terminalWebjars.name, "org.webjars.npm:xterm__addon-fit:0.10.0@jar")
    implementation("org.apache.commons:commons-compress:1.27.1")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
