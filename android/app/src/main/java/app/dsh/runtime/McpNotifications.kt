package app.dsh.runtime

import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.Context
import android.os.Build

/**
 * One place that owns the MCP notification channel.
 *
 * The channel id changed from `dsh_mcp` (IMPORTANCE_LOW, which the system groups under
 * "Silent" and hides from the shade in practice) to `dsh_mcp_status` with IMPORTANCE_DEFAULT.
 * Channel importance is immutable once created, so the legacy id is deleted on the way in.
 *
 * `ensureChannel` must run while the app is in the foreground: with `targetSdkVersion 28`
 * the platform asks for POST_NOTIFICATIONS the first time a channel exists and an activity is
 * visible. Requesting the permission ourselves at the same moment cancels that prompt, so the
 * app deliberately lets the system raise it here instead of calling requestPermissions().
 */
object McpNotifications {
    const val CHANNEL_ID = "dsh_mcp_status"
    private const val LEGACY_CHANNEL_ID = "dsh_mcp"
    const val NOTIFICATION_ID = 8765

    fun ensureChannel(context: Context) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val manager = context.getSystemService(NotificationManager::class.java) ?: return
        manager.deleteNotificationChannel(LEGACY_CHANNEL_ID)
        manager.createNotificationChannel(
            NotificationChannel(
                CHANNEL_ID,
                "MCP server",
                NotificationManager.IMPORTANCE_DEFAULT,
            ).apply {
                description = "Keeps the local MCP endpoint reachable while the app is in background"
                setShowBadge(false)
                enableVibration(false)
                setSound(null, null)
            },
        )
    }
}
