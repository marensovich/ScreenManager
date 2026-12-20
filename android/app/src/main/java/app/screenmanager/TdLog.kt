// File log with rotation (5 files x 1 MB), like the PC side. Default level: warnings and errors only;
// "debug_logs" from the PC settings turns on everything. The PC pulls these files into its debug report:
//   adb pull /sdcard/Android/data/app.screenmanager/files/logs/.
package app.screenmanager

import android.util.Log
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

object TdLog {
    private const val TAG = "ScreenManager"
    private const val MAX_BYTES = 1L shl 20
    private const val FILES = 5

    const val DEBUG = 0
    const val INFO = 1
    const val WARN = 2
    const val ERROR = 3

    @Volatile var level = WARN
    private var dir: File? = null
    private var out: FileOutputStream? = null
    private var written = 0L
    // file IO off the hot paths (stream reader, decoder output)
    private val io = Executors.newSingleThreadExecutor { r -> Thread(r, "log").apply { isDaemon = true } }
    private val fmt = SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US)

    fun init(logDir: File) {
        io.execute {
            logDir.mkdirs()
            dir = logDir
            open()
        }
    }

    private fun file(i: Int) = File(dir, if (i == 0) "app.log" else "app.$i.log")

    private fun open() {
        val f = file(0)
        out = FileOutputStream(f, true)
        written = f.length()
    }

    private fun rotate() {
        out?.close()
        for (i in FILES - 1 downTo 1) {
            val src = file(i - 1)
            if (src.exists()) src.renameTo(file(i))
        }
        file(0).delete()
        open()
    }

    private fun write(lvl: Int, tag: Char, msg: String, t: Throwable?) {
        when (lvl) {
            DEBUG -> Log.d(TAG, msg, t)
            INFO -> Log.i(TAG, msg, t)
            WARN -> Log.w(TAG, msg, t)
            else -> Log.e(TAG, msg, t)
        }
        if (lvl < level) return
        val line = "${fmt.format(Date())} $tag $msg${if (t != null) "\n" + Log.getStackTraceString(t) else ""}\n"
        io.execute {
            val o = out ?: return@execute
            try {
                val b = line.toByteArray()
                if (written + b.size > MAX_BYTES) rotate()
                out!!.write(b)
                written += b.size
            } catch (e: Exception) {
                Log.e(TAG, "log write failed", e)
                out = null
                o.close()
            }
        }
    }

    fun d(msg: String) { if (level <= DEBUG || Log.isLoggable(TAG, Log.DEBUG)) write(DEBUG, 'D', msg, null) }
    fun i(msg: String) = write(INFO, 'I', msg, null)
    fun w(msg: String, t: Throwable? = null) = write(WARN, 'W', msg, t)
    fun e(msg: String, t: Throwable? = null) = write(ERROR, 'E', msg, t)

    fun flush() { io.submit { out?.flush() }.get() }
}
