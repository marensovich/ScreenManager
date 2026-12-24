# Installation and first connection

**English** | [Русский](ru/setup.md)

## Requirements

- Windows 10 2004+ or Windows 11, x64.
- NVIDIA GPU with NVENC, driver 531+ (NVENC API 12.1).
- Android 11+ tablet (minSdk 30) with USB debugging enabled.

The installer sets up everything else: the virtual display driver, adb, the service and the NVIDIA profile.
The service installs the tablet app over ADB on the first connection.

## Installation

Run `ScreenManager-1.1.0-setup.exe` (administrator rights needed). The wizard has one option, "Start ScreenManager
with Windows":

- **on** (default): the service starts with the system and picks the tablet up as soon as it is connected;
- **off**: the service is started from the "ScreenManager" Start menu shortcut (no administrator rights needed)
  and runs until reboot.

You can change this later in the ScreenManager window → Settings. Launching the shortcut while the service is already
running just opens the window.

What the installer does:

1. Copies `ScreenManager.exe`, `ScreenManager.apk`, adb (`adb.exe`, `AdbWinApi.dll`, `AdbWinUsbApi.dll`)
   and the driver package to `%ProgramFiles%\ScreenManager`.
2. Adds the driver certificate `sudovda.cer` ("ScreenManager Driver Signing") to the PC's Trusted Root Certification
   Authorities and Trusted Publishers and installs the SudoVDA virtual display driver.
3. Enables the NVIDIA driver profile (see below).
4. Registers and starts the `ScreenManager` service. The service runs as SYSTEM and starts a worker process
   in the user's console session (`ScreenManager.exe --worker`), so capture keeps working on the lock screen
   and in UAC prompts.

No ADB USB driver is needed: Android 11+ tells Windows that its debugging interface uses WinUSB, and Windows
binds its own `winusb.inf` (verified with a Lenovo Tab P11 Pro).

Silent install: `ScreenManager-1.1.0-setup.exe /VERYSILENT /SUPPRESSMSGBOXES [/MERGETASKS=!autostart]`.
Upgrading keeps the settings and saved test results.

**Uninstalling** (Windows "Apps" or `unins000.exe`) removes the service, the NVIDIA profile, the virtual display
device, the driver certificate, the files and the shortcuts. Settings and logs in `%ProgramData%\ScreenManager` stay.

## Virtual display driver

The service creates and removes the monitor through IOCTLs of the SudoVDA driver (IddCx,
https://github.com/SudoMaker/SudoVDA, MIT). The project publishes no binaries, so ScreenManager builds the driver from
source and signs it with its own certificate (`tools\build-driver.ps1`, see [building.md](building.md)). Windows
loads such a driver only if the certificate is trusted, which is what the installer arranges.

Manually, as administrator: `ScreenManager.exe --driver-install <path>\SudoVDA.inf` (add the certificate first).
The command creates a `root\sudomaker\sudovda` device in the Display class and installs the driver on it.
`--driver-status` checks whether the device exists (exit code 0 — yes, 2 — no). `--driver-remove` removes the device.
Log: `%ProgramData%\ScreenManager\logs\driver.log`.

After installation Device Manager shows "SudoMaker Virtual Display Adapter" under "Display adapters".

### NVIDIA driver profile

The installer enables an NVIDIA driver profile for `ScreenManager.exe` with "Power management mode: Prefer maximum
performance". Without it a single stream leaves the GPU at low clocks and NVENC takes 7–10 ms per frame instead
of ~2.5 ms (RTX 3070, 1920×1200@60). The profile only matters while streaming: without a tablet the GPU drops to its
power-saving state. The cost is about +25 W while streaming (RTX 3070: 47 W versus 21 W idle).

The profile is called "ScreenManager" and is visible in the NVIDIA Control Panel. Manually, as administrator:
`ScreenManager.exe --nv-profile on|off`; `--nv-profile status` returns 0 if the profile is on and 2 if not.
Uninstalling removes the profile. The service never changes it; it only logs a warning when the profile is off
(for example after `--nv-profile off` or a driver settings reset).

If Apollo is installed, don't stream with it at the same time as ScreenManager: both control the same driver.
With Apollo installed, uninstalling ScreenManager leaves the SudoVDA device and certificate in place.

Without the driver the service still runs: the log says `SudoVDA: driver not found` and the tablet shows an error.
For debugging you can stream an existing monitor instead of a virtual one:

```toml
[pc]
vdisplay = "none"      # don't create a monitor
dev_output = ""        # "" — the primary monitor, or \\.\DISPLAY2
```

## Without the installer

For development: `installer\install.ps1` (as administrator) copies the files from `pc\build\release` and installs
the service; `installer\uninstall.ps1` removes it. Or just run `pc\build\release\ScreenManager.exe`: without the
service it works as a regular program with a tray icon (adb is looked up next to the exe, in PATH and in the
Android SDK).

Command line: `--install [--no-autostart]`, `--uninstall`, `--version`, `--driver-status`,
`--driver-install <inf>`, `--driver-remove`, `--nv-profile on|off|status`,
`--selftest [--seconds N] [--out file.h264] [--motion]`, `--quiet`. Without arguments it opens the window of the
running instance, starts the service if it is installed, and otherwise runs as a regular tray program.

## First connection

1. On the tablet: Settings → About tablet → Build number (tap 7 times), then Developer options → USB debugging.
2. Connect the cable. The tablet asks "Allow USB debugging?". Tick "Always allow from this computer" and tap "Allow".
3. The rest is automatic (usually 5–10 s):
   - the service sees the device (`adb devices`), installs or updates the app, runs `adb reverse tcp:27183`
     and starts the app;
   - the app connects, and the service tests the cable (3 blocks of 16 MiB, 200 pings) and the decoder (120 frames
     of every profile that fits the screen and the link);
   - the service creates the monitor in the recommended profile, and a new display appears in Windows Display
     settings; arrange it as you like.
4. Later connections run only a quick check (one 16 MiB block). The full test is repeated only if the result differs
   from the saved one by more than 30 %.

On a USB 2.0 link the app warns about it and suggests a lower profile. On a USB 1.1 port the app suggests switching
ports.

## Behaviour

- **Cable unplugged or app closed:** the service waits 3 s for a reconnect (`reconnect_wait_ms`), then removes the
  monitor. Windows moves the windows to the remaining monitors itself.
- **PC locked:** the tablet shows a black screen at minimum brightness. If the tablet is the primary Windows monitor,
  it shows the sign-in screen instead. With `lock = "black"` the screen is always black.
- **Tablet screen turned off:** the stream stops (BYE "screen off"). The monitor is removed after 3 s and created
  again when the screen comes back on.
