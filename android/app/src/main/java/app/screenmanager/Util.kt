// Small pure-Kotlin helpers (unit-tested on the JVM).
package app.screenmanager

object Nal {
    /** Offsets of Annex-B start codes (position of the first 0 of 00 00 01 / 00 00 00 01). */
    fun startCodes(b: ByteArray): List<Int> {
        val out = ArrayList<Int>()
        var i = 0
        while (i + 3 <= b.size) {
            if (b[i].toInt() == 0 && b[i + 1].toInt() == 0) {
                if (b[i + 2].toInt() == 1) { out += i; i += 3; continue }
                if (i + 4 <= b.size && b[i + 2].toInt() == 0 && b[i + 3].toInt() == 1) { out += i; i += 4; continue }
            }
            i++
        }
        return out
    }

    /**
     * MediaFormat codec-specific data: H.264 wants SPS in csd-0 and PPS in csd-1; HEVC wants VPS+SPS+PPS in csd-0.
     */
    fun splitCsd(csd: ByteArray, codec: Int): List<ByteArray> {
        if (codec == Proto.CODEC_HEVC) return listOf(csd)
        val starts = startCodes(csd)
        if (starts.size < 2) return listOf(csd)
        val sps = ArrayList<ByteArray>()
        val pps = ArrayList<ByteArray>()
        for ((k, s) in starts.withIndex()) {
            val e = if (k + 1 < starts.size) starts[k + 1] else csd.size
            val nal = csd.copyOfRange(s, e)
            val hdr = s + (if (csd[s + 2].toInt() == 1) 3 else 4)
            when (csd[hdr].toInt() and 0x1F) {
                7 -> sps += nal
                8 -> pps += nal
            }
        }
        if (sps.isEmpty() || pps.isEmpty()) return listOf(csd)
        return listOf(concat(sps), concat(pps))
    }

    private fun concat(l: List<ByteArray>): ByteArray {
        val out = ByteArray(l.sumOf { it.size })
        var p = 0
        for (a in l) { a.copyInto(out, p); p += a.size }
        return out
    }
}

/** Fixed-size window of samples with mean / percentile. Not thread-safe. */
class RollingStats(private val capacity: Int) {
    private val v = LongArray(capacity)
    private var n = 0
    private var head = 0

    fun add(x: Long) {
        v[head] = x
        head = (head + 1) % capacity
        if (n < capacity) n++
    }

    val count get() = n
    fun clear() { n = 0; head = 0 }
    fun mean(): Double = if (n == 0) 0.0 else (0 until n).sumOf { v[it].toDouble() } / n
    fun max(): Long = if (n == 0) 0 else (0 until n).maxOf { v[it] }
    fun percentile(p: Double): Long {
        if (n == 0) return 0
        val s = v.copyOf(n).also { it.sort() }
        val idx = Math.ceil(p / 100.0 * n).toInt() - 1
        return s[idx.coerceIn(0, n - 1)]
    }
}

/**
 * Offset between the PC clock (QPC ns) and the tablet clock (System.nanoTime), from PING/PONG exchanges.
 * Keeps the sample with the smallest RTT among recent ones: it has the tightest error bound (±RTT/2).
 */
class ClockSync {
    @Volatile var offsetNs = 0L   // pc - tablet
        private set
    @Volatile var rttNs = 0L
        private set
    @Volatile var valid = false
        private set
    private var bestRtt = Long.MAX_VALUE
    private var bestAgeSamples = 0

    @Synchronized
    fun add(t0: Long, peer: Long, t2: Long) {
        val rtt = t2 - t0
        if (rtt < 0) return
        rttNs = rtt
        bestAgeSamples++
        // a fresh sample wins if it is tighter, or the best one is stale (clock drift)
        if (rtt <= bestRtt || bestAgeSamples > 30) {
            bestRtt = rtt
            bestAgeSamples = 0
            offsetNs = peer - (t0 + rtt / 2)
            valid = true
        }
    }

    fun pcToLocal(pcNs: Long) = pcNs - offsetNs
    fun localToPc(localNs: Long) = localNs + offsetNs
}
