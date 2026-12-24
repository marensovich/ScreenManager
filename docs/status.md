# Verification status (version 1.1.0)

**English** | [Русский](ru/status.md)

Verified on Windows 11 with an RTX 3070 and a Lenovo Tab P11 Pro (Android 11) over USB 2.0, and, before the tablet
was available, on the Android emulator and the tablet simulator. Below: what was verified, the measured numbers, and
what hasn't been checked yet.

## Verified

| What | How | Result |
|------|-----|--------|
| PC build (release) | `tools/build-pc.ps1` | no errors or warnings; `ScreenManager.exe` ≈ 1.4 MB (including Dear ImGui) |
| PC unit tests | `td_tests` | 43 / 43 (re-run 2026-12-25): touch contacts, protocol against the shared vectors, H.264 / SPS / POC type 2 (CABAC, CAVLC), profiles and recommendation, TOML, config, logging |
| Android build | `tools/build-android.ps1` | APK ≈ 140 KB (R8), no Kotlin warnings |
| Android unit tests | `testDebugUnitTest` | 13 / 13 (re-run 2026-12-25): the same protocol vectors (23), NAL parsing, percentiles, clock sync |
| NVENC | `td_selftest` | SPS correct after patching, 181 frames, encode p95 4.2 ms; the stream decodes in FFmpeg (PyAV) |
| POC type 2 on real streams | `td_selftest --to-poc0` / `--rewrite` + FFmpeg (PyAV) | x264 CABAC (2 refs, weighted prediction, 4 slices), x264 CAVLC (3 slices), NVENC: the type 0 version decodes frame-for-frame like the source, rewriting back gives byte-identical slices. NVENC (RTX 3070, ULL without B-frames) already writes type 2 itself — then only the SPS VUI changes |
| PC ↔ tablet simulator | `tools/fake_tablet.py` over loopback | HELLO, link test (≈ 10 Gbit/s), RTT p50 0.2 ms, decoder test of all profiles (2560×1600: avg 2.7 ms, p95 5 ms in PyAV), TEST_REPORT, SETTINGS, CONFIG, VIDEO decodes without errors |
| Full path on an Android 17 emulator (x86_64) | service + `emulator-5554` | see below |

The emulator, step by step:

- The service found the device, installed the APK (reinstalling on a versionName mismatch), set up `adb reverse`
  and started the app. About 1 s from connection to HELLO.
- First test: emulator adb link 820–855 Mbit/s, RTT p50 2.1 ms and p99 33–34 ms. The "unstable link latency" warning
  came up and the banner was shown on the tablet.
- Reconnect: the quick check differed from the saved result by more than 30 %, so the full test ran, as designed.
- Decoder test, then CONFIG 1920×1080@60 25 Mbit/s, low-latency flags.
- The `c2.goldfish.h264.decoder` (software) decoder shows the video (test pattern `TD_SYNTHETIC=1`).
- Statistics overlay: 50–58 FPS, decode 16–19 ms, present 7 ms, capture → screen ≈ 43 ms. This is the emulator's
  software decoder; Snapdragon numbers differ.
- The cursor is a separate SurfaceFlinger layer `screenmanager-cursor` above the video and below the statistics panel.
  It moves (synthetic cursor going round with `TD_SYNTHETIC=1`); the layer buffer is drawn once, moving changes only
  the position.
- A `PerformanceHintManager` session is created for the receive and output threads (8.3 ms target at 60 FPS).
  The emulator doesn't support sustained performance mode: the log says `not supported by this device`.
- The degradation detector fired (p95 decode > 16 ms for 10 s) and showed a notification. Expected on the emulator.
- The settings panel opens, recommended values are marked.
- Closing the app: the service waited 3 s (`reconnect_wait_ms`), then removed the monitor.

Service load while streaming 1080p60 (test pattern, 16 cores):

| | CPU | Working set | Private commit |
|-|----:|------------:|--------:|
| idle, no stream | ≈ 0 % | 27 MB | 12 MB |
| streaming, first 2 s | | 74 MB | 150 MB |
| streaming, after that | **0.37 %** | **7.9 MB** | 151 MB |
| after the stream stops | ≈ 0 % | 6.3 MB | |

Almost all of the working set at stream start is pages needed only to initialize the NVIDIA driver, D3D11 and NVENC.
After 2 s the service trims its working set once. After that it holds only what is actually used: 6–8 MB, so the
"RAM ≤ 40 MB" goal is met. Encode time doesn't change: `td_selftest --motion --seconds 30` with and without `--trim`
gives p95 7.5 ms both ways. Private commit is address space reserved by the driver, not physical memory.

### Lenovo Tab P11 Pro (TB-J706F, Snapdragon 730G, Android 11), USB 2.0, self-built SudoVDA

- The driver was built from source (`tools/build-driver.ps1`), signed with the project certificate and installed with
  `--driver-install`; the service creates a `1920×1200@60` monitor and streams.
- Capture → screen latency, 1920×1200@60: it was 116 ms (p95 134) with 31 % of frames dropped. The cause was
  presentation: `releaseOutputBuffer(idx, true)` stamped the buffer with the PC capture time, SurfaceFlinger showed
  every buffer in turn, the decoder ran out of output buffers and 4–7 frames piled up inside. Presenting "now"
  (`releaseOutputBuffer(idx, System.nanoTime())`): 61 ms (p95 76), 1 % dropped; 0–1 frames inside the decoder.
  The rest: decode 14 ms (the decoder doesn't support partial frames), presentation ≈ 2 display refreshes
  (`dumpsys SurfaceFlinger --latency`: 21–34 ms; the panel runs in command mode).
- The overlay overstates "Present" by about 14 ms: on this tablet `OnFrameRenderedListener` reports a refresh later
  than the real one (checked frame by frame against `dumpsys SurfaceFlinger --latency`). By SurfaceFlinger,
  `releaseOutputBuffer` to display takes 16–33 ms (median 23): ~16 ms of SurfaceFlinger pipeline plus waiting for its
  vsync, since PC frames arrive at a random phase. The real capture → screen latency is ≈ 47 ms.
- A 120 Hz virtual monitor (to pick the frame for the tablet's vsync) didn't change the median: 23.6 versus 24.5 ms.
- 1/2/4 slices don't affect decoding (13–14 ms). 2560×1600: decode 18.5 ms, encode ~11 ms, capture → screen 77 ms
  versus ~60 at 1920×1200.
- USB: the tablet's USB-C port is 3.1 Gen 1 (5 Gbit/s), but the link runs as USB 2.0 High Speed — the cable or the PC
  port. The app detects and reports this.
- The ≤ 35 ms goal can't be reached on this tablet: decoding plus the SurfaceFlinger pipeline already take ≈ 30–37 ms.

### PC: RTX 3070, SudoVDA virtual monitor

- DWM updates an IddCx monitor more often than its declared rate (60 Hz next to a 144 Hz primary: up to ~140 frames/s).
  Encoding is capped at the profile rate on a fixed-step schedule: exactly 60 (or 30) frames/s.
- 3D engine load from the service (1920×1200@60, moving picture): 19.5 % → 12 % after dropping the second frame copy
  (the capture is copied straight into the NVENC input). Another ~5 % is colour conversion inside NVENC (CUDA);
  a BGRA → NV12 shader (`TD_NVENC_NV12=1`) brings it to 7.5 % but adds 1.5 ms to encoding, so it's off.
- Encoding waited 7–10 ms on NVENC: at this load the GPU stayed in P5 with the video engine at 555–585 MHz out of 1950.
  With the NVIDIA driver profile "maximum performance" for ScreenManager.exe (`--nv-profile on`, NVAPI DRS) — P0,
  video engine at 1515 MHz: capture → send 8.5 → 2.5 ms; on the tablet capture → screen by the overlay
  64 → 57 ms (p95 77 → 63), really ≈ 43 ms. Cost: 47 W while streaming versus 21 W idle; without a stream the GPU
  returns to P8. The NV12 shader gives nothing at full clocks (3D 24 versus 26 %, +0.2 ms).
  Task Manager's 3D counter for the service shows ~22 % at P0 (8 % without the profile), but that isn't shader work.
  It counts how long the process's packets sat on the engine, including waiting for NVENC synchronization. Checked:
  without encoding (capture and copy only) the counter is 0.4 %, with encoding and no copy 22 %. SM load by
  `nvidia-smi dmon`: 11–12 % of the whole GPU with encoding and 10–11 % without (the background is DWM and
  animations). Encoding really adds ≤ 1 % SM. The real cost of the profile shows in power (47 versus ~24 W), not in
  the 3D counter.
- Windows may bring a SudoVDA monitor with the same GUID up in its remembered mode; after creating it the service sets
  the required mode (`ChangeDisplaySettingsEx`).
- Android 11 has no `PerformanceHintManager`, and the device doesn't support sustained performance mode.

### Installer and release build (2026-12-20)

- `ScreenManager-1.0.0-setup.exe` (Inno Setup 6.7.3), silent install: certificate, SudoVDA driver, NVIDIA profile,
  service (Auto), start; the service installed `app.screenmanager` on the tablet over ADB by itself and streamed.
- Without autostart (`/MERGETASKS=!autostart`): service Manual, `autostart = false` in config.toml; launching the
  shortcut as a regular user starts the service and opens the window. Upgrading with autostart: Auto again.
- Uninstall: the service, the SudoVDA device, the certificate, the NVIDIA profile, the files and the shortcut are gone.
- Service mode: the worker runs as SYSTEM in the console session, tray and window from SYSTEM, live desktop capture.
- ScreenManager window: all four pages render correctly, compared against screenshots.
- Tablet: status card without a stream, statistics overlay, settings panel; turning the tablet screen off and on —
  the stream comes back by itself. After the monitor is re-created Windows draws the taskbar on it a few seconds late;
  that's Windows behaviour, the picture is streamed as is.

### Version 1.1.0 (2026-12-25)

- Touch injection, `td_selftest --touch` as a regular user: position, two fingers, a resting finger held for 600 ms, pen
  with pressure, the finger lifted when the session ends. Synthetic pointer devices count coordinates from the corner of
  the virtual desktop, which matters when a monitor stands to the left of or above the primary one.
- Tablet side on the emulator against a stub PC: tap, swipe, stylus, two fingers; a third finger cancels the touch.
- New signing key, by hand with adb on the emulator: 1.0.0 → 1.1.0 is refused with
  `INSTALL_FAILED_UPDATE_INCOMPATIBLE`, uninstall + install works, 1.1.0 over itself updates normally.
- Lenovo Tab P11 Pro with the installed service (SYSTEM): tap and swipe (`adb shell input`) reach a window on the tablet's
  monitor at the right place; a window running as administrator gets nothing.
- Upgrade 1.0.0 → 1.1.0 with the installer: the service replaced the tablet app signed with the debug key by itself, the
  PC settings were kept. The installer now also stops the service's adb server, which used to lock `adb.exe`.
- Messages from the tablet UI thread dropped the connection on the Android 17 emulator (`NetworkOnMainThreadException`);
  they now go through a separate thread. On the tablet, changing the codec in the panel keeps the connection.
- HEVC: `OMX.qcom.video.decoder.hevc` starts at 1920×1200@60 after switching from H.264, and back. Latency not measured.
- The numbers above were measured with 1.0.0.

## Not verified

- A real stylus and real fingers on the tablet (only injected events so far), touch while UAC or the sign-in screen is shown.

- Cursor latency (target ≤ 5 ms) and real latency measured with a camera in test mode.
- The `SurfaceControl` cursor layer on Android 11: that the video stays a hardware plane (`dumpsys SurfaceFlinger`:
  the video layer is `DEVICE`, not `CLIENT`).
- adb throughput over real USB 3 and the profile thresholds for it: the tablet only ever connected as USB 2.0.
- Portrait orientation, 120 Hz on the tablet (the P11 Pro is 60 Hz).
- Sign-in screen and UAC while the PC is locked, worker restart on a user switch, brightness during BLANK.
- The interactive setup wizard (pages, images) — only the silent mode was tested.
- ScreenManager window buttons, 10 s recording, debug report, test mode window — rendered but not clicked through.
- Colour: NVENC writes BT.709 limited range VUI. Colours on the tablet weren't compared.
- Running alongside spacedesk (also IddCx) and Apollo.

## How to check on your hardware

1. Install `ScreenManager-1.1.0-setup.exe`. Connect the tablet and make sure the app got installed, the monitor
   appeared and the test passed (ScreenManager window → Tablet; log `%ProgramData%\ScreenManager\logs\worker.log`).
2. Turn on the statistics on the tablet (three-finger double tap): FPS, decode, capture → screen.
3. Test mode from the tray plus a camera photo: the real latency.
4. Unplug the cable and check that the monitor disappears after 3 s. Lock the PC (Win+L): the tablet should go black.
5. If something is wrong: tray → "Debug report…". A zip with logs from both sides is in
   `%ProgramData%\ScreenManager\reports`.
