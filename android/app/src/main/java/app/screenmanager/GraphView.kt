// 60-second graphs: per-frame latency stacked by stage, and frame size. Drawn twice a second while visible.
package app.screenmanager

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.View

class GraphView(context: Context, private val stats: StreamStats) : View(context) {
    private val windowNs = 60_000_000_000L
    private val stageColors = intArrayOf(
        Color.rgb(0x42, 0xA5, 0xF5), // encode
        Color.rgb(0x26, 0xC6, 0xDA), // send
        Color.rgb(0x66, 0xBB, 0x6A), // transfer
        Color.rgb(0xFF, 0xA7, 0x26), // decode
        Color.rgb(0xEF, 0x53, 0x50), // present
    )
    private val stageNames = arrayOf("кодирование", "отправка", "передача", "декодирование", "вывод")
    private val bar = Paint()
    private val axis = Paint().apply { color = Color.argb(120, 255, 255, 255); strokeWidth = 1f }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; textSize = 26f }
    private val small = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.LTGRAY; textSize = 22f }
    private val drop = Paint().apply { color = Color.MAGENTA }
    private val refresh = object : Runnable {
        override fun run() {
            invalidate()
            postDelayed(this, 500)
        }
    }

    init { setBackgroundColor(Color.argb(235, 12, 14, 18)) }

    override fun onAttachedToWindow() { super.onAttachedToWindow(); post(refresh) }
    override fun onDetachedFromWindow() { removeCallbacks(refresh); super.onDetachedFromWindow() }
    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        removeCallbacks(refresh)
        if (visibility == VISIBLE) post(refresh)
    }

    override fun onDraw(c: Canvas) {
        val now = System.nanoTime()
        val samples = stats.graph(now - windowNs)
        val pad = 70f
        val w = width - pad * 2
        val topH = height * 0.58f
        val botTop = topH + 90f
        val botH = height - botTop - 50f
        c.drawText("Задержка кадра по этапам, мс (последние 60 с) — касание закрывает", pad, 40f, text)

        // latency panel: 0..maxMs
        val maxMs = 50f
        val y0 = topH
        for (ms in 0..50 step 10) {
            val y = y0 - (ms / maxMs) * (topH - 70f)
            c.drawLine(pad, y, pad + w, y, axis)
            c.drawText("$ms", 10f, y + 8f, small)
        }
        val barW = maxOf(1f, w / 3600f)
        for (s in samples) {
            val x = pad + w * (1f - (now - s.tNs).toFloat() / windowNs)
            var acc = 0f
            val parts = floatArrayOf(s.encode, s.send, s.transfer, s.decode, s.present)
            for (i in parts.indices) {
                val a = (acc / maxMs).coerceAtMost(1f)
                acc += parts[i]
                val b = (acc / maxMs).coerceAtMost(1f)
                bar.color = stageColors[i]
                c.drawRect(x, y0 - b * (topH - 70f), x + barW, y0 - a * (topH - 70f), bar)
            }
            if (s.dropped) c.drawRect(x, y0 + 4f, x + barW, y0 + 14f, drop)
        }
        var lx = pad
        for (i in stageNames.indices) {
            bar.color = stageColors[i]
            c.drawRect(lx, topH + 30f, lx + 22f, topH + 52f, bar)
            c.drawText(stageNames[i], lx + 30f, topH + 50f, small)
            lx += 60f + small.measureText(stageNames[i])
        }
        drop.let { c.drawRect(lx, topH + 30f, lx + 22f, topH + 52f, it) }
        c.drawText("выброшен", lx + 30f, topH + 50f, small)

        // frame size panel
        val maxKb = maxOf(64f, samples.maxOfOrNull { it.kbytes } ?: 64f)
        c.drawText("Размер кадра, КБ (макс. %.0f)".format(maxKb), pad, botTop - 10f, text)
        c.drawLine(pad, botTop + botH, pad + w, botTop + botH, axis)
        bar.color = Color.rgb(0xAB, 0x47, 0xBC)
        for (s in samples) {
            val x = pad + w * (1f - (now - s.tNs).toFloat() / windowNs)
            c.drawRect(x, botTop + botH * (1f - s.kbytes / maxKb), x + barW, botTop + botH, bar)
        }
    }
}
