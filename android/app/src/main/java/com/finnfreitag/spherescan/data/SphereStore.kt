package com.finnfreitag.spherescan.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID

data class Photo(
    val file: String,
    val focal35: Double = 0.0,
    val q: List<Double>? = null,      // camera -> world rotation (w, x, y, z) at the time of exposure
    val target: Int = -1,             // guided point this photo belongs to
) {
    fun toJson(): JSONObject = JSONObject().put("file", file).put("focal35", focal35).put("target", target)
        .apply { q?.let { put("q", JSONArray(it)) } }

    companion object {
        fun fromJson(o: JSONObject) = Photo(
            o.getString("file"), o.optDouble("focal35", 0.0),
            o.optJSONArray("q")?.let { a -> List(a.length()) { a.getDouble(it) } }?.takeIf { it.size == 4 },
            o.optInt("target", -1),
        )
    }
}

enum class SphereState { CAPTURING, PROCESSING, DONE, FAILED }

data class Sphere(
    val id: String,
    val name: String,
    val created: Long,
    val mode: CaptureMode = CaptureMode.GUIDED,
    val zoom: Double = 1.0,
    val anchor: Double? = null,          // azimuth of the first photo in degrees: position of the guided points and centre of the result
    val photos: List<Photo> = emptyList(),
    val state: SphereState = SphereState.CAPTURING,
    // result options
    val format: OutputFormat = OutputFormat.JPEG,
    val crop: CropMode = CropMode.AUTO,
    val fill: Boolean = true,            // close small gaps
    val evenLight: Boolean = false,      // same exposure everywhere instead of the adapted brightness
    val width: Int = 0,                  // 0 = automatic
    val yaw: Double? = null,             // chosen front, null = first photo
    val pitch: Double = 0.0,
    val roll: Double = 0.0,
    // metadata
    val heading: Double? = null,         // compass heading of azimuth 0
    val lat: Double? = null,
    val lon: Double? = null,
    val imported: Boolean = false,       // a finished 360 degree image, no photos
    // result
    val result: JSONObject? = null,      // {"analyze":…, "render":…}
    val resultFile: String? = null,
    val error: String? = null,
    val processedOn: String? = null,     // "device" or "server"
    val serverJob: String? = null,       // job on the server (for rendering again)
) {
    val render: JSONObject? get() = result?.optJSONObject("render")
    val analyze: JSONObject? get() = result?.optJSONObject("analyze")

    /** Saved image covers the whole sphere. */
    val complete: Boolean get() = render?.let { it.optInt("width") == it.optInt("fullWidth") && it.optInt("height") == it.optInt("fullHeight") } ?: false

    fun geometry(): JSONObject? = render?.let { r ->
        JSONObject().put("fullWidth", r.optInt("fullWidth")).put("fullHeight", r.optInt("fullHeight"))
            .put("left", r.optInt("left")).put("top", r.optInt("top"))
    }

    fun toJson(): JSONObject = JSONObject().apply {
        put("id", id); put("name", name); put("created", created); put("mode", mode.name); put("zoom", zoom)
        putOpt("anchor", anchor)
        put("photos", JSONArray().also { a -> photos.forEach { a.put(it.toJson()) } })
        put("state", state.name); put("format", format.name); put("crop", crop.name); put("fill", fill)
        put("evenLight", evenLight); put("width", width); putOpt("yaw", yaw); put("pitch", pitch); put("roll", roll)
        putOpt("heading", heading); putOpt("lat", lat); putOpt("lon", lon); put("imported", imported)
        putOpt("result", result); putOpt("resultFile", resultFile); putOpt("error", error)
        putOpt("processedOn", processedOn); putOpt("serverJob", serverJob)
    }

    companion object {
        private fun JSONObject.dbl(k: String): Double? = if (has(k)) optDouble(k).takeIf { !it.isNaN() } else null
        private fun JSONObject.str(k: String): String? = optString(k).ifBlank { null }

        fun fromJson(o: JSONObject): Sphere {
            val ph = o.optJSONArray("photos") ?: JSONArray()
            return Sphere(
                id = o.getString("id"), name = o.optString("name"), created = o.optLong("created"),
                mode = o.enum("mode", CaptureMode.GUIDED), zoom = o.optDouble("zoom", 1.0), anchor = o.dbl("anchor"),
                photos = List(ph.length()) { Photo.fromJson(ph.getJSONObject(it)) },
                state = o.enum("state", SphereState.CAPTURING), format = o.enum("format", OutputFormat.JPEG),
                crop = o.enum("crop", CropMode.AUTO), fill = o.optBoolean("fill", true),
                evenLight = o.optBoolean("evenLight", false), width = o.optInt("width", 0),
                yaw = o.dbl("yaw"), pitch = o.optDouble("pitch", 0.0), roll = o.optDouble("roll", 0.0),
                heading = o.dbl("heading"), lat = o.dbl("lat"), lon = o.dbl("lon"), imported = o.optBoolean("imported", false),
                result = o.optJSONObject("result"), resultFile = o.str("resultFile"), error = o.str("error"),
                processedOn = o.str("processedOn"), serverJob = o.str("serverJob"),
            )
        }
    }
}

/** Waits until the content is really stored, so that it survives an empty battery. */
fun File.sync() {
    runCatching { RandomAccessFile(this, "rw").use { it.fd.sync() } }
}

/** Spheres live in filesDir/spheres/<id>/ (sphere.json, photos/, results). */
class SphereStore(context: Context) {
    private val root = File(context.filesDir, "spheres").apply { mkdirs() }
    private val _spheres = MutableStateFlow(loadAll())
    val spheres: StateFlow<List<Sphere>> = _spheres

    fun dir(id: String) = File(root, id)
    fun photoDir(id: String) = File(dir(id), "photos").apply { mkdirs() }
    fun photoFile(s: Sphere, p: Photo) = File(photoDir(s.id), p.file)
    fun resultFile(s: Sphere): File? = s.resultFile?.let { File(dir(s.id), it) }?.takeIf { it.length() > 0 }
    fun tilesFile(s: Sphere) = File(dir(s.id), TILES)
    fun previewFile(s: Sphere): File? = listOf("result_preview.jpg", "analyze_preview.jpg").map { File(dir(s.id), it) }.firstOrNull { it.length() > 0 }

    private fun loadAll(): List<Sphere> = (root.listFiles() ?: emptyArray())
        .mapNotNull { d -> runCatching { Sphere.fromJson(JSONObject(File(d, "sphere.json").readText())) }.getOrNull() }
        .sortedByDescending { it.created }

    fun get(id: String): Sphere? = _spheres.value.firstOrNull { it.id == id }

    @Synchronized
    fun save(s: Sphere) {
        val d = dir(s.id).apply { mkdirs() }
        val tmp = File(d, "sphere.json.tmp")
        tmp.writeText(s.toJson().toString())
        tmp.sync()
        tmp.renameTo(File(d, "sphere.json"))
        _spheres.value = (_spheres.value.filter { it.id != s.id } + s).sortedByDescending { it.created }
    }

    @Synchronized
    fun update(id: String, f: (Sphere) -> Sphere): Sphere? {
        val s = get(id) ?: return null
        val n = f(s)
        if (n != s) save(n)
        return n
    }

    fun create(mode: CaptureMode, zoom: Double, settings: AppSettings): Sphere {
        val now = System.currentTimeMillis()
        val name = "Sphere " + SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault()).format(Date(now))
        return Sphere(UUID.randomUUID().toString().replace("-", ""), name, now, mode, zoom, format = settings.outputFormat).also { save(it) }
    }

    @Synchronized
    fun delete(id: String) {
        dir(id).deleteRecursively()
        _spheres.value = _spheres.value.filter { it.id != id }
    }

    companion object {
        /** Tile pyramid of the result for the viewer. */
        const val TILES = "result.spht"
    }
}
