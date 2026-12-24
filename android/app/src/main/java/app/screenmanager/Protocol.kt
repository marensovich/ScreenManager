// ScreenManager wire protocol v1, tablet side. Spec: protocol/README.md; PC twin: pc/src/core/protocol.h.
// Every message: 8-byte header {type:u8, flags:u8, reserved:u16, length:u32} little-endian + body.
// Pure Kotlin/JVM (no Android classes) so the golden-vector test runs on the build machine.
package app.screenmanager

import java.nio.ByteBuffer
import java.nio.ByteOrder

object Proto {
    const val VERSION = 1
    const val PORT = 27183
    const val HEADER_SIZE = 8
    const val MAX_BODY = 8 * 1024 * 1024
    const val VIDEO_HEADER_SIZE = 8 + 4 + 1 + 1 + 1 + 2 + 2

    // message types
    const val HELLO = 0x01
    const val SETTINGS = 0x02
    const val SPEEDTEST_DATA = 0x10
    const val SPEEDTEST_RESULT = 0x11
    const val DECODE_TEST = 0x12
    const val DECODE_TEST_RESULT = 0x13
    const val CONFIG = 0x20
    const val VIDEO = 0x21
    const val TEST_REPORT = 0x22
    const val CURSOR_POS = 0x30
    const val CURSOR_SHAPE = 0x31
    const val BLANK = 0x40
    const val IDR_REQUEST = 0x41
    const val VSYNC = 0x50
    const val STATS = 0x51
    const val NOTIFY = 0x52
    const val COMMAND = 0x53
    const val PING = 0x60
    const val PONG = 0x61
    const val BYE = 0x70
    const val TOUCH = 0x80 // since 1.1

    const val CODEC_H264 = 0
    const val CODEC_HEVC = 1

    // BYE reasons
    const val BYE_UNKNOWN = 0
    const val BYE_CABLE = 1
    const val BYE_APP_CLOSED = 2
    const val BYE_SCREEN_OFF = 3
    const val BYE_SERVICE_STOPPED = 4
    const val BYE_PROTOCOL_ERROR = 5
    const val BYE_TIMEOUT = 6

    // COMMAND ids
    const val CMD_RETEST = 1
    const val CMD_RESET_PROFILE = 2
    const val CMD_RESTART_STREAM = 3
    const val CMD_LATENCY_TEST = 4

    // VIDEO frame flags
    const val FRAME_KEY = 0x01
    const val FRAME_CURSOR_BAKED = 0x02

    // CONFIG decoder flags
    const val DEC_LOW_LATENCY = 1
    const val DEC_VENDOR_LOW_LATENCY = 2
    const val DEC_PARTIAL_FRAMES = 4

    // DECODE_TEST phases
    const val PHASE_BEGIN = 0
    const val PHASE_FRAME = 1
    const val PHASE_END = 2

    fun name(type: Int): String = when (type) {
        HELLO -> "HELLO"; SETTINGS -> "SETTINGS"; SPEEDTEST_DATA -> "SPEEDTEST_DATA"
        SPEEDTEST_RESULT -> "SPEEDTEST_RESULT"; DECODE_TEST -> "DECODE_TEST"
        DECODE_TEST_RESULT -> "DECODE_TEST_RESULT"; CONFIG -> "CONFIG"; VIDEO -> "VIDEO"
        TEST_REPORT -> "TEST_REPORT"; CURSOR_POS -> "CURSOR_POS"; CURSOR_SHAPE -> "CURSOR_SHAPE"
        BLANK -> "BLANK"; IDR_REQUEST -> "IDR_REQUEST"; VSYNC -> "VSYNC"; STATS -> "STATS"
        NOTIFY -> "NOTIFY"; COMMAND -> "COMMAND"; PING -> "PING"; PONG -> "PONG"; BYE -> "BYE"
        TOUCH -> "TOUCH"; else -> "0x%02x".format(type)
    }
}

class ProtocolException(msg: String) : Exception(msg)

/** Little-endian writer that produces a complete message (header + body). */
class MsgWriter(private val type: Int, capacity: Int = 64) {
    private var buf: ByteBuffer = ByteBuffer.allocate(Proto.HEADER_SIZE + capacity).order(ByteOrder.LITTLE_ENDIAN)

    init {
        buf.position(Proto.HEADER_SIZE)
    }

    private fun ensure(n: Int) {
        if (buf.remaining() >= n) return
        val nb = ByteBuffer.allocate(maxOf(buf.capacity() * 2, buf.position() + n)).order(ByteOrder.LITTLE_ENDIAN)
        buf.flip()
        nb.put(buf)
        buf = nb
    }

    fun u8(v: Int) = apply { ensure(1); buf.put(v.toByte()) }
    fun u16(v: Int) = apply { ensure(2); buf.putShort(v.toShort()) }
    fun i16(v: Int) = apply { ensure(2); buf.putShort(v.toShort()) }
    fun u32(v: Long) = apply { ensure(4); buf.putInt(v.toInt()) }
    fun u32(v: Int) = apply { ensure(4); buf.putInt(v) }
    fun u64(v: Long) = apply { ensure(8); buf.putLong(v) }
    fun bytes(b: ByteArray, off: Int = 0, len: Int = b.size) = apply { ensure(len); buf.put(b, off, len) }
    fun str(s: String) = apply {
        val b = s.toByteArray(Charsets.UTF_8)
        u16(b.size); bytes(b)
    }

    fun build(): ByteArray {
        val len = buf.position() - Proto.HEADER_SIZE
        buf.put(0, type.toByte())
        buf.put(1, 0)
        buf.putShort(2, 0)
        buf.putInt(4, len)
        return buf.array().copyOf(buf.position())
    }
}

/** Little-endian reader over a message body. Throws ProtocolException on truncation. */
class BodyReader(private val b: ByteArray, private var pos: Int = 0, private val end: Int = b.size) {
    val remaining get() = end - pos
    val position get() = pos

    private fun need(n: Int) {
        if (n < 0 || remaining < n) throw ProtocolException("truncated body")
    }

    fun u8(): Int { need(1); return b[pos++].toInt() and 0xFF }
    fun u16(): Int { need(2); val v = (b[pos].toInt() and 0xFF) or ((b[pos + 1].toInt() and 0xFF) shl 8); pos += 2; return v }
    fun i16(): Int = u16().toShort().toInt()
    fun u32(): Long {
        need(4)
        var v = 0L
        for (i in 3 downTo 0) v = (v shl 8) or (b[pos + i].toLong() and 0xFF)
        pos += 4
        return v
    }
    fun u64(): Long {
        need(8)
        var v = 0L
        for (i in 7 downTo 0) v = (v shl 8) or (b[pos + i].toLong() and 0xFF)
        pos += 8
        return v
    }
    fun str(): String {
        val n = u16(); need(n)
        val s = String(b, pos, n, Charsets.UTF_8); pos += n
        return s
    }
    fun bytes(n: Int): ByteArray { need(n); val r = b.copyOfRange(pos, pos + n); pos += n; return r }
    fun rest(): ByteArray = bytes(remaining)
    fun skip(n: Int) { need(n); pos += n }
    fun done() { if (remaining != 0) throw ProtocolException("trailing bytes") }
    /** A fresh reader over the same body starting at [at]. */
    fun rewind(at: Int) = BodyReader(b, at, end)
}

// ------------------------------------------------------------------------------------------- messages

data class DecoderInfo(val name: String, val codec: Int, val flags: Int, val maxWidth: Int, val maxHeight: Int) {
    companion object { const val HARDWARE = 1; const val LOW_LATENCY = 2; const val PARTIAL_FRAME = 4 }
}

data class Hello(
    val version: Int = Proto.VERSION,
    val serial: String,
    val model: String,
    val androidSdk: Int,
    val screenWidth: Int,
    val screenHeight: Int,
    val refreshCentiHz: Int,
    val decoders: List<DecoderInfo>,
)

typealias KeyValues = List<Pair<String, String>>

data class SpeedtestData(val blockId: Int, val chunk: Int, val chunkCount: Int, val payloadSize: Int)
data class SpeedtestResult(val blockId: Int, val bytes: Long, val elapsedUs: Long)
data class DecodeTestBegin(val profileId: Int, val codec: Int, val width: Int, val height: Int, val fps: Int,
                           val frameCount: Int, val csd: ByteArray)
data class DecodeTestResult(val profileId: Int, val avgUs: Long, val p95Us: Long, val frames: Int, val errors: Int)
data class StreamConfig(val codec: Int, val width: Int, val height: Int, val fps: Int, val bitrateKbps: Long,
                        val decoderFlags: Int, val csd: ByteArray)
data class VideoHeader(val ptsUs: Long, val frameId: Long, val slice: Int, val slices: Int, val frameFlags: Int,
                       val encodeUs: Int, val sendUs: Int)
data class CursorPos(val x: Int, val y: Int, val visible: Boolean, val buttons: Int)
data class CursorShape(val width: Int, val height: Int, val hotX: Int, val hotY: Int, val rgba: ByteArray)
data class Vsync(val vsyncNs: Long, val periodNs: Long)
data class Stats(val fpsCenti: Int, val decodeAvgUs: Long, val decodeP95Us: Long, val dropped: Int, val received: Int,
                 val presentAvgUs: Long)
data class Pong(val origNs: Long, val peerNs: Long)
data class Notify(val level: Int, val text: String)
data class Touch(val action: Int, val pointerId: Int, val x: Int, val y: Int, val pressure: Int) {
    companion object {
        const val DOWN = 0; const val MOVE = 1; const val UP = 2; const val CANCEL = 3
        const val PEN = 0x10; const val MORE = 0x80
    }
}

object Codec {
    // ------------------------------------------------------------------ encoders (tablet -> PC mostly)
    fun hello(m: Hello): ByteArray = MsgWriter(Proto.HELLO, 128).apply {
        u16(m.version); str(m.serial); str(m.model); u16(m.androidSdk)
        u16(m.screenWidth); u16(m.screenHeight); u16(m.refreshCentiHz)
        u8(m.decoders.size)
        for (d in m.decoders) { str(d.name); u8(d.codec); u8(d.flags); u16(d.maxWidth); u16(d.maxHeight) }
    }.build()

    fun keyValues(type: Int, kv: KeyValues): ByteArray = MsgWriter(type, 256).apply {
        u16(kv.size)
        for ((k, v) in kv) { str(k); str(v) }
    }.build()

    fun settings(kv: KeyValues) = keyValues(Proto.SETTINGS, kv)
    fun testReport(kv: KeyValues) = keyValues(Proto.TEST_REPORT, kv)

    fun speedtestData(blockId: Int, chunk: Int, count: Int, payload: ByteArray) =
        MsgWriter(Proto.SPEEDTEST_DATA, 3 + payload.size).u8(blockId).u8(chunk).u8(count).bytes(payload).build()

    fun speedtestResult(m: SpeedtestResult) =
        MsgWriter(Proto.SPEEDTEST_RESULT).u8(m.blockId).u32(m.bytes).u32(m.elapsedUs).build()

    fun decodeTestBegin(m: DecodeTestBegin) = MsgWriter(Proto.DECODE_TEST, 16 + m.csd.size).apply {
        u8(m.profileId); u8(Proto.PHASE_BEGIN); u8(m.codec); u16(m.width); u16(m.height); u8(m.fps)
        u16(m.frameCount); u32(m.csd.size); bytes(m.csd)
    }.build()

    fun decodeTestFrame(profileId: Int, idx: Int, au: ByteArray) =
        MsgWriter(Proto.DECODE_TEST, 4 + au.size).u8(profileId).u8(Proto.PHASE_FRAME).u16(idx).bytes(au).build()

    fun decodeTestEnd(profileId: Int) = MsgWriter(Proto.DECODE_TEST).u8(profileId).u8(Proto.PHASE_END).build()

    fun decodeTestResult(m: DecodeTestResult) = MsgWriter(Proto.DECODE_TEST_RESULT)
        .u8(m.profileId).u32(m.avgUs).u32(m.p95Us).u16(m.frames).u16(m.errors).build()

    fun config(m: StreamConfig) = MsgWriter(Proto.CONFIG, 16 + m.csd.size).apply {
        u8(m.codec); u16(m.width); u16(m.height); u8(m.fps); u32(m.bitrateKbps); u8(m.decoderFlags)
        u32(m.csd.size); bytes(m.csd)
    }.build()

    fun video(h: VideoHeader, data: ByteArray) = MsgWriter(Proto.VIDEO, Proto.VIDEO_HEADER_SIZE + data.size).apply {
        u64(h.ptsUs); u32(h.frameId); u8(h.slice); u8(h.slices); u8(h.frameFlags); u16(h.encodeUs); u16(h.sendUs)
        bytes(data)
    }.build()

    fun cursorPos(m: CursorPos) = MsgWriter(Proto.CURSOR_POS)
        .i16(m.x).i16(m.y).u8(if (m.visible) 1 else 0).u8(m.buttons).build()

    fun cursorShape(m: CursorShape) = MsgWriter(Proto.CURSOR_SHAPE, 8 + m.rgba.size)
        .u16(m.width).u16(m.height).u16(m.hotX).u16(m.hotY).bytes(m.rgba).build()

    fun blank(on: Boolean) = MsgWriter(Proto.BLANK).u8(if (on) 1 else 0).build()
    fun idrRequest() = MsgWriter(Proto.IDR_REQUEST).build()
    fun vsync(m: Vsync) = MsgWriter(Proto.VSYNC).u64(m.vsyncNs).u32(m.periodNs).build()
    fun stats(m: Stats) = MsgWriter(Proto.STATS).u16(m.fpsCenti).u32(m.decodeAvgUs).u32(m.decodeP95Us)
        .u16(m.dropped).u16(m.received).u32(m.presentAvgUs).build()

    fun ping(tNs: Long) = MsgWriter(Proto.PING).u64(tNs).build()
    fun pong(m: Pong) = MsgWriter(Proto.PONG).u64(m.origNs).u64(m.peerNs).build()
    fun bye(reason: Int) = MsgWriter(Proto.BYE).u8(reason).build()
    fun notify(m: Notify) = MsgWriter(Proto.NOTIFY, 64).u8(m.level).str(m.text).build()
    fun command(id: Int) = MsgWriter(Proto.COMMAND).u8(id).build()
    fun touch(m: Touch) = MsgWriter(Proto.TOUCH).u8(m.action).u8(m.pointerId).u16(m.x).u16(m.y).u16(m.pressure).build()

    // ------------------------------------------------------------------ decoders (body only)
    fun decodeHello(r: BodyReader): Hello {
        val version = r.u16(); val serial = r.str(); val model = r.str(); val sdk = r.u16()
        val w = r.u16(); val h = r.u16(); val hz = r.u16()
        val n = r.u8()
        val decs = List(n) { DecoderInfo(r.str(), r.u8(), r.u8(), r.u16(), r.u16()) }
        r.done()
        return Hello(version, serial, model, sdk, w, h, hz, decs)
    }

    fun decodeKv(r: BodyReader): KeyValues {
        val n = r.u16()
        val kv = List(n) { r.str() to r.str() }
        r.done()
        return kv
    }

    fun decodeSpeedtestData(r: BodyReader): SpeedtestData =
        SpeedtestData(r.u8(), r.u8(), r.u8(), r.remaining).also { r.skip(r.remaining) }

    fun decodeSpeedtestResult(r: BodyReader) = SpeedtestResult(r.u8(), r.u32(), r.u32()).also { r.done() }

    fun decodeDecodeTestBegin(r: BodyReader): DecodeTestBegin {
        val id = r.u8()
        if (r.u8() != Proto.PHASE_BEGIN) throw ProtocolException("not a BEGIN")
        val codec = r.u8(); val w = r.u16(); val h = r.u16(); val fps = r.u8(); val n = r.u16()
        val csd = r.bytes(r.u32().toInt())
        r.done()
        return DecodeTestBegin(id, codec, w, h, fps, n, csd)
    }

    fun decodeDecodeTestResult(r: BodyReader) =
        DecodeTestResult(r.u8(), r.u32(), r.u32(), r.u16(), r.u16()).also { r.done() }

    fun decodeConfig(r: BodyReader): StreamConfig {
        val codec = r.u8(); val w = r.u16(); val h = r.u16(); val fps = r.u8(); val kbps = r.u32()
        val flags = r.u8(); val csd = r.bytes(r.u32().toInt())
        r.done()
        return StreamConfig(codec, w, h, fps, kbps, flags, csd)
    }

    /** Reads the 19-byte VIDEO header; the slice data is the rest of the body. */
    fun decodeVideoHeader(r: BodyReader) =
        VideoHeader(r.u64(), r.u32(), r.u8(), r.u8(), r.u8(), r.u16(), r.u16())

    fun decodeVideoHeader(b: ByteBuffer): VideoHeader {
        b.order(ByteOrder.LITTLE_ENDIAN)
        return VideoHeader(b.long, b.int.toLong() and 0xFFFFFFFFL, b.get().toInt() and 0xFF, b.get().toInt() and 0xFF,
            b.get().toInt() and 0xFF, b.short.toInt() and 0xFFFF, b.short.toInt() and 0xFFFF)
    }

    fun decodeCursorPos(r: BodyReader) = CursorPos(r.i16(), r.i16(), r.u8() != 0, r.u8()).also { r.done() }

    fun decodeCursorShape(r: BodyReader): CursorShape {
        val w = r.u16(); val h = r.u16(); val hx = r.u16(); val hy = r.u16()
        val rgba = r.rest()
        if (rgba.size != w * h * 4) throw ProtocolException("cursor shape size")
        return CursorShape(w, h, hx, hy, rgba)
    }

    fun decodeVsync(r: BodyReader) = Vsync(r.u64(), r.u32()).also { r.done() }
    fun decodeStats(r: BodyReader) = Stats(r.u16(), r.u32(), r.u32(), r.u16(), r.u16(), r.u32()).also { r.done() }
    fun decodePing(r: BodyReader) = r.u64().also { r.done() }
    fun decodePong(r: BodyReader) = Pong(r.u64(), r.u64()).also { r.done() }
    fun decodeBye(r: BodyReader) = r.u8().also { r.done() }
    fun decodeBlank(r: BodyReader) = (r.u8() != 0).also { r.done() }
    fun decodeNotify(r: BodyReader) = Notify(r.u8(), r.str()).also { r.done() }
    fun decodeCommand(r: BodyReader) = r.u8().also { r.done() }
    fun decodeTouch(r: BodyReader) = Touch(r.u8(), r.u8(), r.u16(), r.u16(), r.u16()).also { r.done() }
}
