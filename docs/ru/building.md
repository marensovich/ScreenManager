# Сборка

[English](../building.md) | **Русский**

## ПК (`pc/`)

Нужны Visual Studio 2022 (Desktop C++, Windows SDK), CMake 3.24+ и Ninja (входят в VS).
Заголовки NVENC (`nv-codec-headers`) CMake скачивает сам через FetchContent. NVIDIA Video Codec SDK
и CUDA не нужны: `nvEncodeAPI64.dll` поставляется с драйвером и загружается во время работы.
Так же скачиваются заголовки NVAPI (`NVIDIA/nvapi`, MIT, закреплённый коммит с проверкой SHA-256; без сети —
`-DTD_NVAPI_DIR=<папка с nvapi.h>`). Библиотека `nvapi64.lib` не линкуется: функции берутся из `nvapi64.dll` драйвера.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-pc.ps1 -Test
```

Скрипт поднимает окружение VS (vcvars64) и выполняет `cmake --preset` и `cmake --build`. С `-Test` он затем запускает
`td_tests`, а `-Preset debug` собирает отладочную версию. Результат складывается в `pc/build/<preset>/`:

| Файл | Что |
|------|-----|
| `ScreenManager.exe` | служба / программа |
| `td_tests.exe` | юнит-тесты ядра: протокол (по общим векторам), H.264 (разбор и патч SPS, POC type 0 → 2), профили, TOML, config, логи |
| `td_selftest.exe` | проверка захвата и NVENC без планшета: пишет `.h264` (`--out`, `--raw` — до перезаписи), печатает время кодирования и память (`--trim` — как в службе). Отладка перезаписи H.264: `--to-poc0 in out` (2 → 0) и `--rewrite in out` (0 → 2). `td_selftest --touch` проверяет ввод касаний и пера в собственном маленьком окне. |
| `ScreenManager.apk` | кладётся сюда скриптом сборки Android; служба ставит APK из своей папки |

Пресет `core-only` собирает только ядро и тесты, без Windows-части (для проверки на других компиляторах).

## Android (`android/`)

Нужны JDK 17+ (проверено на 21) и Android SDK (platform 36, build-tools). Путь к SDK задаётся в `android/local.properties`
(`sdk.dir=...`) или переменной `ANDROID_HOME`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
```

Скрипт запускает `gradlew testDebugUnitTest assembleRelease` и копирует APK в `pc/build/release` и `pc/build/debug`.
`-SkipTests` пропускает юнит-тесты.

Release-сборка минифицирована (R8) и подписана ключом, описанным в `%USERPROFILE%\.screenmanager\signing.properties`
(`storeFile`, `storePassword`, `keyAlias`, `keyPassword`; другой путь — `SM_SIGNING_PROPERTIES`). Без этого файла берётся
debug-ключ, Gradle выводит предупреждение. Ключа в репозитории нет, **храните резервную копию**: Android обновляет
приложение только с той же подписью. Если подпись другая, служба удаляет старое приложение и ставит новое.

Версии: AGP 8.13, Kotlin 2.2, Gradle 9.2 (wrapper), compileSdk 36, targetSdk 35, minSdk 30. Зависимостей, кроме
junit для тестов, нет.

### «Unable to establish loopback connection»

JDK создаёт служебный AF_UNIX-сокет в `%TEMP%`. Если `%TEMP%` перенаправлен или виртуализирован (контейнеры
упакованных приложений, песочницы), Gradle падает с этой ошибкой. `build-android.ps1` направляет сокет в `android/.gradle/jtmp`:

```powershell
$env:JAVA_TOOL_OPTIONS = "-Djdk.net.unixdomain.tmpdir=D:\path\to\android\.gradle\jtmp"
```

## Драйвер SudoVDA (`tools/build-driver.ps1`)

Нужны Visual Studio с компонентом «Windows Driver Kit» (`Component.Microsoft.Windows.DriverKit`) и WDK
(проверено: VS 2026 + WDK 10.0.26100). Исходники — https://github.com/SudoMaker/SudoVDA (MIT), по умолчанию
скрипт ищет их в `ext\SudoVDA` внутри репозитория (папка в `.gitignore`).

```powershell
git clone https://github.com/SudoMaker/SudoVDA ext\SudoVDA
powershell -ExecutionPolicy Bypass -File tools\build-driver.ps1
```

Скрипт собирает драйвер (Release x64), подписывает `SudoVDA.dll` и `sudovda.cat` сертификатом
`CN=ScreenManager Driver Signing` и кладёт пакет в `installer\drivers\sudovda` (папка в `.gitignore`).
Сертификат создаётся один раз в хранилище текущего пользователя (`Cert:\CurrentUser\My`), его закрытый ключ
не экспортируется. В пакет попадает только открытая часть, `sudovda.cer`: установщик добавляет её в доверенные
корневые и доверенные издатели на целевом ПК. Пакет, подписанный на другой машине, — с другим сертификатом.

Особенности сборки с VS 2026: в WDK 10.0.26100 есть MSBuild-задачи только для VS 2022, скрипт подставляет
`VisualStudioVersion=17.0`; новый компилятор выдаёт предупреждения анализа в заголовках UMDF 2.25 самого WDK,
поэтому для этой сборки отключён `/WX`.

## Установщик (`tools/build-installer.ps1`)

Нужен Inno Setup 6 (`winget install JRSoftware.InnoSetup`) и собранные ПК, APK и пакет драйвера. Скрипт копирует
adb (`adb.exe`, `AdbWinApi.dll`, `AdbWinUsbApi.dll`) из Platform Tools (`ANDROID_HOME` или `sdk.dir`
из `android\local.properties`, либо `-PlatformTools <папка>`) в `installer\adb` и компилирует
`installer\ScreenManager.iss` в `dist\ScreenManager-<версия>-setup.exe`.

Иконки (`pc\res\*.ico`, картинки мастера `installer\wizard*.bmp`, `assets\logo-1024.png`) генерируются из
`assets\logo.svg`: `python tools\make-icons.py` (нужны Pillow и Microsoft Edge для отрисовки SVG). Значок
приложения Android — векторный, `android\app\src\main\res\drawable\ic_*.xml`.

Окно ПК использует Dear ImGui (MIT): CMake скачивает его тег `v1.93.1` с проверкой SHA-256; `-DTD_IMGUI_DIR=<папка>`
берёт локальную копию.

## Проверка без планшета

**Имитатор планшета.** `tools/fake_tablet.py` (Python 3.10+, для теста декодера нужен `pip install av`) подключается
к службе как планшет: HELLO, тесты, приём CONFIG и VIDEO, декодирование, STATS, VSYNC, PING. Без adb:

```powershell
python tools\fake_tablet.py --seconds 20 --png frame.png
```

**Эмулятор Android.** Служба видит эмулятор как обычное устройство: ставит APK, делает reverse и запускает приложение.
Эмулятор декодирует программно (`c2.goldfish.h264.decoder`), поэтому время декодирования там не показательно.

**Переменные окружения для отладки:**

| Переменная | Действие |
|------------|----------|
| `TD_DATA_DIR` | папка данных вместо `%ProgramData%\ScreenManager` |
| `TD_IGNORE_LOCK=1` | не гасить планшет при заблокированном ПК или выключенном дисплее |
| `TD_SYNTHETIC=1` | транслировать тестовую картинку (движущаяся полоса + счётчик кадров) вместо рабочего стола; помогает, когда DWM не выдаёт кадры (дисплей выключен, ПК заблокирован, нет монитора) |

**Ключи запуска приложения планшета** (для снимков экрана из скриптов, без жестов тремя пальцами):

```powershell
adb shell am start -n app.screenmanager/.StreamActivity --ez settings true
adb shell am start -n app.screenmanager/.StreamActivity --ez stats true
```

Пример отладочного `config.toml` (в папке `TD_DATA_DIR`):

```toml
[pc]
vdisplay = "none"
log_level = "debug"
```
