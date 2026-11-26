package com.bubbleapps.bubblelink

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.PointF
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraConstrainedHighSpeedCaptureSession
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
import android.util.Rational
import android.view.Surface
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** Exposure: automatic (with compensation) or manual ISO + shutter time. */
data class Exposure(
    val manual: Boolean = false,
    val evIndex: Int = 0,          // auto: compensation in steps of CameraChoice.evStep
    val iso: Int = 400,            // manual
    val exposureNs: Long = 10_000_000L,  // manual (1/100 s)
)

/** Focus: automatic (continuous, or tap-to-focus) or a manual distance in diopters (1/metres, 0 = infinity). */
data class Focus(
    val manual: Boolean = false,
    val diopters: Float = 0f,
)

/** White balance: an Android AWB mode (auto or a preset) and whether it's locked. */
data class WhiteBalance(
    val mode: Int = CameraMetadata.CONTROL_AWB_MODE_AUTO,
    val locked: Boolean = false,
)

/**
 * Camera2 -> hardware H.264/HEVC encoder. The camera renders straight into the encoder's input
 * surface (no copies) and, while the app is visible, into an on-screen preview surface.
 * The preview can come and go (app in background, screen off) without stopping the encoder.
 *
 * 90/120 fps modes use a constrained high-speed session, in which Android only honours exposure
 * compensation, AE/AWB locks, zoom and focus regions; manual ISO/shutter and white-balance
 * presets need a normal session.
 *
 * Tuned for latency in normal sessions: preview template, video stabilization off, fast noise
 * reduction / edge enhancement.
 */
class CameraStreamer(
    private val context: Context,
    val choice: CameraChoice,
    val mode: StreamMode,
    initialBitrate: Int,
    initialExposure: Exposure,
    initialWhiteBalance: WhiteBalance,
    initialFocus: Focus,
    private val sink: Sink,
) {
    interface Sink {
        fun onCodecConfig(parameterSets: ByteArray)
        fun onFrame(captureTimeUs: Long, keyframe: Boolean, data: ByteArray)
        fun onError(message: String)
    }

    /** What a camera can do (independent of the stream mode). */
    data class CameraChoice(
        val id: String,
        val facing: Int,
        val sensorOrientation: Int,
        val hasFlash: Boolean,
        val activeArray: Rect,
        val zoomRange: Range<Float>,
        val maxAfRegions: Int,
        val maxAeRegions: Int,
        val stabilizationOff: Boolean,
        val fastNoiseReduction: Boolean,
        val fastEdge: Boolean,
        val evRange: Range<Int>,
        val evStep: Rational,
        val manualSensor: Boolean,
        val isoRange: Range<Int>?,
        val exposureRange: Range<Long>?,
        val awbModes: IntArray,
        /** Nearest focus distance in diopters; 0 means a fixed-focus lens (no manual focus). */
        val minFocusDiopters: Float,
        val characteristics: CameraCharacteristics,
    )

    private val thread = HandlerThread("BubbleLink camera").apply { start() }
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
    private var exposure = initialExposure
    private var whiteBalance = initialWhiteBalance
    private var focus = initialFocus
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

    @Suppress("DEPRECATION")  // the List<Surface> overloads are fine for our min SDK
    private fun createSession(done: CountDownLatch?) {
        val device = camera ?: run { done?.countDown(); return }
        val targets = listOfNotNull(encoderSurface, previewSurface?.takeIf { it.isValid })
        val callback = object : CameraCaptureSession.StateCallback() {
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
        }
        try {
            session?.close()
            session = null
            if (mode.highSpeed) device.createConstrainedHighSpeedCaptureSession(targets, callback, handler)
            else device.createCaptureSession(targets, callback, handler)
        } catch (e: Exception) {
            done?.countDown()
            sink.onError("camera: ${e.message}")
        }
    }

    private fun applyRequest(triggerFocus: Boolean) {
        val device = camera ?: return
        val s = session ?: return
        try {
            val template = if (mode.highSpeed) CameraDevice.TEMPLATE_RECORD else CameraDevice.TEMPLATE_PREVIEW
            val b = device.createCaptureRequest(template)
            sessionTargets.forEach { b.addTarget(it) }
            b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, Range(mode.fps, mode.fps))
            if (!mode.highSpeed) {
                if (choice.stabilizationOff)
                    b.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE, CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF)
                if (choice.fastNoiseReduction)
                    b.set(CaptureRequest.NOISE_REDUCTION_MODE, CameraMetadata.NOISE_REDUCTION_MODE_FAST)
                if (choice.fastEdge) b.set(CaptureRequest.EDGE_MODE, CameraMetadata.EDGE_MODE_FAST)
            }

            // Exposure
            val e = exposure
            if (e.manual && choice.manualSensor && !mode.highSpeed) {
                val frameNs = 1_000_000_000L / mode.fps
                b.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
                b.set(CaptureRequest.SENSOR_SENSITIVITY, choice.isoRange?.clamp(e.iso) ?: e.iso)
                b.set(CaptureRequest.SENSOR_EXPOSURE_TIME,
                    (choice.exposureRange?.clamp(e.exposureNs) ?: e.exposureNs).coerceAtMost(frameNs))
                b.set(CaptureRequest.SENSOR_FRAME_DURATION, frameNs)
            } else {
                b.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)
                b.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, choice.evRange.clamp(e.evIndex))
            }

            // White balance (presets need a normal session; the lock works everywhere)
            if (!mode.highSpeed) b.set(CaptureRequest.CONTROL_AWB_MODE, whiteBalance.mode)
            b.set(CaptureRequest.CONTROL_AWB_LOCK, whiteBalance.locked)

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

            // Focus: manual distance, tap-to-focus point, or continuous
            val point = focusPoint
            if (focus.manual && choice.minFocusDiopters > 0f && !mode.highSpeed) {
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
                b.set(CaptureRequest.LENS_FOCUS_DISTANCE, focus.diopters.coerceIn(0f, choice.minFocusDiopters))
            } else if (point == null) {
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
            } else {
                val region = meteringRegion(point)
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_AUTO)
                if (choice.maxAfRegions > 0) b.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(region))
                if (choice.maxAeRegions > 0) b.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(region))
            }

            val tapFocus = triggerFocus && point != null && !focus.manual
            if (s is CameraConstrainedHighSpeedCaptureSession) {
                s.setRepeatingBurst(s.createHighSpeedRequestList(b.build()), null, handler)
                if (tapFocus) {
                    b.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_START)
                    s.captureBurst(s.createHighSpeedRequestList(b.build()), null, handler)
                }
            } else {
                s.setRepeatingRequest(b.build(), null, handler)
                if (tapFocus) {
                    b.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_START)
                    s.capture(b.build(), null, handler)
                }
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
        if (focus.manual) focus = focus.copy(manual = false)  // tapping hands focus back to the camera
        applyRequest(triggerFocus = point != null)
    }.let { }

    fun setExposure(value: Exposure) = handler.post {
        exposure = value
        applyRequest(triggerFocus = false)
    }.let { }

    fun setFocus(value: Focus) = handler.post {
        focus = value
        if (value.manual) focusPoint = null
        applyRequest(triggerFocus = false)
    }.let { }

    fun setWhiteBalance(value: WhiteBalance) = handler.post {
        whiteBalance = value
        applyRequest(triggerFocus = false)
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
        val format = MediaFormat.createVideoFormat(mode.mime, mode.width, mode.height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
            setInteger(MediaFormat.KEY_FRAME_RATE, mode.fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            setInteger(MediaFormat.KEY_PRIORITY, 0)  // realtime
            if (mode.fps > 30) setInteger(MediaFormat.KEY_OPERATING_RATE, mode.fps)
            if (mode.isHevc) setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.HEVCProfileMain)
            else setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            if (Build.VERSION.SDK_INT >= 29) {
                setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
                setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1)
            }
            if (Build.VERSION.SDK_INT >= 30) setInteger(MediaFormat.KEY_LATENCY, 1)
        }
        val codec = MediaCodec.createByCodecName(mode.encoderName)
        val caps = codec.codecInfo.getCapabilitiesForType(mode.mime)
        if (caps.encoderCapabilities?.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR) == true) {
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
            // Some encoders reject the explicit profile; fall back to their defaults.
            Log.w(TAG, "configure with explicit profile failed, retrying with defaults", e)
            codec.reset()
            format.removeKey(MediaFormat.KEY_PROFILE)
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        }
        encoderSurface = codec.createInputSurface()
        codec.start()
        encoder = codec
    }

    companion object {
        private const val TAG = "BubbleLink"

        /** The first camera facing [facing], with what it can do. */
        fun choose(context: Context, facing: Int): CameraChoice? {
            val manager = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
            for (id in manager.cameraIdList) {
                val c = manager.getCameraCharacteristics(id)
                if (c.get(CameraCharacteristics.LENS_FACING) != facing) continue
                if (c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) == null) continue
                val zoomRange = if (Build.VERSION.SDK_INT >= 30) {
                    c.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) ?: Range(1f, 1f)
                } else {
                    Range(1f, c.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f)
                }
                val stab = c.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES) ?: IntArray(0)
                val nr = c.get(CameraCharacteristics.NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES) ?: IntArray(0)
                val edge = c.get(CameraCharacteristics.EDGE_AVAILABLE_EDGE_MODES) ?: IntArray(0)
                val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
                val activeArray = c.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: Rect(0, 0, 1920, 1080)
                return CameraChoice(
                    id = id,
                    facing = facing,
                    sensorOrientation = c.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90,
                    hasFlash = c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true,
                    activeArray = activeArray,
                    zoomRange = Range(maxOf(1f, zoomRange.lower), zoomRange.upper),  // no ultra-wide switching
                    maxAfRegions = c.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF) ?: 0,
                    maxAeRegions = c.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AE) ?: 0,
                    stabilizationOff = stab.contains(CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF),
                    fastNoiseReduction = nr.contains(CameraMetadata.NOISE_REDUCTION_MODE_FAST),
                    fastEdge = edge.contains(CameraMetadata.EDGE_MODE_FAST),
                    evRange = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE) ?: Range(0, 0),
                    evStep = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP) ?: Rational(1, 3),
                    manualSensor = caps.contains(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR),
                    isoRange = c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE),
                    exposureRange = c.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE),
                    awbModes = c.get(CameraCharacteristics.CONTROL_AWB_AVAILABLE_MODES) ?: intArrayOf(CameraMetadata.CONTROL_AWB_MODE_AUTO),
                    minFocusDiopters = if (caps.contains(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR))
                        c.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f else 0f,
                    characteristics = c,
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
        Log.i("BubbleLink", "frame clock: ${if (useBootTime == true) "boottime" else "monotonic"} (asleep ${(boot - mono) / 1000} ms)")
    }

    /** Current time on the frame clock, or null until the first frame has been seen. */
    fun nowUs(): Long? = when (useBootTime) {
        true -> SystemClock.elapsedRealtimeNanos() / 1000
        false -> System.nanoTime() / 1000
        null -> null
    }
}
