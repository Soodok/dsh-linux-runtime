package app.dsh.runtime

import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.VibrationEffect
import android.os.Vibrator
import android.widget.Toast
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/**
 * Termux:API-style bridge for the guest shell.
 *
 * The guest cannot call Android APIs, so `dsh-exec` writes a small request file
 * into <rootfs>/var/lib/dsh/bridge and waits for resp.<id>. This poller answers
 * it: toast, clipboard, vibrate, notify, open. Requests are plain text, so no
 * extra binaries are needed inside the rootfs (only /bin/sh).
 */
class GuestBridge(private val context: Context, private val store: RootfsStore) : AutoCloseable {
    // The factory must hand back a *not yet started* thread: ThreadPoolExecutor.addWorker
    // throws IllegalThreadStateException when the thread is already alive (kotlin's
    // thread {} starts immediately, which crashed onCreate on device).
    private val worker = Executors.newSingleThreadScheduledExecutor { runnable ->
        Thread(runnable, "guest-bridge").apply { isDaemon = true }
    }

    private val inbox: File get() = File(store.root(distro), GuestRuntime.BRIDGE_DIR.removePrefix("/"))

    @Volatile
    private var distro: Distro = Distro.ALPINE

    fun track(selected: Distro) {
        distro = selected
    }

    fun start() {
        worker.scheduleWithFixedDelay({ runCatching { drain() } }, 0, 400, TimeUnit.MILLISECONDS)
    }

    private fun drain() {
        val dir = inbox
        if (!dir.isDirectory) return
        val requests = dir.listFiles { file -> file.isFile && file.name.startsWith("req.") } ?: return
        for (request in requests) {
            val id = request.name.removePrefix("req.")
            val answer = runCatching { handle(request.readText().trim()) }
                .getOrElse { "ERR ${it.message ?: it.javaClass.simpleName}" }
            runCatching { request.delete() }
            runCatching { File(dir, "resp.$id").writeText(answer + "\n") }
        }
    }

    private fun handle(line: String): String {
        if (line.isEmpty()) return "ERR empty request"
        val tab = line.indexOf('\t')
        val verb = if (tab < 0) line else line.substring(0, tab)
        val argument = if (tab < 0) "" else line.substring(tab + 1)
        return when (verb) {
            "toast" -> {
                toast(argument)
                "OK"
            }
            "clipboard-get" -> "OK " + clipText()
            "clipboard-set" -> {
                val manager = context.getSystemService(ClipboardManager::class.java)
                manager?.setPrimaryClip(ClipData.newPlainText("dsh-exec", argument))
                "OK"
            }
            "vibrate" -> {
                val millis = argument.toLongOrNull()?.coerceIn(1, 5000) ?: 80L
                vibrate(millis)
                "OK"
            }
            "notify" -> {
                val split = argument.indexOf('\t')
                val title = if (split < 0) argument else argument.substring(0, split)
                val body = if (split < 0) "" else argument.substring(split + 1)
                notify(title.ifBlank { "DSH Linux" }, body)
                "OK"
            }
            "open" -> {
                val intent = Intent(Intent.ACTION_VIEW, Uri.parse(argument))
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                context.startActivity(intent)
                "OK"
            }
            else -> "ERR unknown verb $verb"
        }
    }

    private fun toast(text: String) {
        if (text.isBlank()) return
        main { Toast.makeText(context, text, Toast.LENGTH_SHORT).show() }
    }

    private fun vibrate(millis: Long) {
        val vibrator = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            context.getSystemService(Vibrator::class.java)
        } else {
            @Suppress("DEPRECATION")
            context.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
        } ?: return
        if (!vibrator.hasVibrator()) return
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            vibrator.vibrate(VibrationEffect.createOneShot(millis, VibrationEffect.DEFAULT_AMPLITUDE))
        } else {
            @Suppress("DEPRECATION")
            vibrator.vibrate(millis)
        }
    }

    private fun notify(title: String, body: String) {
        val manager = context.getSystemService(NotificationManager::class.java) ?: return
        val channel = "dsh_exec"
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && manager.getNotificationChannel(channel) == null) {
            manager.createNotificationChannel(
                NotificationChannel(channel, "Guest notifications", NotificationManager.IMPORTANCE_DEFAULT),
            )
        }
        val notification = android.app.Notification.Builder(context, channel)
            .setSmallIcon(android.R.drawable.stat_notify_chat)
            .setContentTitle(title)
            .setContentText(body)
            .setAutoCancel(true)
            .build()
        manager.notify(title.hashCode(), notification)
    }

    private fun clipText(): String {
        val clip = context.getSystemService(ClipboardManager::class.java)?.primaryClip ?: return ""
        if (clip.itemCount == 0) return ""
        val item = clip.getItemAt(0)
        return item.coerceToText(context)?.toString().orEmpty()
    }

    private fun main(block: () -> Unit) {
        android.os.Handler(android.os.Looper.getMainLooper()).post(block)
    }

    override fun close() = worker.shutdownNow().let { }
}
