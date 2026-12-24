# Building

**English** | [Русский](ru/building.md)

## PC (`pc/`)

Requires Visual Studio 2022 or newer (Desktop C++, Windows SDK), CMake 3.24+ and Ninja (both ship with VS).
CMake downloads the NVENC headers (`nv-codec-headers`) via FetchContent. The NVIDIA Video Codec SDK and CUDA are not
needed: `nvEncodeAPI64.dll` comes with the driver and is loaded at run time.
The NVAPI headers are downloaded too (`NVIDIA/nvapi`, MIT, pinned commit with a SHA-256 check; offline —
`-DTD_NVAPI_DIR=<folder with nvapi.h>`). `nvapi64.lib` is not linked: the functions come from the driver's
`nvapi64.dll`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-pc.ps1 -Test
```

The script sets up the VS environment (vcvars64) and runs `cmake --preset` and `cmake --build`. With `-Test` it then
runs `td_tests`; `-Preset debug` builds the debug version. Output goes to `pc/build/<preset>/`:

| File | What |
|------|------|
| `ScreenManager.exe` | the service / program |
| `td_tests.exe` | core unit tests: protocol (shared vectors), H.264 (SPS parsing and patching, POC type 0 → 2), profiles, TOML, config, logging |
| `td_selftest.exe` | capture and NVENC check without a tablet: writes `.h264` (`--out`; `--raw` — before rewriting), prints encode time and memory (`--trim` — as in the service). H.264 rewrite debugging: `--to-poc0 in out` (2 → 0) and `--rewrite in out` (0 → 2). `td_selftest --touch` checks touch and pen injection in a small window of its own. |
| `ScreenManager.apk` | copied here by the Android build script; the service installs the APK from its own folder |

The `core-only` preset builds only the core and the tests, without the Windows part (for checking other compilers).

## Android (`android/`)

Requires JDK 17+ (tested with 21) and the Android SDK (platform 36, build-tools). Set the SDK path in
`android/local.properties` (`sdk.dir=...`) or the `ANDROID_HOME` variable.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
```

The script runs `gradlew testDebugUnitTest assembleRelease` and copies the APK to `pc/build/release` and
`pc/build/debug`. `-SkipTests` skips the unit tests.

The release build is minified (R8) and signed with the key described in `%USERPROFILE%\.screenmanager\signing.properties`
(`storeFile`, `storePassword`, `keyAlias`, `keyPassword`; another path: `SM_SIGNING_PROPERTIES`). Without that file the
debug key is used and Gradle prints a warning. The key is not in the repository; **keep a backup**: Android updates an app
only over the same signature. If the signature differs, the service removes the old app and installs the new one.

Versions: AGP 8.13, Kotlin 2.2, Gradle 9.2 (wrapper), compileSdk 36, targetSdk 35, minSdk 30. No dependencies other
than junit for tests.

### "Unable to establish loopback connection"

The JDK creates an internal AF_UNIX socket in `%TEMP%`. If `%TEMP%` is redirected or virtualized (packaged app
containers, sandboxes), Gradle fails with this error. `build-android.ps1` points the socket at `android/.gradle/jtmp`:

```powershell
$env:JAVA_TOOL_OPTIONS = "-Djdk.net.unixdomain.tmpdir=D:\path\to\android\.gradle\jtmp"
```

## SudoVDA driver (`tools/build-driver.ps1`)

Requires Visual Studio with the "Windows Driver Kit" component (`Component.Microsoft.Windows.DriverKit`) and the WDK
(tested: VS 2026 + WDK 10.0.26100). Sources: https://github.com/SudoMaker/SudoVDA (MIT); by default the script looks
for them in `ext\SudoVDA` inside the repository (git-ignored).

```powershell
git clone https://github.com/SudoMaker/SudoVDA ext\SudoVDA
powershell -ExecutionPolicy Bypass -File tools\build-driver.ps1
```

The script builds the driver (Release x64), signs `SudoVDA.dll` and `sudovda.cat` with the
`CN=ScreenManager Driver Signing` certificate and puts the package into `installer\drivers\sudovda` (git-ignored).
The certificate is created once in the current user's store (`Cert:\CurrentUser\My`); its private key is not
exportable. Only the public part, `sudovda.cer`, goes into the package: the installer adds it to Trusted Root and
Trusted Publishers on the target PC. A package signed on another machine has a different certificate.

Building with VS 2026: WDK 10.0.26100 ships MSBuild tasks only for VS 2022, so the script sets
`VisualStudioVersion=17.0`; the newer compiler emits analysis warnings in the WDK's own UMDF 2.25 headers, so `/WX`
is off for this build.

## Installer (`tools/build-installer.ps1`)

Requires Inno Setup 6 (`winget install JRSoftware.InnoSetup`) and the built PC part, APK and driver package. The
script copies adb (`adb.exe`, `AdbWinApi.dll`, `AdbWinUsbApi.dll`) from Platform Tools (`ANDROID_HOME`, `sdk.dir`
from `android\local.properties`, or `-PlatformTools <folder>`) into `installer\adb` and compiles
`installer\ScreenManager.iss` into `dist\ScreenManager-<version>-setup.exe`.

The icons (`pc\res\*.ico`, wizard images `installer\wizard*.bmp`, `assets\logo-1024.png`) are generated from
`assets\logo.svg` with `python tools\make-icons.py` (needs Pillow and Microsoft Edge to render the SVG). The Android
app icon is a vector drawable, `android\app\src\main\res\drawable\ic_*.xml`.

The PC window uses Dear ImGui (MIT): CMake downloads tag `v1.93.1` with a SHA-256 check; `-DTD_IMGUI_DIR=<folder>`
uses a local copy.

## Testing without a tablet

**Tablet simulator.** `tools/fake_tablet.py` (Python 3.10+; the decoder test needs `pip install av`) connects to the
service as a tablet: HELLO, tests, CONFIG and VIDEO, decoding, STATS, VSYNC, PING. Without adb:

```powershell
python tools\fake_tablet.py --seconds 20 --png frame.png
```

**Android emulator.** The service treats the emulator as a regular device: installs the APK, sets up reverse and
starts the app. The emulator decodes in software (`c2.goldfish.h264.decoder`), so its decode times mean little.

**Debug environment variables:**

| Variable | Effect |
|----------|--------|
| `TD_DATA_DIR` | data folder instead of `%ProgramData%\ScreenManager` |
| `TD_IGNORE_LOCK=1` | don't blank the tablet when the PC is locked or its display is off |
| `TD_SYNTHETIC=1` | stream a test pattern (moving bar + frame counter) instead of the desktop; useful when DWM delivers no frames (display off, PC locked, no monitor) |

**Tablet app intents** (for scripted screenshots, no multi-touch needed):

```powershell
adb shell am start -n app.screenmanager/.StreamActivity --ez settings true
adb shell am start -n app.screenmanager/.StreamActivity --ez stats true
```

Example debug `config.toml` (in the `TD_DATA_DIR` folder):

```toml
[pc]
vdisplay = "none"
log_level = "debug"
```
