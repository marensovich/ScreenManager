// MediaCodec decoder for the stream: output straight to the SurfaceView's Surface.
// Input is fed on the network thread slice by slice (BUFFER_FLAG_PARTIAL_FRAME when the decoder supports it),
// output is released for rendering immediately; if a newer frame is already waiting, the older one is dropped.
package app.screenmanager

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Handler
import android.os.HandlerThread
import android.os.Process
import android.view.Surface
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

object Decoders {
    fun mime(codec: Int) = if (codec == Proto.CODEC_HEVC) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC

    private val infos: List<MediaCodecInfo> by lazy {
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { !it.isEncoder }
    }

    /** All video/avc and video/hevc decoders for HELLO, hardware first. */
    fun list(): List<DecoderInfo> {
        val out = ArrayList<DecoderInfo>()
        for (info in infos) {
            for (codec in listOf(Proto.CODEC_H264, Proto.CODEC_HEVC)) {
                val m = mime(codec)
                if (info.supportedTypes.none { it.equals(m, true) }) continue
                val caps = try { info.getCapabilitiesForType(m) } catch (_: Exception) { continue }
                var flags = 0
                if (info.isHardwareAccelerated) flags = flags or DecoderInfo.HARDWARE
                if (caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)) flags = flags or DecoderInfo.LOW_LATENCY
                if (caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_PartialFrame)) flags = flags or DecoderInfo.PARTIAL_FRAME
                val vc = caps.videoCapabilities
                out += DecoderInfo(info.name, codec, flags, vc?.supportedWidths?.upper ?: 0, vc?.supportedHeights?.upper ?: 0)
            }
        }
        return out.sortedByDescending { it.flags and DecoderInfo.HARDWARE }.take(255)
    }

    /** Best decoder for the stream: hardware, then low-latency capable, then the platform order. */
    fun pick(codec: Int, w: Int, h: Int): MediaCodecInfo? {
        val m = mime(codec)
        return infos.filter { info -> info.supportedTypes.any { it.equals(m, true) } }
            .filter { info ->
                try { info.getCapabilitiesForType(m).videoCapabilities?.isSizeSupported(w, h) ?: true } catch (_: Exception) { false }
            }
            .sortedWith(compareByDescending<MediaCodecInfo> { it.isHardwareAccelerated }
                .thenByDescending { it.getCapabilitiesForType(m).isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency) })
            .firstOrNull()
    }

    fun supportsPartial(info: MediaCodecInfo, codec: Int) = try {
        info.getCapabilitiesForType(mime(codec)).isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_PartialFrame)
    } catch (_: Exception) { false }

    /** Format with every latency knob the config allows. */
    fun format(codec: Int, w: Int, h: Int, fps: Int, flags: Int, csd: ByteArray, partial: Boolean): MediaFormat {
        val f = MediaFormat.createVideoFormat(mime(codec), w, h)
        Nal.splitCsd(csd, codec).forEachIndexed { i, b -> f.setByteBuffer("csd-$i", java.nio.ByteBuffer.wrap(b)) }
        f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, maxOf(w * h, 1 shl 20))
        f.setInteger(MediaFormat.KEY_PRIORITY, 0) // realtime
        if (fps > 0) f.setInteger(MediaFormat.KEY_FRAME_RATE, fps)
        // ask for full clocks (Qualcomm decoders scale frequency by operating rate)
        f.setInteger(MediaFormat.KEY_OPERATING_RATE, Short.MAX_VALUE.toInt())
        if (flags and Proto.DEC_LOW_LATENCY != 0) f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
        if (flags and Proto.DEC_VENDOR_LOW_LATENCY != 0) {
            f.setInteger("vendor.qti-ext-dec-low-latency.enable", 1)
            f.setInteger("vendor.qti-ext-dec-picture-order.enable", 1) // output in decode order (no reordering)
        }
        if (partial) f.setInteger("feature-" + MediaCodecInfo.CodecCapabilities.FEATURE_PartialFrame, 1)
        return f
    }
}

class VideoDecoder(
    private val stats: StreamStats,
    private val clock: ClockSync,
    private val onNeedIdr: () -> Unit,
    private val onFirstFrame: () -> Unit,
    private val hints: PerfHints? = null,
) {
    private val lock = ReentrantLock()
    private val surfaceReady = lock.newCondition()
    private var surface: Surface? = null

    private var codec: MediaCodec? = null
    private var config: StreamConfig? = null
    private var partial = false
    @Volatile var decoderName = ""; private set
    @Volatile var appliedFlags = ""; private set
    @Volatile private var failed = false
    private var outThread: Thread? = null
    @Volatile private var running = false
    private val renderThread = HandlerThread("render-cb").apply { start() }
    private val renderHandler = Handler(renderThread.looper)
    @Volatile private var gotFirst = false

    // diagnostics (debug log, once a second): how long the network thread waits for input buffers,
    // how many access units sit inside the decoder
    private val diagIn = java.util.concurrent.atomic.AtomicLong()
    private val diagOut = java.util.concurrent.atomic.AtomicLong()
    private var diagWaitNs = 0L; private var diagWaitMax = 0L; private var diagWaits = 0; private var diagMiss = 0
    private var diagMaxInflight = 0L; private var diagLastNs = 0L
    private fun diagDequeue(c: MediaCodec, timeoutUs: Long): Int {
        val t = System.nanoTime()
        val idx = c.dequeueInputBuffer(timeoutUs)
        val w = System.nanoTime() - t
        diagWaitNs += w; diagWaits++; if (w > diagWaitMax) diagWaitMax = w; if (idx < 0) diagMiss++
        if (t - diagLastNs > 1_000_000_000L) {
            if (diagLastNs != 0L) TdLog.d("dec diag: input wait avg %.2f max %.2f ms, miss %d, in decoder now %d max %d".format(
                diagWaitNs / 1e6 / maxOf(diagWaits, 1), diagWaitMax / 1e6, diagMiss, diagIn.get() - diagOut.get(), diagMaxInflight))
            diagLastNs = t; diagWaitNs = 0; diagWaitMax = 0; diagWaits = 0; diagMiss = 0; diagMaxInflight = 0
        }
        return idx
    }
    private fun diagQueued() { val n = diagIn.incrementAndGet() - diagOut.get(); if (n > diagMaxInflight) diagMaxInflight = n }

    // current access unit (whole-frame mode: slices accumulate in one input buffer)
    private var curIdx = -1
    private var curBuf: java.nio.ByteBuffer? = null
    private var curFrame = -1L
    private var curFirstNs = 0L
    private var curBytes = 0
    private var curBroken = false

    fun setSurface(s: Surface?) = lock.withLock {
        val changed = s !== surface
        surface = s
        if (s != null) surfaceReady.signalAll()
        if (changed && codec != null) {
            // the old Surface is gone: rebuild on the new one (next frame needs an IDR)
            if (s == null) releaseCodec() else config?.let { startCodec(it, s) }
        }
    }

    /** CONFIG from the PC. Runs on the network thread; waits up to 2 s for the Surface. */
    fun configure(cfg: StreamConfig) {
        lock.withLock {
            config = cfg
            var s = surface
            val deadline = System.nanoTime() + 2_000_000_000L
            while (s == null) {
                val left = deadline - System.nanoTime()
                if (left <= 0) { TdLog.w("no surface for CONFIG"); return }
                surfaceReady.await(left, TimeUnit.NANOSECONDS)
                s = surface
            }
            startCodec(cfg, s)
        }
    }

    private fun startCodec(cfg: StreamConfig, s: Surface) {
        releaseCodec()
        val info = Decoders.pick(cfg.codec, cfg.width, cfg.height)
        if (info == null) {
            TdLog.e("no decoder for ${Decoders.mime(cfg.codec)} ${cfg.width}x${cfg.height}")
            failed = true
            return
        }
        partial = cfg.decoderFlags and Proto.DEC_PARTIAL_FRAMES != 0 && Decoders.supportsPartial(info, cfg.codec)
        hints?.setFps(cfg.fps)
        val fmt = Decoders.format(cfg.codec, cfg.width, cfg.height, cfg.fps, cfg.decoderFlags, cfg.csd, partial)
        try {
            val c = MediaCodec.createByCodecName(info.name)
            c.configure(fmt, s, null, 0)
            c.setVideoScalingMode(MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT)
            c.setOnFrameRenderedListener({ _, ptsUs, ns ->
                // systemNano should be System.nanoTime(), but some decoders report another clock: fall back to
                // the callback time when it is clearly not ours. The callback itself may come late (Qualcomm on
                // Android 11 reports a frame once the next one replaces it: seconds later on a still desktop), so
                // a timestamp that old is still the real present time.
                val now = System.nanoTime()
                stats.onRendered(ptsUs, if (ns in (now - 10_000_000_000L)..(now + 50_000_000L)) ns else now)
            }, renderHandler)
            c.start()
            codec = c
            decoderName = info.name
            appliedFlags = buildList {
                if (cfg.decoderFlags and Proto.DEC_LOW_LATENCY != 0) add("KEY_LOW_LATENCY")
                if (cfg.decoderFlags and Proto.DEC_VENDOR_LOW_LATENCY != 0) add("qti low-latency")
                if (partial) add("partial frames")
            }.joinToString(", ").ifEmpty { "нет" }
            failed = false
            gotFirst = false
            curIdx = -1
            stats.reset()
            running = true
            outThread = Thread({ outputLoop(c) }, "dec-out").apply { priority = Thread.MAX_PRIORITY; start() }
            TdLog.i("decoder ${info.name} ${cfg.width}x${cfg.height}@${cfg.fps} flags=$appliedFlags")
        } catch (e: Exception) {
            TdLog.e("decoder start failed", e)
            failed = true
            codec = null
        }
    }

    private fun releaseCodec() {
        running = false
        val c = codec ?: return
        codec = null
        outThread?.join(500)
        outThread = null
        try { c.stop() } catch (_: Exception) {}
        try { c.release() } catch (_: Exception) {}
        curIdx = -1
    }

    fun release() {
        lock.withLock { releaseCodec(); config = null }
    }

    fun quit() {
        release()
        renderThread.quitSafely()
    }

    /** VIDEO slice from the network thread. Must consume [len] bytes from [conn]. */
    fun onVideo(h: VideoHeader, len: Int, conn: Connection) {
        val now = System.nanoTime()
        if (h.slice == 0 && (h.frameId and 63L) == 1L) hints?.registerNetThread()  // cheap; catches reconnects
        lock.lock()
        try {
            if (failed && config != null) {
                // decoder died: rebuild and ask the PC for a key frame
                surface?.let { s -> config?.let { startCodec(it, s) } }
                if (codec != null) onNeedIdr()
            }
            val c = codec
            if (c == null) { conn.skip(len); return }
            try {
                if (partial) feedPartial(c, h, len, conn, now) else feedWhole(c, h, len, conn, now)
            } catch (e: IllegalStateException) {
                TdLog.w("decoder input error: ${e.message}")
                failed = true
                curIdx = -1
            }
        } finally {
            lock.unlock()
        }
    }

    private fun captureLocal(h: VideoHeader) = if (clock.valid) clock.pcToLocal(h.ptsUs * 1000) else 0L

    private fun feedPartial(c: MediaCodec, h: VideoHeader, len: Int, conn: Connection, now: Long) {
        if (h.slice == 0) { curFrame = h.frameId; curFirstNs = now; curBytes = 0; curBroken = false }
        if (curFrame != h.frameId || curBroken) { conn.skip(len); return }
        val idx = diagDequeue(c, 50_000)
        if (idx < 0) { conn.skip(len); curBroken = true; onNeedIdr(); return }
        val buf = c.getInputBuffer(idx)!!
        buf.clear()
        if (len > buf.remaining()) { conn.skip(len); c.queueInputBuffer(idx, 0, 0, h.ptsUs, 0); curBroken = true; onNeedIdr(); return }
        conn.readInto(buf, len)
        curBytes += len
        val last = h.slice == h.slices - 1
        val q = System.nanoTime()
        c.queueInputBuffer(idx, 0, len, h.ptsUs, if (last) 0 else MediaCodec.BUFFER_FLAG_PARTIAL_FRAME)
        if (last) { diagQueued(); stats.onFrameQueued(h, curBytes, curFirstNs, q, captureLocal(h)) }
    }

    private fun feedWhole(c: MediaCodec, h: VideoHeader, len: Int, conn: Connection, now: Long) {
        if (h.slice == 0) {
            if (curIdx >= 0) c.queueInputBuffer(curIdx, 0, 0, 0, 0) // previous frame never completed
            curIdx = diagDequeue(c, 50_000)
            curBuf = if (curIdx >= 0) c.getInputBuffer(curIdx)!!.also { it.clear() } else null
            curFrame = h.frameId; curFirstNs = now; curBytes = 0
            if (curIdx < 0) onNeedIdr()
        }
        val buf = curBuf
        if (curIdx < 0 || buf == null || curFrame != h.frameId || len > buf.remaining()) {
            conn.skip(len)
            return
        }
        conn.readInto(buf, len)
        curBytes += len
        if (h.slice == h.slices - 1) {
            val q = System.nanoTime()
            c.queueInputBuffer(curIdx, 0, curBytes, h.ptsUs, 0)
            curIdx = -1; curBuf = null
            diagQueued()
            stats.onFrameQueued(h, curBytes, curFirstNs, q, captureLocal(h))
        }
    }

    private fun outputLoop(c: MediaCodec) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        hints?.registerDecoderThread()
        val info = MediaCodec.BufferInfo()
        val next = MediaCodec.BufferInfo()
        try {
            while (running) {
                var idx = c.dequeueOutputBuffer(info, 20_000)
                if (idx < 0) {
                    if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) TdLog.i("output format ${c.outputFormat}")
                    continue
                }
                diagOut.incrementAndGet()
                hints?.report(stats.onDecoded(info.presentationTimeUs, System.nanoTime()))
                // a newer frame already decoded? show only the newest one
                while (true) {
                    val n = c.dequeueOutputBuffer(next, 0)
                    if (n < 0) break
                    diagOut.incrementAndGet()
                    hints?.report(stats.onDecoded(next.presentationTimeUs, System.nanoTime()))
                    c.releaseOutputBuffer(idx, false)
                    stats.onDropped(info.presentationTimeUs)
                    idx = n
                    info.set(next.offset, next.size, next.presentationTimeUs, next.flags)
                }
                // Render "now", not at the buffer's pts. releaseOutputBuffer(idx, true) stamps the buffer with the
                // PC capture time; SurfaceFlinger then presents every queued buffer in turn instead of dropping
                // stale ones, the decoder runs out of output buffers and 4-7 frames pile up inside it
                // (Lenovo P11 Pro: 116 -> 61 ms capture-to-screen, drops 31% -> 1%).
                c.releaseOutputBuffer(idx, System.nanoTime())
                stats.onReleased()
                if (!gotFirst) { gotFirst = true; onFirstFrame() }
            }
        } catch (e: IllegalStateException) {
            if (running) {
                TdLog.w("decoder output error: ${e.message}")
                failed = true
            }
        }
    }
}
