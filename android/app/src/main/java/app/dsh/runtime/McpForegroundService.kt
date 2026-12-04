package app.dsh.runtime

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Intent
import android.os.Build
import android.os.IBinder
import java.util.concurrent.Executors

class McpForegroundService : Service() {
    private val worker = Executors.newSingleThreadExecutor()
    private lateinit var stateStore: McpStateStore
    private var server: McpServer? = null
    private var activeConfig: McpServiceState? = null
    private var runtime: GuestRuntime? = null
    private var desktop: DesktopSession? = null
    private var desktopDistro: Distro? = null

    override fun onCreate() {
        super.onCreate()
        stateStore = McpStateStore(this)
        createNotificationChannel()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // Android requires startForeground() within a few seconds of startForegroundService();
        // tearing down the old guest runtime first can exceed that window, so post the
        // notification from this (main) thread before any heavy work is queued.
        val action = intent?.action
        if (action != ACTION_STOP) {
            runCatching { startForeground(NOTIFICATION_ID, notification("Starting MCP", stateStore.load())) }
        }
        when (action) {
            ACTION_STOP -> worker.execute { stopRequested(startId) }
            ACTION_RESTART -> worker.execute {
                stopResources()
                startRequested(restored = false, startId = startId)
            }
            ACTION_START -> worker.execute { startRequested(restored = false, startId = startId) }
            else -> worker.execute { startRequested(restored = true, startId = startId) }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        // Serialize teardown with the worker so sockets and guest processes are closed once.
        val done = java.util.concurrent.CountDownLatch(1)
        val queued = runCatching { worker.execute { stopResources(); done.countDown() } }.isSuccess
        if (queued) done.await(5, java.util.concurrent.TimeUnit.SECONDS) else stopResources()
        worker.shutdownNow()
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    private fun startRequested(restored: Boolean = false, startId: Int = 0) {
        if (restored && !stateStore.load().enabled) {
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf(startId)
            return
        }
        val requested = stateStore.load().copy(enabled = true, error = null)
        stateStore.save(requested)
        startForeground(NOTIFICATION_ID, notification("Starting MCP", requested))
        val active = activeConfig
        if (server != null && active != null) {
            if (active.port != requested.port || active.lan != requested.lan || active.token != requested.token) {
                stopResources()
            } else {
                stateStore.save(active.copy(running = true, error = null))
                updateNotification("MCP listening on ${active.bindAddress}:${active.port}", active)
                return
            }
        }

        val createdRuntime = GuestRuntime(this, RootfsStore(this))
        val provider = DesktopProvider { distro, start ->
            if (start) startDesktop(createdRuntime, distro) else stopDesktop(distro)
        }
        val tools = McpTools(
            createdRuntime.store,
            createdRuntime,
            provider,
            McpStateProvider { stateStore.load() },
        )
        val createdServer = McpServer(
            requested.bindAddress,
            requested.port,
            requested.token,
            McpProtocolHandler { body ->
                McpProtocol.dispatch(body, McpProtocolContext { name, args -> tools.call(name, args) })
            },
        )
        try {
            createdServer.start()
            runtime = createdRuntime
            server = createdServer
            activeConfig = requested
            stateStore.save(
                requested.copy(
                    running = true,
                    error = null,
                    startedAt = System.currentTimeMillis(),
                ),
            )
            updateNotification("MCP listening on ${requested.bindAddress}:${requested.port}", requested)
        } catch (failure: Exception) {
            createdServer.close()
            createdRuntime.close()
            stateStore.save(requested.copy(enabled = false, running = false, error = failure.message))
            updateNotification("MCP stopped: ${failure.message ?: "start failed"}", requested)
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf(startId)
        }
    }

    private fun stopRequested(startId: Int = 0) {
        stopResources()
        stateStore.markStopped()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf(startId)
    }

    private fun stopResources() {
        server?.close()
        server = null
        activeConfig = null
        desktop?.close()
        desktop = null
        desktopDistro = null
        runtime?.close()
        runtime = null
        if (::stateStore.isInitialized) {
            val current = stateStore.load()
            if (current.running) stateStore.save(current.copy(running = false))
        }
    }

    private fun startDesktop(activeRuntime: GuestRuntime, distro: Distro): String {
        if (desktop != null) {
            return if (desktopDistro == distro) "Desktop already running for ${distro.label}"
            else "Desktop already running for ${desktopDistro?.label}"
        }
        check(activeRuntime.store.installed(distro)) { "${distro.label} is not installed" }
        val session = DesktopSession(this, activeRuntime, distro)
        session.start {}
        desktop = session
        desktopDistro = distro
        return "Desktop started for ${distro.label}"
    }

    private fun stopDesktop(distro: Distro): String {
        val session = desktop ?: return "Desktop is not running"
        check(desktopDistro == distro) { "Desktop is running for ${desktopDistro?.label}" }
        session.close()
        desktop = null
        desktopDistro = null
        return "Desktop stopped for ${distro.label}"
    }

    private fun createNotificationChannel() = McpNotifications.ensureChannel(this)

    private fun updateNotification(message: String, state: McpServiceState) {
        getSystemService(NotificationManager::class.java)
            .notify(NOTIFICATION_ID, notification(message, state))
    }

    private fun notification(message: String, state: McpServiceState): Notification {
        val stopIntent = Intent(this, McpForegroundService::class.java).setAction(ACTION_STOP)
        val stop = PendingIntent.getService(
            this,
            REQUEST_STOP,
            stopIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or pendingIntentImmutable(),
        )
        val openIntent = Intent(this, MainActivity::class.java)
            .setAction("app.dsh.runtime.action.OPEN_MCP")
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        val open = PendingIntent.getActivity(
            this,
            REQUEST_OPEN,
            openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or pendingIntentImmutable(),
        )
        return Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_runtime)
            .setContentTitle("DSH Linux MCP")
            .setContentText(message)
            .setSubText(if (state.lan) "LAN · ${state.port}" else "Localhost · ${state.port}")
            .setContentIntent(open)
            .setOngoing(state.running || state.enabled)
            .setOnlyAlertOnce(true)
            .addAction(0, "Stop", stop)
            .build()
    }

    @Suppress("DEPRECATION")
    private fun pendingIntentImmutable(): Int =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) PendingIntent.FLAG_IMMUTABLE else 0

    companion object {
        const val ACTION_START = "app.dsh.runtime.action.START_MCP"
        const val ACTION_STOP = "app.dsh.runtime.action.STOP_MCP"
        const val ACTION_RESTART = "app.dsh.runtime.action.RESTART_MCP"
        private const val CHANNEL_ID = McpNotifications.CHANNEL_ID
        private const val NOTIFICATION_ID = McpNotifications.NOTIFICATION_ID
        private const val REQUEST_STOP = 8766
        private const val REQUEST_OPEN = 8767
    }
}
