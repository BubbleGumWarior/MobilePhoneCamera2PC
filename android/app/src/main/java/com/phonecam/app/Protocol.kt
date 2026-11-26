package com.phonecam.app

import java.io.EOFException
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Wire format shared with the desktop app; see protocol/PROTOCOL.md. */
object Protocol {
    const val VERSION = 2
    const val DEFAULT_PORT = 47800
    const val MAX_PAYLOAD = 8 * 1024 * 1024

    const val HELLO: Byte = 0x01
    const val PAIR: Byte = 0x02
    const val AUTH_RESULT: Byte = 0x03
    const val CODEC_CONFIG: Byte = 0x10
    const val VIDEO: Byte = 0x11
    const val ORIENTATION: Byte = 0x12
    const val KEYFRAME_REQ: Byte = 0x20
    const val PING: Byte = 0x30
    const val PONG: Byte = 0x31
    const val STATS: Byte = 0x40

    const val CODEC_H264: Byte = 1

    /** Builds a complete framed message (header + payload) in one array. */
    fun frame(type: Byte, payloadSize: Int, fill: (ByteBuffer) -> Unit): ByteArray {
        val buf = ByteBuffer.allocate(5 + payloadSize).order(ByteOrder.LITTLE_ENDIAN)
        buf.put(type).putInt(payloadSize)
        fill(buf)
        return buf.array()
    }

    fun hello(deviceName: String): ByteArray {
        val name = deviceName.toByteArray(Charsets.UTF_8)
        return frame(HELLO, 2 + name.size) { it.putShort(VERSION.toShort()).put(name) }
    }

    fun pair(code: String): ByteArray {
        val bytes = code.toByteArray(Charsets.UTF_8)
        return frame(PAIR, bytes.size) { it.put(bytes) }
    }

    // AUTH_RESULT codes
    const val AUTH_ACCEPTED = 0
    const val AUTH_NOT_PAIRED = 1
    const val AUTH_BAD_CODE = 2
    const val AUTH_UNSUPPORTED_VERSION = 3

    fun codecConfig(width: Int, height: Int, fps: Int, parameterSets: ByteArray): ByteArray =
        frame(CODEC_CONFIG, 7 + parameterSets.size) {
            it.put(CODEC_H264).putShort(width.toShort()).putShort(height.toShort()).putShort(fps.toShort())
                .put(parameterSets)
        }

    fun video(captureTimeUs: Long, keyframe: Boolean, data: ByteArray): ByteArray =
        frame(VIDEO, 9 + data.size) {
            it.putLong(captureTimeUs).put(if (keyframe) 1 else 0).put(data)
        }

    fun orientation(rotationDegrees: Int, mirror: Boolean): ByteArray =
        frame(ORIENTATION, 3) { it.putShort(rotationDegrees.toShort()).put(if (mirror) 1 else 0) }

    fun stats(encoderLatencyMs: Int, batteryTempDeciC: Int, batteryPercent: Int, thermalStatus: Int,
              bitrate: Int, droppedFrames: Int): ByteArray =
        frame(STATS, 12) {
            it.putShort(encoderLatencyMs.coerceIn(0, 65535).toShort())
                .putShort(batteryTempDeciC.toShort())
                .put(batteryPercent.coerceIn(0, 255).toByte())
                .put(thermalStatus.coerceIn(0, 255).toByte())
                .putInt(bitrate)
                .putShort(droppedFrames.coerceIn(0, 65535).toShort())
        }

    fun pong(echoedUs: Long, responderUs: Long): ByteArray =
        frame(PONG, 16) { it.putLong(echoedUs).putLong(responderUs) }

    class Message(val type: Byte, val payload: ByteArray) {
        fun le(): ByteBuffer = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN)
    }

    /** Blocking read of one message; returns null on clean end of stream. */
    fun read(input: InputStream): Message? {
        val header = ByteArray(5)
        if (!readFully(input, header, allowEof = true)) return null
        val type = header[0]
        val length = ByteBuffer.wrap(header, 1, 4).order(ByteOrder.LITTLE_ENDIAN).int
        if (length < 0 || length > MAX_PAYLOAD) throw java.io.IOException("bad message length $length")
        val payload = ByteArray(length)
        readFully(input, payload, allowEof = false)
        return Message(type, payload)
    }

    private fun readFully(input: InputStream, buf: ByteArray, allowEof: Boolean): Boolean {
        var off = 0
        while (off < buf.size) {
            val n = input.read(buf, off, buf.size - off)
            if (n < 0) {
                if (off == 0 && allowEof) return false
                throw EOFException("connection closed mid-message")
            }
            off += n
        }
        return true
    }
}
