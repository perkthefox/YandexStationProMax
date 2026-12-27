package com.openstation.launcher

import org.json.JSONObject
import org.json.JSONArray
import java.net.HttpURLConnection
import java.net.URL

internal data class WidgetItem(
    val label: String,
    val value: String,
    val percent: Int? = null,
    val detail: String = "",
    val number: Double? = null,
    val icon: String? = null
)

internal data class HomeWidget(
    val id: Long, val title: String, val subtitle: String, val kind: String, val items: List<WidgetItem>
) {
    companion object {
        private val counts = mapOf(
            "metric" to 1..1, "list" to 1..5, "bars" to 1..5,
            "comparison" to 2..3, "forecast" to 1..5, "trend" to 2..12
        )
        private val symbols = setOf("sunny", "cloudy", "partly_cloudy", "rain", "snow", "storm", "fog")
        private val controls = Regex("[\\p{Cc}\\p{Cf}]+")
        private fun JSONObject.text(key: String, limit: Int): String {
            val text = (opt(key) as? String)?.replace(controls, " ")?.trim().orEmpty()
            // The daemon counts code points, not UTF-16 units. Never split a surrogate pair.
            if (text.codePointCount(0, text.length) <= limit) return text
            return text.substring(0, text.offsetByCodePoints(0, limit - 1)) + "…"
        }

        fun read(data: JSONObject, dismissed: Long): HomeWidget? {
            if (!data.optBoolean("active")) return null
            val id = data.optLong("id", -1)
            if (id < 0 || id == dismissed) return null
            val title = data.text("title", 48)
            if (title.isBlank()) return null
            val kind = data.optString("kind").takeIf { it in counts } ?: "list"
            val array = data.optJSONArray("items") ?: return null
            val count = counts.getValue(kind)
            val legacyRows = kind == "list" || kind == "bars"
            if (!legacyRows && array.length() !in count) return null
            val items = mutableListOf<WidgetItem>()
            for (index in 0 until minOf(array.length(), count.last)) {
                val row = array.optJSONObject(index)
                if (row == null) {
                    if (legacyRows) continue
                    return null
                }
                val label = row.text("label", 38)
                val value = row.text("value", 24)
                if (label.isBlank() && value.isBlank()) {
                    if (legacyRows) continue
                    return null
                }
                if (!legacyRows && kind != "metric" && (label.isBlank() || value.isBlank())) return null
                val percent = (row.opt("percent") as? Number)?.toDouble()?.takeIf { it.isFinite() }
                    ?.toInt()?.coerceIn(0, 100)
                // Never drop or replace a missing sample and connect its two neighbours.
                val number = if (kind == "trend") {
                    (row.opt("number") as? Number)?.toDouble()?.takeIf { it.isFinite() } ?: return null
                } else null
                val icon = if (kind == "forecast") row.optString("icon").takeIf { it in symbols } else null
                items.add(WidgetItem(label, value, percent, row.text("detail", 52), number, icon))
            }
            if (items.size !in count) return null
            return HomeWidget(id, title, data.text("subtitle", 72), kind, items)
        }
    }
}

/** Equal category spacing on X. A linear Y scale preserves all finite signed samples. */
internal class TrendScale(values: List<Double>) {
    val lowIndex = values.indices.minBy { values[it] }
    val highIndex = values.indices.maxBy { values[it] }
    private val low = values[lowIndex]
    private val high = values[highIndex]
    val flat = high == low
    private val factor = if ((high - low).isFinite()) 1.0 else 0.5
    private val span = high * factor - low * factor
    private fun y(n: Double) = if (flat) 0.5f else ((high * factor - n * factor) / span).toFloat().coerceIn(0f, 1f)
    val positions = values.map(::y)
    val zero = if (low <= 0.0 && high >= 0.0) y(0.0) else null
}

internal data class Weather(val temperature: Int, val city: String, val description: String, val code: String) {
    companion object {
        fun read(data: JSONObject): Weather? {
            if (!data.optBoolean("ok", true)) return null
            val current = data.optJSONObject("current") ?: data
            val degree = current.optInt("tempNum", current.optInt("tempC", Int.MIN_VALUE))
            if (degree !in -100..75) return null
            return Weather(degree, data.line("city", 42), current.line("condition", 40), current.line("conditionCode", 32))
        }
    }
}

private fun JSONObject.line(field: String, limit: Int): String =
    if (isNull(field)) "" else optString(field).take(limit).replace(Regex("[\\p{Cc}\\p{Cf}]+"), " ").trim()

/** Partition the complete list before laying anything out. Page sizes differ by at most one. */
internal class ShelfLayout(size: Int) {
    val pages = (size + 4) / 5
    private val regular = size / maxOf(1, pages)
    private val longer = size % maxOf(1, pages)
    private val boundary = longer * (regular + 1)

    fun pageOf(index: Int) = when {
        pages <= 1 -> 0
        index < boundary -> index / (regular + 1)
        else -> longer + (index - boundary) / regular
    }

    fun start(page: Int) = page * regular + minOf(page, longer)
    fun count(page: Int) = regular + if (page < longer) 1 else 0
}

/** Nominal 1920-wide geometry. Preserve the four-slot dimensions on small pages. */
internal class ShelfGeometry(count: Int) {
    private val dense = count == 5
    val width = if (dense) 324 else 400
    val height = if (dense) 182 else 224
    val top = (224 - height) / 2
    val labelTop = if (dense) 218 else 235
    val labelSize = if (dense) 34 else 36
    fun x(slot: Int) = slot * if (dense) 349 else 440
}

/** State is expressed in package names, not view positions. Keep the same app selected on refresh. */
internal class Shelf {
    var packages = emptyList<String>()
        private set
    var index = 0
        private set
    val current get() = packages.getOrNull(index)
    private var layout = ShelfLayout(0)
    val page get() = layout.pageOf(index)
    val pages get() = layout.pages
    val slot get() = index - layout.start(page)
    val visible get() = packages.subList(layout.start(page), layout.start(page) + layout.count(page))
    fun replace(ids: List<String>, preferred: String? = current) {
        packages = ids.distinct()
        layout = ShelfLayout(packages.size)
        index = packages.indexOf(preferred).takeIf { it >= 0 } ?: index.coerceAtMost(maxOf(0, packages.lastIndex))
    }
    fun shift(delta: Int, reorder: Boolean = false): Boolean {
        val next = index + delta
        if (next !in packages.indices) return false
        if (reorder) packages = packages.toMutableList().apply { add(next, removeAt(index)) }
        index = next
        return true
    }
    fun focus(id: String) {
        packages.indexOf(id).takeIf { it >= 0 }?.let { index = it }
    }
}

internal object StationApi {
    // All endpoints are on the device. Never navigate URLs provided in a widget.
    fun cache(entries: Collection<HomeApp>) {
        val catalogue = JSONArray()
        for (app in entries) {
            val launch = app.launch ?: continue
            catalogue.put(JSONObject().put("label", app.title).put("package", app.id)
                .put("leanback", launch.hasCategory(android.content.Intent.CATEGORY_LEANBACK_LAUNCHER)))
        }
        call("apps/cache", catalogue.toString())
    }

    fun widget() = call("tv/widget")
    fun home() = call("tv/home")
    fun select(name: String) = call("tv/home", JSONObject().put("launcher", name).toString(), 5000)
    fun open(name: String) = call("tv/open", JSONObject().put("app", name).toString(), 5000)
    fun weather() = call("weather?days=1&silent=1", timeoutMs = 15_000)
    fun address(): String? {
        val ip = call("status")?.optString("ip") ?: return null
        val parts = ip.split('.')
        return if (parts.size == 4 && parts.all { it.toIntOrNull() in 0..255 } && parts[0] !in setOf("0", "127"))
            "http://$ip:8080" else null
    }

    fun get(path: String, timeout: Int = 7000) = request(path, null, timeout)
    fun post(path: String, data: JSONObject = JSONObject(), timeout: Int = 8000) = request(path, data.toString().toByteArray(), timeout)
    fun chunk(path: String, bytes: ByteArray) = request(path, bytes, 12000, "application/octet-stream")

    private fun call(path: String, post: String? = null, timeoutMs: Int = 1500): JSONObject? =
        request(path, post?.toByteArray(), timeoutMs)?.takeUnless { it.optBoolean("httpError") }

    private fun request(path: String, post: ByteArray?, timeoutMs: Int, mime: String = "application/json"): JSONObject? {
        val client = URL("http://127.0.0.1:8080/api/$path").openConnection() as HttpURLConnection
        return try {
            client.connectTimeout = 900
            client.readTimeout = timeoutMs
            client.useCaches = false
            client.instanceFollowRedirects = false
            if (post != null) {
                val bytes = post
                client.doOutput = true
                client.requestMethod = "POST"
                client.setRequestProperty("Content-Type", mime)
                client.setFixedLengthStreamingMode(bytes.size)
                client.outputStream.use { it.write(bytes) }
            }
            val failed = client.responseCode !in 200..299
            val stream = if (failed) client.errorStream else client.inputStream
            val limit = if (path == "panel") 65536 else 1024 * 1024
            (stream ?: return null).bufferedReader().use { reader ->
                val text = StringBuilder()
                val buffer = CharArray(2048)
                while (true) {
                    val count = reader.read(buffer)
                    if (count < 0) break
                    if (text.length + count > limit) return null
                    text.append(buffer, 0, count)
                }
                JSONObject(text.toString()).also { if (failed) it.put("httpError", true) }
            }
        } catch (_: Exception) {
            null
        } finally {
            client.disconnect()
        }
    }
}

// Package labels are foreign text. Keep diagnostics single-line, bounded and unambiguous.
internal fun actionLabel(raw: String): String = raw
    .replace(Regex("[\\p{Cc}\\p{Cf}\\p{Zl}\\p{Zp}]+"), " ")
    .replace("STATION_HOME_JSON:", "")
    .trim()
    .take(46)
    .dropLastWhile { it.isHighSurrogate() }
