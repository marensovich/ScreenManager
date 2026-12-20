package app.screenmanager

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Byte-for-byte check against protocol/testvectors/vectors.txt, which the PC side generates
 * (`td_tests --write-vectors`, values in pc/tests/vectors.h). Both sides must agree on the wire format.
 */
class GoldenVectorsTest {
    private val vectors: Map<String, ByteArray> by lazy {
        val text = javaClass.classLoader!!.getResourceAsStream("vectors.txt")!!.bufferedReader().readText()
        text.lines().filter { it.isNotBlank() && !it.startsWith("#") }.associate { line ->
            val (name, hex) = line.trim().split(Regex("\\s+"), limit = 2)
            name to hex.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
        }
    }

    private fun bytes(vararg v: Int) = ByteArray(v.size) { v[it].toByte() }

    private fun check(name: String, actual: ByteArray) {
        val expected = vectors[name] ?: error("no vector $name")
        assertArrayEquals(name, expected, actual)
    }

    /** Body of a golden message (header stripped), header validated. */
    private fun body(name: String, type: Int): BodyReader {
        val m = vectors[name]!!
        assertEquals(type, m[0].toInt() and 0xFF)
        val len = (m[4].toInt() and 0xFF) or ((m[5].toInt() and 0xFF) shl 8) or
            ((m[6].toInt() and 0xFF) shl 16) or ((m[7].toInt() and 0xFF) shl 24)
        assertEquals(m.size - Proto.HEADER_SIZE, len)
        return BodyReader(m, Proto.HEADER_SIZE)
    }

    private val hello = Hello(
        serial = "HA1B2C3D", model = "Lenovo TB-J706F", androidSdk = 30, screenWidth = 2560, screenHeight = 1600,
        refreshCentiHz = 6000,
        decoders = listOf(
            DecoderInfo("c2.qti.avc.decoder", Proto.CODEC_H264, 7, 4096, 2160),
            DecoderInfo("c2.qti.hevc.decoder", Proto.CODEC_HEVC, 3, 4096, 2160),
        ),
    )

    @Test fun allVectorsCovered() {
        assertEquals(23, vectors.size)
    }

    @Test fun hello() {
        check("hello", Codec.hello(hello))
        assertEquals(hello, Codec.decodeHello(body("hello", Proto.HELLO)))
    }

    @Test fun keyValues() {
        val kv = listOf("profile" to "2", "cursor" to "hybrid", "slices" to "4")
        check("settings", Codec.settings(kv))
        assertEquals(kv, Codec.decodeKv(body("settings", Proto.SETTINGS)))
        val tr = listOf("valid" to "1", "recommended" to "2")
        check("test_report", Codec.testReport(tr))
        assertEquals(tr, Codec.decodeKv(body("test_report", Proto.TEST_REPORT)))
    }

    @Test fun speedtest() {
        check("speedtest_data", Codec.speedtestData(3, 7, 16, bytes(1, 2, 3, 4, 5)))
        assertEquals(SpeedtestData(3, 7, 16, 5), Codec.decodeSpeedtestData(body("speedtest_data", Proto.SPEEDTEST_DATA)))
        val r = SpeedtestResult(2, 16777216, 1234567)
        check("speedtest_result", Codec.speedtestResult(r))
        assertEquals(r, Codec.decodeSpeedtestResult(body("speedtest_result", Proto.SPEEDTEST_RESULT)))
    }

    @Test fun decodeTest() {
        val csd = bytes(0, 0, 0, 1, 0x67, 0x64, 0, 0x28)
        check("decode_test_begin", Codec.decodeTestBegin(DecodeTestBegin(2, Proto.CODEC_H264, 1920, 1200, 60, 120, csd)))
        val b = Codec.decodeDecodeTestBegin(body("decode_test_begin", Proto.DECODE_TEST))
        assertEquals(1920, b.width); assertEquals(120, b.frameCount); assertArrayEquals(csd, b.csd)
        check("decode_test_frame", Codec.decodeTestFrame(2, 5, bytes(0, 0, 0, 1, 0x65, 0x88)))
        check("decode_test_end", Codec.decodeTestEnd(2))
        val res = DecodeTestResult(2, 7800, 11250, 120, 0)
        check("decode_test_result", Codec.decodeTestResult(res))
        assertEquals(res, Codec.decodeDecodeTestResult(body("decode_test_result", Proto.DECODE_TEST_RESULT)))
    }

    @Test fun config() {
        val csd = bytes(0, 0, 0, 1, 0x67, 0x64, 0, 0x28, 0, 0, 0, 1, 0x68, 0xee)
        val c = StreamConfig(Proto.CODEC_H264, 1920, 1200, 60, 25000,
            Proto.DEC_LOW_LATENCY or Proto.DEC_VENDOR_LOW_LATENCY, csd)
        check("config", Codec.config(c))
        val d = Codec.decodeConfig(body("config", Proto.CONFIG))
        assertEquals(c.copy(csd = d.csd), d)
        assertArrayEquals(csd, d.csd)
    }

    @Test fun video() {
        val h = VideoHeader(123456789012L, 42, 1, 4, Proto.FRAME_KEY, 2100, 150)
        val slice = bytes(0, 0, 0, 1, 0x65, 0xb8, 0x00)
        check("video", Codec.video(h, slice))
        val r = body("video", Proto.VIDEO)
        assertEquals(h, Codec.decodeVideoHeader(r))
        assertArrayEquals(slice, r.rest())
        // the zero-copy path used by the stream reader
        val bb = java.nio.ByteBuffer.wrap(vectors["video"]!!, Proto.HEADER_SIZE, Proto.VIDEO_HEADER_SIZE)
        assertEquals(h, Codec.decodeVideoHeader(bb))
    }

    @Test fun cursor() {
        val p = CursorPos(-5, 900, true, 1)
        check("cursor_pos", Codec.cursorPos(p))
        assertEquals(p, Codec.decodeCursorPos(body("cursor_pos", Proto.CURSOR_POS)))
        val rgba = bytes(255, 255, 255, 255, 0, 0, 0, 128)
        check("cursor_shape", Codec.cursorShape(CursorShape(2, 1, 0, 0, rgba)))
        val s = Codec.decodeCursorShape(body("cursor_shape", Proto.CURSOR_SHAPE))
        assertEquals(2, s.width); assertArrayEquals(rgba, s.rgba)
    }

    @Test fun small() {
        check("blank_on", Codec.blank(true))
        assertTrue(Codec.decodeBlank(body("blank_on", Proto.BLANK)))
        check("idr_request", Codec.idrRequest())
        val v = Vsync(987654321000L, 16666667)
        check("vsync", Codec.vsync(v))
        assertEquals(v, Codec.decodeVsync(body("vsync", Proto.VSYNC)))
        val st = Stats(5990, 8100, 11900, 1, 60, 2300)
        check("stats", Codec.stats(st))
        assertEquals(st, Codec.decodeStats(body("stats", Proto.STATS)))
        val n = Notify(1, "Снизьте профиль")
        check("notify", Codec.notify(n))
        assertEquals(n, Codec.decodeNotify(body("notify", Proto.NOTIFY)))
        check("command", Codec.command(Proto.CMD_RETEST))
        check("ping", Codec.ping(1000000000L))
        assertEquals(1000000000L, Codec.decodePing(body("ping", Proto.PING)))
        val pong = Pong(1000000000L, 5000000000L)
        check("pong", Codec.pong(pong))
        assertEquals(pong, Codec.decodePong(body("pong", Proto.PONG)))
        check("bye", Codec.bye(Proto.BYE_SCREEN_OFF))
        assertEquals(Proto.BYE_SCREEN_OFF, Codec.decodeBye(body("bye", Proto.BYE)))
        val t = Touch(1, 0, 100, 200, 512)
        check("touch", Codec.touch(t))
        assertEquals(t, Codec.decodeTouch(body("touch", Proto.TOUCH)))
    }

    @Test(expected = ProtocolException::class) fun truncatedBodyThrows() {
        Codec.decodePong(BodyReader(bytes(1, 2, 3)))
    }

    @Test fun nalSplit() {
        val csd = bytes(0, 0, 0, 1, 0x67, 0x64, 0, 0x28, 0, 0, 1, 0x68, 0xee)
        val parts = Nal.splitCsd(csd, Proto.CODEC_H264)
        assertEquals(2, parts.size)
        assertArrayEquals(bytes(0, 0, 0, 1, 0x67, 0x64, 0, 0x28), parts[0])
        assertArrayEquals(bytes(0, 0, 1, 0x68, 0xee), parts[1])
        assertEquals(1, Nal.splitCsd(csd, Proto.CODEC_HEVC).size)
    }

    @Test fun percentiles() {
        val w = RollingStats(100)
        for (i in 1..100) w.add(i.toLong())
        assertEquals(50.5, w.mean(), 1e-9)
        assertEquals(95L, w.percentile(95.0))
        assertEquals(100L, w.max())
    }

    @Test fun clockOffset() {
        val c = ClockSync()
        // PC clock = tablet clock + 1 s; symmetric 2 ms RTT
        c.add(t0 = 0, peer = 1_001_000_000, t2 = 2_000_000)
        assertEquals(1_000_000_000L, c.offsetNs) // pc - tablet
        assertEquals(5_000_000L, c.pcToLocal(1_005_000_000))
    }
}
