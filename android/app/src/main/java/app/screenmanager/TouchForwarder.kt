// Sends fingers and the stylus to the PC as TOUCH messages (coordinates are fractions of the image).
// A third finger belongs to the app's own gestures (settings, statistics): the PC gets a cancel and nothing more
// until every finger is lifted. While the stylus is down fingers are ignored, so a resting palm does not tap.
package app.screenmanager

import android.view.MotionEvent
import android.view.View
import kotlin.math.roundToInt

class TouchForwarder(private val view: View, private val send: (ByteArray) -> Unit) {
    private class Contact(var x: Int, var y: Int, val pen: Boolean)

    private val active = LinkedHashMap<Int, Contact>() // by Android pointer id
    private var suppressed = false

    fun onTouch(ev: MotionEvent) {
        val i = ev.actionIndex
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                cancel()
                suppressed = false
                view.requestUnbufferedDispatch(ev) // samples as they come, not once per vsync
                down(ev, i)
            }
            MotionEvent.ACTION_POINTER_DOWN -> if (!suppressed) {
                if (!isPen(ev, i) && ev.pointerCount >= 3 && active.values.none { it.pen }) {
                    cancel()
                    suppressed = true
                } else down(ev, i)
            }
            MotionEvent.ACTION_MOVE -> if (!suppressed) move(ev)
            MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP -> up(ev.getPointerId(i))
            MotionEvent.ACTION_CANCEL -> cancel()
        }
    }

    /** Lifts everything without a click: a panel opened, the stream stopped, the system took the gesture. */
    fun cancel() {
        val ids = active.entries.toList()
        active.clear()
        ids.forEachIndexed { n, (id, c) -> emit(Touch.CANCEL, id, c, 0, more = n < ids.size - 1) }
    }

    private fun isPen(ev: MotionEvent, i: Int) = ev.getToolType(i) == MotionEvent.TOOL_TYPE_STYLUS

    private fun down(ev: MotionEvent, i: Int) {
        val pen = isPen(ev, i)
        if (pen) cancel() else if (active.values.any { it.pen }) return
        val c = Contact(nx(ev.getX(i)), ny(ev.getY(i)), pen)
        active[ev.getPointerId(i)] = c
        emit(Touch.DOWN, ev.getPointerId(i), c, pressure(ev.getPressure(i)), more = false)
    }

    private fun move(ev: MotionEvent) {
        // strokes keep the samples Android batched between events; for fingers the newest is enough
        if (active.values.any { it.pen }) for (h in 0 until ev.historySize) {
            sample(ev, { ev.getHistoricalX(it, h) }, { ev.getHistoricalY(it, h) }, { ev.getHistoricalPressure(it, h) })
        }
        sample(ev, { ev.getX(it) }, { ev.getY(it) }, { ev.getPressure(it) })
    }

    private inline fun sample(ev: MotionEvent, x: (Int) -> Float, y: (Int) -> Float, p: (Int) -> Float) {
        val idx = (0 until ev.pointerCount).filter { active.containsKey(ev.getPointerId(it)) }
        idx.forEachIndexed { n, i ->
            val c = active.getValue(ev.getPointerId(i))
            c.x = nx(x(i)); c.y = ny(y(i))
            emit(Touch.MOVE, ev.getPointerId(i), c, pressure(p(i)), more = n < idx.size - 1)
        }
    }

    private fun up(id: Int) {
        val c = active.remove(id) ?: return
        emit(Touch.UP, id, c, 0, more = false)
    }

    private fun emit(action: Int, id: Int, c: Contact, pressure: Int, more: Boolean) {
        val flags = (if (c.pen) Touch.PEN else 0) or (if (more) Touch.MORE else 0)
        send(Codec.touch(Touch(action or flags, id, c.x, c.y, pressure)))
    }

    private fun nx(v: Float) = norm(v, view.width)
    private fun ny(v: Float) = norm(v, view.height)
    private fun norm(v: Float, size: Int) = if (size <= 1) 0 else (v / (size - 1) * 65535).roundToInt().coerceIn(0, 65535)
    private fun pressure(p: Float) = (p * 1024).roundToInt().coerceIn(0, 1024)
}
