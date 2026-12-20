// Cursor as its own SurfaceFlinger layer (ТЗ: "курсор — отдельный слой SurfaceControl"): the video SurfaceView
// stays a pure HWC overlay plane, and moving the cursor is a single Transaction.setPosition — no View layout,
// no redraw, no GPU composition of the window.
//
// The cursor layer is a child of a second, full-screen SurfaceView in media-overlay Z order (above the video,
// below the window's views such as the stats panel). That SurfaceView never gets a buffer of its own, so it costs
// nothing in composition; it only provides an unscaled parent (the video SurfaceView uses setFixedSize, and on
// some Android versions children inherit the parent's buffer scaling).
package app.screenmanager

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.PixelFormat
import android.graphics.PorterDuff
import android.graphics.Rect
import android.view.Surface
import android.view.SurfaceControl
import android.view.SurfaceHolder
import android.view.SurfaceView

class CursorLayer(context: Context, private val onReady: (Boolean) -> Unit) : SurfaceHolder.Callback {
    val host: SurfaceView = SurfaceView(context).apply {
        setZOrderMediaOverlay(true)
        holder.setFormat(PixelFormat.TRANSPARENT)
        holder.addCallback(this@CursorLayer)
    }

    private var sc: SurfaceControl? = null
    private var surface: Surface? = null
    private var bitmap: Bitmap? = null
    private var bufW = 0
    private var bufH = 0
    private var visible = false
    private var lastX = Float.NaN
    private var lastY = Float.NaN
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)

    /** True while the layer exists and can be used instead of the View fallback. */
    val ready get() = sc != null

    override fun surfaceCreated(holder: SurfaceHolder) {
        try {
            val c = SurfaceControl.Builder()
                .setName("screenmanager-cursor")
                .setParent(host.surfaceControl)
                .setBufferSize(1, 1)
                .setFormat(PixelFormat.RGBA_8888)
                .setOpaque(false)
                .build()
            SurfaceControl.Transaction().setLayer(c, 1).setVisibility(c, false).apply()
            sc = c
            surface = Surface(c)
            visible = false
            lastX = Float.NaN
            bufW = 0
            bufH = 0
            TdLog.i("cursor: SurfaceControl layer created")
            onReady(true)
        } catch (t: Throwable) {
            TdLog.w("cursor: SurfaceControl layer unavailable, using a View: $t")
            release()
            onReady(false)
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        release()
        onReady(false)
    }

    /** New cursor image, drawn into the layer's buffer at w × h screen pixels. */
    fun setShape(bmp: Bitmap, w: Int, h: Int) {
        bitmap = bmp
        draw(w, h)
    }

    /** Re-draw at a new size (stream or view size changed). */
    fun resize(w: Int, h: Int) {
        if (w != bufW || h != bufH) draw(w, h)
    }

    private fun draw(w: Int, h: Int) {
        val c = sc ?: return
        val s = surface ?: return
        val b = bitmap ?: return
        if (w <= 0 || h <= 0) return
        try {
            if (w != bufW || h != bufH) {
                SurfaceControl.Transaction().setBufferSize(c, w, h).apply()
                bufW = w
                bufH = h
            }
            val canvas: Canvas = s.lockHardwareCanvas()
            try {
                canvas.drawColor(Color.TRANSPARENT, PorterDuff.Mode.CLEAR)
                canvas.drawBitmap(b, Rect(0, 0, b.width, b.height), Rect(0, 0, w, h), paint)
            } finally {
                s.unlockCanvasAndPost(canvas)
            }
        } catch (t: Throwable) {
            TdLog.w("cursor: draw failed: $t")
        }
    }

    /** Position in screen pixels (top-left of the cursor image); show = false hides the layer. */
    fun update(show: Boolean, x: Float, y: Float) {
        val c = sc ?: return
        if (!show && !visible) return
        if (show && visible && x == lastX && y == lastY) return
        val t = SurfaceControl.Transaction()
        if (show) {
            t.setPosition(c, x, y)
            lastX = x
            lastY = y
        }
        if (show != visible) {
            t.setVisibility(c, show)
            visible = show
        }
        t.apply()
    }

    fun release() {
        surface?.release()
        surface = null
        sc?.let {
            try {
                SurfaceControl.Transaction().reparent(it, null).apply()
            } catch (_: Throwable) {}
            it.release()
        }
        sc = null
        visible = false
    }
}
