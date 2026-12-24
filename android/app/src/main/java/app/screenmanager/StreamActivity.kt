// The one Activity: full-screen SurfaceView with the decoded stream, cursor overlay, blanking, statistics,
// graphs and settings. Started by the PC with
//   am start -n app.screenmanager/.StreamActivity --ez fromPc true --es serial <adb serial>
package app.screenmanager

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ActivityInfo
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Choreographer
import android.view.Gravity
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import java.io.File
import kotlin.math.abs
import kotlin.math.roundToInt

class StreamActivity : Activity(), StreamClient.Ui, SurfaceHolder.Callback, Choreographer.FrameCallback {
    private lateinit var client: StreamClient
    private lateinit var root: FrameLayout
    private lateinit var surfaceView: SurfaceView
    private lateinit var cursorView: ImageView      // fallback when the SurfaceControl layer is not available
    private lateinit var cursorLayer: CursorLayer
    private var cursorBitmap: Bitmap? = null
    private lateinit var statsView: TextView
    private lateinit var statusBox: FrameLayout
    private lateinit var statusText: TextView
    private lateinit var blankView: View
    private lateinit var banner: TextView
    private lateinit var hintView: TextView
    private lateinit var graphView: GraphView
    private lateinit var settingsPanel: SettingsPanel

    private val main = Handler(Looper.getMainLooper())
    private var streamW = 0
    private var streamH = 0
    private var cursor: CursorPos? = null
    private var cursorShape: CursorShape? = null
    private var cursorMode = "hybrid"
    private var statsOn = false
    private var blanked = false
    private var streaming = false
    private var firstFrame = false
    private var vsyncOn = false
    private var serial = ""
    private var decoders: List<DecoderInfo> = emptyList()

    private val screenOff = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            if (i.action == Intent.ACTION_SCREEN_OFF) {
                TdLog.i("screen off: BYE")
                client.stop(Proto.BYE_SCREEN_OFF)
            }
        }
    }

    // ------------------------------------------------------------------------------------------ lifecycle

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        TdLog.init(File(getExternalFilesDir(null), "logs"))
        TdLog.i("start ${Build.MANUFACTURER} ${Build.MODEL} Android ${Build.VERSION.RELEASE}, app ${packageManager.getPackageInfo(packageName, 0).versionName}")
        readIntent(intent)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        Thread { decoders = Decoders.list() }.apply { start(); join(2000) }
        client = StreamClient(::makeHello, this, PerfHints(this))
        buildUi()
        immersive()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        readIntent(intent)
    }

    private fun readIntent(i: Intent) {
        val prefs = getSharedPreferences("td", MODE_PRIVATE)
        i.getStringExtra("serial")?.takeIf { it.isNotBlank() }?.let {
            serial = it
            prefs.edit().putString("serial", it).apply()
        }
        if (serial.isEmpty()) serial = prefs.getString("serial", "") ?: ""
        // am start ... --ez settings true: open the settings panel (diagnostics, no multi-touch needed)
        if (i.getBooleanExtra("settings", false)) main.post { if (::settingsPanel.isInitialized) showSettings(true) }
        // --ez stats true|false: statistics overlay for this session, like the three-finger double tap
        if (i.hasExtra("stats")) { val on = i.getBooleanExtra("stats", false); main.post { if (::statsView.isInitialized) setStats(on) } }
    }

    override fun onStart() {
        super.onStart()
        registerReceiver(screenOff, IntentFilter(Intent.ACTION_SCREEN_OFF))
        client.start()
        vsyncOn = true
        Choreographer.getInstance().postFrameCallback(this)
        main.post(statsTick)
    }

    override fun onStop() {
        // The app being closed or hidden means "disconnected" — the PC removes the monitor after 3 s
        client.stop(Proto.BYE_APP_CLOSED)
        try { unregisterReceiver(screenOff) } catch (_: Exception) {}
        vsyncOn = false
        main.removeCallbacks(statsTick)
        setBlank(false)
        if (streaming) setSustained(false)
        streaming = false
        firstFrame = false
        super.onStop()
    }

    override fun onDestroy() {
        client.quit()
        TdLog.flush()
        super.onDestroy()
    }

    @Deprecated("Activity API; OnBackInvokedDispatcher needs API 33")
    override fun onBackPressed() {
        // Back closes an open panel instead of leaving the app (and dropping the stream)
        when {
            settingsPanel.visibility == View.VISIBLE -> showSettings(false)
            graphView.visibility == View.VISIBLE -> graphView.visibility = View.GONE
            else -> @Suppress("DEPRECATION") super.onBackPressed()
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) immersive()
    }

    private fun immersive() {
        window.insetsController?.let {
            it.hide(WindowInsets.Type.systemBars())
            it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }

    @Suppress("DEPRECATION")
    private fun makeHello(): Hello {
        val b = windowManager.maximumWindowMetrics.bounds
        val hz = display?.refreshRate ?: 60f
        client.vsyncPeriodNs = (1e9 / hz).toLong()
        return Hello(
            serial = serial,
            model = "${Build.MANUFACTURER} ${Build.MODEL}".trim(),
            androidSdk = Build.VERSION.SDK_INT,
            screenWidth = maxOf(b.width(), b.height()),
            screenHeight = minOf(b.width(), b.height()),
            refreshCentiHz = (hz * 100).roundToInt(),
            decoders = decoders,
        )
    }

    // ------------------------------------------------------------------------------------------ UI

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    /** Translucent grey plate under service text, so it reads on any picture. */
    private fun plate(alpha: Int = 190) = GradientDrawable().apply {
        setColor(Color.argb(alpha, 0x30, 0x32, 0x38))
        cornerRadius = dp(10).toFloat()
    }

    private fun buildUi() {
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        surfaceView = SurfaceView(this).apply { holder.addCallback(this@StreamActivity) }
        root.addView(surfaceView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT, Gravity.CENTER))

        cursorView = ImageView(this).apply {
            visibility = View.GONE
            scaleType = ImageView.ScaleType.FIT_XY
            pivotX = 0f; pivotY = 0f
        }
        root.addView(cursorView, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.START))
        cursorLayer = CursorLayer(this) { ok ->
            if (ok) { cursorView.visibility = View.GONE; layoutCursor() } else updateCursor()
        }
        root.addView(cursorLayer.host, 1, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        statsView = TextView(this).apply {
            setTextColor(Color.WHITE)
            textSize = 13f
            typeface = Typeface.MONOSPACE
            background = plate()
            setPadding(dp(12), dp(10), dp(12), dp(10))
            visibility = View.GONE
        }
        root.addView(statsView, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.START).apply {
            setMargins(dp(12), dp(12), 0, 0)
        })

        statusText = TextView(this).apply {
            setTextColor(Color.WHITE); textSize = 22f; gravity = Gravity.CENTER
        }
        val hint = TextView(this).apply {
            hintView = this
            setTextColor(Color.GRAY); textSize = 14f; gravity = Gravity.CENTER
            maxWidth = dp(620)
            text = "Подключите планшет к ПК кабелем USB — монитор появится автоматически.\n" +
                "Поверх картинки: долгое касание тремя пальцами — настройки, двойное — статистика."
            setPadding(0, dp(12), 0, dp(20))
        }
        hint.setTextColor(Color.rgb(0xC8, 0xCC, 0xD4))
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            background = plate()
            setPadding(dp(32), dp(24), dp(32), dp(20))
            // explicit WRAP_CONTENT: LinearLayout's default MATCH_PARENT would squeeze the text to the button's width
            addView(statusText, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))
            addView(hint, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))
            addView(Button(this@StreamActivity).apply {
                text = "Настройки"; isAllCaps = false
                setOnClickListener { showSettings(true) }
            }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))
        }
        // Opaque black: when the PC goes away the SurfaceView keeps its last frame, which must not stay on screen.
        statusBox = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            isClickable = true
            addView(card, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.CENTER).apply {
                setMargins(dp(24), dp(24), dp(24), dp(24))
            })
        }
        root.addView(statusBox, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        blankView = View(this).apply { setBackgroundColor(Color.BLACK); visibility = View.GONE }
        root.addView(blankView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        banner = TextView(this).apply {
            setTextColor(Color.WHITE); textSize = 16f
            setPadding(dp(16), dp(12), dp(16), dp(12))
            maxWidth = dp(720)
            visibility = View.GONE
            setOnClickListener { visibility = View.GONE }
        }
        root.addView(banner, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.CENTER_HORIZONTAL).apply {
            topMargin = dp(16)
        })

        graphView = GraphView(this, client.stats).apply {
            visibility = View.GONE
            setOnClickListener { visibility = View.GONE }
        }
        root.addView(graphView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        settingsPanel = SettingsPanel(this, client,
            onClose = { showSettings(false) },
            onShowGraphs = { showSettings(false); graphView.visibility = View.VISIBLE },
            onStatsOverlay = { setStats(it) },
            infoText = ::decoderInfo,
        ).apply { visibility = View.GONE }
        root.addView(settingsPanel, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        setContentView(root)
        onState(StreamClient.State.Waiting, "")
    }

    private fun showSettings(on: Boolean) {
        touch.cancel()
        if (on) settingsPanel.update(client.settings, client.testReport)
        settingsPanel.visibility = if (on) View.VISIBLE else View.GONE
    }

    private fun setStats(on: Boolean) {
        statsOn = on
        statsView.visibility = if (on) View.VISIBLE else View.GONE
    }

    private fun updateStatusBox() {
        statusBox.visibility = if (streaming && firstFrame) View.GONE else View.VISIBLE
    }

    private fun decoderInfo(): String {
        val cfg = client.config
        val hz = display?.refreshRate ?: 0f
        return buildString {
            append("Декодер: ${client.decoder.decoderName.ifEmpty { "—" }}\n")
            append("Флаги: ${client.decoder.appliedFlags.ifEmpty { "—" }}\n")
            if (cfg != null) append("Поток: ${if (cfg.codec == Proto.CODEC_HEVC) "HEVC" else "H.264"} ${cfg.width}×${cfg.height} @ ${cfg.fps}, ${cfg.bitrateKbps / 1000} Мбит/с\n")
            append("Экран: %.2f Гц\n".format(hz))
            append("USB: ${client.testReport["usb_mode"] ?: "?"}\n")
            append("Смещение часов ПК: %.3f мс (RTT %.2f мс)\n".format(client.clock.offsetNs / 1e6, client.clock.rttNs / 1e6))
            append("Тест декодера: ${client.decodeTestInfo.ifEmpty { "—" }}\n")
            append("Серийный номер: ${serial.ifEmpty { "неизвестен (ПК определит сам)" }}\n")
            append("Декодеры:\n")
            for (d in decoders) {
                val f = listOfNotNull(
                    if (d.flags and DecoderInfo.HARDWARE != 0) "аппаратный" else "программный",
                    if (d.flags and DecoderInfo.LOW_LATENCY != 0) "low-latency" else null,
                    if (d.flags and DecoderInfo.PARTIAL_FRAME != 0) "partial-frame" else null)
                append("  ${d.name} (${if (d.codec == Proto.CODEC_HEVC) "HEVC" else "H.264"}, ${f.joinToString()}, до ${d.maxWidth}×${d.maxHeight})\n")
            }
        }
    }

    private val statsTick = object : Runnable {
        override fun run() {
            if (statsOn) statsView.text = statsText()
            main.postDelayed(this, 500)
        }
    }

    private fun statsText(): String {
        val s = client.stats
        val sum = s.summary()
        val cfg = client.config
        return buildString {
            append("%s  %.1f FPS  %.1f Мбит/с\n".format(cfg?.let { "${it.width}×${it.height}" } ?: "—", s.fps, s.kbps / 1000))
            append("Декодирование  %.1f мс, p95 %.1f\n".format(sum.decodeAvgMs, sum.decodeP95Ms))
            append("Вывод          %.1f мс\n".format(sum.presentAvgMs))
            append("Сеть (RTT)     %.2f мс\n".format(client.clock.rttNs / 1e6))
            if (client.clock.valid) {
                append("Захват→экран   %.1f мс, p95 %.1f\n".format(sum.totalAvgMs, sum.totalP95Ms))
                append("  кодир. %.1f  отпр. %.1f  перед. %.1f\n".format(s.lastEncodeUs / 1000.0, s.lastSendUs / 1000.0, sum.transferAvgMs))
            }
            append("Выброшено      ${s.droppedTotal} из ${s.receivedTotal}\n")
            append("Курсор         ${if (s.bakedCursor) "в видео" else cursorMode}")
        }
    }

    // ------------------------------------------------------------------------------------------ gestures

    private var threeDownNs = 0L
    private var threeStartX = 0f
    private var threeStartY = 0f
    private var lastThreeTapNs = 0L
    private var threeActive = false
    private val longPress = Runnable {
        if (threeActive) {
            threeActive = false
            showSettings(true)
        }
    }

    private val touch by lazy { TouchForwarder(surfaceView) { client.sendTouch(it) } }

    /** Touches no view took (panels, banner and buttons consume theirs) go to the PC. */
    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (streaming && firstFrame && !blanked && client.settings["touch"] == "1") touch.onTouch(ev) else touch.cancel()
        return true
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        when (ev.actionMasked) {
            MotionEvent.ACTION_POINTER_DOWN -> if (ev.pointerCount == 3 && (0..2).all { ev.getToolType(it) == MotionEvent.TOOL_TYPE_FINGER }) {
                threeActive = true
                threeDownNs = System.nanoTime()
                threeStartX = ev.getX(0); threeStartY = ev.getY(0)
                main.postDelayed(longPress, 700)
            }
            MotionEvent.ACTION_MOVE -> if (threeActive && (abs(ev.getX(0) - threeStartX) > dp(40) || abs(ev.getY(0) - threeStartY) > dp(40))) {
                threeActive = false
                main.removeCallbacks(longPress)
            }
            MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> if (threeActive) {
                threeActive = false
                main.removeCallbacks(longPress)
                val now = System.nanoTime()
                if (ev.actionMasked != MotionEvent.ACTION_CANCEL && now - threeDownNs < 300_000_000L) {
                    if (now - lastThreeTapNs < 500_000_000L) { setStats(!statsOn); lastThreeTapNs = 0 } else lastThreeTapNs = now
                }
                return true
            }
        }
        return super.dispatchTouchEvent(ev)
    }

    // ------------------------------------------------------------------------------------------ surface / vsync

    override fun surfaceCreated(holder: SurfaceHolder) {}
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        client.decoder.setSurface(holder.surface)
        layoutCursor()
    }
    override fun surfaceDestroyed(holder: SurfaceHolder) = client.decoder.setSurface(null)

    override fun doFrame(frameTimeNanos: Long) {
        client.lastVsyncNs = frameTimeNanos
        if (vsyncOn) Choreographer.getInstance().postFrameCallback(this)
    }

    // ------------------------------------------------------------------------------------------ StreamClient.Ui

    override fun onState(state: StreamClient.State, detail: String) {
        val was = streaming
        streaming = state == StreamClient.State.Streaming
        if (streaming != was) setSustained(streaming)
        if (!streaming) { firstFrame = false; cursorView.visibility = View.GONE; cursorLayer.update(false, 0f, 0f) }
        statusText.text = when (state) {
            StreamClient.State.Waiting, StreamClient.State.Closed -> detail.ifEmpty { "Ожидание ПК…" }
            StreamClient.State.Connected -> "Подключено к ПК"
            StreamClient.State.Testing -> "${detail.ifEmpty { "Проверка" }}…"
            StreamClient.State.Streaming -> "Запуск изображения…"
        }
        hintView.visibility = if (state == StreamClient.State.Waiting || state == StreamClient.State.Closed) View.VISIBLE else View.GONE
        if (state == StreamClient.State.Waiting) setBlank(false)
        updateStatusBox()
        if (settingsPanel.visibility == View.VISIBLE) settingsPanel.update(client.settings, client.testReport)
    }

    override fun onSettings(kv: Map<String, String>) {
        cursorMode = kv["cursor"] ?: "hybrid"
        kv["stats_overlay"]?.let { setStats(it == "1") }
        requestedOrientation = if (kv["portrait"] == "1") ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        else ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        if (blanked) applyBrightness()
        if (settingsPanel.visibility == View.VISIBLE) settingsPanel.update(kv, client.testReport)
        updateCursor()
    }

    override fun onTestReport(kv: Map<String, String>) {
        if (settingsPanel.visibility == View.VISIBLE) settingsPanel.update(client.settings, kv)
    }

    override fun onConfig(cfg: StreamConfig) {
        streamW = cfg.width
        streamH = cfg.height
        // decode at stream size, let the display hardware scale to the panel (no GPU pass)
        surfaceView.holder.setFixedSize(cfg.width, cfg.height)
        layoutCursor()
    }

    override fun onFirstFrame() {
        firstFrame = true
        updateStatusBox()
    }

    override fun onCursorPos(p: CursorPos) {
        cursor = p
        updateCursor()
    }

    override fun onCursorShape(s: CursorShape) {
        cursorShape = s
        val px = IntArray(s.width * s.height)
        val b = s.rgba
        for (i in px.indices) {
            val o = i * 4
            px[i] = ((b[o + 3].toInt() and 0xFF) shl 24) or ((b[o].toInt() and 0xFF) shl 16) or
                ((b[o + 1].toInt() and 0xFF) shl 8) or (b[o + 2].toInt() and 0xFF)
        }
        val bmp = Bitmap.createBitmap(px, s.width, s.height, Bitmap.Config.ARGB_8888)
        cursorBitmap = bmp
        cursorView.setImageBitmap(bmp)
        val (w, h) = cursorSize(s)
        cursorLayer.setShape(bmp, w, h)
        layoutCursor()
    }

    private fun cursorSize(s: CursorShape): Pair<Int, Int> {
        if (streamW == 0 || root.width == 0) return s.width to s.height
        return maxOf(1, (s.width * root.width.toFloat() / streamW).roundToInt()) to
            maxOf(1, (s.height * root.height.toFloat() / streamH).roundToInt())
    }

    private fun layoutCursor() {
        val s = cursorShape ?: return
        if (streamW == 0) return
        val (w, h) = cursorSize(s)
        if (cursorLayer.ready) {
            cursorLayer.resize(w, h)
        } else {
            val lp = cursorView.layoutParams
            lp.width = w
            lp.height = h
            cursorView.layoutParams = lp
        }
        updateCursor()
    }

    private fun updateCursor() {
        val p = cursor ?: return
        if (streamW == 0 || cursorShape == null) return
        // hybrid: while a button is held the PC bakes the cursor into the video, so the overlay hides
        val show = streaming && firstFrame && !blanked && p.visible && cursorMode != "video" &&
            !(cursorMode == "hybrid" && p.buttons != 0)
        val x = p.x * root.width.toFloat() / streamW
        val y = p.y * root.height.toFloat() / streamH
        if (cursorLayer.ready) {
            // own SurfaceFlinger layer: one transaction, the window is not touched
            cursorLayer.update(show, x, y)
            return
        }
        cursorView.visibility = if (show) View.VISIBLE else View.GONE
        if (!show) return
        // fallback: translation only, no relayout, no redraw of the bitmap
        cursorView.translationX = x
        cursorView.translationY = y
    }

    /** Fixed clocks while streaming, so decode time does not jump with thermal/governor changes. */
    private fun setSustained(on: Boolean) {
        val pm = getSystemService(android.os.PowerManager::class.java)
        if (pm?.isSustainedPerformanceModeSupported != true) {
            if (on) TdLog.i("sustained performance mode: not supported by this device")
            return
        }
        window.setSustainedPerformanceMode(on)
        TdLog.i("sustained performance mode: ${if (on) "on" else "off"}")
    }

    override fun onBlank(on: Boolean) = setBlank(on)

    private fun setBlank(on: Boolean) {
        blanked = on
        blankView.visibility = if (on) View.VISIBLE else View.GONE
        applyBrightness()
        updateCursor()
    }

    private fun applyBrightness() {
        window.attributes = window.attributes.apply {
            screenBrightness = if (blanked) {
                val pct = client.settings["blank_brightness"]?.toIntOrNull() ?: 0
                maxOf(0.004f, pct / 100f) // 0 would turn the backlight off on some panels
            } else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        }
    }

    override fun onNotify(n: Notify) {
        banner.text = n.text
        banner.background = GradientDrawable().apply {
            setColor(when (n.level) {
                0 -> Color.argb(225, 0x1F, 0x4E, 0x8C)
                1 -> Color.argb(225, 0x9A, 0x5B, 0x12)
                else -> Color.argb(225, 0xA3, 0x2E, 0x34)
            })
            cornerRadius = dp(10).toFloat()
        }
        banner.visibility = View.VISIBLE
        main.removeCallbacks(hideBanner)
        main.postDelayed(hideBanner, 8000)
    }

    private val hideBanner = Runnable { banner.visibility = View.GONE }
}
