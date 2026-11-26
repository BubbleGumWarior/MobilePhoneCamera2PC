package com.phonecam.app

import android.Manifest
import android.app.Activity
import android.content.ComponentName
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.graphics.PointF
import android.hardware.camera2.CameraCharacteristics
import android.hardware.display.DisplayManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.TextView
import com.google.mlkit.vision.barcode.common.Barcode
import com.google.mlkit.vision.codescanner.GmsBarcodeScannerOptions
import com.google.mlkit.vision.codescanner.GmsBarcodeScanning

/**
 * Pair once by scanning the QR code in the desktop app, then press Start: the phone finds the
 * PC on the Wi-Fi and streams its camera over an encrypted connection. Streaming runs in a
 * foreground service, so it continues with the app in the background or the screen off.
 *
 * On the preview: pinch to zoom, tap to focus there, double-tap to return to auto-focus.
 */
class MainActivity : Activity() {
    private lateinit var preview: SurfaceView
    private lateinit var status: TextView
    private lateinit var pcLabel: TextView
    private lateinit var startButton: Button
    private lateinit var pairButton: Button
    private lateinit var facingButton: Button
    private lateinit var qualityButton: Button
    private lateinit var torchButton: Button

    private val ui = Handler(Looper.getMainLooper())
    private val prefs by lazy { getSharedPreferences("settings", MODE_PRIVATE) }
    private var facing = CameraCharacteristics.LENS_FACING_BACK
    private var quality = StreamingService.Quality.FULL_HD
    private var surfaceReady = false
    private var previewAttached = false
    private var message: String? = null

    private var pc: PairedPc? = null
    /** Set while pairing: the PC from the scanned QR code and its one-time code. */
    private var pairing: PairingInfo? = null
    private var startWhenBound = false

    private var service: StreamingService? = null
    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
            val s = (binder as StreamingService.LocalBinder).service
            service = s
            s.listener = serviceListener
            s.setDisplayRotation(displayRotationDegrees())
            if (s.isStreaming) {
                facing = s.facing
                quality = s.quality
                s.choice?.let { sizePreviewFor(it) }
            }
            if (startWhenBound) {
                startWhenBound = false
                beginStreaming()
            }
            refreshButtons()
        }

        override fun onServiceDisconnected(name: ComponentName?) {
            service = null
        }
    }

    private val serviceListener = object : StreamingService.Listener {
        override fun onPaired(pc: PairedPc) {
            this@MainActivity.pc = pc
            showPc()
        }

        override fun onStopped(message: String?) {
            this@MainActivity.message = message
            detachPreview()
            refreshButtons()
        }

        override fun onCameraChanged(choice: CameraStreamer.CameraChoice) {
            sizePreviewFor(choice)
            refreshButtons()
        }
    }

    private val displayListener = object : DisplayManager.DisplayListener {
        override fun onDisplayChanged(displayId: Int) { service?.setDisplayRotation(displayRotationDegrees()) }
        override fun onDisplayAdded(displayId: Int) = Unit
        override fun onDisplayRemoved(displayId: Int) = Unit
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        preview = findViewById(R.id.preview)
        status = findViewById(R.id.status)
        pcLabel = findViewById(R.id.pcLabel)
        startButton = findViewById(R.id.start)
        pairButton = findViewById(R.id.pair)
        facingButton = findViewById(R.id.facing)
        qualityButton = findViewById(R.id.quality)
        torchButton = findViewById(R.id.torch)

        facing = prefs.getInt("facing", CameraCharacteristics.LENS_FACING_BACK)
        quality = StreamingService.Quality.entries.getOrElse(prefs.getInt("quality", 1)) { StreamingService.Quality.FULL_HD }
        pc = PairedPc.load(this)
        showPc()
        Thread { PhoneIdentity.ensure() }.start()  // key generation can take a moment the first time

        startButton.setOnClickListener {
            when {
                service?.isStreaming == true -> service?.stop(null)
                pc == null -> status.text = "Pair with your PC first: tap Pair and scan the code in the PhoneCam desktop app"
                else -> requestStart()
            }
        }
        pairButton.setOnClickListener { scanPairingCode() }
        facingButton.setOnClickListener {
            facing = if (facing == CameraCharacteristics.LENS_FACING_BACK) CameraCharacteristics.LENS_FACING_FRONT
            else CameraCharacteristics.LENS_FACING_BACK
            prefs.edit().putInt("facing", facing).apply()
            detachPreview()
            service?.switchCamera(facing)
            refreshButtons()
        }
        qualityButton.setOnClickListener {
            quality = if (quality == StreamingService.Quality.FULL_HD) StreamingService.Quality.HD
            else StreamingService.Quality.FULL_HD
            prefs.edit().putInt("quality", quality.ordinal).apply()
            detachPreview()
            service?.changeQuality(quality)
            refreshButtons()
        }
        torchButton.setOnClickListener {
            service?.toggleTorch()
            refreshButtons()
        }

        setUpGestures()
        preview.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) { surfaceReady = true }
            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) { attachPreviewIfReady() }
            override fun surfaceDestroyed(holder: SurfaceHolder) {
                surfaceReady = false
                detachPreview()  // waits until the camera has let go of the surface
            }
        })
        refreshButtons()
    }

    override fun onStart() {
        super.onStart()
        bindService(Intent(this, StreamingService::class.java), connection, BIND_AUTO_CREATE)
        getSystemService(DisplayManager::class.java).registerDisplayListener(displayListener, ui)
        ui.post(statusTick)
    }

    override fun onStop() {
        ui.removeCallbacks(statusTick)
        getSystemService(DisplayManager::class.java).unregisterDisplayListener(displayListener)
        detachPreview()
        service?.listener = null
        unbindService(connection)
        service = null
        super.onStop()
    }

    private fun showPc() {
        pcLabel.text = pc?.let { "PC: ${it.name}" } ?: "Not paired"
        pairButton.text = if (pc == null) "Pair" else "Re-pair"
    }

    private fun refreshButtons() {
        val s = service
        val streaming = s?.isStreaming == true
        startButton.text = if (streaming) "Stop" else "Start"
        facingButton.text = if (facing == CameraCharacteristics.LENS_FACING_BACK) "Back" else "Front"
        qualityButton.text = quality.label
        val hasFlash = s?.choice?.hasFlash == true
        torchButton.isEnabled = streaming && hasFlash
        torchButton.text = if (s?.torchOn == true) "Light on" else "Light"
    }

    private val statusTick = object : Runnable {
        override fun run() {
            val s = service
            status.text = when {
                s != null && s.isStreaming -> buildString {
                    append(s.connectionText).append('\n')
                    s.choice?.let { append("${it.size.width}x${it.size.height}  ") }
                    append("${s.sentFps} fps  ${"%.1f".format(s.sentMbps)} Mbit/s  encode ${s.encoderLatencyMs} ms")
                    if (s.currentZoom() > 1.01f) append("  zoom ${"%.1f".format(s.currentZoom())}x")
                    if (s.thermalStatus >= 2) append("\nphone is warm: quality reduced")
                    append("\nkeeps streaming with the screen off — stop from the notification")
                }
                message != null -> message!!
                else -> "Not streaming"
            }
            ui.postDelayed(this, 500)
        }
    }

    // ---- pairing ----

    private fun scanPairingCode() {
        service?.stop(null)
        val options = GmsBarcodeScannerOptions.Builder().setBarcodeFormats(Barcode.FORMAT_QR_CODE).build()
        GmsBarcodeScanning.getClient(this, options).startScan()
            .addOnSuccessListener { barcode ->
                val info = barcode.rawValue?.let { PairingInfo.parse(it) }
                if (info == null) {
                    message = "That isn't a PhoneCam pairing code"
                    return@addOnSuccessListener
                }
                pairing = info
                message = "Pairing with ${info.pc.name}…"
                requestStart()
            }
            .addOnCanceledListener { message = "Pairing cancelled" }
            .addOnFailureListener { e -> message = "Scanner unavailable: ${e.message}" }
    }

    // ---- streaming ----

    private fun requestStart() {
        val needed = mutableListOf<String>()
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED)
            needed += Manifest.permission.CAMERA
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED &&
            !prefs.getBoolean("askedNotifications", false)) {
            needed += Manifest.permission.POST_NOTIFICATIONS
            prefs.edit().putBoolean("askedNotifications", true).apply()
        }
        if (needed.isNotEmpty()) {
            requestPermissions(needed.toTypedArray(), REQ_PERMISSIONS)
            return
        }
        if (Lan.current(this) == null) {
            message = "Connect to the same Wi-Fi as your PC (mobile data is never used)"
            return
        }
        message = null
        // Started *and* bound: keeps running after the activity goes away.
        startForegroundService(Intent(this, StreamingService::class.java))
        if (service != null) beginStreaming() else startWhenBound = true
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<String>, results: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, results)
        if (requestCode != REQ_PERMISSIONS) return
        if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) requestStart()
        else message = "Camera permission is needed to stream"
    }

    private fun beginStreaming() {
        val s = service ?: return
        val pairingNow = pairing
        val target = pairingNow?.pc ?: pc ?: return
        pairing = null
        detachPreview()
        s.begin(target, pairingNow?.code, facing, quality, displayRotationDegrees())
        refreshButtons()
    }

    // ---- preview surface ----

    /** The preview surface must have exactly the camera's output size before the camera uses it. */
    private fun sizePreviewFor(choice: CameraStreamer.CameraChoice) {
        fitPreview(choice.size.width, choice.size.height)
        preview.holder.setFixedSize(choice.size.width, choice.size.height)
        attachPreviewIfReady()
    }

    private fun attachPreviewIfReady() {
        val s = service ?: return
        val size = s.choice?.size ?: return
        val frame = preview.holder.surfaceFrame
        if (!surfaceReady || previewAttached || frame.width() != size.width || frame.height() != size.height) return
        previewAttached = true
        s.setPreview(preview.holder.surface, wait = false)
    }

    private fun detachPreview() {
        if (!previewAttached) return
        previewAttached = false
        service?.setPreview(null, wait = true)
    }

    private fun fitPreview(w: Int, h: Int) {
        val parent = preview.parent as FrameLayout
        val pw = parent.width.takeIf { it > 0 } ?: resources.displayMetrics.widthPixels
        val ph = parent.height.takeIf { it > 0 } ?: resources.displayMetrics.heightPixels
        val scale = minOf(pw.toFloat() / w, ph.toFloat() / h)
        preview.layoutParams = (preview.layoutParams as FrameLayout.LayoutParams).apply {
            width = (w * scale).toInt()
            height = (h * scale).toInt()
        }
    }

    @Suppress("DEPRECATION")
    private fun displayRotationDegrees(): Int {
        val rotation = if (Build.VERSION.SDK_INT >= 30) display?.rotation ?: 1 else windowManager.defaultDisplay.rotation
        return rotation * 90
    }

    // ---- gestures: pinch zoom, tap focus, double-tap auto-focus ----

    private fun setUpGestures() {
        val scale = ScaleGestureDetector(this, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val s = service ?: return false
                s.setZoom(s.currentZoom() * detector.scaleFactor)
                return true
            }
        })
        val taps = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean {
                val s = service ?: return false
                val choice = s.choice ?: return false
                s.focusAt(viewToSensor(e.x / preview.width, e.y / preview.height, choice))
                message = null
                return true
            }

            override fun onDoubleTap(e: MotionEvent): Boolean {
                service?.focusAt(null)
                return true
            }
        })
        preview.setOnTouchListener { _, event ->
            scale.onTouchEvent(event)
            if (!scale.isInProgress) taps.onTouchEvent(event)
            true
        }
    }

    /** Maps a normalized point on the on-screen preview to normalized sensor coordinates. */
    private fun viewToSensor(u0: Float, v0: Float, choice: CameraStreamer.CameraChoice): PointF {
        // The front preview is shown mirrored; undo that first.
        val u = if (choice.facing == CameraCharacteristics.LENS_FACING_FRONT) 1f - u0 else u0
        val v = v0
        // Rotation from the sensor image to the screen, as for the PC (mirror aside).
        return when (CameraStreamer.rotationForPc(choice, displayRotationDegrees())) {
            90 -> PointF(v, 1f - u)
            180 -> PointF(1f - u, 1f - v)
            270 -> PointF(1f - v, u)
            else -> PointF(u, v)
        }
    }

    companion object {
        private const val REQ_PERMISSIONS = 1
    }
}
