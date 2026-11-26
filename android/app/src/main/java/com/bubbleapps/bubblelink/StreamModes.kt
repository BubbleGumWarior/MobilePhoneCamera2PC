package com.bubbleapps.bubblelink

import android.hardware.camera2.CameraCharacteristics
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import android.util.Range
import android.util.Size
import kotlin.math.pow

/**
 * One way to stream: resolution x frame rate, whether it needs a constrained high-speed camera
 * session (typical for 90/120 fps), and which codec/encoder carries it.
 */
data class StreamMode(
    val width: Int,
    val height: Int,
    val fps: Int,
    val highSpeed: Boolean,
    val mime: String,
    val encoderName: String,
) {
    val size: Size get() = Size(width, height)
    val isHevc: Boolean get() = mime == MediaFormat.MIMETYPE_VIDEO_HEVC
    val codecId: Byte get() = if (isHevc) Protocol.CODEC_HEVC else Protocol.CODEC_H264
    val codecName: String get() = if (isHevc) "HEVC" else "H.264"
    val resolutionLabel: String get() = StreamModes.label(height)

    /**
     * Target bitrate: ~0.12 bit per pixel at 30 fps for H.264, growing sub-linearly with frame rate
     * (consecutive frames are more alike), HEVC ~40% less for the same quality. Capped for Wi-Fi.
     */
    fun bitrate(): Int {
        val h264 = 0.12 * width * height * 30 * (fps / 30.0).pow(0.7)
        val bits = if (isHevc) h264 * 0.6 else h264
        return bits.coerceIn(2_000_000.0, 60_000_000.0).toInt()
    }
}

object StreamModes {
    /** Offered resolutions (16:9) and frame rates. */
    val RESOLUTIONS = listOf(Size(1280, 720), Size(1920, 1080), Size(2560, 1440), Size(3840, 2160))
    val FRAME_RATES = listOf(30, 60, 90, 120)

    fun label(height: Int) = when (height) {
        2160 -> "4K"
        else -> "${height}p"
    }

    /**
     * Every resolution/frame-rate this camera and one of the phone's hardware encoders can do,
     * restricted to codecs the PC can decode ([pcCodecMask]). H.264 is used up to 1080p60
     * (lowest latency, decodes anywhere); above that HEVC when available, for the bandwidth.
     */
    fun detect(characteristics: CameraCharacteristics, pcCodecMask: Int): List<StreamMode> {
        val map = characteristics.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: return emptyList()
        val regularSizes = map.getOutputSizes(MediaCodec::class.java)?.toSet() ?: emptySet()
        val aeRanges = characteristics.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: emptyArray()
        val capabilities = characteristics.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
        val highSpeedCapable = capabilities.contains(
            CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_CONSTRAINED_HIGH_SPEED_VIDEO)
        val highSpeedSizes = if (highSpeedCapable) map.highSpeedVideoSizes?.toSet() ?: emptySet() else emptySet()

        val modes = mutableListOf<StreamMode>()
        for (size in RESOLUTIONS) {
            for (fps in FRAME_RATES) {
                val regular = size in regularSizes &&
                    aeRanges.any { it.lower == fps && it.upper == fps } &&
                    map.getOutputMinFrameDuration(MediaCodec::class.java, size) <= 1_000_000_000L / fps + 100_000L
                val highSpeed = !regular && size in highSpeedSizes &&
                    map.getHighSpeedVideoFpsRangesFor(size).any { it.lower == fps && it.upper == fps }
                if (!regular && !highSpeed) continue
                val codec = pickCodec(size, fps, pcCodecMask) ?: continue
                modes += StreamMode(size.width, size.height, fps, highSpeed, codec.first, codec.second)
            }
        }
        Log.i("BubbleLink", "stream modes: " + modes.joinToString { "${it.resolutionLabel}${it.fps}${if (it.highSpeed) "hs" else ""}/${it.codecName}" })
        return modes
    }

    /** The requested mode, or the closest available one (same resolution first, then lower). */
    fun pick(modes: List<StreamMode>, wantHeight: Int, wantFps: Int): StreamMode? {
        modes.firstOrNull { it.height == wantHeight && it.fps == wantFps }?.let { return it }
        modes.filter { it.height == wantHeight && it.fps <= wantFps }.maxByOrNull { it.fps }?.let { return it }
        modes.filter { it.height == wantHeight }.minByOrNull { it.fps }?.let { return it }
        return modes.filter { it.height < wantHeight }.maxWithOrNull(compareBy({ it.height }, { it.fps }))
            ?: modes.minByOrNull { it.height * 1000 + it.fps }
    }

    private fun pickCodec(size: Size, fps: Int, pcCodecMask: Int): Pair<String, String>? {
        val preferHevc = size.height > 1080 || fps > 60
        val order = if (preferHevc) listOf(MediaFormat.MIMETYPE_VIDEO_HEVC, MediaFormat.MIMETYPE_VIDEO_AVC)
        else listOf(MediaFormat.MIMETYPE_VIDEO_AVC, MediaFormat.MIMETYPE_VIDEO_HEVC)
        for (mime in order) {
            val bit = if (mime == MediaFormat.MIMETYPE_VIDEO_HEVC) Protocol.MASK_HEVC else Protocol.MASK_H264
            if (pcCodecMask and bit == 0) continue
            findEncoder(mime, size, fps)?.let { return mime to it }
        }
        return null
    }

    private val encoders: List<MediaCodecInfo> by lazy {
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { info ->
            info.isEncoder && (Build.VERSION.SDK_INT < 29 || info.isHardwareAccelerated)
        }
    }

    /** Name of a hardware encoder for [mime] that supports [size] at [fps], or null. */
    fun findEncoder(mime: String, size: Size, fps: Int): String? = encoders.firstOrNull { info ->
        info.supportedTypes.any { it.equals(mime, ignoreCase = true) } &&
            runCatching {
                info.getCapabilitiesForType(mime).videoCapabilities
                    ?.areSizeAndRateSupported(size.width, size.height, fps.toDouble()) == true
            }.getOrDefault(false)
    }?.name

    fun fixedRange(fps: Int) = Range(fps, fps)
}
