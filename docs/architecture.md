# Architecture

**English** | [Русский](ru/architecture.md)

## PC processes

```
services.exe
 └─ ScreenManager.exe --service       (SYSTEM, session 0) — the service: keeps the worker alive
     └─ ScreenManager.exe --worker    (SYSTEM, the user's console session)
          ├─ tray and window (Dear ImGui + D3D11)
          ├─ DeviceManager: `adb track-devices` → install / reverse / am start
          ├─ Listener 127.0.0.1:27183 → one Session per tablet
          └─ Session → Streamer (capture + encode)
```

The worker runs as SYSTEM in the console session (`WTSGetActiveConsoleSessionId` + a SYSTEM token with the SessionId
replaced). Only this way can Desktop Duplication capture the secure desktops: the sign-in screen (Winlogon) and UAC.
On a user switch or an RDP connection the service restarts the worker in the new console session. Without the service
the same code runs as a regular user program (`run_app`), but without the sign-in screen.

## `pc/src` modules

| Module | Responsible for |
|--------|-----------------|
| `core/protocol` | message encoding and parsing, streaming parser |
| `core/h264` | NAL parsing; `LowLatencyRewriter`: adds `bitstream_restriction` to the SPS (`max_num_reorder_frames=0`, `max_dec_frame_buffering=1`) and sets `pic_order_cnt_type = 2` in the SPS and slice headers (CABAC and CAVLC) so the decoder holds no frames |
| `core/profile` | profiles, thresholds, recommendation, degradation detector (10 s of low FPS or slow decoding) |
| `core/config`, `core/toml` | `config.toml`: `[pc]`, `[tablet.<serial>]` and `[tablet.<serial>.test]` sections |
| `core/log` | log with 5 × 1 MB rotation; warnings and above are flushed to disk immediately |
| `win/vdisplay` | SudoVDA: creating and removing the monitor via IOCTL. The monitor GUID is stable per serial (`screenmanager:<serial>`), so Windows remembers the layout. Portrait is created directly in a portrait resolution |
| `win/capture` | DXGI Desktop Duplication: frame, cursor position and shape, handling of `ACCESS_LOST` and desktop switches |
| `win/nvenc` | NVENC over D3D11: P1, ultra-low-latency, CBR, VBV ≈ 1 frame, infinite GOP + intra refresh, 4 slices; bitrate changes without re-creating the encoder |
| `win/cursor_compositor` | burning the cursor into the frame (`video` mode, and `hybrid` while a button is held) |
| `core/vsync` | choosing when to encode from the tablet's VSYNC at 120 Hz |
| `win/streamer` | capture → encode → send slices loop; 10 s recording; frame skipping when the link falls behind |
| `win/session` | tablet lifecycle: HELLO, settings, tests, recommendation, CONFIG, statistics, PC lock, notifications |
| `win/transport` | TCP: separate read and write threads, a bounded video queue (at most 2 frames queued); sockets are not inheritable |
| `win/adb_client`, `win/device_manager` | finding adb, tracking devices, installing and updating the APK by versionName, reverse, launch |
| `win/usb_speed` | USB mode of the tablet's port (SuperSpeed / High / Full) via `IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX` |
| `win/app`, `tray`, `settings_window`, `latency_test_window` | UI: tray, window (Dear ImGui on its own D3D11 device, One Dark palette as in Zed/GPUI; a frame is drawn on input and on a timer — 30 Hz in the foreground, 1 Hz in the background), test mode (full-screen timer) |
| `win/debug_report` | zip: PC logs, tablet logs and logcat, config, system and GPU info |
| `win/service` | the service, starting the worker in the console session |
| `win/driver_install` | installing SudoVDA via SetupAPI: `root\sudomaker\sudovda` node + `UpdateDriverForPlugAndPlayDevices` |

Child processes (adb) are started with `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` and inherit only their output pipe. Otherwise
the adb server, which outlives ScreenManager, would keep the listening socket and port 27183 would stay busy after a
restart.

## Tablet app

| Class | Responsible for |
|-------|-----------------|
| `StreamActivity` | full-screen Activity: SurfaceView, statistics, blanking, notifications, gestures, Choreographer, sustained performance mode while streaming |
| `CursorLayer` | the cursor as a separate `SurfaceControl` layer (a child of a transparent SurfaceView in the media overlay Z-order). Moving it is a `Transaction.setPosition`, with no redraw or layout. Falls back to an `ImageView` if the layer can't be created |
| `PerfHints` | `PerformanceHintManager` (Android 12+): a session for the receive and decoder output threads, actual frame time versus a half-frame target |
| `StreamClient` | connection (retry every 500 ms), message parsing, PING / STATS / VSYNC once a second, 3 s timeout |
| `Connection` | blocking SocketChannel; VIDEO is read straight into the decoder's input buffer, without copies |
| `VideoDecoder` | MediaCodec on a Surface: hardware decoder, `KEY_LOW_LATENCY`, Qualcomm extensions, partial frames (slices are queued as they arrive), dropping stale frames, re-creation on error + IDR_REQUEST |
| `DecodeTester` | decoder test: 120 frames into an ImageReader, one frame at a time, mean and p95 |
| `StreamStats`, `GraphView` | per-stage frame timings (encode, network, decode, present); 60 s graphs |
| `SettingsPanel` | settings with hints and warnings |
| `TdLog` | file logs, 5 × 1 MB |

## Frame path and latency

```
DWM frame ─▶ AcquireNextFrame ─▶ CopyResource ─▶ NVENC (4 slices) ─▶ send() ─▶ adb (USB) ─▶ recv
          ─▶ queueInputBuffer (each slice) ─▶ decoder ─▶ releaseOutputBuffer(render) ─▶ SurfaceFlinger ─▶ screen
```

Target budget at 60 Hz (≤ 35 ms): capture 1–2 ms, encode 3–5 ms, USB 2–4 ms at 25–40 Mbit/s, decode 5–8 ms,
composition and vsync up to 16 ms. To fit into it:

- no buffering: no B-frames, reorder = 0, DPB = 1, POC type 2, VBV ≈ 1 frame. NVENC without B-frames usually writes
  POC type 2 by itself; if the driver produces type 0, the service rewrites the SPS and slice headers. If a slice can't
  be rewritten, the frame is dropped, rewriting is turned off and the stream restarts with an IDR (`TD_NO_POC2=1`
  turns it off from the start);
- slices are sent as soon as they are ready, and the decoder gets them right away (partial frames);
- if 2 frames are already queued for sending, new ones aren't encoded (a skipped frame beats growing latency);
- the tablet presents only the newest decoded frame and drops the rest;
- the cursor doesn't wait for the video: its position comes in a separate small message and moves the cursor layer
  in SurfaceFlinger (one 14-byte message, one transaction, ≤ 5 ms). The video stays a separate hardware plane: the
  window isn't redrawn and isn't composed on the GPU. While a button is held (dragging) in `hybrid` mode the cursor is
  drawn into the video so it doesn't detach from the dragged object.

Every VIDEO carries `pts_us` (capture time), `encode_us` and `send_us`. The tablet knows the clock offset (PING/PONG)
and shows the full capture → screen latency and its stages in the statistics and graphs.

For an objective measurement there is a test mode: the PC draws a full-screen millisecond timer. Photograph the tablet
and the main monitor together with a camera and subtract the readings.

## PC lock

`WTSRegisterSessionNotification` with `WTS_SESSION_LOCK` / `UNLOCK`, plus the display state
(`GUID_CONSOLE_DISPLAY_STATE`).
- `lock = auto`: the tablet gets `BLANK 1` (black screen at `blank_brightness`, capture and encoding paused). The
  exception is a tablet that is the primary Windows monitor: then the sign-in screen is shown on it. On a switch to the
  Winlogon desktop capture gets `ACCESS_LOST`, moves to the current input desktop (`OpenInputDesktop` /
  `SetThreadDesktop`) and re-creates the duplication.
- A PC display that is turned off (`GUID_CONSOLE_DISPLAY_STATE`) also triggers BLANK.
- `lock = black`: always BLANK.

## Test and recommendation

1. Quick check: one 16 MiB block. If the result is within 30 % of the saved one, the saved report is used.
2. Full test:
   - the USB port mode;
   - 3 blocks of 16 MiB, median taken;
   - 200 PINGs, p50 and p99;
   - for every profile that fits the screen and the link, a test clip is encoded (120 frames, a moving scene with small
     text) and the tablet decodes it the same way as when streaming.
3. The first (highest) profile without warnings is recommended: link with headroom, normal p99 RTT, p95 decode within
   a frame. Results are saved to `[tablet.<serial>.test]`.
4. While streaming, a degradation detector: 10 s of FPS below 55 (for a 60 FPS profile with motion on screen) or p95
   decode above 1.5 frames (25 ms at 60 FPS) → a notification suggesting a lower profile.
   The tablet counts FPS from `releaseOutputBuffer`, not from `OnFrameRenderedListener`: on Qualcomm with Android 11
   those callbacks arrive in bursts and with gaps (they showed ~49 at a real 60). Decode time is the latency of the
   decoder pipeline (~17 ms at 1920×1200 on the P11 Pro), not its throughput, so a "longer than a frame" threshold
   produced false notifications.

## Service memory

Right after the stream starts the working set is ≈ 74 MB. Almost all of it is pages needed only to initialize the
NVIDIA driver, D3D11 and NVENC. 2 s after the stream starts the service trims its working set once
(`SetProcessWorkingSetSize(-1, -1)`), and in steady state it is 6–8 MB. Encode time doesn't change (30 s at 60 FPS,
p95 7.5 ms either way). The trim is repeated after the stream stops. `TD_NO_TRIM=1` disables it.

Private commit (≈ 150 MB) is address space the driver reserved for D3D11 and NVENC. It isn't RAM: until the pages are
used they take no physical memory.
