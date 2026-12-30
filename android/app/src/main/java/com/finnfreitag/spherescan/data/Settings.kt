package com.finnfreitag.spherescan.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONObject

enum class CaptureMode { GUIDED, FREE }
enum class ProcessingTarget { AUTO, DEVICE, SERVER }
enum class OutputFormat(val ext: String) { JPEG("jpg"), PNG("png") }
enum class CropMode(val key: String, val label: String) {
    AUTO("auto", "Automatic"), FULL("full", "Full sphere"), COVERED("covered", "Covered area"), CLEAN("clean", "Clean edges")
}

/** All user settings with defaults that work without touching anything. */
data class AppSettings(
    // capture
    val captureMode: CaptureMode = CaptureMode.GUIDED,
    val zoom: Double = 1.0,              // lens used last
    val overlapPct: Int = 35,            // overlap between neighbouring photos
    val autoCapture: Boolean = true,
    val lockExposure: Boolean = false,
    val shutterSound: Boolean = true,
    val saveLocation: Boolean = false,
    // processing
    val processing: ProcessingTarget = ProcessingTarget.AUTO,
    val serverUrl: String = "",
    val serverToken: String = "",
    val deviceWidth: Int = 0,            // width of results made on the device, 0 = by memory, -1 = full resolution
    val parallax: Boolean = true,
    val level: Boolean = true,
    // result
    val outputFormat: OutputFormat = OutputFormat.JPEG,
    val jpegQuality: Int = 94,
) {
    val serverConfigured get() = serverUrl.isNotBlank()

    fun toJson(): String = JSONObject().apply {
        put("captureMode", captureMode.name); put("zoom", zoom); put("overlapPct", overlapPct)
        put("autoCapture", autoCapture); put("lockExposure", lockExposure); put("shutterSound", shutterSound)
        put("saveLocation", saveLocation); put("processing", processing.name); put("serverUrl", serverUrl)
        put("serverToken", serverToken); put("deviceWidth", deviceWidth); put("parallax", parallax); put("level", level)
        put("outputFormat", outputFormat.name); put("jpegQuality", jpegQuality)
    }.toString()

    companion object {
        fun fromJson(s: String?): AppSettings {
            val d = AppSettings()
            if (s.isNullOrBlank()) return d
            return try {
                val o = JSONObject(s)
                AppSettings(
                    captureMode = o.enum("captureMode", d.captureMode),
                    zoom = o.optDouble("zoom", d.zoom).coerceIn(0.3, 5.0),
                    overlapPct = o.optInt("overlapPct", d.overlapPct).coerceIn(25, 60),
                    autoCapture = o.optBoolean("autoCapture", d.autoCapture),
                    lockExposure = o.optBoolean("lockExposure", d.lockExposure),
                    shutterSound = o.optBoolean("shutterSound", d.shutterSound),
                    saveLocation = o.optBoolean("saveLocation", d.saveLocation),
                    processing = o.enum("processing", d.processing),
                    serverUrl = o.optString("serverUrl", d.serverUrl),
                    serverToken = o.optString("serverToken", d.serverToken),
                    deviceWidth = o.optInt("deviceWidth", d.deviceWidth),
                    parallax = o.optBoolean("parallax", d.parallax),
                    level = o.optBoolean("level", d.level),
                    outputFormat = o.enum("outputFormat", d.outputFormat),
                    jpegQuality = o.optInt("jpegQuality", d.jpegQuality).coerceIn(50, 100),
                )
            } catch (e: Exception) { d }
        }
    }
}

inline fun <reified E : Enum<E>> JSONObject.enum(key: String, def: E): E =
    enumValues<E>().firstOrNull { it.name == optString(key) } ?: def

class SettingsStore(context: Context) {
    private val prefs = context.getSharedPreferences("settings", Context.MODE_PRIVATE)
    private val _state = MutableStateFlow(AppSettings.fromJson(prefs.getString("json", null)))
    val state: StateFlow<AppSettings> = _state

    fun update(f: (AppSettings) -> AppSettings) {
        val n = f(_state.value)
        _state.value = n
        prefs.edit().putString("json", n.toJson()).apply()
    }

    fun reset() = update { AppSettings() }
}
