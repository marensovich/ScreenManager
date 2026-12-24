<p align="center"><img src="assets/logo-1024.png" width="128" alt="ScreenManager logo"></p>

# ScreenManager — an Android tablet as a USB monitor for Windows

**English** | [Русский](README.ru.md)

ScreenManager turns an Android tablet into a second Windows monitor over an ordinary USB cable.
The PC creates a virtual monitor, captures it, encodes it to H.264/HEVC with NVENC and sends it to the tablet through
`adb reverse`. The tablet decodes the video in hardware and shows it with minimal buffering. The mouse cursor is drawn
on the tablet as a separate layer, so it moves without waiting for the video.

Developed and tested with a Lenovo Tab P11 Pro (Android 11) and an RTX 3070. See [docs/status.md](docs/status.md)
for what has been verified and the measured numbers.

## Install

Download `ScreenManager-<version>-setup.exe` from [Releases](../../releases) and run it (administrator rights needed).
It installs the virtual display driver, adb, the service and an NVIDIA driver profile, and asks whether to start
ScreenManager with Windows. Then enable **USB debugging** on the tablet, connect the cable and allow debugging.
The service installs the tablet app over ADB by itself, tests the cable and the decoder, and picks the recommended
profile. Details: [docs/setup.md](docs/setup.md).

Requirements:

- Windows 10 2004+ or Windows 11, x64
- NVIDIA GPU with NVENC, driver 531+
- Android 11+ tablet

## How it works

```
 Windows (ScreenManager service)                                      Tablet (app.screenmanager)
 ┌──────────────────────────────────────────────────────┐          ┌──────────────────────────────┐
 │ SudoVDA (IddCx) → virtual monitor up to 2560×1600    │          │ StreamActivity               │
 │ DXGI Desktop Duplication → D3D11 texture             │   USB    │  SurfaceView ← MediaCodec    │
 │ NVENC H.264 (P1, ULL, CBR, 4 slices, intra refresh)  │ ═══════▶ │  cursor on its own layer     │
 │ TCP 127.0.0.1:27183 ← adb reverse                    │   adb    │  Choreographer → VSYNC       │
 │ cursor sent apart: CURSOR_SHAPE / CURSOR_POS         │ ◀═══════ │  STATS, PING                 │
 │ tray + window, config.toml per tablet serial         │          │  settings panel              │
 └──────────────────────────────────────────────────────┘          └──────────────────────────────┘
```

More: [docs/architecture.md](docs/architecture.md); wire protocol: [protocol/README.md](protocol/README.md).

## Repository layout

| Folder | Contents |
|--------|----------|
| [pc/](pc/) | `ScreenManager.exe`: C++20, CMake. `src/core` — platform-independent logic (protocol, H.264, profiles, TOML, logging); `src/win` — Windows (capture, NVENC, virtual monitor, adb, service, tray, window); `tests` — unit tests |
| [android/](android/) | the tablet app: Kotlin, minSdk 30, no AndroidX |
| [protocol/](protocol/) | protocol specification and the shared test vectors both sides are checked against |
| [installer/](installer/) | Inno Setup script (`ScreenManager.iss`) and wizard images; `install.ps1` / `uninstall.ps1` for development |
| [tools/](tools/) | build scripts (`build-pc.ps1`, `build-android.ps1`, `build-driver.ps1`, `build-installer.ps1`), icon generator (`make-icons.py`) and `fake_tablet.py`, a tablet simulator for testing the PC side without a device |
| [docs/](docs/) | architecture, building, setup, verification status ([Russian versions](docs/ru/)) |

## Building

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-pc.ps1 -Test
```
```powershell
powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
```
```powershell
powershell -ExecutionPolicy Bypass -File tools\build-installer.ps1
```

The installer goes to `dist\`. The driver is built separately (`tools\build-driver.ps1`, needs the WDK); see
[docs/building.md](docs/building.md). Without installing: `pc\build\release\ScreenManager.exe` runs as a regular
program with a tray icon.

## Controls

**PC tray icon:** the ScreenManager window, rerun the cable and decoder test, restart the stream, recreate the monitor,
record 10 s of the stream, latency test mode (a full-screen millisecond timer to photograph with a camera),
debug report (a zip with PC and tablet logs and system info), logs folder.

**ScreenManager window** (dark theme in the style of Zed/GPUI, Dear ImGui on Direct3D 11):
*Overview* — state and live stream metrics; *Tablet* — ADB devices and app install state ("Reinstall app"),
cable and decoder test results; *Settings* — autostart, GPU, port, reconnect wait, adb path, log level;
*Diagnostics* — tray actions and settings reset.

**Touch:** the tablet works as a Windows touch screen: one or two fingers and a stylus with pressure. Windows started as
administrator, UAC prompts and the sign-in screen ignore it. Switched off in the tablet settings.

**Tablet:** three-finger double tap — statistics overlay; three-finger long press — settings: profile, resolution,
bitrate, codec, refresh rate, orientation, cursor mode, vsync alignment, decoder and encoder options, PC lock behaviour,
graphs, test mode, reset. Recommended values are marked; picking another value shows what it affects.
The UI of the tablet app and of the PC window is in Russian.

## Files on the PC

| Path | What |
|------|------|
| `%ProgramData%\ScreenManager\config.toml` | PC settings, per-tablet settings (by serial number) and saved test results |
| `%ProgramData%\ScreenManager\logs\` | `service.log`, `worker.log`, `driver.log` (`app.log` without the service), rotated 5 × 1 MB |
| `%ProgramData%\ScreenManager\recordings\` | stream recordings (`.h264` + `.csv` with frame timings) |
| `%ProgramData%\ScreenManager\reports\` | debug reports |

Tablet logs live in `Android/data/app.screenmanager/files/logs/` (also 5 × 1 MB) and are added to debug reports
automatically.

## Third-party components

- [SudoVDA](https://github.com/SudoMaker/SudoVDA) (MIT) — IddCx virtual display driver, built from source and signed
  with the project's own certificate
- [Dear ImGui](https://github.com/ocornut/imgui) (MIT) — PC window UI
- [nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers) and [NVAPI](https://github.com/NVIDIA/nvapi) (MIT) headers
- Android Platform Tools (`adb`), shipped in the installer
