// TCP connection to the PC through the `adb reverse` tunnel (localhost:27183).
// One reader thread, no intermediate queues: VIDEO slices go from the socket straight into
// MediaCodec input buffers (readInto), everything else is parsed in place and dispatched synchronously.
package app.screenmanager

import java.io.EOFException
import java.net.InetSocketAddress
import java.net.StandardSocketOptions
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.SocketChannel

class Connection(private val sink: Sink) {
    interface Sink {
        /** Non-video message; [body] is valid only during the call. Runs on the reader thread. */
        fun onMessage(type: Int, body: BodyReader)

        /** VIDEO message: the implementation must consume exactly [dataLen] bytes with readInto / skip. */
        fun onVideo(h: VideoHeader, dataLen: Int, conn: Connection)

        fun onClosed(error: Throwable?)
    }

    private var ch: SocketChannel? = null
    private val writeLock = Any()
    private val hdr = ByteBuffer.allocateDirect(Proto.HEADER_SIZE).order(ByteOrder.LITTLE_ENDIAN)
    private val vhdr = ByteBuffer.allocate(Proto.VIDEO_HEADER_SIZE).order(ByteOrder.LITTLE_ENDIAN)
    private var body = ByteArray(64 * 1024)
    private var skipBuf: ByteBuffer = ByteBuffer.allocateDirect(64 * 1024)
    @Volatile private var closed = false
    private var thread: Thread? = null

    @Volatile var lastRxNs = 0L
        private set
    @Volatile var rxBytes = 0L
        private set

    val isOpen get() = !closed && ch?.isConnected == true

    /** Connects (blocking, short timeout) and starts the reader thread. Throws on failure. */
    fun connect(host: String = "127.0.0.1", port: Int = Proto.PORT, timeoutMs: Int = 1000) {
        val c = SocketChannel.open()
        try {
            c.socket().connect(InetSocketAddress(host, port), timeoutMs)
            c.setOption(StandardSocketOptions.TCP_NODELAY, true)
            c.setOption(StandardSocketOptions.SO_RCVBUF, 1 shl 20)
            c.configureBlocking(true)
        } catch (e: Exception) {
            c.close()
            throw e
        }
        ch = c
        lastRxNs = System.nanoTime()
        thread = Thread({ readLoop() }, "net-rx").apply {
            priority = Thread.MAX_PRIORITY
            start()
        }
    }

    private fun readFully(b: ByteBuffer) {
        val c = ch ?: throw EOFException()
        while (b.hasRemaining()) {
            if (c.read(b) < 0) throw EOFException("closed by PC")
        }
        lastRxNs = System.nanoTime()
    }

    /** Reads [len] bytes of the current VIDEO body into [dst] at its position. */
    fun readInto(dst: ByteBuffer, len: Int) {
        val lim = dst.limit()
        dst.limit(dst.position() + len)
        readFully(dst)
        dst.limit(lim)
        rxBytes += len
    }

    fun skip(len: Int) {
        var left = len
        while (left > 0) {
            skipBuf.clear()
            skipBuf.limit(minOf(left, skipBuf.capacity()))
            readFully(skipBuf)
            left -= skipBuf.limit()
        }
        rxBytes += len
    }

    private fun readLoop() {
        var err: Throwable? = null
        try {
            while (!closed) {
                hdr.clear()
                readFully(hdr)
                hdr.flip()
                val type = hdr.get(0).toInt() and 0xFF
                val len = hdr.getInt(4)
                if (len < 0 || len > Proto.MAX_BODY) throw ProtocolException("bad length $len for ${Proto.name(type)}")
                rxBytes += Proto.HEADER_SIZE
                if (type == Proto.VIDEO) {
                    if (len < Proto.VIDEO_HEADER_SIZE) throw ProtocolException("short VIDEO")
                    vhdr.clear()
                    readFully(vhdr)
                    vhdr.flip()
                    val h = Codec.decodeVideoHeader(vhdr)
                    rxBytes += Proto.VIDEO_HEADER_SIZE
                    sink.onVideo(h, len - Proto.VIDEO_HEADER_SIZE, this)
                    continue
                }
                if (len > body.size) body = ByteArray(maxOf(len, body.size * 2))
                val bb = ByteBuffer.wrap(body, 0, len)
                readFully(bb)
                rxBytes += len
                sink.onMessage(type, BodyReader(body, 0, len))
            }
        } catch (e: Throwable) {
            if (!closed) err = e
        }
        val wasClosed = closed
        close()
        if (!wasClosed || err != null) sink.onClosed(err)
    }

    /** Thread-safe; small messages from any thread. Returns false when the connection is gone. */
    fun send(msg: ByteArray): Boolean {
        val c = ch ?: return false
        if (closed) return false
        return try {
            synchronized(writeLock) {
                val b = ByteBuffer.wrap(msg)
                while (b.hasRemaining()) c.write(b)
            }
            true
        } catch (e: Exception) {
            TdLog.w("send failed: ${e.message}")
            close()
            false
        }
    }

    /** Sends BYE and closes; the reader thread exits without calling onClosed. */
    fun bye(reason: Int) {
        if (closed) return
        send(Codec.bye(reason))
        close()
    }

    fun close() {
        if (closed) return
        closed = true
        try { ch?.close() } catch (_: Exception) {}
    }

    fun join(ms: Long) { thread?.join(ms) }
}
