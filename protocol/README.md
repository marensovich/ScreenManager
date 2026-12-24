# ScreenManager protocol, version 1

One TCP connection per tablet. The tablet connects to `127.0.0.1:27183`; `adb reverse tcp:27183 tcp:27183`
forwards it to the PC service over USB. Implementations:

- PC: [pc/src/core/protocol.h](../pc/src/core/protocol.h), [protocol.cpp](../pc/src/core/protocol.cpp)
- Android: [Protocol.kt](../android/app/src/main/java/app/screenmanager/Protocol.kt)
- Simulator: [tools/fake_tablet.py](../tools/fake_tablet.py)

Both sides are checked against the same golden vectors: [testvectors/vectors.txt](testvectors/vectors.txt)
(`td_tests` on the PC, `GoldenVectorsTest` on Android). If you change an encoding, update the vectors and both tests.

## Framing

Every number is **little-endian**. Each message is an 8-byte header followed by the body:

| Offset | Size | Field                                  |
|-------:|-----:|----------------------------------------|
| 0      | u8   | type                                   |
| 1      | u8   | flags (0, reserved)                    |
| 2      | u16  | reserved, 0                            |
| 4      | u32  | body length, ≤ 8 MiB                   |

`str` = `u16 length` + UTF-8 bytes. `bytes` = raw data to the end of the body, unless a length is given.
A receiver **must skip** a message of an unknown type (the length is known) and must ignore extra bytes at the end
of a known body, so new fields can be appended without changing the version.
A body that is too short is a protocol error: BYE(5), then close.

## Messages

Direction: T→P tablet to PC, P→T PC to tablet.

| Type | Name               | Dir  | Body |
|-----:|--------------------|------|------|
| 0x01 | HELLO              | T→P  | `u16 version`, `str serial`, `str model`, `u16 android_sdk`, `u16 screen_w`, `u16 screen_h`, `u16 refresh_centihz`, `u8 n`, n × decoder `{str name, u8 codec, u8 flags, u16 max_w, u16 max_h}` |
| 0x02 | SETTINGS           | both | key/value list: `u16 n`, n × `{str key, str value}` |
| 0x10 | SPEEDTEST_DATA     | P→T  | `u8 block`, `u8 chunk`, `u8 chunk_count`, `bytes payload` (1 MiB) |
| 0x11 | SPEEDTEST_RESULT   | T→P  | `u8 block`, `u32 bytes`, `u32 elapsed_us` |
| 0x12 | DECODE_TEST        | P→T  | `u8 profile`, `u8 phase`, then by phase: Begin(0) `u8 codec, u16 w, u16 h, u8 fps, u16 frames, u32 csd_len, csd`; Frame(1) `u16 index, bytes access_unit`; End(2) nothing |
| 0x13 | DECODE_TEST_RESULT | T→P  | `u8 profile`, `u32 avg_us`, `u32 p95_us`, `u16 frames`, `u16 errors` |
| 0x20 | CONFIG             | P→T  | `u8 codec`, `u16 w`, `u16 h`, `u8 fps`, `u32 bitrate_kbps`, `u8 decoder_flags`, `u32 csd_len`, `csd` (SPS+PPS, Annex B) |
| 0x21 | VIDEO              | P→T  | `u64 pts_us`, `u32 frame_id`, `u8 slice`, `u8 slices`, `u8 frame_flags`, `u16 encode_us`, `u16 send_us`, `bytes slice_data` (Annex B) |
| 0x22 | TEST_REPORT        | P→T  | key/value list, see below *(extension)* |
| 0x30 | CURSOR_POS         | P→T  | `i16 x`, `i16 y` (top-left of the image, monitor pixels), `u8 visible`, `u8 buttons` (bit0 L, bit1 R, bit2 M) |
| 0x31 | CURSOR_SHAPE       | P→T  | `u16 w`, `u16 h`, `u16 hot_x`, `u16 hot_y`, `bytes rgba` (w·h·4, not premultiplied) |
| 0x40 | BLANK              | P→T  | `u8 on` (1 = black screen, lowest brightness) |
| 0x41 | IDR_REQUEST        | T→P  | empty |
| 0x50 | VSYNC              | T→P  | `u64 vsync_ns` (tablet clock), `u32 period_ns` |
| 0x51 | STATS              | T→P  | `u16 fps_centi`, `u32 decode_avg_us`, `u32 decode_p95_us`, `u16 dropped`, `u16 received`, `u32 present_avg_us` |
| 0x52 | NOTIFY             | P→T  | `u8 level` (0 info, 1 warning, 2 error), `str text` *(extension)* |
| 0x53 | COMMAND            | T→P  | `u8 id`: 1 retest, 2 reset profile, 3 restart stream, 4 toggle the test mode (millisecond timer on the PC) *(extension)* |
| 0x60 | PING               | both | `u64 t_ns` (sender clock) |
| 0x61 | PONG               | both | `u64 orig_ns` (echo), `u64 peer_ns` (responder clock) |
| 0x70 | BYE                | both | `u8 reason`: 0 unknown, 1 cable, 2 app closed, 3 screen off, 4 service stopped, 5 protocol error, 6 timeout |
| 0x80 | TOUCH              | T→P  | `u8 action`, `u8 pointer`, `u16 x`, `u16 y` (0…65535 across the image), `u16 pressure` (0…1024). Since 1.1, see below |

Decoder `flags`: bit0 hardware, bit1 `FEATURE_LowLatency`, bit2 `FEATURE_PartialFrame`. Codec: 0 H.264, 1 HEVC.
CONFIG `decoder_flags`: bit0 set `KEY_LOW_LATENCY`, bit1 Qualcomm `vendor.qti-ext-dec-low-latency`,
bit2 feed each slice to the decoder as it arrives (`BUFFER_FLAG_PARTIAL_FRAME`).
TOUCH `action`: low 4 bits 0 down, 1 move, 2 up, 3 cancel; bit 4 stylus (otherwise a finger); bit 7 the next TOUCH
belongs to the same frame (several fingers moved at once). Only contacts that changed are sent; the PC keeps the rest.
VIDEO `frame_flags`: bit0 IDR (the access unit starts with SPS+PPS), bit1 the cursor is drawn into the image.

## Session

```
tablet                                   PC
  HELLO ───────────────────────────────▶
        ◀─────────────────────────────── SETTINGS (stored values for this serial)
        ◀─────────────────────────────── TEST_REPORT (saved, if any)
  ── quick check: 1 block of 16 MiB; if it differs from the saved result by > 30 %, full test ──
        ◀──── SPEEDTEST_DATA × 16 × 3 ──
  SPEEDTEST_RESULT × 3 ────────────────▶
  ── PING/PONG × 200 (RTT p50/p99) ──
        ◀──── DECODE_TEST Begin/Frame×120/End, for every profile that fits the screen and the link ──
  DECODE_TEST_RESULT ──────────────────▶
        ◀─────────────────────────────── TEST_REPORT (results + recommendation), NOTIFY (warnings)
        ◀─────────────────────────────── CONFIG
        ◀─────────────────────────────── CURSOR_SHAPE, CURSOR_POS, VIDEO…
  STATS, VSYNC (1 per second) ─────────▶
  PING (1 per second) ─────────────────▶  (no data for 3 s → the side considers the link lost)
  BYE ─────────────────────────────────▶
```

Speed test: the tablet starts its timer when chunk 0 of the block arrives and counts the bytes after it, so
`throughput = bytes·8 / elapsed_us` does not include the first chunk's latency. The result is the median of the blocks.

After a new CONFIG the tablet rebuilds the decoder and waits for an IDR. When the decoder fails, the tablet sends
IDR_REQUEST. Video frames are never retransmitted: when the socket buffer is full, the PC skips frames until the
link catches up (`dropped` in the PC statistics).

Clocks: `pts_us` is the capture time on the PC clock (QPC). The tablet estimates the offset from PING/PONG
(offset = peer − (t0 + rtt/2), taken from the sample with the smallest RTT) and uses it to show capture→screen latency.
VSYNC is on the tablet clock; the PC converts it with the same offset to plan encoding (`vsync_sync`).

## SETTINGS keys

Values are strings. The tablet sends only the keys that changed; the PC answers with the full list.

| Key | Values | Meaning |
|-----|--------|---------|
| `profile` | `auto`, `1`…`5` | profile (`auto` = recommended by the test) |
| `width`, `height`, `fps` | number, 0 = from the profile | explicit mode |
| `bitrate_kbps` | number, 0 = from the profile | bitrate |
| `profile_auto` | `1`/`0` | read only: the current profile was selected automatically |
| `codec` | `h264`, `hevc` | codec |
| `refresh_hz` | `60`, `120` | refresh rate of the virtual monitor |
| `portrait` | `1`/`0` | portrait monitor |
| `cursor` | `hybrid`, `local`, `video` | cursor: drawn on the tablet, drawn into video while a button is held / always local / always in video |
| `vsync_sync` | `1`/`0` | align encoding with the tablet vsync |
| `vsync_margin_us` | number | margin before vsync |
| `dec_low_latency`, `dec_vendor_ext`, `dec_partial_frames` | `1`/`0` | → CONFIG `decoder_flags` |
| `nvenc_preset` | `1`…`7` | NVENC preset P1…P7 |
| `slices` | `1`, `2`, `4`, `8` | slices per frame |
| `intra_refresh` | `1`/`0` | intra refresh instead of periodic IDR |
| `vbv_frames` | `1`…`4` | VBV size in frames |
| `touch` | `1`/`0` | touches and stylus of the tablet act in Windows |
| `lock` | `auto`, `black` | locked PC: black screen / sign-in screen when the tablet is the only monitor; always black |
| `blank_brightness` | `0`…`100` | brightness of the black screen, % |
| `stats_overlay`, `debug_logs` | `1`/`0` | statistics over the image; DEBUG logs on the tablet |
| `reset` | `1` | write only: reset every setting of this tablet to its default |

## TEST_REPORT keys

| Key | Meaning |
|-----|---------|
| `valid` | `1` if the test was completed |
| `usb_mode` | text: «USB 3.x (5 Гбит/с)», «USB 2.0 (480 Мбит/с)», «неизвестно» |
| `usb_full_speed` | `1` if the port works at USB 1.1 |
| `throughput_mbps`, `rtt_p50_ms`, `rtt_p99_ms` | link |
| `recommended` | profile id, or empty if no profile is recommended |
| `timestamp` | Unix time of the test |
| `profile.N.name`, `profile.N.available`, `profile.N.decode_avg_ms`, `profile.N.decode_p95_ms`, `profile.N.warnings` | per profile, N = 1…5 |
| `cable_advice` | text shown to the user when the cable is the bottleneck |

## Profiles

| Id | Mode | Bitrate |
|---:|------|--------:|
| 1 | 2560×1600 @ 60 | 40 Mbit/s |
| 2 | 1920×1200 @ 60 | 25 Mbit/s |
| 3 | 1920×1200 @ 30 | 15 Mbit/s |
| 4 | 1280×800 @ 60  | 12 Mbit/s |
| 5 | 1280×800 @ 30  |  6 Mbit/s |

Thresholds (link, RTT, decoder time) live in [pc/src/core/profile.cpp](../pc/src/core/profile.cpp).
