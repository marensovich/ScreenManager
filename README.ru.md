<p align="center"><img src="assets/logo-1024.png" width="128" alt="Логотип ScreenManager"></p>

# ScreenManager — планшет на Android как USB-монитор для Windows

[English](README.md) | **Русский**

ScreenManager превращает Android-планшет во второй монитор Windows по обычному USB-кабелю.
ПК создаёт виртуальный монитор, захватывает его, кодирует в H.264/HEVC на NVENC и отправляет на планшет через
`adb reverse`. Планшет декодирует видео аппаратно и показывает его с минимальной буферизацией. Курсор рисуется
на планшете отдельным слоем, поэтому движется без задержки видео.

Разработано и проверено на Lenovo Tab P11 Pro (Android 11) и RTX 3070. Что проверено и какие цифры получились —
в [docs/ru/status.md](docs/ru/status.md).

## Установка

Скачайте `ScreenManager-<версия>-setup.exe` со страницы [Releases](../../releases) и запустите (нужны права
администратора). Установщик ставит драйвер виртуального монитора, adb, службу и профиль драйвера NVIDIA
и спрашивает, запускать ли ScreenManager вместе с Windows. Затем на планшете включите «Отладку по USB», подключите
кабель и подтвердите доступ к отладке. Приложение на планшет служба установит сама через ADB, проверит кабель
и декодер и включит рекомендованный профиль. Подробно — [docs/ru/setup.md](docs/ru/setup.md).

Требования:

- Windows 10 2004+ или Windows 11, x64
- видеокарта NVIDIA с NVENC, драйвер 531+
- планшет на Android 11+

## Как это работает

```
 Windows (служба ScreenManager)                                        Планшет (app.screenmanager)
 ┌──────────────────────────────────────────────────────┐          ┌──────────────────────────────┐
 │ SudoVDA (IddCx) → виртуальный монитор до 2560×1600   │          │ StreamActivity               │
 │ DXGI Desktop Duplication → D3D11 текстура            │   USB    │  SurfaceView ← MediaCodec    │
 │ NVENC H.264 (P1, ULL, CBR, 4 слайса, intra refresh)  │ ═══════▶ │  курсор — отдельный слой     │
 │ TCP 127.0.0.1:27183 ← adb reverse                    │   adb    │  Choreographer → VSYNC       │
 │ курсор отдельно: CURSOR_SHAPE / CURSOR_POS           │ ◀═══════ │  STATS, PING                 │
 │ трей + окно, config.toml по серийнику планшета       │          │  панель настроек             │
 └──────────────────────────────────────────────────────┘          └──────────────────────────────┘
```

Подробнее: [docs/ru/architecture.md](docs/ru/architecture.md), протокол — [protocol/README.md](protocol/README.md)
(на английском).

## Структура

| Папка | Что внутри |
|-------|-----------|
| [pc/](pc/) | `ScreenManager.exe`: C++20, CMake. `src/core` — платформонезависимая логика (протокол, H.264, профили, TOML, логи); `src/win` — Windows (захват, NVENC, виртуальный монитор, adb, служба, трей, окно); `tests` — юнит-тесты |
| [android/](android/) | приложение планшета: Kotlin, minSdk 30, без AndroidX |
| [protocol/](protocol/) | спецификация протокола и общие тестовые векторы, по которым проверяются обе стороны |
| [installer/](installer/) | установщик Inno Setup (`ScreenManager.iss`), картинки мастера; `install.ps1` / `uninstall.ps1` для разработки |
| [tools/](tools/) | сборка (`build-pc.ps1`, `build-android.ps1`, `build-driver.ps1`, `build-installer.ps1`), иконки (`make-icons.py`) и `fake_tablet.py` — имитатор планшета для проверки ПК без устройства |
| [docs/](docs/) | архитектура, сборка, установка, статус проверки (русские версии — в [docs/ru/](docs/ru/)) |

## Сборка

```powershell
powershell -ExecutionPolicy Bypass -File tools\build-pc.ps1 -Test
```
```powershell
powershell -ExecutionPolicy Bypass -File tools\build-android.ps1
```
```powershell
powershell -ExecutionPolicy Bypass -File tools\build-installer.ps1
```

Установщик попадает в `dist\`. Драйвер собирается отдельно (`tools\build-driver.ps1`, нужен WDK), подробно —
[docs/ru/building.md](docs/ru/building.md). Без установки: `pc\build\release\ScreenManager.exe` работает как обычная
программа со значком в трее.

## Управление

**ПК, значок в трее:** окно ScreenManager, повтор теста кабеля и декодера, перезапуск стрима, пересоздание монитора,
запись потока на 10 с, тестовый режим (таймер миллисекунд для замера задержки камерой), отчёт для отладки (zip с логами
ПК и планшета и сведениями о системе), папка логов.

**Окно ScreenManager** (тёмная тема в духе Zed/GPUI, Dear ImGui на Direct3D 11): «Обзор» — состояние и живые
метрики стрима; «Планшет» — устройства ADB и состояние установки приложения (кнопка «Переустановить приложение»),
результаты теста кабеля и декодера; «Настройки» — автозапуск, GPU, порт, ожидание переподключения, путь к adb,
уровень логов; «Диагностика» — действия из трея и сброс настроек.

**Касания:** планшет работает как сенсорный экран Windows: один-два пальца и стилус с нажимом. Окна от администратора,
запросы UAC и экран входа на касания не реагируют. Отключается в настройках на планшете.

**Планшет:** касание тремя пальцами дважды — статистика поверх картинки, долгое касание тремя пальцами — настройки:
профиль, разрешение, битрейт, кодек, частота, ориентация, курсор, синхронизация с vsync, параметры декодера
и кодировщика, поведение при блокировке ПК, графики, тестовый режим, сброс. Рекомендованные значения отмечены;
при выборе другого значения приложение предупреждает, на что оно влияет.

## Файлы на ПК

| Путь | Что |
|------|-----|
| `%ProgramData%\ScreenManager\config.toml` | настройки ПК и каждого планшета (по серийному номеру) и сохранённые результаты тестов |
| `%ProgramData%\ScreenManager\logs\` | логи `service.log`, `worker.log`, `driver.log` (`app.log` без службы), ротация 5 × 1 МБ |
| `%ProgramData%\ScreenManager\recordings\` | записи потока (`.h264` + `.csv` с таймингами кадров) |
| `%ProgramData%\ScreenManager\reports\` | отчёты для отладки |

Логи планшета хранятся в `Android/data/app.screenmanager/files/logs/` (тоже 5 × 1 МБ). В отчёт для отладки они
попадают автоматически.

## Сторонние компоненты

- [SudoVDA](https://github.com/SudoMaker/SudoVDA) (MIT) — драйвер виртуального монитора IddCx, собирается
  из исходников и подписывается собственным сертификатом проекта
- [Dear ImGui](https://github.com/ocornut/imgui) (MIT) — интерфейс окна на ПК
- заголовки [nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers) и [NVAPI](https://github.com/NVIDIA/nvapi) (MIT)
- Android Platform Tools (`adb`) — входят в установщик
