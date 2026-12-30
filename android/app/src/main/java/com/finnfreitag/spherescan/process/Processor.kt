package com.finnfreitag.spherescan.process

import android.app.ActivityManager
import android.content.Context
import com.finnfreitag.spherescan.NativeLib
import com.finnfreitag.spherescan.data.AppSettings
import com.finnfreitag.spherescan.data.ProcessingTarget
import com.finnfreitag.spherescan.data.Sphere
import com.finnfreitag.spherescan.data.SphereState
import com.finnfreitag.spherescan.data.SphereStore
import com.finnfreitag.spherescan.data.sync
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException

data class JobProgress(val sphereId: String, val fraction: Double, val stage: String, val where: String)

/**
 * Runs analysis + rendering of a sphere, on the device (JNI) or on the
 * configured server. Called from [ProcessingService] on a worker thread.
 */
class Processor(private val context: Context, private val store: SphereStore) {
    private val _progress = MutableStateFlow<JobProgress?>(null)
    val progress: StateFlow<JobProgress?> = _progress

    @Volatile var cancelRequested = false

    private fun report(id: String, f: Double, stage: String, where: String): Boolean {
        _progress.value = JobProgress(id, f.coerceIn(0.0, 1.0), stage, where)
        return !cancelRequested
    }

    /** full = analyze + render, otherwise only render again (after changing the result options). */
    fun run(id: String, full: Boolean, settings: AppSettings) {
        cancelRequested = false
        val sphere = store.update(id) { it.copy(state = SphereState.PROCESSING, error = null) } ?: return
        try {
            val useServer = when (settings.processing) {
                ProcessingTarget.DEVICE -> false
                ProcessingTarget.SERVER -> {
                    if (!settings.serverConfigured) throw IOException("No server configured (Settings → Server).")
                    true
                }
                ProcessingTarget.AUTO -> settings.serverConfigured && runCatching {
                    report(id, 0.0, "Contacting server", "server")
                    ServerClient(settings.serverUrl, settings.serverToken).info()
                }.isSuccess
            }
            if (useServer) runServer(sphere, full, settings)
            else runDevice(sphere, full || sphere.processedOn == "server" || !File(store.dir(id), "align.json").exists(), settings)
        } catch (e: Exception) {
            val msg = if (cancelRequested) "Cancelled." else (e.message ?: e.toString())
            store.update(id) { it.copy(state = if (store.resultFile(it) != null) SphereState.DONE else SphereState.FAILED, error = msg) }
        } finally {
            _progress.value = null
        }
    }

    // ------------------------------------------------------------------ options

    private fun manifest(sphere: Sphere, s: AppSettings, device: Boolean): JSONObject {
        val imgs = JSONArray()
        for (p in sphere.photos) {
            imgs.put(JSONObject().apply {
                if (device) put("path", store.photoFile(sphere, p).absolutePath) else put("name", p.file)
                if (p.focal35 > 0) put("focal35", p.focal35)
                p.q?.let { put("q", JSONArray(it)) }
            })
        }
        val opts = JSONObject().put("localAlign", s.parallax).put("level", s.level)
        // enough for the resolution a phone renders; the server uses the larger defaults of the core
        if (device) opts.put("registrationMaxDim", 1200).put("maxFeatures", 2500).put("seamWidth", 1024)
        return JSONObject().put("images", imgs).put("options", opts)
    }

    private fun renderOptions(p: Sphere, s: AppSettings) = JSONObject().apply {
        put("format", p.format.ext)
        put("quality", s.jpegQuality)
        put("crop", p.crop.key)
        put("fill", if (p.fill) "auto" else "none")
        put("yaw", p.yaw ?: p.anchor ?: 0.0)
        put("pitch", p.pitch)
        put("roll", p.roll)
        put("adaptiveExposure", if (p.evenLight) 0.0 else 0.9)
        p.heading?.let { put("heading", it) }
        put("width", maxOf(0, p.width))
    }

    private fun totalRamMB(): Long {
        val mi = ActivityManager.MemoryInfo()
        (context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager).getMemoryInfo(mi)
        return mi.totalMem / (1 shl 20)
    }

    // ------------------------------------------------------------------ device

    private fun runDevice(sphere0: Sphere, full: Boolean, s: AppSettings) {
        val id = sphere0.id
        val dir = store.dir(id)
        val align = File(dir, "align.json")
        val where = "device"
        var analysis: JSONObject? = sphere0.analyze
        if (full) {
            analysis = JSONObject(NativeLib.analyze(manifest(sphere0, s, true).toString(), align.absolutePath,
                File(dir, "analyze_preview.jpg").absolutePath) { f, st -> report(id, f * 0.7, st, where) })
            check(analysis)
        }
        val sphere = store.get(id) ?: return
        val ram = totalRamMB()
        val native = analysis?.optInt("nativeWidth") ?: 0
        var width = when {
            sphere.width != 0 -> sphere.width
            s.deviceWidth != 0 -> s.deviceWidth
            ram < 3300 -> 4096
            ram < 5200 -> 6144
            else -> 8192
        }
        if (width < 0 || (native in 1 until width)) width = 0   // full resolution of the photos
        val out = "result.${sphere.format.ext}"
        val lo = if (full) 0.7 else 0.0
        // written next to the old result, which stays until the new one is complete
        val opts = renderOptions(sphere, s).apply {
            put("width", width)
            put("out", File(dir, "new.${sphere.format.ext}").absolutePath)
            put("preview", File(dir, "new_preview.jpg").absolutePath)
            put("tiles", File(dir, "new.spht").absolutePath)
            put("cacheMB", (ram / 8).coerceIn(192, 768))
        }
        val r = JSONObject(NativeLib.render(align.absolutePath, opts.toString()) { f, st -> report(id, lo + (1 - lo) * f, st, where) })
        check(r)
        replaceResult(dir, out)
        store.update(id) {
            it.copy(state = SphereState.DONE, result = JSONObject().putOpt("analyze", analysis).put("render", r),
                resultFile = out, error = null, processedOn = "device")
        }
    }

    private fun check(r: JSONObject) {
        if (!r.optBoolean("ok")) throw IOException(r.optString("error").ifBlank { "Processing failed." })
    }

    private fun replaceResult(dir: File, out: String) {
        for (f in listOf("new.${File(out).extension}", "new_preview.jpg", "new.spht", "align.json")) File(dir, f).let { if (it.exists()) it.sync() }
        for (f in listOf("result.jpg", "result.png", "result_preview.jpg", SphereStore.TILES)) File(dir, f).delete()
        if (!File(dir, "new.${File(out).extension}").renameTo(File(dir, out))) throw IOException("Cannot save the result.")
        File(dir, "new_preview.jpg").renameTo(File(dir, "result_preview.jpg"))
        File(dir, "new.spht").renameTo(File(dir, SphereStore.TILES))
    }

    // ------------------------------------------------------------------ server

    private fun runServer(sphere: Sphere, full: Boolean, s: AppSettings) {
        val id = sphere.id
        val dir = store.dir(id)
        val where = "server"
        val client = ServerClient(s.serverUrl, s.serverToken)
        var job = sphere.serverJob
        var again = false
        if (!full && job != null && sphere.processedOn == "server") {
            try {
                report(id, 0.0, "Rendering on server", where)
                client.rerender(job, renderOptions(sphere, s))
                again = true
            } catch (e: ServerException) {
                if (e.code != 404 && e.code != 409) throw e   // else: the job is gone, upload again
            }
        }
        if (!again) {
            if (job != null) client.delete(job)
            job = client.createJob(manifest(sphere, s, false).put("render", renderOptions(sphere, s))).getString("id")
            store.update(id) { it.copy(serverJob = job) }
            val total = sphere.photos.sumOf { store.photoFile(sphere, it).length() }.coerceAtLeast(1)
            var done = 0L
            for (p in sphere.photos) {
                val f = store.photoFile(sphere, p)
                client.upload(job, p.file, f) { sent ->
                    if (!report(id, 0.3 * (done + sent) / total, "Uploading photos", where)) throw IOException("Cancelled.")
                }
                done += f.length()
            }
            client.start(job)
        }
        val lo = if (again) 0.0 else 0.3
        var st: JSONObject
        var failures = 0
        while (true) {
            try {
                st = client.status(job!!)
                failures = 0
            } catch (e: ServerException) {
                throw e
            } catch (e: IOException) {      // short network failure
                if (++failures > 20) throw e
                Thread.sleep(3000)
                if (cancelRequested) throw IOException("Cancelled.")
                continue
            }
            val state = st.optString("state")
            val qp = st.optInt("queuePosition", 0)
            val stage = if (state == "queued" && qp > 1) "Waiting for server ($qp in queue)" else st.optString("stage")
            if (!report(id, lo + (0.95 - lo) * st.optDouble("progress", 0.0), stage, where)) {
                if (!again) client.delete(job)
                throw IOException("Cancelled.")
            }
            if (state == "done" || state == "error") break
            Thread.sleep(1500)
        }
        if (st.optString("state") == "error") throw IOException(st.optString("error").ifBlank { "Processing failed on the server." })
        val render = st.optJSONObject("render") ?: JSONObject()
        val ext = File(render.optString("file", "result.jpg")).extension.ifBlank { "jpg" }
        report(id, 0.96, "Downloading result", where)
        client.download("/api/jobs/$job/result", File(dir, "new.$ext"))
        client.download("/api/jobs/$job/preview", File(dir, "new_preview.jpg"))
        report(id, 0.98, "Downloading viewer data", where)
        client.download("/api/jobs/$job/tiles", File(dir, "new.spht"))
        replaceResult(dir, "result.$ext")
        File(dir, "align.json").delete()  // belongs to an older run on this device
        store.update(id) {
            it.copy(state = SphereState.DONE, result = JSONObject().putOpt("analyze", st.optJSONObject("analyze")).put("render", render),
                resultFile = "result.$ext", error = null, processedOn = "server", serverJob = job)
        }
    }
}
