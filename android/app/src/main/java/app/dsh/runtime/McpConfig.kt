package app.dsh.runtime

import android.content.Context
import android.content.SharedPreferences
import java.nio.charset.StandardCharsets
import java.nio.file.Files
import java.nio.file.InvalidPathException
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.Base64

data class McpConfig(
    val enabled: Boolean,
    val lan: Boolean,
    val port: Int,
    val token: String,
) {
    val bindAddress: String
        get() = if (lan) "0.0.0.0" else "127.0.0.1"

    companion object {
        fun default(): McpConfig = McpConfig(false, false, 8765, McpToken.generate())

        fun validatePort(port: Int) {
            require(port in 1024..65535) { "Port must be between 1024 and 65535" }
        }
    }
}

data class McpServiceState(
    val enabled: Boolean = false,
    val running: Boolean = false,
    val lan: Boolean = false,
    val port: Int = 8765,
    val token: String = McpToken.generate(),
    val error: String? = null,
    val startedAt: Long = 0L,
) {
    val bindAddress: String
        get() = if (lan) "0.0.0.0" else "127.0.0.1"

    val endpoint: String
        get() = "http://${if (lan) "0.0.0.0" else bindAddress}:$port/mcp"
}

interface McpPreferences {
    fun getBoolean(key: String, default: Boolean): Boolean
    fun getInt(key: String, default: Int): Int
    fun getLong(key: String, default: Long): Long
    fun getString(key: String, default: String?): String?
    fun putBoolean(key: String, value: Boolean)
    fun putInt(key: String, value: Int)
    fun putLong(key: String, value: Long)
    fun putString(key: String, value: String)
}

class McpStateStore(private val preferences: McpPreferences) {
    constructor(context: Context) : this(
        AndroidMcpPreferences(
            context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE),
        ),
    )

    fun load(): McpServiceState {
        val port = preferences.getInt(KEY_PORT, 8765).takeIf { it in 1024..65535 } ?: 8765
        val token = preferences.getString(KEY_TOKEN, null).orEmpty().ifBlank { McpToken.generate() }
        if (preferences.getString(KEY_TOKEN, null).isNullOrBlank()) {
            preferences.putString(KEY_TOKEN, token)
        }
        return McpServiceState(
            enabled = preferences.getBoolean(KEY_ENABLED, false),
            running = preferences.getBoolean(KEY_RUNNING, false),
            lan = preferences.getBoolean(KEY_LAN, false),
            port = port,
            token = token,
            error = preferences.getString(KEY_ERROR, null)?.takeIf { it.isNotBlank() },
            startedAt = preferences.getLong(KEY_STARTED_AT, 0L),
        )
    }

    fun save(state: McpServiceState) {
        McpConfig.validatePort(state.port)
        require(state.token.isNotBlank()) { "MCP token cannot be empty" }
        preferences.putBoolean(KEY_ENABLED, state.enabled)
        preferences.putBoolean(KEY_RUNNING, state.running)
        preferences.putBoolean(KEY_LAN, state.lan)
        preferences.putInt(KEY_PORT, state.port)
        preferences.putString(KEY_TOKEN, state.token)
        preferences.putString(KEY_ERROR, state.error.orEmpty())
        preferences.putLong(KEY_STARTED_AT, state.startedAt)
    }

    fun markStopped() {
        save(load().copy(enabled = false, running = false, error = null))
    }

    fun markFailed(message: String) {
        save(load().copy(running = false, error = message.take(240)))
    }

    private companion object {
        const val PREFERENCES = "mcp"
        const val KEY_ENABLED = "mcp_enabled"
        const val KEY_RUNNING = "mcp_running"
        const val KEY_LAN = "mcp_lan"
        const val KEY_PORT = "mcp_port"
        const val KEY_TOKEN = "mcp_token"
        const val KEY_ERROR = "mcp_error"
        const val KEY_STARTED_AT = "mcp_started_at"
    }
}

private class AndroidMcpPreferences(
    private val preferences: SharedPreferences,
) : McpPreferences {
    override fun getBoolean(key: String, default: Boolean) = preferences.getBoolean(key, default)
    override fun getInt(key: String, default: Int) = preferences.getInt(key, default)
    override fun getLong(key: String, default: Long) = preferences.getLong(key, default)
    override fun getString(key: String, default: String?) = preferences.getString(key, default)
    override fun putBoolean(key: String, value: Boolean) {
        preferences.edit().putBoolean(key, value).apply()
    }
    override fun putInt(key: String, value: Int) {
        preferences.edit().putInt(key, value).apply()
    }
    override fun putLong(key: String, value: Long) {
        preferences.edit().putLong(key, value).apply()
    }
    override fun putString(key: String, value: String) {
        preferences.edit().putString(key, value).apply()
    }
}

object McpToken {
    private const val TOKEN_BYTES = 32
    private val random = SecureRandom()

    fun generate(): String {
        val bytes = ByteArray(TOKEN_BYTES)
        random.nextBytes(bytes)
        return Base64.getUrlEncoder().withoutPadding().encodeToString(bytes)
    }

    fun matches(expected: String, actual: String): Boolean {
        return MessageDigest.isEqual(
            expected.toByteArray(StandardCharsets.US_ASCII),
            actual.toByteArray(StandardCharsets.US_ASCII),
        )
    }
}

object GuestPath {
    fun resolve(root: Path, guestPath: String): Path {
        if (guestPath.isEmpty() || '\\' in guestPath || '\u0000' in guestPath ||
            (guestPath.length >= 2 && guestPath[0].isLetter() && guestPath[1] == ':')
        ) {
            throw IllegalArgumentException("Invalid guest path: $guestPath")
        }

        val parts = guestPath.split('/').filter { it.isNotEmpty() && it != "." }
        if (".." in parts) throw IllegalArgumentException("Guest path escapes root: $guestPath")

        val realRoot = try {
            root.toRealPath()
        } catch (failure: Exception) {
            throw IllegalArgumentException("Guest root is unavailable: $root", failure)
        }
        val candidate = try {
            root.resolve(parts.joinToString(root.fileSystem.separator)).normalize()
        } catch (failure: InvalidPathException) {
            throw IllegalArgumentException("Invalid guest path: $guestPath", failure)
        }
        if (!candidate.startsWith(root.normalize())) {
            throw IllegalArgumentException("Guest path escapes root: $guestPath")
        }

        val exists = Files.exists(candidate, NOFOLLOW_LINKS)
        val checked = try {
            if (exists) {
                candidate.toRealPath()
            } else {
                var parent = candidate.parent
                while (parent != null && !Files.exists(parent, NOFOLLOW_LINKS)) {
                    parent = parent.parent
                }
                (parent ?: realRoot).toRealPath()
            }
        } catch (failure: Exception) {
            throw IllegalArgumentException("Invalid guest path: $guestPath", failure)
        }
        if (!checked.startsWith(realRoot)) {
            throw IllegalArgumentException("Guest path escapes root: $guestPath")
        }
        // Hand back the resolved path for existing entries so an open() cannot be re-pointed at a
        // symlink that appears between this check and the caller's I/O.
        return if (exists) checked else candidate
    }
}
