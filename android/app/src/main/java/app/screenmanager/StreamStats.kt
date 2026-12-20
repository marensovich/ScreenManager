// Per-frame timings and counters for STATS, the overlay and the 60-second graphs.
package app.screenmanager

/**
 * One frame's path, all in tablet nanoTime (PC times converted with the PING clock offset).
 * Stages: encode (PC capture -> bitstream), send (PC queue -> socket), transfer (socket -> last slice here),
 * decode (last slice queued -> output buffer), present (release -> on screen, OnFrameRenderedListener).
 */
class FrameTiming {
    var frameId = 0L
    var ptsUs = 0L
    var bytes = 0
    var key = false
    var baked = false
    var encodeUs = 0
    var sendUs = 0
    var captureLocalNs = 0L   // PC capture time on the tablet clock (0 if clock not synced)
    var firstSliceNs = 0L
    var queuedNs = 0L          // last slice handed to the decoder
    var decodedNs = 0L
    var renderedNs = 0L
    var dropped = false

    fun transferMs(): Double =
        if (captureLocalNs == 0L) 0.0
        else ((queuedNs - captureLocalNs) / 1e6 - (encodeUs + sendUs) / 1e3).coerceAtLeast(0.0)
    fun decodeMs() = if (decodedNs > queuedNs) (decodedNs - queuedNs) / 1e6 else 0.0
    fun presentMs() = if (renderedNs > decodedNs) (renderedNs - decodedNs) / 1e6 else 0.0
    fun totalMs() = if (captureLocalNs != 0L && renderedNs > captureLocalNs) (renderedNs - captureLocalNs) / 1e6 else 0.0
}

/** Immutable copy of one frame for the graph. */
data class GraphSample(val tNs: Long, val encode: Float, val send: Float, val transfer: Float, val decode: Float,
                       val present: Float, val kbytes: Float, val dropped: Boolean)

class StreamStats {
    private val lock = Any()
    // frames in flight, matched by pts (MediaCodec gives back presentationTimeUs)
    private val inflight = Array(64) { FrameTiming() }
    private var inflightHead = 0

    private val decodeUs = RollingStats(120)
    private val presentUs = RollingStats(120)
    private val totalUs = RollingStats(120)
    private val transferUs = RollingStats(120)

    // 60 s of history at up to 120 FPS
    private val history = arrayOfNulls<GraphSample>(7200)
    private var histHead = 0
    private var histCount = 0

    // per-second counters (reset by takeSecond)
    private var secReceived = 0
    private var secReleased = 0
    private var secDropped = 0
    private var secBytes = 0L
    private var secStart = System.nanoTime()

    // last completed second, for the overlay
    @Volatile var fps = 0.0; private set
    @Volatile var kbps = 0.0; private set
    @Volatile var droppedTotal = 0L; private set
    @Volatile var receivedTotal = 0L; private set
    @Volatile var lastEncodeUs = 0; private set
    @Volatile var lastSendUs = 0; private set
    @Volatile var bakedCursor = false; private set

    fun onFrameQueued(h: VideoHeader, bytes: Int, firstSliceNs: Long, queuedNs: Long, captureLocalNs: Long) {
        synchronized(lock) {
            val f = inflight[inflightHead]
            inflightHead = (inflightHead + 1) % inflight.size
            if (f.queuedNs != 0L && f.decodedNs == 0L && f.frameId != 0L) record(f) // never came out
            f.frameId = h.frameId; f.ptsUs = h.ptsUs; f.bytes = bytes
            f.key = h.frameFlags and Proto.FRAME_KEY != 0
            f.baked = h.frameFlags and Proto.FRAME_CURSOR_BAKED != 0
            f.encodeUs = h.encodeUs; f.sendUs = h.sendUs
            f.captureLocalNs = captureLocalNs; f.firstSliceNs = firstSliceNs; f.queuedNs = queuedNs
            f.decodedNs = 0; f.renderedNs = 0; f.dropped = false
            secReceived++; receivedTotal++
            secBytes += bytes
            lastEncodeUs = h.encodeUs; lastSendUs = h.sendUs
            bakedCursor = f.baked
        }
    }

    private fun find(ptsUs: Long): FrameTiming? {
        for (i in inflight.indices) {
            val f = inflight[(inflightHead - 1 - i + inflight.size * 2) % inflight.size]
            if (f.ptsUs == ptsUs && f.queuedNs != 0L) return f
        }
        return null
    }

    /** Returns the frame's work time on this side (first slice received -> decoded), ns; 0 if unknown. */
    fun onDecoded(ptsUs: Long, nowNs: Long): Long {
        synchronized(lock) {
            val f = find(ptsUs) ?: return 0
            f.decodedNs = nowNs
            decodeUs.add((nowNs - f.queuedNs) / 1000)
            return nowNs - f.firstSliceNs
        }
    }

    /** Older frame thrown away because a newer one was ready before vsync. */
    fun onDropped(ptsUs: Long) {
        synchronized(lock) {
            secDropped++; droppedTotal++
            val f = find(ptsUs) ?: return
            f.dropped = true
            record(f)
        }
    }

    /**
     * Frame handed to the display. FPS counts these, not OnFrameRendered callbacks: on this Qualcomm/Android 11
     * tablet the callbacks come late and not for every frame (FPS showed ~49 at a real 60), which made the PC's
     * "low FPS for 10 s" warning fire on a healthy stream.
     */
    fun onReleased() {
        synchronized(lock) { secReleased++ }
    }

    fun onRendered(ptsUs: Long, renderNs: Long) {
        synchronized(lock) {
            val f = find(ptsUs) ?: return
            if (f.renderedNs != 0L) return
            f.renderedNs = renderNs
            if (f.decodedNs != 0L) presentUs.add((renderNs - f.decodedNs) / 1000)
            val t = f.totalMs()
            if (t > 0) totalUs.add((t * 1000).toLong())
            transferUs.add((f.transferMs() * 1000).toLong())
            record(f)
        }
    }

    private fun record(f: FrameTiming) {
        history[histHead] = GraphSample(
            if (f.renderedNs != 0L) f.renderedNs else f.queuedNs,
            f.encodeUs / 1000f, f.sendUs / 1000f, f.transferMs().toFloat(), f.decodeMs().toFloat(),
            f.presentMs().toFloat(), f.bytes / 1024f, f.dropped)
        histHead = (histHead + 1) % history.size
        if (histCount < history.size) histCount++
        f.queuedNs = 0 // consumed
    }

    /** Called once a second: builds the STATS message and rolls the counters. */
    fun takeSecond(nowNs: Long): Stats {
        synchronized(lock) {
            val el = (nowNs - secStart).coerceAtLeast(1)
            fps = secReleased * 1e9 / el
            kbps = secBytes * 8.0 / (el / 1e9) / 1000.0
            val s = Stats(
                fpsCenti = (fps * 100).toInt().coerceIn(0, 65535),
                decodeAvgUs = decodeUs.mean().toLong(),
                decodeP95Us = decodeUs.percentile(95.0),
                dropped = secDropped.coerceAtMost(65535),
                received = secReceived.coerceAtMost(65535),
                presentAvgUs = presentUs.mean().toLong(),
            )
            secReceived = 0; secReleased = 0; secDropped = 0; secBytes = 0; secStart = nowNs
            return s
        }
    }

    data class Summary(val decodeAvgMs: Double, val decodeP95Ms: Double, val presentAvgMs: Double,
                       val transferAvgMs: Double, val totalAvgMs: Double, val totalP95Ms: Double)

    fun summary(): Summary = synchronized(lock) {
        Summary(decodeUs.mean() / 1000, decodeUs.percentile(95.0) / 1000.0, presentUs.mean() / 1000,
            transferUs.mean() / 1000, totalUs.mean() / 1000, totalUs.percentile(95.0) / 1000.0)
    }

    /** Samples newer than [sinceNs], oldest first. */
    fun graph(sinceNs: Long): List<GraphSample> = synchronized(lock) {
        val out = ArrayList<GraphSample>(histCount)
        for (i in 0 until histCount) {
            val s = history[(histHead - histCount + i + history.size) % history.size] ?: continue
            if (s.tNs >= sinceNs) out += s
        }
        out
    }

    fun reset() = synchronized(lock) {
        for (f in inflight) { f.queuedNs = 0; f.frameId = 0 }
        decodeUs.clear(); presentUs.clear(); totalUs.clear(); transferUs.clear()
    }
}
