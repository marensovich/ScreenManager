// DECODE_TEST: the PC sends a 2-second test clip per candidate profile; we decode it off-screen
// (ImageReader surface) with the same decoder and flags as the stream, one frame at a time, and report
// the average and 95th percentile of per-frame decode latency (queue -> output), which is what the stream sees.
package app.screenmanager

import android.graphics.ImageFormat
import android.media.ImageReader
import android.media.MediaCodec
import android.os.Handler
import android.os.HandlerThread
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

class DecodeTester(private val send: (ByteArray) -> Unit) {
    private sealed class Item {
        class Begin(val b: DecodeTestBegin) : Item()
        class Frame(val idx: Int, val au: ByteArray) : Item()
        object End : Item()
    }

    // The PC pushes the clip faster than real time; the queue holds one clip at most (~120 frames).
    private val queue = LinkedBlockingQueue<Item>()
    private var thread: Thread? = null
    @Volatile var lastResult: String = ""; private set
    @Volatile private var quit = false

    /** DECODE_TEST message body, from the network thread. */
    fun onMessage(r: BodyReader) {
        val pos = r.position
        val profile = r.u8()
        when (r.u8()) {
            Proto.PHASE_BEGIN -> {
                val b = Codec.decodeDecodeTestBegin(r.rewind(pos))
                ensureThread()
                queue.put(Item.Begin(b))
            }
            Proto.PHASE_FRAME -> queue.put(Item.Frame(r.u16(), r.rest()))
            Proto.PHASE_END -> queue.put(Item.End)
            else -> TdLog.w("DECODE_TEST: bad phase for profile $profile")
        }
    }

    private fun ensureThread() {
        if (thread?.isAlive == true) return
        thread = Thread({ loop() }, "decode-test").apply { start() }
    }

    fun stop() {
        quit = true
        thread?.interrupt()
    }

    private class Run(val begin: DecodeTestBegin) {
        var codec: MediaCodec? = null
        var reader: ImageReader? = null
        var cbThread: HandlerThread? = null
        val times = ArrayList<Long>()
        var errors = 0
    }

    private fun loop() {
        var cur: Run? = null
        try {
            while (!quit) {
                val item = queue.poll(5, TimeUnit.SECONDS)
                if (item == null) {
                    cur?.let { TdLog.w("decode test: PC stopped sending"); finish(it) }
                    cur = null
                    continue
                }
                when (item) {
                    is Item.Begin -> { cur?.let { finish(it) }; cur = start(item.b) }
                    is Item.Frame -> cur?.let { decodeOne(it, item) }
                    is Item.End -> { cur?.let { finish(it) }; cur = null }
                }
            }
        } catch (_: InterruptedException) {
        } finally {
            cur?.let { cleanup(it) }
        }
    }

    private fun start(b: DecodeTestBegin): Run {
        val run = Run(b)
        try {
            val info = Decoders.pick(b.codec, b.width, b.height) ?: throw IllegalStateException("no decoder")
            val t = HandlerThread("decode-test-img").apply { start() }
            run.cbThread = t
            val reader = ImageReader.newInstance(b.width, b.height, ImageFormat.PRIVATE, 4)
            reader.setOnImageAvailableListener({ r -> r.acquireLatestImage()?.close() }, Handler(t.looper))
            run.reader = reader
            val flags = Proto.DEC_LOW_LATENCY or Proto.DEC_VENDOR_LOW_LATENCY
            val c = MediaCodec.createByCodecName(info.name)
            c.configure(Decoders.format(b.codec, b.width, b.height, b.fps, flags, b.csd, false), reader.surface, null, 0)
            c.start()
            run.codec = c
            TdLog.i("decode test ${b.profileId}: ${b.width}x${b.height}@${b.fps} on ${info.name}")
        } catch (e: Exception) {
            TdLog.w("decode test ${b.profileId} setup failed: ${e.message}")
            run.errors = b.frameCount.coerceAtLeast(1)
        }
        return run
    }

    private fun decodeOne(run: Run, f: Item.Frame) {
        val c = run.codec ?: return
        try {
            val idx = c.dequeueInputBuffer(200_000)
            if (idx < 0) { run.errors++; return }
            val buf = c.getInputBuffer(idx)!!
            buf.clear()
            if (f.au.size > buf.remaining()) { c.queueInputBuffer(idx, 0, 0, 0, 0); run.errors++; return }
            buf.put(f.au)
            val pts = f.idx.toLong() * 1000
            val t0 = System.nanoTime()
            c.queueInputBuffer(idx, 0, f.au.size, pts, 0)
            val info = MediaCodec.BufferInfo()
            val deadline = t0 + 300_000_000L
            while (System.nanoTime() < deadline) {
                val o = c.dequeueOutputBuffer(info, 10_000)
                if (o >= 0) {
                    val t1 = System.nanoTime()
                    c.releaseOutputBuffer(o, true)
                    if (info.presentationTimeUs == pts) { run.times += (t1 - t0) / 1000; return }
                    // a late frame from before: its latency is unknown, the current one is still pending
                }
            }
            run.errors++ // no output within 300 ms
        } catch (e: Exception) {
            TdLog.w("decode test frame ${f.idx}: ${e.message}")
            run.errors++
        }
    }

    private fun finish(run: Run) {
        cleanup(run)
        val t = run.times.sorted()
        val avg = if (t.isEmpty()) 0 else t.sum() / t.size
        val p95 = if (t.isEmpty()) 1_000_000 else t[(Math.ceil(t.size * 0.95).toInt() - 1).coerceIn(0, t.size - 1)]
        val res = DecodeTestResult(run.begin.profileId, avg, p95, t.size, run.errors.coerceAtMost(65535))
        lastResult = "профиль ${run.begin.profileId}: %.1f / %.1f мс (p95), %d кадров, %d ошибок"
            .format(avg / 1000.0, p95 / 1000.0, t.size, run.errors)
        TdLog.i("decode test result: $lastResult")
        send(Codec.decodeTestResult(res))
    }

    private fun cleanup(run: Run) {
        run.codec?.let { c -> try { c.stop() } catch (_: Exception) {}; try { c.release() } catch (_: Exception) {} }
        run.codec = null
        run.reader?.close(); run.reader = null
        run.cbThread?.quitSafely(); run.cbThread = null
    }
}

