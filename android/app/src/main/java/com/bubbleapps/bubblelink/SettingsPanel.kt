package com.bubbleapps.bubblelink

import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.hardware.camera2.CameraMetadata
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import kotlin.math.exp
import kotlin.math.ln
import kotlin.math.roundToInt
import kotlin.math.roundToLong

/**
 * The phone's settings panel: resolution, frame rate, exposure (auto + compensation, or manual
 * ISO + shutter) and white balance (presets + lock). Built in code from plain widgets.
 */
class SettingsPanel(private val context: Context, private val root: LinearLayout, private val actions: Actions) {

    interface Actions {
        fun onModeSelected(height: Int, fps: Int)
        fun onExposureChanged(exposure: Exposure)
        fun onWhiteBalanceChanged(whiteBalance: WhiteBalance)
        fun onFocusChanged(focus: Focus)
    }

    /** Everything the panel shows. */
    data class State(
        val choice: CameraStreamer.CameraChoice?,
        val modes: List<StreamMode>,
        val wantHeight: Int,
        val wantFps: Int,
        val exposure: Exposure,
        val whiteBalance: WhiteBalance,
        val focus: Focus,
        val pcKnowsHevc: Boolean,
    )

    private var state: State? = null

    fun render(s: State) {
        state = s
        root.removeAllViews()
        val active = StreamModes.pick(s.modes, s.wantHeight, s.wantFps)

        // ---- stream ----
        header("Resolution")
        row {
            for (res in StreamModes.RESOLUTIONS) {
                val h = res.height
                chip(StreamModes.label(h), selected = active?.height == h, enabled = s.modes.any { it.height == h }) {
                    val fps = s.modes.filter { it.height == h }.let { list ->
                        list.firstOrNull { it.fps == s.wantFps }?.fps ?: list.maxOf { it.fps }
                    }
                    actions.onModeSelected(h, fps)
                    render(s.copy(wantHeight = h, wantFps = fps))
                }
            }
        }
        header("Frame rate")
        row {
            for (fps in StreamModes.FRAME_RATES) {
                val height = active?.height ?: s.wantHeight
                chip("$fps", selected = active?.fps == fps, enabled = s.modes.any { it.height == height && it.fps == fps }) {
                    actions.onModeSelected(height, fps)
                    render(s.copy(wantHeight = height, wantFps = fps))
                }
            }
        }
        note(when {
            active == null -> "No stream mode available for this camera."
            else -> "${active.width}x${active.height} at ${active.fps} fps · ${active.codecName} · " +
                "${"%.0f".format(active.bitrate() / 1e6)} Mbit/s" + if (active.highSpeed) " · high-speed mode" else ""
        })
        if (!s.pcKnowsHevc) note("Connect to your PC once: higher modes may appear if it can decode HEVC.")
        if (s.modes.none { it.fps > 60 }) note("This camera doesn't offer more than 60 fps.")

        val highSpeed = active?.highSpeed == true
        val choice = s.choice ?: return

        // ---- exposure ----
        header("Exposure")
        val canManual = choice.manualSensor && !highSpeed && choice.isoRange != null && choice.exposureRange != null
        row {
            chip("Auto", selected = !s.exposure.manual || !canManual, enabled = true) {
                setExposure(s.exposure.copy(manual = false))
            }
            chip("Manual", selected = s.exposure.manual && canManual, enabled = canManual) {
                setExposure(s.exposure.copy(manual = true))
            }
        }
        if (s.exposure.manual && canManual) {
            val iso = choice.isoRange!!
            logSlider("ISO", iso.lower.toDouble(), iso.upper.toDouble(), s.exposure.iso.toDouble(),
                format = { "ISO ${it.roundToInt()}" }) { setExposure(state!!.exposure.copy(iso = it.roundToInt()), rerender = false) }
            val frameNs = 1_000_000_000L / (active?.fps ?: 30)
            val exp = choice.exposureRange!!
            val maxNs = minOf(exp.upper, frameNs)
            logSlider("Shutter", exp.lower.toDouble(), maxNs.toDouble(), s.exposure.exposureNs.coerceIn(exp.lower, maxNs).toDouble(),
                format = { shutterLabel(it.roundToLong()) }) { setExposure(state!!.exposure.copy(exposureNs = it.roundToLong()), rerender = false) }
        } else {
            val ev = choice.evRange
            if (ev.upper > ev.lower) {
                val step = choice.evStep.toDouble()
                linearSlider(ev.lower, ev.upper, s.exposure.evIndex.coerceIn(ev.lower, ev.upper),
                    format = { "Brightness ${"%+.1f".format(it * step)} EV" }) {
                    setExposure(state!!.exposure.copy(evIndex = it), rerender = false)
                }
            }
        }

        // ---- focus ----
        header("Focus")
        val canManualFocus = choice.minFocusDiopters > 0f && !highSpeed
        row {
            chip("Auto", selected = !s.focus.manual || !canManualFocus, enabled = true) {
                setFocus(s.focus.copy(manual = false))
            }
            chip("Manual", selected = s.focus.manual && canManualFocus, enabled = canManualFocus) {
                setFocus(s.focus.copy(manual = true))
            }
        }
        if (s.focus.manual && canManualFocus) {
            val steps = 200
            val maxD = choice.minFocusDiopters
            linearSlider(0, steps, ((s.focus.diopters.coerceIn(0f, maxD) / maxD) * steps).roundToInt(),
                format = { focusLabel(it * maxD / steps) }) {
                setFocus(state!!.focus.copy(diopters = it * maxD / steps), rerender = false)
            }
        } else {
            note(if (choice.minFocusDiopters <= 0f) "This camera has fixed focus." else "Tap the preview to focus on a spot; double-tap for continuous focus.")
        }

        // ---- white balance ----
        header("White balance")
        val presets = listOf(
            CameraMetadata.CONTROL_AWB_MODE_AUTO to "Auto",
            CameraMetadata.CONTROL_AWB_MODE_DAYLIGHT to "Daylight",
            CameraMetadata.CONTROL_AWB_MODE_CLOUDY_DAYLIGHT to "Cloudy",
            CameraMetadata.CONTROL_AWB_MODE_INCANDESCENT to "Tungsten",
            CameraMetadata.CONTROL_AWB_MODE_FLUORESCENT to "Fluorescent",
        ).filter { (m, _) -> choice.awbModes.contains(m) }
        row {
            for ((awb, label) in presets.take(3)) {
                chip(label, selected = s.whiteBalance.mode == awb, enabled = !highSpeed || awb == CameraMetadata.CONTROL_AWB_MODE_AUTO) {
                    setWhiteBalance(s.whiteBalance.copy(mode = awb))
                }
            }
        }
        if (presets.size > 3) row {
            for ((awb, label) in presets.drop(3)) {
                chip(label, selected = s.whiteBalance.mode == awb, enabled = !highSpeed) {
                    setWhiteBalance(s.whiteBalance.copy(mode = awb))
                }
            }
        }
        row {
            chip(if (s.whiteBalance.locked) "Locked" else "Lock", selected = s.whiteBalance.locked, enabled = true) {
                setWhiteBalance(s.whiteBalance.copy(locked = !s.whiteBalance.locked))
            }
        }
        if (highSpeed) note("At 90/120 fps Android's high-speed mode only allows brightness and locks, not manual ISO/shutter or white-balance presets.")
    }

    private fun setExposure(e: Exposure, rerender: Boolean = true) {
        actions.onExposureChanged(e)
        state = state?.copy(exposure = e)
        if (rerender) state?.let { render(it) }
    }

    private fun setFocus(f: Focus, rerender: Boolean = true) {
        actions.onFocusChanged(f)
        state = state?.copy(focus = f)
        if (rerender) state?.let { render(it) }
    }

    /** Diopters -> distance: 0 is infinity, 10 diopters is 10 cm. */
    private fun focusLabel(diopters: Float): String = when {
        diopters < 0.05f -> "Focus: far (∞)"
        diopters >= 1f -> "Focus: ${(100f / diopters).roundToInt()} cm"
        else -> "Focus: ${"%.1f".format(1f / diopters)} m"
    }

    private fun setWhiteBalance(wb: WhiteBalance) {
        actions.onWhiteBalanceChanged(wb)
        state?.let { render(it.copy(whiteBalance = wb)) }
    }

    private fun shutterLabel(ns: Long): String =
        if (ns >= 500_000_000L) "Shutter ${"%.1f".format(ns / 1e9)} s"
        else "Shutter 1/${(1e9 / ns).roundToInt()} s"

    // ---- tiny widget helpers ----

    private fun dp(v: Int) = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), context.resources.displayMetrics).toInt()

    private fun header(text: String) {
        root.addView(TextView(context).apply {
            this.text = text
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            setPadding(0, dp(12), 0, dp(4))
        })
    }

    private fun note(text: String) {
        root.addView(TextView(context).apply {
            this.text = text
            setTextColor(Color.parseColor("#9AA3AD"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setPadding(0, dp(4), 0, 0)
        })
    }

    private inline fun row(fill: LinearLayout.() -> Unit) {
        root.addView(LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            fill()
        })
    }

    private fun LinearLayout.chip(text: String, selected: Boolean, enabled: Boolean, onClick: () -> Unit) {
        addView(Button(context).apply {
            this.text = text
            isAllCaps = false
            isEnabled = enabled
            minWidth = 0
            minimumWidth = 0
            setPadding(dp(10), 0, dp(10), 0)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            backgroundTintList = ColorStateList.valueOf(Color.parseColor(if (selected) "#FFAA28" else "#3A4350"))
            setTextColor(if (selected) Color.BLACK else if (enabled) Color.WHITE else Color.parseColor("#6B7480"))
            setOnClickListener { onClick() }
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            marginEnd = dp(6)
        })
    }

    private fun linearSlider(min: Int, max: Int, value: Int, format: (Int) -> String, onChange: (Int) -> Unit) {
        val label = TextView(context).apply {
            setTextColor(Color.WHITE)
            text = format(value)
        }
        root.addView(label)
        root.addView(SeekBar(context).apply {
            this.min = min
            this.max = max
            progress = value
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, p: Int, fromUser: Boolean) {
                    label.text = format(p)
                    if (fromUser) onChange(p)
                }
                override fun onStartTrackingTouch(bar: SeekBar) = Unit
                override fun onStopTrackingTouch(bar: SeekBar) = Unit
            })
        })
    }

    /** Slider over [min, max] on a logarithmic scale (ISO, shutter time). */
    private fun logSlider(name: String, min: Double, max: Double, value: Double, format: (Double) -> String, onChange: (Double) -> Unit) {
        val steps = 1000
        val lo = ln(min.coerceAtLeast(1e-9))
        val hi = ln(max.coerceAtLeast(min + 1e-9))
        fun toValue(p: Int) = exp(lo + (hi - lo) * p / steps)
        fun toProgress(v: Double) = (((ln(v.coerceIn(min, max)) - lo) / (hi - lo)) * steps).roundToInt()
        val label = TextView(context).apply {
            setTextColor(Color.WHITE)
            text = format(value)
            contentDescription = name
        }
        root.addView(label)
        root.addView(SeekBar(context).apply {
            this.max = steps
            progress = toProgress(value)
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar, p: Int, fromUser: Boolean) {
                    val v = toValue(p)
                    label.text = format(v)
                    if (fromUser) onChange(v)
                }
                override fun onStartTrackingTouch(bar: SeekBar) = Unit
                override fun onStopTrackingTouch(bar: SeekBar) = Unit
            })
        })
    }
}
