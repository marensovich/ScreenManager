// Tablet side of a session: connects to the PC, answers tests, feeds the decoder, reports timings.
// Reconnects while the Activity is started; the PC decides everything else (profile, settings, blanking).
package app.screenmanager

import android.os.Handler
import android.os.Looper
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit

class StreamClient(private val hello: () -> Hello, private val ui: Ui, private val hints: PerfHints? = null) :
    Connection.Sink {
    /** All callbacks run on the main thread. */
    interface Ui {
        fun onState(state: State, detail: String)
        fun onSettings(kv: Map<String, String>)
        fun onTestReport(kv: Map<String, String>)
        fun onConfig(cfg: StreamConfig)
        fun onFirstFrame()
        fun onCursorPos(p: CursorPos)
        fun onCursorShape(s: CursorShape)
        fun onBlank(on: Boolean)
        fun onNotify(n: Notify)
    }

    enum class State { Waiting, Connected, Testing, Streaming, Closed }

    private val main = Handler(Looper.getMainLooper())
    val stats = StreamStats()
    val clock = ClockSync()
    val decoder = VideoDecoder(stats, clock, onNeedIdr = { requestIdr() }, onFirstFrame = { main.post { ui.onFirstFrame() } },
        hints = hints)
    private val tester = DecodeTester { send(it) }

    @Volatile private var conn: Connection? = null
    @Volatile private var started = false
    private var timer: ScheduledExecutorService? = null
    private var connectThread: Thread? = null

    @Volatile var lastVsyncNs = 0L
    @Volatile var vsyncPeriodNs = 16_666_667L
    @Volatile var settings: Map<String, String> = emptyMap(); private set
    @Volatile var testReport: Map<String, String> = emptyMap(); private set
    @Volatile var config: StreamConfig? = null; private set
    @Volatile var state = State.Closed; private set
    @Volatile private var lastIdrReqNs = 0L

    // speed test: arrival of chunk 0 and bytes per block
    private val speedStart = HashMap<Int, Long>()
    private val speedBytes = HashMap<Int, Long>()

    val connected get() = conn?.isOpen == true
    val decodeTestInfo get() = tester.lastResult

    fun start() {
        if (started) return
        started = true
        connectThread = Thread({ connectLoop() }, "net-connect").apply { start() }
        timer = Executors.newSingleThreadScheduledExecutor { r -> Thread(r, "net-timer").apply { isDaemon = true } }
            .also { it.scheduleWithFixedDelay({ tick() }, 1, 1, TimeUnit.SECONDS) }
    }

    /** BYE + close; the PC removes the monitor after its reconnect wait. */
    fun stop(reason: Int) {
        if (!started) return
        started = false
        connectThread?.interrupt()
        timer?.shutdownNow()
        timer = null
        conn?.let { c -> uiSender.execute { c.bye(reason) } }
        conn = null
        decoder.release()
        setState(State.Closed, "")
    }

    fun quit() {
        stop(Proto.BYE_APP_CLOSED)
        uiSender.shutdown()
        tester.stop()
        decoder.quit()
        hints?.close()
    }

    // A socket write on the main thread throws NetworkOnMainThreadException, and Connection.send then closes the
    // connection. Everything the UI sends goes through this one thread, which also keeps the order of touches.
    private val uiSender = Executors.newSingleThreadExecutor { r -> Thread(r, "net-ui").apply { priority = Thread.MAX_PRIORITY } }
    /** Any thread. From the main thread the message is queued: true means the connection was open. */
    fun send(msg: ByteArray): Boolean {
        val c = conn ?: return false
        if (Looper.myLooper() != Looper.getMainLooper()) return c.send(msg)
        if (!c.isOpen) return false
        uiSender.execute { c.send(msg) }
        return true
    }
    fun sendTouch(msg: ByteArray) { send(msg) }
    fun sendSettings(kv: KeyValues) = send(Codec.settings(kv))
    fun sendCommand(id: Int) = send(Codec.command(id))

    private fun requestIdr() {
        val now = System.nanoTime()
        if (now - lastIdrReqNs < 200_000_000L) return
        lastIdrReqNs = now
        send(Codec.idrRequest())
    }

    private fun setState(s: State, detail: String) {
        state = s
        main.post { ui.onState(s, detail) }
    }

    private fun connectLoop() {
        var attempts = 0
        while (started) {
            if (conn?.isOpen != true) {
                val c = Connection(this)
                try {
                    c.connect()
                    conn = c
                    attempts = 0
                    c.send(Codec.hello(hello()))
                    setState(State.Connected, "")
                    TdLog.i("connected to PC")
                } catch (e: Exception) {
                    attempts++
                    if (attempts == 1 || attempts % 30 == 0) TdLog.i("PC not reachable: ${e.message}")
                    if (state != State.Waiting) setState(State.Waiting, "")
                }
            }
            try { Thread.sleep(if (conn?.isOpen == true) 1000 else 500) } catch (_: InterruptedException) { return }
        }
    }

    private fun tick() {
        val c = conn ?: return
        if (!c.isOpen) return
        val now = System.nanoTime()
        // no data from the PC for 3 s (it pings every second): treat as a hang and reconnect
        if (now - c.lastRxNs > 3_000_000_000L) {
            TdLog.w("PC silent for 3 s, reconnecting")
            c.bye(Proto.BYE_TIMEOUT)
            decoder.release()
            setState(State.Waiting, "ПК не отвечает")
            return
        }
        c.send(Codec.ping(now))
        if (state == State.Streaming) {
            c.send(Codec.stats(stats.takeSecond(now)))
            if (lastVsyncNs != 0L) c.send(Codec.vsync(Vsync(lastVsyncNs, vsyncPeriodNs)))
        }
    }

    // ---------------------------------------------------------------- Connection.Sink (network thread)

    override fun onVideo(h: VideoHeader, dataLen: Int, conn: Connection) = decoder.onVideo(h, dataLen, conn)

    override fun onMessage(type: Int, body: BodyReader) {
        val c = conn ?: return
        when (type) {
            Proto.PING -> c.send(Codec.pong(Pong(Codec.decodePing(body), System.nanoTime())))
            Proto.PONG -> {
                val p = Codec.decodePong(body)
                clock.add(p.origNs, p.peerNs, System.nanoTime())
            }
            Proto.SETTINGS -> {
                val kv = Codec.decodeKv(body).toMap()
                settings = kv
                TdLog.level = if (kv["debug_logs"] == "1") TdLog.DEBUG else TdLog.WARN
                main.post { ui.onSettings(kv) }
            }
            Proto.TEST_REPORT -> {
                val kv = Codec.decodeKv(body).toMap()
                testReport = kv
                main.post { ui.onTestReport(kv) }
            }
            Proto.SPEEDTEST_DATA -> onSpeedData(Codec.decodeSpeedtestData(body), c)
            Proto.DECODE_TEST -> {
                if (state != State.Testing) setState(State.Testing, "Проверка декодера")
                tester.onMessage(body)
            }
            Proto.CONFIG -> {
                val cfg = Codec.decodeConfig(body)
                config = cfg
                TdLog.i("CONFIG ${cfg.width}x${cfg.height}@${cfg.fps} ${cfg.bitrateKbps} kbit/s flags=${cfg.decoderFlags}")
                main.post { ui.onConfig(cfg) }  // sizes the Surface to the stream
                decoder.configure(cfg)
                setState(State.Streaming, "")
            }
            Proto.CURSOR_POS -> { val p = Codec.decodeCursorPos(body); main.post { ui.onCursorPos(p) } }
            Proto.CURSOR_SHAPE -> { val s = Codec.decodeCursorShape(body); main.post { ui.onCursorShape(s) } }
            Proto.BLANK -> { val on = Codec.decodeBlank(body); main.post { ui.onBlank(on) } }
            Proto.NOTIFY -> { val n = Codec.decodeNotify(body); main.post { ui.onNotify(n) } }
            Proto.BYE -> {
                val r = Codec.decodeBye(body)
                TdLog.i("BYE from PC, reason $r")
                c.close()
                decoder.release()
                setState(State.Waiting, if (r == Proto.BYE_SERVICE_STOPPED) "Служба на ПК остановлена" else "")
            }
            else -> TdLog.d("ignored ${Proto.name(type)}")
        }
    }

    private fun onSpeedData(d: SpeedtestData, c: Connection) {
        val now = System.nanoTime()
        if (state != State.Testing) setState(State.Testing, "Проверка кабеля")
        // the clock starts when chunk 0 has arrived, so only the bytes after it count
        if (d.chunk == 0) { speedStart[d.blockId] = now; speedBytes[d.blockId] = 0 }
        else speedBytes[d.blockId] = (speedBytes[d.blockId] ?: 0) + d.payloadSize
        if (d.chunk == d.chunkCount - 1) {
            val t0 = speedStart.remove(d.blockId) ?: now
            val bytes = speedBytes.remove(d.blockId) ?: 0
            val us = ((now - t0) / 1000).coerceAtLeast(1)
            c.send(Codec.speedtestResult(SpeedtestResult(d.blockId, bytes, us)))
            TdLog.i("speed block ${d.blockId}: %.0f Mbit/s".format(bytes * 8.0 / us))
        }
    }

    override fun onClosed(error: Throwable?) {
        TdLog.i("connection closed: ${error?.message ?: "by PC"}")
        decoder.release()
        conn = null
        if (started) setState(State.Waiting, "")
    }
}
