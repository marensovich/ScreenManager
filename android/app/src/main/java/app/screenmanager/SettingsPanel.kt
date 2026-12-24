// Settings screen over the stream (an in-Activity panel: a second Activity would stop this one and end the stream).
// Values live on the PC (config.toml per tablet serial); the panel shows what SETTINGS reported and sends changes back.
// Every setting has a default, a hint and a "рекомендуется" mark; a non-recommended value asks for confirmation first.
package app.screenmanager

import android.app.AlertDialog
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.view.Gravity
import android.view.View
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Spinner
import android.widget.TextView

class SettingsPanel(
    context: Context,
    private val client: StreamClient,
    private val onClose: () -> Unit,
    private val onShowGraphs: () -> Unit,
    private val onStatsOverlay: (Boolean) -> Unit,
    private val infoText: () -> String,
) : FrameLayout(context) {

    private class Opt(val value: String, val label: String)
    private class Setting(
        val key: String,
        val title: String,
        val hint: String,
        val options: () -> List<Opt>,
        val recommended: () -> String?,
        val warning: (String) -> String? = { null },
    ) {
        lateinit var spinner: Spinner
        var shown: List<Opt> = emptyList()
    }

    private val list = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(32), dp(24), dp(32), dp(48)) }
    private val settings = ArrayList<Setting>()
    private var values: Map<String, String> = emptyMap()
    private var report: Map<String, String> = emptyMap()
    private var updating = false
    private val testText = text("", 15f, Color.LTGRAY)
    private val infoView = text("", 13f, Color.LTGRAY).apply { typeface = Typeface.MONOSPACE }
    private val offline = text("Настройки хранятся на ПК и доступны, когда планшет подключён.", 16f, Color.rgb(0xFF, 0xB7, 0x4D))

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun text(s: String, sp: Float, color: Int = Color.WHITE) = TextView(context).apply {
        text = s; textSize = sp; setTextColor(color)
    }

    private fun header(s: String) {
        list.addView(text(s, 20f, Color.rgb(0x90, 0xCA, 0xF9)).apply {
            typeface = Typeface.DEFAULT_BOLD
            setPadding(0, dp(20), 0, dp(6))
        })
    }

    private fun button(label: String, onClick: () -> Unit) = Button(context).apply {
        text = label
        isAllCaps = false
        setOnClickListener { onClick() }
    }

    private fun row(vararg views: View) {
        list.addView(LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            for (v in views) addView(v, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dp(8) })
        })
    }

    private fun bool(v: Boolean) = if (v) "1" else "0"
    private val onOff = { listOf(Opt("1", "Вкл"), Opt("0", "Выкл")) }

    // after every property above: build() uses them
    init {
        setBackgroundColor(Color.argb(242, 16, 18, 24))
        isClickable = true // swallow touches meant for the stream
        addView(ScrollView(context).apply { addView(list); isFillViewport = true })
        build()
    }

    private fun add(s: Setting) {
        settings += s
        val title = text(s.title, 16f)
        val sp = Spinner(context)
        s.spinner = sp
        val hint = text(s.hint, 13f, Color.GRAY)
        list.addView(title)
        list.addView(sp)
        list.addView(hint.apply { setPadding(0, 0, 0, dp(10)) })
        sp.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
                if (updating) return
                val opt = s.shown.getOrNull(pos) ?: return
                if (opt.value == values[s.key] || (s.key == "profile" && opt.value == currentProfileValue())) return
                choose(s, opt)
            }
            override fun onNothingSelected(p: AdapterView<*>?) {}
        }
    }

    private fun currentProfileValue() = if (values["profile_auto"] == "1") "0" else values["profile"]

    private fun choose(s: Setting, opt: Opt) {
        val rec = s.recommended()
        val warn = s.warning(opt.value)
        if (rec != null && opt.value != rec && warn != null) {
            AlertDialog.Builder(context)
                .setTitle("Значение не рекомендуется")
                .setMessage(warn)
                .setPositiveButton("Применить") { _, _ -> apply(s, opt) }
                .setNegativeButton("Отмена") { _, _ -> refresh() }
                .setOnCancelListener { refresh() }
                .show()
        } else apply(s, opt)
    }

    private fun apply(s: Setting, opt: Opt) {
        if (!client.sendSettings(listOf(s.key to opt.value))) refresh()
        if (s.key == "stats_overlay") onStatsOverlay(opt.value == "1")
    }

    private fun profileName(id: String) = report["profile.$id.name"] ?: when (id) {
        "1" -> "2560×1600 @ 60"; "2" -> "1920×1200 @ 60"; "3" -> "1920×1200 @ 30"; "4" -> "1280×800 @ 60"
        "5" -> "1280×800 @ 30"; else -> "профиль $id"
    }

    private fun build() {
        list.addView(LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(text("Настройки ScreenManager", 26f).apply { typeface = Typeface.DEFAULT_BOLD },
                LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            addView(button("Закрыть") { onClose() })
        })
        list.addView(offline)

        header("Профиль")
        add(Setting("profile", "Разрешение и FPS",
            "По умолчанию — профиль, рекомендованный тестом кабеля и декодера. Профиль выше рекомендованного может дёргаться.",
            options = {
                val rec = report["recommended"] ?: "0"
                listOf(Opt("0", "Авто" + if (rec != "0") " — ${profileName(rec)}" else "")) +
                    (1..5).filter { report["profile.$it.available"] != "0" }.map { id ->
                        val p95 = report["profile.$id.decode_p95_ms"]?.let { " · декод. p95 $it мс" } ?: ""
                        Opt("$id", profileName("$id") + p95)
                    }
            },
            recommended = { "0" },
            warning = { v ->
                val rec = report["recommended"] ?: "0"
                if (v == "0" || v == rec) null
                else report["profile.$v.warnings"]?.takeIf { it.isNotBlank() }
                    ?: (if ((v.toIntOrNull() ?: 9) < (rec.toIntOrNull() ?: 0)) "Профиль выше рекомендованного: возможны рывки и рост задержки." else null)
            }))
        add(Setting("bitrate_kbps", "Битрейт",
            "Выше — чётче текст, но больше нагрузка на кабель и декодер. «По профилю» подобран под пороги кабеля.",
            options = { listOf(Opt("0", "По профилю")) + listOf(6, 10, 15, 20, 25, 30, 40, 50, 60).map { Opt("${it * 1000}", "$it Мбит/с") } },
            recommended = { "0" },
            warning = { v ->
                val mbps = report["throughput_mbps"]?.toDoubleOrNull()
                val need = (v.toIntOrNull() ?: 0) / 1000.0 * 2.5
                if (mbps != null && need > mbps) "Кабель пропускает %.0f Мбит/с, для такого битрейта нужно ≥ %.0f. Возможны рывки и рост задержки.".format(mbps, need)
                else null
            }))
        add(Setting("codec", "Кодек",
            "H.264 декодируется на этом планшете быстрее; HEVC экономит канал, но добавляет задержку декодирования.",
            options = { listOf(Opt("h264", "H.264"), Opt("hevc", "HEVC")) },
            recommended = { "h264" },
            warning = { if (it == "hevc") "HEVC на этом планшете декодируется заметно дольше (до +10 мс на кадр)." else null }))
        list.addView(testText)
        row(button("Повторить тест") { client.sendCommand(Proto.CMD_RETEST) },
            button("Сбросить профиль к рекомендованному") { client.sendCommand(Proto.CMD_RESET_PROFILE) })

        header("Дисплей")
        add(Setting("portrait", "Ориентация", "Монитор в Windows создаётся сразу в выбранной ориентации.",
            options = { listOf(Opt("0", "Альбомная"), Opt("1", "Портретная")) }, recommended = { "0" }))
        add(Setting("refresh_hz", "Частота виртуального монитора",
            "60 Гц — как у экрана планшета. 120 Гц заставляет Windows рисовать чаще, кадры всё равно идут с частотой профиля.",
            options = { listOf(Opt("60", "60 Гц"), Opt("120", "120 Гц")) }, recommended = { "60" },
            warning = { if (it == "120") "Экран планшета — 60 Гц: 120 Гц увеличит нагрузку на ПК без выигрыша в плавности." else null }))

        header("Задержка")
        add(Setting("cursor", "Курсор",
            "Гибридный: курсор рисует планшет (≤ 5 мс), при зажатой кнопке — из видео, чтобы не расходился с перетаскиваемым окном.",
            options = { listOf(Opt("hybrid", "Гибридный"), Opt("local", "Локальный"), Opt("video", "Из видео")) },
            recommended = { "hybrid" },
            warning = { when (it) {
                "video" -> "Курсор из видео отстаёт на полную задержку картинки (~30 мс)."
                "local" -> "При перетаскивании окна курсор будет опережать окно."
                else -> null
            } }))
        add(Setting("vsync_sync", "Синхронизация с vsync планшета", "ПК отправляет кадр так, чтобы он успевал к ближайшему обновлению экрана.",
            options = onOff, recommended = { "1" }, warning = { if (it == "0") "Без синхронизации кадры приходят в случайный момент: +0…16 мс и неровная плавность." else null }))
        add(Setting("vsync_margin_us", "Запас до vsync", "Время до обновления экрана, к которому кадр должен быть готов.",
            options = { listOf(500, 1000, 1500, 2500, 4000, 6000).map { Opt("$it", "%.1f мс".format(it / 1000.0)) } },
            recommended = { "2500" }))
        add(Setting("dec_low_latency", "Декодер: KEY_LOW_LATENCY", "Кадр выдаётся сразу, без внутренней буферизации декодера.",
            options = onOff, recommended = { "1" }, warning = { if (it == "0") "Декодер будет держать кадры в очереди: +1–3 кадра задержки." else null }))
        add(Setting("dec_vendor_ext", "Декодер: расширение Qualcomm low-latency", "vendor.qti-ext-dec-low-latency.enable = 1.",
            options = onOff, recommended = { "1" }, warning = { if (it == "0") "Без расширения декодер Snapdragon работает медленнее." else null }))
        add(Setting("dec_partial_frames", "Декодер: подача по слайсам", "Слайсы отдаются в декодер по мере прихода, не дожидаясь кадра целиком.",
            options = onOff, recommended = { "1" }))

        header("Кодировщик (расширенные)")
        add(Setting("nvenc_preset", "Пресет NVENC", "P1 — самый быстрый. Старшие пресеты дают качество ценой задержки кодирования.",
            options = { (1..7).map { Opt("$it", "P$it") } }, recommended = { "1" },
            warning = { if (it != "1") "Пресеты выше P1 кодируют медленнее: задержка вырастет на 1–5 мс." else null }))
        add(Setting("slices", "Число слайсов", "Кадр делится на части, которые передаются и декодируются, не дожидаясь всего кадра.",
            options = { listOf(1, 2, 4, 8).map { Opt("$it", "$it") } }, recommended = { "4" }))
        add(Setting("intra_refresh", "Intra-refresh", "Вместо тяжёлых I-кадров обновление идёт полосой, без всплесков размера кадра.",
            options = onOff, recommended = { "1" }, warning = { if (it == "0") "Периодические I-кадры дают всплески размера и рывки." else null }))
        add(Setting("vbv_frames", "Буфер VBV, кадров", "Сколько кадров может «накопить» битрейт. 1 — минимальная задержка.",
            options = { (1..4).map { Opt("$it", "$it") } }, recommended = { "1" },
            warning = { if (it != "1") "Больший буфер — лучше качество на всплесках, но выше задержка." else null }))

        header("Ввод")
        add(Setting("touch", "Касания и стилус", "Экран планшета работает как сенсорный: до двух пальцев и стилус с нажимом. " +
            "Окна, запущенные от администратора, на касания не реагируют.", options = onOff, recommended = { "1" }))

        header("Блокировка")
        add(Setting("lock", "При блокировке ПК",
            "Авто: чёрный экран, если планшет — дополнительный монитор, и экран входа, если основной.",
            options = { listOf(Opt("auto", "Авто"), Opt("black", "Всегда чёрный экран")) }, recommended = { "auto" }))
        add(Setting("blank_brightness", "Яркость на чёрном экране", "0 — минимальная яркость подсветки.",
            options = { listOf(0, 5, 10, 25, 50).map { Opt("$it", "$it %") } }, recommended = { "0" }))

        header("Отладка")
        add(Setting("stats_overlay", "Оверлей статистики", "Также двойное касание тремя пальцами.", options = onOff, recommended = { "0" }))
        add(Setting("debug_logs", "Подробные логи", "По умолчанию в логи пишутся только предупреждения и ошибки.",
            options = onOff, recommended = { "0" }))
        row(button("Графики за 60 с") { onShowGraphs() },
            button("Тестовый режим (таймер на ПК)") { client.sendCommand(Proto.CMD_LATENCY_TEST); onClose() })
        list.addView(infoView)

        header("Сброс")
        row(button("Сбросить все настройки планшета") {
            AlertDialog.Builder(context).setTitle("Сбросить все настройки?")
                .setMessage("Профиль, задержка, кодировщик и блокировка вернутся к значениям по умолчанию.")
                .setPositiveButton("Сбросить") { _, _ -> client.sendSettings(listOf("reset" to "1")) }
                .setNegativeButton("Отмена", null).show()
        })
    }

    fun update(values: Map<String, String>, report: Map<String, String>) {
        this.values = values
        this.report = report
        refresh()
    }

    fun refresh() {
        updating = true
        val online = client.connected && values.isNotEmpty()
        offline.visibility = if (online) GONE else VISIBLE
        for (s in settings) {
            val rec = s.recommended()
            s.shown = s.options()
            val labels = s.shown.map { if (it.value == rec) it.label + " (рекомендуется)" else it.label }
            s.spinner.adapter = ArrayAdapter(context, android.R.layout.simple_spinner_dropdown_item, labels)
            val cur = if (s.key == "profile") currentProfileValue() else values[s.key]
            val idx = s.shown.indexOfFirst { it.value == cur }
            if (idx >= 0) s.spinner.setSelection(idx, false)
            s.spinner.isEnabled = online
        }
        testText.text = testSummary()
        infoView.text = infoText()
        post { updating = false } // selection callbacks arrive after layout
    }

    private fun testSummary(): String {
        val r = report
        if (r["valid"] != "1") return "Тест кабеля и декодера ещё не проводился."
        val usb = (r["usb_mode"] ?: "?").let { if (it.startsWith("USB")) it else "USB $it" }
        val sb = StringBuilder("Последний тест: $usb, канал ${r["throughput_mbps"]} Мбит/с, " +
            "RTT ${r["rtt_p50_ms"]} / ${r["rtt_p99_ms"]} мс (p99)")
        r["recommended"]?.takeIf { it != "0" }?.let { sb.append("\nРекомендуется: ${profileName(it)}") }
        for (id in 1..5) {
            val avg = r["profile.$id.decode_avg_ms"] ?: continue
            sb.append("\n  ${profileName("$id")}: декодирование $avg / ${r["profile.$id.decode_p95_ms"]} мс (p95)")
        }
        if (r["usb_full_speed"] == "1")
            sb.append("\n⚠ Порт работает в режиме USB 1.1 (12 Мбит/с). Замените кабель или подключите к другому порту.")
        r["cable_advice"]?.let { sb.append("\n⚠ $it") }
        return sb.toString()
    }
}
