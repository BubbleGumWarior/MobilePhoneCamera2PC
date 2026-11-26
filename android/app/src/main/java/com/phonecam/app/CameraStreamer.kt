package com.phonecam.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.PointF
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.params.MeteringRectangle
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Log
import android.util.Range
import android.util.Size
import android.view.Surface
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Camera2 -> hardware H.264 encoder. The camera renders straight into the encoder's input
 * surface (no copies) and, while the app is visible, into an on-screen preview surface.
 * The preview can come and go (app in background, screen off) without stopping the encoder.
 *
 * Tuned for latency: preview template (no recording pipeline extras), video stabilization off
 * (it holds frames back to smooth motion), fast noise reduction / edge enhancement.
 */
class CameraStreamer(
    private val context: Context,
    val choice: CameraChoice,
    initialBitrate: Int,
    private val sink: Sink,
) {
    interface Sink {
        fun onCodecConfig(parameterSets: ByteArray)
        fun onFrame(captureTimeUs: Long, keyframe: Boolean, data: ByteArray)
        fun onError(message: String)
    }

    data class CameraChoice(
        val id: String,
        val facing: Int,
        val size: Size,
        val fps: Int,
        val sensorOrientation: Int,
        val hasFlash: Boolean,
        val activeArray: Rect,
        val zoomRange: Range<Float>,
        val maxAfRegions: Int,
        val maxAeRegions: Int,
        val stabilizationOff: Boolean,
        val fastNoiseReduction: Boolean,
        val fastEdge: Boolean,
    )

    private val thread = HandlerThread("PhoneCam camera").apply { start() }
    private val handler = Handler(thread.looper)
    private var encoder: MediaCodec? = null
    private var encoderSurface: Surface? = null
    private var camera: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var sessionTargets: List<Surface> = emptyList()
    private var previewSurface: Surface? = null
    @Volatile private var stopped = false

    // Controls (camera thread only)
    private var zoom = 1f
    private var torch = false
    private var focusPoint: PointF? = null  // normalized sensor coordinates; null = continuous AF
    var bitrate = initialBitrate
        private set

    @SuppressLint("MissingPermission")  // callers check CAMERA permission before starting
    fun start(preview: Surface?) {
        handler.post {
            try {
                previewSurface = preview
                startEncoder()
                val manager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
                manager.openCamera(choice.id, object : CameraDevice.StateCallback() {
                    override fun onOpened(device: CameraDevice) {
                        if (stopped) { device.close(); return }
                        camera = device
                        createSession(null)
                    }
                    override fun onDisconnected(device: CameraDevice) {
                        device.close()
                        if (!stopped) sink.onError("camera taken by another app")
                    }
                    override fun onError(device: CameraDevice, error: Int) {
                        device.close()
                        if (!stopped) sink.onError("camera error $error")
                    }
                }, handler)
            } catch (e: Exception) {
                Log.e(TAG, "start failed", e)
                sink.onError(e.message ?: e.javaClass.simpleName)
            }
        }
    }

    /**
     * Attaches (or with null, detaches) the on-screen preview. Reconfigures the capture session;
     * the encoder keeps running. When [wait] is set, blocks until the camera stopped using the
     * old surface — needed when the old surface is about to be destroyed.
     */
    fun setPreviewSurface(surface: Surface?, wait: Boolean) {
        val done = CountDownLatch(1)
        handler.post {
            if (surface == previewSurface && (surface == null || sessionTargets.contains(surface))) {
                done.countDown()
                return@post
            }
            previewSurface = surface
            if (camera == null) done.countDown() else createSession(done)
        }
        if (wait) done.await(1500, TimeUnit.MILLISECONDS)
    }

    @Suppress("DEPRECATION")  // the List<Surface> overload is fine for our min SDK
    private fun createSession(done: CountDownLatch?) {
        val device = camera ?: run { done?.countDown(); return }
        val targets = listOfNotNull(encoderSurface, previewSurface?.takeIf { it.isValid })
        try {
            session?.close()
            session = null
            device.createCaptureSession(targets, object : CameraCaptureSession.StateCallback() {
                override fun onConfigured(s: CameraCaptureSession) {
                    if (stopped) { s.close(); done?.countDown(); return }
                    session = s
                    sessionTargets = targets
                    applyRequest(triggerFocus = false)
                    done?.countDown()
                }
                override fun onConfigureFailed(s: CameraCaptureSession) {
                    done?.countDown()
                    sink.onError("camera session configuration failed")
                }
            }, handler)
        } catch (e: Exception) {
            done?.countDown()
            sink.onError("camera: ${e.message}")
        }
    }

    private fun applyRequest(triggerFocus: Boolean) {
        val device = camera ?: return
        val s = session ?: return
        try {
            val b = device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            sessionTargets.forEach { b.addTarget(it) }
            b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(choice.fps, choice.fps))
            if (choice.stabilizationOff)
                b.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
            if (choice.fastNoiseReduction)
                b.set(CaptureRequest.NOISE_REDUCTION_MODE, CameraMetadata.NOISE_REDUCTION_MODE_FAST)
            if (choice.fastEdge) b.set(CaptureRequest.EDGE_MODE, CameraMetadata.EDGE_MODE_FAST)

            // Zoom
            if (Build.VERSION.SDK_INT >= 30) {
                b.set(CaptureRequest.CONTROL_ZOOM_RATIO, zoom)
            } else if (zoom > 1f) {
                val a = choice.activeArray
                val w = (a.width() / zoom).toInt()
                val h = (a.height() / zoom).toInt()
                b.set(CaptureRequest.SCALER_CROP_REGION, Rect(a.centerX() - w / 2, a.centerY() - h / 2,
                    a.centerX() + w / 2, a.centerY() + h / 2))
            }

            // Torch
            if (choice.hasFlash) {
                b.set(CaptureRequest.FLASH_MODE,
                    if (torch) CameraMetadata.FLASH_MODE_TORCH else CameraMetadata.FLASH_MODE_OFF)
            }

            // Focus: continuous unless the user tapped a point
            val point = focusPoint
            if (point == null) {
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
            } else {
                val region = meteringRegion(point)
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_AUTO)
                if (choice.maxAfRegions > 0) b.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(region))
                if (choice.maxAeRegions > 0) b.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(region))
            }
            s.setRepeatingRequest(b.build(), null, handler)
            if (triggerFocus && point != null) {
                b.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_START)
                s.capture(b.build(), null, handler)
            }
        } catch (e: Exception) {
            Log.w(TAG, "capture request failed: ${e.message}")
        }
    }

    private fun meteringRegion(p: PointF): MeteringRectangle {
        val a = choice.activeArray
        val half = (minOf(a.width(), a.height()) * 0.08f).toInt()
        val cx = (a.left + p.x * a.width()).toInt()
        val cy = (a.top + p.y * a.height()).toInt()
        val left = (cx - half).coerceIn(a.left, a.right - 2 * half)
        val top = (cy - half).coerceIn(a.top, a.bottom - 2 * half)
        return MeteringRectangle(left, top, 2 * half, 2 * half, MeteringRectangle.METERING_WEIGHT_MAX - 1)
    }

    // ---- controls (any thread) ----

    fun setZoom(ratio: Float) = handler.post {
        zoom = ratio.coerceIn(choice.zoomRange.lower, choice.zoomRange.upper)
        applyRequest(triggerFocus = false)
    }.let { }

    fun currentZoom(): Float = zoom

    fun setTorch(on: Boolean) = handler.post {
        torch = on && choice.hasFlash
        applyRequest(triggerFocus = false)
    }.let { }

    /** Focus (and meter) at a point in normalized sensor coordinates; null returns to continuous AF. */
    fun focusAt(point: PointF?) = handler.post {
        focusPoint = point
        applyRequest(triggerFocus = point != null)
    }.let { }

    fun setBitrate(bps: Int) = handler.post {
        bitrate = bps
        try {
            encoder?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, bps) })
        } catch (e: IllegalStateException) {
            Log.w(TAG, "bitrate change ignored: ${e.message}")
        }
    }.let { }

    fun requestKeyframe() = handler.post {
        try {
            encoder?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) })
        } catch (e: IllegalStateException) {
            Log.w(TAG, "keyframe request ignored: ${e.message}")
        }
    }.let { }

    fun stop() {
        stopped = true
        handler.post {
            try { session?.close() } catch (_: Exception) {}
            try { camera?.close() } catch (_: Exception) {}
            try { encoder?.stop() } catch (_: Exception) {}
            try { encoder?.release() } catch (_: Exception) {}
            encoderSurface?.release()
            session = null; camera = null; encoder = null; encoderSurface = null
            thread.quitSafely()
        }
    }

    private fun startEncoder() {
        val size = choice.size
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, size.width, size.height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, choice.fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            setInteger(MediaFormat.KEY_PRIORITY, 0)  // realtime
            setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel41)
            if (Build.VERSION.SDK_INT >= 29) {
                setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
                setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1)
            }
            if (Build.VERSION.SDK_INT >= 30) setInteger(MediaFormat.KEY_LATENCY, 1)
        }
        val codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        val caps = codec.codecInfo.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC)
        if (caps.encoderCapabilities.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)) {
            format.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
        }
        codec.setCallback(object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(codec: MediaCodec, index: Int) = Unit  // surface input

            override fun onOutputBufferAvailable(codec: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                if (stopped) return
                try {
                    val buffer = codec.getOutputBuffer(index)
                    if (buffer != null && info.size > 0) {
                        buffer.position(info.offset)
                        buffer.limit(info.offset + info.size)
                        val data = ByteArray(info.size)
                        buffer.get(data)
                        if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                            sink.onCodecConfig(data)
                        } else {
                            val key = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0
                            sink.onFrame(info.presentationTimeUs, key, data)
                        }
                    }
                    codec.releaseOutputBuffer(index, false)
                } catch (e: IllegalStateException) {
                    Log.w(TAG, "output after stop: ${e.message}")
                }
            }

            override fun onError(codec: MediaCodec, e: MediaCodec.CodecException) {
                if (!stopped) sink.onError("encoder: ${e.diagnosticInfo}")
            }

            override fun onOutputFormatChanged(codec: MediaCodec, format: MediaFormat) {
                Log.i(TAG, "encoder output format $format")
            }
        }, handler)
        try {
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        } catch (e: MediaCodec.CodecException) {
            // Some encoders reject the explicit profile/level; fall back to their defaults.
            Log.w(TAG, "configure with baseline profile failed, retrying with defaults", e)
            codec.reset()
            format.removeKey(MediaFormat.KEY_PROFILE)
            format.removeKey(MediaFormat.KEY_LEVEL)
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        }
        encoderSurface = codec.createInputSurface()
        codec.start()
        encoder = codec
    }

    companion object {
        private const val TAG = "PhoneCam"

        /** Picks a camera of the given facing, the best 16:9 size up to [maxWidth] and a fixed fps range. */
        fun choose(context: Context, facing: Int, maxWidth: Int, wantFps: Int = 30): CameraChoice? {
            val manager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
            for (id in manager.cameraIdList) {
                val c = manager.getCameraCharacteristics(id)
                if (c.get(CameraCharacteristics.LENS_FACING) != facing) continue
                val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: continue
                val sizes = map.getOutputSizes(MediaCodec::class.java) ?: continue
                val size = sizes
                    .filter { it.width <= maxWidth && it.width * 9 == it.height * 16 }
                    .maxByOrNull { it.width * it.height }
                    ?: sizes.filter { it.width <= maxWidth }.maxByOrNull { it.width * it.height }
                    ?: continue
                val ranges = c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: emptyArray()
                val fps = if (ranges.any { it.lower == wantFps && it.upper == wantFps }) wantFps
                else ranges.filter { it.lower == it.upper && it.upper <= wantFps }.maxOfOrNull { it.upper } ?: wantFps
                val zoomRange = if (Build.VERSION.SDK_INT >= 30) {
                    c.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) ?: Range(1f, 1f)
                } else {
                    Range(1f, c.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f)
                }
                val stab = c.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES) ?: IntArray(0)
                val nr = c.get(CameraCharacteristics.NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES) ?: IntArray(0)
                val edge = c.get(CameraCharacteristics.EDGE_AVAILABLE_EDGE_MODES) ?: IntArray(0)
                return CameraChoice(
                    id = id,
                    facing = facing,
                    size = size,
                    fps = fps,
                    sensorOrientation = c.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90,
                    hasFlash = c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true,
                    activeArray = c.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: Rect(0, 0, size.width, size.height),
                    zoomRange = Range(maxOf(1f, zoomRange.lower), zoomRange.upper),  // no ultra-wide switching
                    maxAfRegions = c.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF) ?: 0,
                    maxAeRegions = c.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AE) ?: 0,
                    stabilizationOff = stab.contains(CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF),
                    fastNoiseReduction = nr.contains(CameraMetadata.NOISE_REDUCTION_MODE_FAST),
                    fastEdge = edge.contains(CameraMetadata.EDGE_MODE_FAST),
                )
            }
            return null
        }

        /**
         * Clockwise rotation the PC must apply so frames are upright, given the display rotation
         * in degrees (Display.getRotation() * 90). Same formula as Camera2's JPEG_ORIENTATION.
         */
        fun rotationForPc(choice: CameraChoice, displayRotationDegrees: Int): Int {
            val deviceOrientation = (360 - displayRotationDegrees) % 360
            val signed = if (choice.facing == CameraCharacteristics.LENS_FACING_FRONT) -deviceOrientation else deviceOrientation
            return (choice.sensorOrientation + signed + 360) % 360
        }
    }
}

/**
 * The clock frame timestamps are on. Camera timestamps use either CLOCK_BOOTTIME
 * (elapsedRealtime) or CLOCK_MONOTONIC (nanoTime); they differ by the time the phone has spent
 * asleep, and devices don't always report correctly which one the encoder output carries.
 * So decide from the first frame: whichever clock is closer to its timestamp.
 */
class FrameClock {
    @Volatile private var useBootTime: Boolean? = null

    fun observeFrame(ptsUs: Long) {
        if (useBootTime != null) return
        val mono = System.nanoTime() / 1000
        val boot = SystemClock.elapsedRealtimeNanos() / 1000
        useBootTime = kotlin.math.abs(ptsUs - boot) < kotlin.math.abs(ptsUs - mono)
        Log.i("PhoneCam", "frame clock: ${if (useBootTime == true) "boottime" else "monotonic"} (asleep ${(boot - mono) / 1000} ms)")
    }

    /** Current time on the frame clock, or null until the first frame has been seen. */
    fun nowUs(): Long? = when (useBootTime) {
        true -> SystemClock.elapsedRealtimeNanos() / 1000
        false -> System.nanoTime() / 1000
        null -> null
    }
}
