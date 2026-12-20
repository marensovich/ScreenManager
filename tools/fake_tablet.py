#!/usr/bin/env python3
"""Fake tablet: speaks protocol v1 to ScreenManager over TCP, the way the Android app does.

Lets you test the PC side end to end without a tablet or adb:
    1. config.toml:  vdisplay = "none"   (stream an existing monitor)
    2. run ScreenManager (no arguments) with TD_DATA_DIR pointing at that config's folder
    3. python tools/fake_tablet.py --seconds 10 [--png last.png]

Answers the cable test (speed / ping) and the decoder test (decodes with PyAV if installed, otherwise reports
fixed timings), decodes the VIDEO stream, sends PING / STATS / VSYNC every second and BYE at the end.
Only the standard library is required; PyAV (`pip install av`) adds real H.264 decoding.
"""
import argparse
import socket
import struct
import sys
import threading
import time

try:
    import av  # type: ignore
except ImportError:  # pragma: no cover
    av = None

T = {
    "HELLO": 0x01, "SETTINGS": 0x02, "SPEEDTEST_DATA": 0x10, "SPEEDTEST_RESULT": 0x11, "DECODE_TEST": 0x12,
    "DECODE_TEST_RESULT": 0x13, "CONFIG": 0x20, "VIDEO": 0x21, "TEST_REPORT": 0x22, "CURSOR_POS": 0x30,
    "CURSOR_SHAPE": 0x31, "BLANK": 0x40, "IDR_REQUEST": 0x41, "VSYNC": 0x50, "STATS": 0x51, "NOTIFY": 0x52,
    "COMMAND": 0x53, "PING": 0x60, "PONG": 0x61, "BYE": 0x70,
}
NAMES = {v: k for k, v in T.items()}


def now_ns():
    return time.perf_counter_ns()


def s16(s: str) -> bytes:
    b = s.encode()
    return struct.pack("<H", len(b)) + b


class R:
    def __init__(self, b):
        self.b, self.p = b, 0

    def take(self, fmt):
        v = struct.unpack_from("<" + fmt, self.b, self.p)
        self.p += struct.calcsize("<" + fmt)
        return v if len(v) > 1 else v[0]

    def str(self):
        n = self.take("H")
        s = self.b[self.p:self.p + n].decode()
        self.p += n
        return s

    def rest(self):
        r = self.b[self.p:]
        self.p = len(self.b)
        return r

    def kv(self):
        return [(self.str(), self.str()) for _ in range(self.take("H"))]


class FakeTablet:
    def __init__(self, a):
        self.a = a
        self.sock = socket.create_connection((a.host, a.port))
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.wlock = threading.Lock()
        self.alive = True
        self.speed = {}
        self.dec_test = None
        self.decoder = None
        self.frames = 0
        self.frame_bytes = 0
        self.slices = []
        self.dec_times = []
        self.errors = 0
        self.cursor_pos = 0
        self.cursor_shapes = 0
        self.config = None
        self.last_frame = None
        self.blank = False
        self.lat = []

    def send(self, t, body=b""):
        with self.wlock:
            self.sock.sendall(struct.pack("<BBHI", t, 0, 0, len(body)) + body)

    def hello(self):
        decs = [("c2.fake.avc.decoder", 0, 1 | 2 | 4, 4096, 2160)]
        b = struct.pack("<H", 1) + s16(self.a.serial) + s16("Fake Tab") + struct.pack(
            "<HHHH", 34, self.a.width, self.a.height, 6000) + struct.pack("<B", len(decs))
        for n, c, f, w, h in decs:
            b += s16(n) + struct.pack("<BBHH", c, f, w, h)
        self.send(T["HELLO"], b)

    def recv_exact(self, n):
        buf = bytearray()
        while len(buf) < n:
            c = self.sock.recv(n - len(buf))
            if not c:
                raise EOFError
            buf += c
        return bytes(buf)

    def new_decoder(self, csd):
        if av is None:
            return None
        c = av.CodecContext.create("h264", "r")
        if csd:
            try:
                c.decode(av.Packet(csd))
            except Exception:
                pass
        return c

    def decode(self, c, au):
        if c is None:
            return 0.004, None
        t0 = time.perf_counter()
        out = None
        try:
            for f in c.decode(av.Packet(au)):
                out = f
        except Exception as e:  # noqa
            self.errors += 1
            print("decode error:", e)
        return time.perf_counter() - t0, out

    # ------------------------------------------------------------------ handlers
    def on(self, t, b):
        r = R(b)
        name = NAMES.get(t, hex(t))
        if t == T["PING"]:
            self.send(T["PONG"], struct.pack("<QQ", r.take("Q"), now_ns()))
        elif t == T["PONG"]:
            orig, _peer = r.take("QQ")
            self.rtt_ms = (now_ns() - orig) / 1e6
        elif t == T["SETTINGS"]:
            kv = dict(r.kv())
            print(f"SETTINGS: profile {kv.get('width')}x{kv.get('height')}@{kv.get('fps')} "
                  f"{kv.get('bitrate_kbps')} kbit/s, cursor={kv.get('cursor')} ({len(kv)} keys)")
        elif t == T["TEST_REPORT"]:
            kv = r.kv()
            print("TEST_REPORT:")
            for k, v in kv:
                print(f"   {k} = {v}")
        elif t == T["SPEEDTEST_DATA"]:
            block, chunk, count = r.take("BBB")
            payload = len(b) - 3
            st = self.speed.setdefault(block, [now_ns(), 0])
            if chunk == 0:
                st[0], st[1] = now_ns(), 0  # clock starts after chunk 0: count only later bytes
            else:
                st[1] += payload
            if chunk == count - 1:
                el = max(1, (now_ns() - st[0]) // 1000)
                mbps = st[1] * 8 / el
                print(f"speed block {block}: {st[1] >> 20} MiB in {el / 1000:.1f} ms = {mbps:.0f} Mbit/s")
                self.send(T["SPEEDTEST_RESULT"], struct.pack("<BII", block, st[1], el))
                del self.speed[block]
        elif t == T["DECODE_TEST"]:
            pid, phase = r.take("BB")
            if phase == 0:
                codec, w, h, fps, n = r.take("BHHBH")
                csd = r.rest()[4:]
                self.dec_test = dict(pid=pid, w=w, h=h, n=n, times=[], errors=0, dec=self.new_decoder(csd))
                print(f"decode test profile {pid}: {w}x{h}@{fps}, {n} frames")
            elif phase == 1 and self.dec_test:
                _idx = r.take("H")
                dt, _ = self.decode(self.dec_test["dec"], r.rest())
                self.dec_test["times"].append(dt * 1e6)
            elif phase == 2 and self.dec_test:
                ts = sorted(self.dec_test["times"]) or [0]
                avg = sum(ts) / len(ts)
                p95 = ts[min(len(ts) - 1, int(len(ts) * 0.95))]
                if self.a.slow_decoder:
                    avg, p95 = avg + 20000, p95 + 20000
                print(f"  -> decoded {len(self.dec_test['times'])} frames, avg {avg / 1000:.2f} ms, p95 {p95 / 1000:.2f} ms")
                self.send(T["DECODE_TEST_RESULT"], struct.pack("<BIIHH", pid, int(avg), int(p95),
                                                                len(self.dec_test["times"]), self.errors))
                self.dec_test = None
        elif t == T["CONFIG"]:
            codec, w, h, fps, kbps, flags, csd_len = r.take("BHHBIBI")
            csd = r.rest()
            self.config = (w, h, fps, kbps)
            self.decoder = self.new_decoder(csd)
            print(f"CONFIG: {w}x{h}@{fps} {kbps} kbit/s flags={flags:#x} csd={csd_len} bytes")
        elif t == T["VIDEO"]:
            pts, fid, sl, nsl, ff, enc_us, send_us = r.take("QIBBBHH")
            self.slices.append(r.rest())
            if sl == nsl - 1:
                au = b"".join(self.slices)
                self.slices = []
                dt, frame = self.decode(self.decoder, au)
                self.dec_times.append(dt * 1e3)
                self.frames += 1
                self.frame_bytes += len(au)
                if frame is not None:
                    self.last_frame = frame
                if self.frames <= 3 or self.frames % 60 == 0:
                    print(f"VIDEO #{fid}: {len(au)} B in {nsl} slices, key={ff & 1}, baked={ff >> 1 & 1}, "
                          f"encode {enc_us} us, send {send_us} us")
        elif t == T["CURSOR_POS"]:
            self.cursor_pos += 1
        elif t == T["CURSOR_SHAPE"]:
            self.cursor_shapes += 1
            w, h, hx, hy = r.take("HHHH")
            print(f"CURSOR_SHAPE {w}x{h} hot {hx},{hy}")
        elif t == T["BLANK"]:
            self.blank = bool(r.take("B"))
            print("BLANK", self.blank)
        elif t == T["NOTIFY"]:
            lvl = r.take("B")
            print(f"NOTIFY[{lvl}]: {r.str()}")
        elif t == T["BYE"]:
            print("BYE from PC, reason", r.take("B"))
            self.alive = False
        else:
            print("message", name, len(b))

    def reader(self):
        try:
            while self.alive:
                h = self.recv_exact(8)
                t, _f, _r, n = struct.unpack("<BBHI", h)
                self.on(t, self.recv_exact(n) if n else b"")
        except (EOFError, OSError):
            pass
        self.alive = False

    def run(self):
        threading.Thread(target=self.reader, daemon=True).start()
        self.hello()
        t_end = time.time() + self.a.seconds + 60  # + time for the tests
        streaming_since = None
        last = time.time()
        last_frames = 0
        while self.alive and time.time() < t_end:
            time.sleep(0.05)
            if self.config and streaming_since is None:
                streaming_since = time.time()
                t_end = streaming_since + self.a.seconds
            if time.time() - last >= 1:
                last = time.time()
                self.send(T["PING"], struct.pack("<Q", now_ns()))
                fps = self.frames - last_frames
                last_frames = self.frames
                ts = sorted(self.dec_times[-120:]) or [0]
                self.send(T["STATS"], struct.pack("<HIIHHI", fps * 100, int(ts[len(ts) // 2] * 1000),
                                                  int(ts[int(len(ts) * 0.95) - 1 if len(ts) > 1 else 0] * 1000), 0,
                                                  fps, 2000))
                self.send(T["VSYNC"], struct.pack("<QI", now_ns(), 16666667))
        if self.alive:
            self.send(T["BYE"], struct.pack("<B", 2))
            time.sleep(0.3)
        self.sock.close()
        dur = (time.time() - streaming_since) if streaming_since else 0
        print(f"\nframes {self.frames}, {self.frame_bytes / 1e6:.2f} MB, decode errors {self.errors}, "
              f"cursor pos {self.cursor_pos}, shapes {self.cursor_shapes}, stream {dur:.1f} s")
        if self.last_frame is not None and self.a.png:
            self.last_frame.to_image().save(self.a.png)
            print("last frame ->", self.a.png)
        return 0 if (self.config and self.errors == 0) else 1


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=27183)
    p.add_argument("--serial", default="FAKE0001")
    p.add_argument("--width", type=int, default=2560)
    p.add_argument("--height", type=int, default=1600)
    p.add_argument("--seconds", type=float, default=10)
    p.add_argument("--png", help="save the last decoded frame")
    p.add_argument("--slow-decoder", action="store_true", help="report +20 ms decode times (tests warnings)")
    sys.exit(FakeTablet(p.parse_args()).run())


if __name__ == "__main__":
    main()
