package app.dsh.runtime

import android.net.DnsResolver
import android.os.CancellationSignal
import android.util.Log
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.Executors
import java.util.concurrent.Semaphore
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

class GuestDns : AutoCloseable {
    private val loopback = InetAddress.getByAddress(byteArrayOf(127, 0, 0, 1))
    private val tcp = ServerSocket().apply { bind(InetSocketAddress(loopback, 0)) }
    private val udp = DatagramSocket(InetSocketAddress(loopback, tcp.localPort))
    private val pending = Semaphore(32)
    private val clients = ThreadPoolExecutor(
        2, 4, 30, TimeUnit.SECONDS, ArrayBlockingQueue(16),
    )
    private val scheduler = Executors.newSingleThreadScheduledExecutor()
    // DnsResolver dispatches through the main looper before invoking this executor.
    private val responses = Executors.newSingleThreadExecutor()
    val port: Int = tcp.localPort

    init {
        Log.d(TAG, "Listening on loopback port $port")
        thread(isDaemon = true, name = "guest-dns-udp") {
            while (!udp.isClosed) {
                val packet = DatagramPacket(ByteArray(65535), 65535)
                if (runCatching { udp.receive(packet) }.isFailure) break
                query(packet.data.copyOf(packet.length)) { answer ->
                    runCatching { udp.send(DatagramPacket(answer, answer.size, packet.socketAddress)) }
                        .onFailure { Log.d(TAG, "UDP response failed: $it") }
                }
            }
        }
        thread(isDaemon = true, name = "guest-dns-tcp") {
            while (!tcp.isClosed) {
                val socket = runCatching { tcp.accept() }.getOrNull() ?: break
                runCatching {
                    clients.execute {
                        runCatching {
                            socket.soTimeout = 5000
                            val request = DataInputStream(socket.getInputStream())
                            val bytes = ByteArray(request.readUnsignedShort())
                            request.readFully(bytes)
                            query(bytes) { answer ->
                                socket.use {
                                    runCatching {
                                        val output = DataOutputStream(it.getOutputStream())
                                        output.writeShort(answer.size)
                                        output.write(answer)
                                        output.flush()
                                    }.onFailure { error -> Log.d(TAG, "TCP response failed: $error") }
                                }
                            }
                        }.onFailure { socket.close() }
                    }
                }.onFailure { socket.close() }
            }
        }
    }

    private fun query(bytes: ByteArray, send: (ByteArray) -> Unit) {
        fun failure(): ByteArray {
            if (bytes.size < 12) return byteArrayOf()
            return bytes.copyOf().apply {
                this[2] = (this[2].toInt() or 0x80).toByte()
                this[3] = 0x82.toByte()
                fill(0, 6, 12)
            }
        }
        if (bytes.size < 12 || !pending.tryAcquire()) {
            send(failure())
            return
        }
        val done = AtomicBoolean()
        val cancel = CancellationSignal()
        fun reply(answer: ByteArray, source: String) {
            if (!done.compareAndSet(false, true)) return
            pending.release()
            if (answer.size >= 2) {
                answer[0] = bytes[0]
                answer[1] = bytes[1]
            }
            if (source != "Android") Log.d(TAG, "DNS response via $source: ${answer.size} bytes")
            send(answer)
        }
        try {
            scheduler.schedule({
                if (!done.get()) {
                    reply(failure(), "timeout")
                    cancel.cancel()
                }
            }, 4600, TimeUnit.MILLISECONDS)
            DnsResolver.getInstance().rawQuery(
                null, bytes, DnsResolver.FLAG_EMPTY,
                { callback -> if (!responses.isShutdown) runCatching { responses.execute(callback) } },
                cancel,
                object : DnsResolver.Callback<ByteArray> {
                    override fun onAnswer(answer: ByteArray, rcode: Int) {
                        reply(answer, if (rcode == 0) "Android" else "Android rcode=$rcode")
                    }

                    override fun onError(error: DnsResolver.DnsException) {
                        Log.d(TAG, "Android DNS failed: $error")
                        reply(failure(), "resolver error")
                    }
                },
            )
        } catch (error: Exception) {
            Log.d(TAG, "Android DNS request failed: $error")
            reply(failure(), "request error")
        }
    }

    override fun close() {
        udp.close()
        tcp.close()
        clients.shutdown()
        scheduler.shutdown()
        responses.shutdown()
    }

    private companion object {
        const val TAG = "DshGuestDns"
    }
}
