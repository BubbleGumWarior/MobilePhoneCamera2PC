package com.bubbleapps.bubblelink

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.SharedPreferences
import android.content.pm.ServiceInfo
import android.graphics.PointF
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraMetadata
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Binder
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.view.Surface
import java.util.concurrent.atomic.AtomicLong

/**
 * Runs the stream as a foreground service (type "camera"), so it keeps going when the app is in
 * the background or the screen is off. Holds the camera/encoder, the connection, Wi-Fi and wake
 * locks, adapts the bitrate to the network and the phone's temperature, and remembers the
 * user's resolution / frame rate / exposure / white balance choices.
 */
class StreamingService : Service() {

    /** What the activity needs to show. Read on the main thread. */
    interface Listener {
        fun onPaired(pc: PairedPc)
        fun onStopped(message: String?)
        fun onCameraChanged(choice: CameraStreamer.CameraChoice, mode: StreamMode)
    }

    inner class LocalBinder : Binder() {
        val service: StreamingService get() = this@StreamingService
    }

    private val binder = LocalBinder()
    private val main = Handler(Looper.getMainLooper())
    private val prefs: SharedPreferences by lazy { getSharedPreferences("settings", MODE_PRIVATE) }
    var listener: Listener? = null

    private var pc: PairedPc? = null
    private var client: StreamClient? = null
    private var streamer: CameraStreamer? = null
    private var clock = FrameClock()
    private var wakeLock: PowerManager.WakeLock? = null
    private var wifiLock: WifiManager.WifiLock? = null
    private var displayRotation = 90
    private var preview: Surface? = null

    // ---- user settings (persisted) ----
    val facing: Int get() = prefs.getInt("facing", CameraCharacteristics.LENS_FACING_BACK)
    val wantHeight: Int get() = prefs.getInt("height", 1080)
    val wantFps: Int get() = prefs.getInt("fps", 30)
    var exposure: Exposure
        get() = Exposure(prefs.getBoolean("aeManual", false), prefs.getInt("ev", 0), prefs.getInt("iso", 400),
            prefs.getLong("exposureNs", 10_000_000L))
        private set(v) {
            prefs.edit().putBoolean("aeManual", v.manual).putInt("ev", v.evIndex).putInt("iso", v.iso)
                .putLong("exposureNs", v.exposureNs).apply()
        }
    var focus: Focus
        get() = Focus(prefs.getBoolean("mfManual", false), prefs.getFloat("mfDiopters", 0f))
        private set(v) {
            prefs.edit().putBoolean("mfManual", v.manual).putFloat("mfDiopters", v.diopters).apply()
        }
    var whiteBalance: WhiteBalance
        get() = WhiteBalance(prefs.getInt("awb", CameraMetadata.CONTROL_AWB_MODE_AUTO), prefs.getBoolean("awbLock", false))
        private set(v) {
            prefs.edit().putInt("awb", v.mode).putBoolean("awbLock", v.locked).apply()
        }

    // ---- status shown in the activity ----
    @Volatile var connectionText = "not streaming"
        private set
    val isStreaming: Boolean get() = client != null
    val choice: CameraStreamer.CameraChoice? get() = streamer?.choice
    val mode: StreamMode? get() = streamer?.mode
    /** Modes the current camera + PC support (for the settings panel). */
    var modes: List<StreamMode> = emptyList()
        private set
    var torchOn = false
        private set

    // Per-second measurements
    private val encodeLatencySumUs = AtomicLong()
    private val encodeLatencyCount = AtomicLong()
    private var lastDropped = 0L
    private var lastFramesSent = 0L
    private var lastBytesSent = 0L
    var sentFps = 0L
        private set
    var sentMbps = 0.0
        private set
    var encoderLatencyMs = 0
        private set
    private var targetBitrate = 8_000_000
    private var cleanSeconds = 0
    var thermalStatus = 0
        private set

    override fun onBind(intent: Intent?): IBinder = binder

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) stop(null)
        return START_NOT_STICKY  // the camera can't be restarted from the background anyway
    }

    override fun onDestroy() {
        stop(null)
        super.onDestroy()
    }

    // ---- control (main thread) ----

    /** Starts streaming. Must be called while the app is visible (camera foreground-service rules). */
    fun begin(target: PairedPc, pairingCode: String?, displayRotation: Int) {
        if (isStreaming) stop(null)
        pc = target
        this.displayRotation = displayRotation
        startForegroundNotification("Connecting to ${target.name}…")
        acquireLocks()

        clock = FrameClock()
        val c = StreamClient(this, target, pairingCode, "${Build.MANUFACTURER} ${Build.MODEL}", { clock.nowUs() },
            object : StreamClient.Listener {
                override fun onStatus(text: String) { main.post { connectionText = text } }

                override fun onAuthenticated(serverName: String, host: String, paired: Boolean) {
                    main.post {
                        val updated = (pc ?: target).copy(name = serverName, lastHost = host)
                        updated.save(this@StreamingService)
                        pc = updated
                        connectionText = if (paired) "paired with $serverName (encrypted)" else "streaming to $serverName (encrypted)"
                        updateNotification("Streaming to $serverName")
                        listener?.onPaired(updated)
                    }
                }

                override fun onCapabilities(codecMask: Int) {
                    main.post {
                        val current = pc ?: return@post
                        if (current.codecs == codecMask) return@post
                        val updated = current.copy(codecs = codecMask)
                        updated.save(this@StreamingService)
                        pc = updated
                        // The PC decodes different codecs than we assumed: re-pick the mode.
                        if (isStreaming) restartCamera()
                    }
                }

                override fun onSetMode(height: Int, fps: Int) { main.post { changeMode(height, fps) } }

                override fun onFatal(message: String) { main.post { stop(message) } }

                override fun onKeyframeRequested() { streamer?.requestKeyframe() }
            })
        client = c
        c.start()
        startCamera()
        main.post(tick)
    }

    fun stop(message: String?) {
        main.removeCallbacks(tick)
        streamer?.stop()
        client?.stop()
        streamer = null
        client = null
        torchOn = false
        connectionText = message ?: "not streaming"
        releaseLocks()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
        listener?.onStopped(message)
    }

    fun setPreview(surface: Surface?, wait: Boolean) {
        preview = surface
        streamer?.setPreviewSurface(surface, wait)
    }

    fun setDisplayRotation(degrees: Int) {
        if (degrees == displayRotation) return
        displayRotation = degrees
        sendOrientation()
    }

    fun switchCamera(newFacing: Int) {
        prefs.edit().putInt("facing", newFacing).apply()
        if (isStreaming) restartCamera()
    }

    /** Resolution (height) and frame rate; snaps to the nearest supported combination. */
    fun changeMode(height: Int, fps: Int) {
        prefs.edit().putInt("height", height).putInt("fps", fps).apply()
        if (isStreaming && (mode?.height != height || mode?.fps != fps)) restartCamera()
    }

    fun changeExposure(value: Exposure) {
        exposure = value
        streamer?.setExposure(value)
    }

    fun changeFocus(value: Focus) {
        focus = value
        streamer?.setFocus(value)
    }

    fun changeWhiteBalance(value: WhiteBalance) {
        whiteBalance = value
        streamer?.setWhiteBalance(value)
    }

    fun setZoom(ratio: Float) = streamer?.setZoom(ratio)
    fun currentZoom(): Float = streamer?.currentZoom() ?: 1f
    /** Tap-to-focus (or null: continuous). Turns manual focus off, as the camera now decides. */
    fun focusAt(point: PointF?) {
        if (focus.manual) focus = focus.copy(manual = false)
        streamer?.focusAt(point)
    }

    fun toggleTorch(): Boolean {
        val s = streamer ?: return false
        if (!s.choice.hasFlash) return false
        torchOn = !torchOn
        s.setTorch(torchOn)
        return torchOn
    }

    /** Modes for the camera currently selected in settings, even when not streaming. */
    fun modesForSettings(): Pair<CameraStreamer.CameraChoice?, List<StreamMode>> {
        if (isStreaming) return choice to modes
        val choice = CameraStreamer.choose(this, facing) ?: return null to emptyList()
        val codecs = pc?.codecs ?: PairedPc.load(this)?.codecs ?: Protocol.MASK_H264
        return choice to StreamModes.detect(choice.characteristics, codecs)
    }

    // ---- camera ----

    private fun startCamera() {
        val c = client ?: return
        val choice = CameraStreamer.choose(this, facing)
        if (choice == null) {
            stop("No suitable camera found")
            return
        }
        modes = StreamModes.detect(choice.characteristics, pc?.codecs ?: Protocol.MASK_H264)
        val mode = StreamModes.pick(modes, wantHeight, wantFps)
        if (mode == null) {
            stop("This camera can't stream in any supported format")
            return
        }
        targetBitrate = mode.bitrate()
        cleanSeconds = 0
        val s = CameraStreamer(this, choice, mode, targetBitrate, exposure, whiteBalance, focus, object : CameraStreamer.Sink {
            override fun onCodecConfig(parameterSets: ByteArray) =
                c.setCodecConfig(mode.codecId, mode.width, mode.height, mode.fps, parameterSets)

            override fun onFrame(captureTimeUs: Long, keyframe: Boolean, data: ByteArray) {
                clock.observeFrame(captureTimeUs)
                clock.nowUs()?.let { now ->
                    encodeLatencySumUs.addAndGet(now - captureTimeUs)
                    encodeLatencyCount.incrementAndGet()
                }
                c.offerFrame(captureTimeUs, keyframe, data)
            }

            override fun onError(message: String) { main.post { stop("Camera: $message") } }
        })
        streamer = s
        torchOn = false
        sendOrientation()
        c.setModes(Protocol.modes(modes, modes.indexOf(mode)))
        // Preview only once it has the right size; the activity re-attaches it.
        s.start(null)
        listener?.onCameraChanged(choice, mode)
    }

    private fun restartCamera() {
        streamer?.let { old ->
            // A surface can only feed one camera session: take the preview off the old one first.
            if (preview != null) old.setPreviewSurface(null, wait = true)
            old.stop()
        }
        streamer = null
        preview = null  // the activity re-attaches it once sized for the new mode
        startCamera()
    }

    private fun sendOrientation() {
        val choice = streamer?.choice ?: return
        client?.setOrientation(CameraStreamer.rotationForPc(choice, displayRotation), mirror = false)
    }

    // ---- once a second: stats, adaptive bitrate, thermal ----

    private val tick = object : Runnable {
        override fun run() {
            val c = client ?: return
            val s = streamer

            val frames = c.framesSent.get()
            val bytes = c.bytesSent.get()
            sentFps = frames - lastFramesSent
            sentMbps = (bytes - lastBytesSent) * 8 / 1e6
            lastFramesSent = frames
            lastBytesSent = bytes
            val count = encodeLatencyCount.getAndSet(0)
            encoderLatencyMs = if (count > 0) (encodeLatencySumUs.getAndSet(0) / count / 1000).toInt() else 0
            val dropped = c.framesDropped.get()
            val droppedNow = (dropped - lastDropped).toInt()
            lastDropped = dropped

            val power = getSystemService(PowerManager::class.java)
            thermalStatus = if (Build.VERSION.SDK_INT >= 29) power.currentThermalStatus else 0
            if (Build.VERSION.SDK_INT >= 29 && thermalStatus >= PowerManager.THERMAL_STATUS_CRITICAL) {
                stop("Stopped: the phone is too hot")
                return
            }

            if (s != null) adaptBitrate(s, droppedNow)

            val battery = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            val tempDeci = battery?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0
            val level = battery?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
            val scale = battery?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
            val percent = if (level >= 0 && scale > 0) level * 100 / scale else 0
            c.sendStats(Protocol.stats(encoderLatencyMs, tempDeci, percent, thermalStatus, s?.bitrate ?: 0, droppedNow))

            main.postDelayed(this, 1000)
        }
    }

    /**
     * Back off quickly when frames had to be dropped (the network can't keep up), creep back up
     * after a while without drops. The ceiling shrinks when the phone heats up.
     */
    private fun adaptBitrate(s: CameraStreamer, droppedNow: Int) {
        val thermalFactor = when {
            Build.VERSION.SDK_INT < 29 -> 1.0
            thermalStatus >= PowerManager.THERMAL_STATUS_SEVERE -> 0.5
            thermalStatus >= PowerManager.THERMAL_STATUS_MODERATE -> 0.75
            else -> 1.0
        }
        val full = s.mode.bitrate()
        val ceiling = (full * thermalFactor).toInt()
        val floor = full / 4
        var next = targetBitrate
        if (droppedNow > 0) {
            next = (targetBitrate * 0.7).toInt()
            cleanSeconds = 0
        } else if (++cleanSeconds >= 5) {
            next = (targetBitrate * 1.15).toInt()
            cleanSeconds = 0
        }
        next = next.coerceIn(floor, ceiling)
        if (next != targetBitrate) {
            targetBitrate = next
            s.setBitrate(next)
        }
    }

    // ---- foreground service plumbing ----

    private fun startForegroundNotification(text: String) {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL, "Streaming", NotificationManager.IMPORTANCE_LOW).apply {
                description = "Shown while BubbleLink streams your camera to your PC"
            })
        val notification = buildNotification(text)
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun updateNotification(text: String) {
        getSystemService(NotificationManager::class.java).notify(NOTIFICATION_ID, buildNotification(text))
    }

    private fun buildNotification(text: String): Notification {
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        val stop = PendingIntent.getService(this, 1, Intent(this, StreamingService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_bubblelink)
            .setContentTitle("BubbleLink")
            .setContentText(text)
            .setOngoing(true)
            .setContentIntent(open)
            .addAction(Notification.Action.Builder(null, "Stop", stop).build())
            .build()
    }

    private fun acquireLocks() {
        val power = getSystemService(PowerManager::class.java)
        wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "BubbleLink:stream").apply {
            setReferenceCounted(false)
            acquire(12 * 60 * 60 * 1000L)  // safety cap; released on stop
        }
        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        @Suppress("DEPRECATION")
        val mode = if (Build.VERSION.SDK_INT >= 29) WifiManager.WIFI_MODE_FULL_LOW_LATENCY else WifiManager.WIFI_MODE_FULL_HIGH_PERF
        wifiLock = wifi.createWifiLock(mode, "BubbleLink").apply {
            setReferenceCounted(false)
            acquire()
        }
    }

    private fun releaseLocks() {
        wakeLock?.takeIf { it.isHeld }?.release()
        wifiLock?.takeIf { it.isHeld }?.release()
        wakeLock = null
        wifiLock = null
    }

    companion object {
        private const val CHANNEL = "streaming"
        private const val NOTIFICATION_ID = 1
        const val ACTION_STOP = "com.bubbleapps.bubblelink.STOP"
    }
}
