// Stable clocks while streaming (ТЗ: "setSustainedPerformanceMode + PerformanceHintManager для потока декодера"):
// a hint session over the threads that receive and decode video, fed with the real per-frame work time
// (first slice received -> frame decoded) against a target of half a frame period. The scheduler/CPU governor
// then ramps up before decode times grow instead of after, and does not drop clocks between frames.
package app.screenmanager

import android.content.Context
import android.os.Build
import android.os.PerformanceHintManager
import android.os.Process

class PerfHints(context: Context) {
    private val mgr: PerformanceHintManager? =
        if (Build.VERSION.SDK_INT >= 31) context.getSystemService(PerformanceHintManager::class.java) else null
    private val lock = Any()
    private var session: PerformanceHintManager.Session? = null
    private var tids = IntArray(0)
    private var targetNs = 8_333_333L
    @Volatile private var netTid = 0
    @Volatile private var decTid = 0

    /** Call from the network thread that feeds the decoder. */
    fun registerNetThread() {
        val t = Process.myTid()
        if (t != netTid) { netTid = t; rebuild() }
    }

    /** Call from the decoder output thread when it starts. */
    fun registerDecoderThread() {
        val t = Process.myTid()
        if (t != decTid) { decTid = t; rebuild() }
    }

    fun setFps(fps: Int) {
        val ns = 1_000_000_000L / maxOf(1, fps) / 2
        synchronized(lock) {
            if (ns == targetNs) return
            targetNs = ns
            if (Build.VERSION.SDK_INT >= 31) session?.updateTargetWorkDuration(ns)
        }
    }

    /** Work time of one frame (ns). Cheap: called once per decoded frame. */
    fun report(workNs: Long) {
        if (workNs <= 0 || Build.VERSION.SDK_INT < 31) return
        val s = session ?: return
        try { s.reportActualWorkDuration(workNs) } catch (_: Exception) {}
    }

    private fun rebuild() {
        val m = mgr ?: return
        if (Build.VERSION.SDK_INT < 31) return
        synchronized(lock) {
            val want = intArrayOf(netTid, decTid).filter { it != 0 }.toIntArray()
            if (want.isEmpty() || want.contentEquals(tids)) return
            try {
                val s = session
                if (s != null && Build.VERSION.SDK_INT >= 34) {
                    s.setThreads(want)
                } else {
                    s?.close()
                    session = m.createHintSession(want, targetNs)
                }
                tids = want
                TdLog.i("perf hint session: threads ${want.joinToString()}, target ${targetNs / 1000} us" +
                    if (session == null) " (not supported by this device)" else "")
            } catch (e: Exception) {
                TdLog.w("perf hint session failed: $e")
                session = null
            }
        }
    }

    fun close() {
        synchronized(lock) {
            if (Build.VERSION.SDK_INT >= 31) session?.close()
            session = null
            tids = IntArray(0)
        }
    }
}
