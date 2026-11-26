package com.bubbleapps.bubblelink

import android.content.Context
import android.util.Log
import java.io.IOException
import java.io.OutputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import javax.net.ssl.SSLHandshakeException
import javax.net.ssl.SSLSocket

/**
 * Encrypted connection to the paired PC, restricted to the local Wi-Fi network.
 *
 * Each (re)connect: find the PC (last address that worked, then mDNS discovery, then the
 * addresses from the QR code), keeping only private addresses in the phone's own Wi-Fi subnet;
 * bind the socket to Wi-Fi; TLS with the PC's pinned certificate; HELLO (+ PAIR when pairing);
 * wait for AUTH_RESULT. Video only flows after the PC accepted us.
 *
 * Video frames go through a small bounded queue: when the network can't keep up, frames are
 * dropped until the next keyframe (and one is requested) instead of letting delay build up.
 */
class StreamClient(
    private val context: Context,
    private val pc: PairedPc,
    pairingCode: String?,
    private val deviceName: String,
    private val clockUs: () -> Long?,
    private val listener: Listener,
) {
    interface Listener {
        fun onStatus(text: String)
        /** The PC accepted us; [host] is the address that worked. */
        fun onAuthenticated(serverName: String, host: String, paired: Boolean)
        /** Permanent failure (not paired, bad code, PC identity changed): the client has stopped. */
        fun onFatal(message: String)
        fun onKeyframeRequested()
        /** The PC's decodable codecs (Protocol.MASK_*). */
        fun onCapabilities(codecMask: Int)
        /** The PC asked for a different resolution / frame rate. */
        fun onSetMode(height: Int, fps: Int)
    }

    private class Packet(val bytes: ByteArray, val isVideo: Boolean)

    // Control messages are always queued; video is limited to QUEUE_CAPACITY frames in flight.
    private val queue = LinkedBlockingQueue<Packet>()
    private val videoQueued = AtomicInteger()
    @Volatile private var pairingCode: String? = pairingCode
    @Volatile private var running = false
    @Volatile private var socket: Socket? = null
    @Volatile private var output: OutputStream? = null
    @Volatile private var dropping = false
    @Volatile private var pendingConfig: ByteArray? = null
    @Volatile private var pendingOrientation: ByteArray? = null
    @Volatile private var pendingModes: ByteArray? = null
    private var writer: Thread? = null
    private val discovery = PcDiscovery(context)

    val framesSent = AtomicLong()
    val bytesSent = AtomicLong()
    val framesDropped = AtomicLong()

    fun start() {
        running = true
        writer = Thread(::writeLoop, "BubbleLink writer").also { it.start() }
    }

    fun stop() {
        running = false
        try { socket?.close() } catch (_: IOException) {}
        writer?.interrupt()
        writer = null
    }

    /** Latest SPS/PPS; re-sent automatically on every (re)connect. */
    fun setCodecConfig(codec: Byte, width: Int, height: Int, fps: Int, parameterSets: ByteArray) {
        val msg = Protocol.codecConfig(codec, width, height, fps, parameterSets)
        pendingConfig = msg
        clearQueue()  // frames from an old encoder session are useless now
        if (output != null) queue.offer(Packet(msg, isVideo = false))
        pendingOrientation?.let { if (output != null) queue.offer(Packet(it, isVideo = false)) }
    }

    /** Rotation the PC applies to frames (see Protocol.orientation); re-sent on every (re)connect. */
    fun setOrientation(rotationDegrees: Int, mirror: Boolean) {
        val msg = Protocol.orientation(rotationDegrees, mirror)
        pendingOrientation = msg
        if (output != null) queue.offer(Packet(msg, isVideo = false))
    }

    /** Supported modes + the current one; re-sent on every (re)connect. */
    fun setModes(msg: ByteArray) {
        pendingModes = msg
        if (output != null) queue.offer(Packet(msg, isVideo = false))
    }

    /** Sends a STATS message if connected (dropped silently otherwise). */
    fun sendStats(msg: ByteArray) {
        if (output != null) queue.offer(Packet(msg, isVideo = false))
    }

    val isConnected: Boolean get() = output != null

    private fun clearQueue() {
        queue.clear()
        videoQueued.set(0)
    }

    fun offerFrame(captureTimeUs: Long, keyframe: Boolean, data: ByteArray) {
        if (output == null) return  // not connected/authenticated; the encoder keeps running
        if (dropping && !keyframe) {
            framesDropped.incrementAndGet()
            return
        }
        if (keyframe) dropping = false
        if (videoQueued.get() >= QUEUE_CAPACITY) {
            // Queue full: the frames after this would reference a missing one, so skip to a keyframe.
            framesDropped.incrementAndGet()
            dropping = true
            listener.onKeyframeRequested()
            return
        }
        videoQueued.incrementAndGet()
        queue.offer(Packet(Protocol.video(captureTimeUs, keyframe, data), isVideo = true))
    }

    private class FatalError(message: String) : Exception(message)

    private fun writeLoop() {
        var failures = 0
        while (running) {
            val reason = try {
                runConnection()
                "connection closed"
            } catch (e: FatalError) {
                running = false
                listener.onFatal(e.message ?: "error")
                return
            } catch (e: SSLHandshakeException) {
                if (e.findCause<PcIdentityMismatch>() != null) {
                    running = false
                    listener.onFatal("The PC's identity changed. Pair again.")
                    return
                }
                "TLS: ${e.message}"
            } catch (e: IOException) {
                e.message ?: e.javaClass.simpleName
            } catch (_: InterruptedException) {
                break
            }
            output = null
            try { socket?.close() } catch (_: IOException) {}
            socket = null
            if (!running) break
            failures = if (reason.contains("not found") || reason == "not on Wi-Fi") failures + 1 else 0
            listener.onStatus(if (failures >= 2) troubleshooting(reason) else "Reconnecting… ($reason)")
            try { Thread.sleep(RECONNECT_DELAY_MS) } catch (_: InterruptedException) { break }
        }
    }

    /** What to check when the PC can't be reached (still retrying in the background). */
    private fun troubleshooting(reason: String): String =
        if (reason == "not on Wi-Fi") "Waiting for Wi-Fi: connect to the same Wi-Fi as ${pc.name}."
        else "Can't reach ${pc.name}, still trying. Check that:\n" +
            "• BubbleLink is running on the PC\n" +
            "• this phone is on the same Wi-Fi as the PC (not a guest network)\n" +
            "• the router doesn't use 'client' or 'AP isolation'\n" +
            "• Windows treats the network as Private"

    /** Opens a TLS connection to the PC on the local Wi-Fi, or throws. */
    private fun connect(): Pair<SSLSocket, String> {
        val lan = Lan.current(context) ?: throw IOException("not on Wi-Fi")
        val tried = mutableSetOf<String>()

        fun attempt(host: String, port: Int): SSLSocket? {
            if (!tried.add(host)) return null
            val address = runCatching { InetAddress.getByName(host) }.getOrNull() ?: return null
            if (!lan.contains(address)) {
                Log.i(TAG, "skip $host: not on this Wi-Fi ($lan)")
                return null
            }
            val raw = Socket()
            try {
                lan.network.bindSocket(raw)  // never over mobile data
                raw.tcpNoDelay = true
                raw.sendBufferSize = 256 * 1024
                raw.connect(InetSocketAddress(address, port), CONNECT_TIMEOUT_MS)
                socket = raw
                val ssl = PhoneIdentity.sslContext(pc.fingerprint).socketFactory
                    .createSocket(raw, address.hostAddress, port, true) as SSLSocket
                ssl.soTimeout = HANDSHAKE_TIMEOUT_MS
                ssl.startHandshake()
                socket = ssl
                return ssl
            } catch (e: SSLHandshakeException) {
                raw.close()
                throw e
            } catch (e: IOException) {
                Log.i(TAG, "connect $host:$port failed: ${e.message}")
                raw.close()
                return null
            }
        }

        listener.onStatus("Connecting to ${pc.name}…")
        pc.lastHost?.let { h -> attempt(h, pc.port)?.let { return it to h } }
        listener.onStatus("Looking for ${pc.name} on the network…")
        discovery.find(pc.serverId, DISCOVERY_TIMEOUT_MS)?.let { (address, port) ->
            val h = address.hostAddress ?: return@let
            attempt(h, port)?.let { return it to h }
        }
        for (h in pc.candidateHosts()) attempt(h, pc.port)?.let { return it to h }
        throw IOException("${pc.name} not found on this Wi-Fi")
    }

    private fun runConnection() {
        val (s, host) = connect()
        val out = s.getOutputStream()
        val input = s.getInputStream()
        clearQueue()
        dropping = false

        write(out, Protocol.hello(deviceName))
        val code = pairingCode
        if (code != null) write(out, Protocol.pair(code))
        pairingCode = null  // single use, whatever the outcome

        val auth = CountDownLatch(1)
        val authCode = AtomicInteger(-1)
        var serverName = pc.name
        val reader = Thread({
            try {
                while (true) {
                    val msg = Protocol.read(input) ?: break
                    when (msg.type) {
                        Protocol.AUTH_RESULT -> {
                            serverName = String(msg.payload, 1, msg.payload.size - 1, Charsets.UTF_8)
                            authCode.set(msg.payload[0].toInt())
                            auth.countDown()
                        }
                        Protocol.PING -> clockUs()?.let { now -> write(out, Protocol.pong(msg.le().long, now)) }
                        Protocol.CAPABILITIES -> if (msg.payload.isNotEmpty()) listener.onCapabilities(msg.payload[0].toInt() and 0xFF)
                        Protocol.SET_MODE -> if (msg.payload.size >= 3) {
                            val b = msg.le()
                            listener.onSetMode(b.short.toInt() and 0xFFFF, b.get().toInt() and 0xFF)
                        }
                        Protocol.KEYFRAME_REQ -> listener.onKeyframeRequested()
                    }
                }
            } catch (e: IOException) {
                Log.i(TAG, "reader: ${e.message}")
            }
            auth.countDown()
            try { s.close() } catch (_: IOException) {}
        }, "BubbleLink reader")
        reader.isDaemon = true
        reader.start()

        if (!auth.await(AUTH_TIMEOUT_MS, TimeUnit.MILLISECONDS)) throw IOException("no answer from PC")
        when (authCode.get()) {
            Protocol.AUTH_ACCEPTED -> Unit
            Protocol.AUTH_NOT_PAIRED -> throw FatalError("${pc.name} doesn't know this phone any more. Pair again.")
            Protocol.AUTH_BAD_CODE -> throw FatalError("Pairing code was wrong or expired. Scan the current code.")
            Protocol.AUTH_UNSUPPORTED_VERSION -> throw FatalError("Update BubbleLink on the PC.")
            Protocol.AUTH_SERVER_FULL -> throw FatalError("${pc.name} already has the maximum of 4 phones connected.")
            else -> throw IOException("connection closed during login")
        }
        s.soTimeout = 0
        listener.onAuthenticated(serverName, host, paired = code != null)

        output = out  // from here setCodecConfig queues too; a duplicate config is harmless
        pendingConfig?.let { write(out, it) }
        pendingOrientation?.let { write(out, it) }
        pendingModes?.let { write(out, it) }
        listener.onKeyframeRequested()  // start the new connection with a clean picture
        while (running && !s.isClosed) {
            val packet = queue.poll(200, TimeUnit.MILLISECONDS) ?: continue
            if (packet.isVideo) videoQueued.decrementAndGet()
            write(out, packet.bytes)
            if (packet.isVideo) {
                framesSent.incrementAndGet()
                bytesSent.addAndGet(packet.bytes.size.toLong())
            }
        }
    }

    private fun write(out: OutputStream, bytes: ByteArray) {
        synchronized(this) {
            out.write(bytes)
            out.flush()
        }
    }

    private inline fun <reified T : Throwable> Throwable.findCause(): T? {
        var t: Throwable? = this
        while (t != null) {
            if (t is T) return t
            t = t.cause
        }
        return null
    }

    companion object {
        private const val TAG = "BubbleLink"
        private const val QUEUE_CAPACITY = 4
        private const val CONNECT_TIMEOUT_MS = 2000
        private const val HANDSHAKE_TIMEOUT_MS = 8000
        private const val AUTH_TIMEOUT_MS = 10_000L
        private const val DISCOVERY_TIMEOUT_MS = 3000L
        private const val RECONNECT_DELAY_MS = 2000L
    }
}
