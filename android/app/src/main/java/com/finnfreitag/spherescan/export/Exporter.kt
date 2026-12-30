package com.finnfreitag.spherescan.export

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.ImageDecoder
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import android.provider.OpenableColumns
import androidx.core.content.FileProvider
import androidx.exifinterface.media.ExifInterface
import com.finnfreitag.spherescan.NativeLib
import com.finnfreitag.spherescan.data.AppSettings
import com.finnfreitag.spherescan.data.CaptureMode
import com.finnfreitag.spherescan.data.Photo
import com.finnfreitag.spherescan.data.Sphere
import com.finnfreitag.spherescan.data.SphereState
import com.finnfreitag.spherescan.data.SphereStore
import com.finnfreitag.spherescan.data.sync
import java.io.File
import java.io.IOException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.json.JSONObject

/** Saving to the gallery / Downloads, sharing, cube export and imports. Everything here blocks: call it from a worker thread. */
class Exporter(private val context: Context, private val store: SphereStore) {
    private val tmp get() = File(context.cacheDir, "export").apply { mkdirs() }

    private fun baseName(s: Sphere) = s.name.replace(Regex("[^\\p{L}\\p{N} _-]"), "-").trim().ifBlank { "sphere" }

    private fun result(s: Sphere) = store.resultFile(s) ?: throw IOException("No result yet.")

    private fun check(json: String): JSONObject = JSONObject(json).also {
        if (!it.optBoolean("ok")) throw IOException(it.optString("error").ifBlank { "Failed." })
    }

    /** Copy of the result under a readable name, with date and place. */
    private fun prepared(s: Sphere): File {
        val src = result(s)
        val out = File(tmp, "${baseName(s)}.${src.extension}")
        src.copyTo(out, overwrite = true)
        if (!s.imported) runCatching {
            // keeps the photo sphere metadata (XMP) of the file
            val e = ExifInterface(out)
            val date = SimpleDateFormat("yyyy:MM:dd HH:mm:ss", Locale.US).format(Date(s.created))
            e.setAttribute(ExifInterface.TAG_DATETIME, date)
            e.setAttribute(ExifInterface.TAG_DATETIME_ORIGINAL, date)
            e.setAttribute(ExifInterface.TAG_SOFTWARE, "SphereScan")
            if (s.lat != null && s.lon != null) e.setLatLong(s.lat, s.lon)
            e.saveAttributes()
        }
        return out
    }

    // ------------------------------------------------------------------ saving

    private fun save(collection: Uri, dir: String, src: File, mime: String, taken: Long? = null): Uri {
        val cr = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, src.name)
            put(MediaStore.MediaColumns.MIME_TYPE, mime)
            put(MediaStore.MediaColumns.RELATIVE_PATH, dir)
            put(MediaStore.MediaColumns.IS_PENDING, 1)
            taken?.let { put(MediaStore.MediaColumns.DATE_TAKEN, it) }
        }
        val uri = cr.insert(collection, values) ?: throw IOException("Cannot create the file.")
        try {
            (cr.openOutputStream(uri) ?: throw IOException("Cannot write the file.")).use { out -> src.inputStream().use { it.copyTo(out, 1 shl 20) } }
            cr.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
        } catch (e: Exception) {
            cr.delete(uri, null, null)
            throw e
        }
        return uri
    }

    private val images get() = MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
    private val downloads get() = MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
    private fun mime(f: File) = when (f.extension) { "png" -> "image/png"; "zip" -> "application/zip"; else -> "image/jpeg" }

    private inline fun <T> File.useThenDelete(f: (File) -> T): T = try { f(this) } finally { deleteRecursively() }

    fun saveToGallery(s: Sphere) {
        prepared(s).useThenDelete { save(images, "$PICTURES/SphereScan", it, mime(it), s.created) }
    }

    fun saveToGallery(f: File) {
        f.useThenDelete { save(images, "$PICTURES/SphereScan", it, mime(it)) }
    }

    fun shareIntent(f: File): Intent {
        val uri = FileProvider.getUriForFile(context, context.packageName + ".files", f)
        return Intent.createChooser(Intent(Intent.ACTION_SEND).apply {
            type = mime(f)
            putExtra(Intent.EXTRA_STREAM, uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }, null)
    }

    fun shareable(s: Sphere): File = prepared(s)

    // ------------------------------------------------------------------ cube

    /** Six images (front, back, left, right, top, bottom) with a 3D model and placement notes. */
    private fun cube(s: Sphere, size: Int, png: Boolean, quality: Int, model: Boolean, progress: (Double) -> Unit): File {
        val dir = File(tmp, "cube").apply { deleteRecursively(); mkdirs() }
        try {
            check(NativeLib.cube(JSONObject().put("in", result(s).path).put("outDir", dir.path).put("size", size)
                .put("format", if (png) "png" else "jpg").put("quality", quality).put("model", model)
                .putOpt("geometry", s.geometry()).toString()) { f, _ -> progress(f); true })
        } catch (e: Exception) {
            dir.deleteRecursively()
            throw e
        }
        return dir
    }

    fun cubeZip(s: Sphere, size: Int, png: Boolean, quality: Int, progress: (Double) -> Unit): File =
        cube(s, size, png, quality, true) { progress(it * 0.9) }.useThenDelete { dir ->
            val zip = File(tmp, "${baseName(s)} cube.zip")
            ZipOutputStream(zip.outputStream().buffered(1 shl 20)).use { z ->
                z.setLevel(Deflater.BEST_SPEED)     // the images are compressed already
                for (f in dir.listFiles()!!.sortedBy { it.name }) {
                    z.putNextEntry(ZipEntry("${baseName(s)} cube/${f.name}"))
                    f.inputStream().use { it.copyTo(z, 1 shl 20) }
                    z.closeEntry()
                }
            }
            zip
        }

    fun saveCubeZip(s: Sphere, size: Int, png: Boolean, quality: Int, progress: (Double) -> Unit) {
        cubeZip(s, size, png, quality, progress).useThenDelete { save(downloads, "${Environment.DIRECTORY_DOWNLOADS}/SphereScan", it, "application/zip") }
    }

    fun saveCubeImages(s: Sphere, size: Int, png: Boolean, quality: Int, progress: (Double) -> Unit) {
        cube(s, size, png, quality, false) { progress(it * 0.9) }.useThenDelete { dir ->
            for (f in dir.listFiles()!!.sortedBy { it.name }) save(images, "$PICTURES/SphereScan/${baseName(s)} cube", f, mime(f))
        }
    }

    // ------------------------------------------------------------------ flat pictures

    /** The view as a normal picture. fov: horizontal, degrees; aspect: width / height. */
    fun view(s: Sphere, yaw: Double, pitch: Double, fov: Double, aspect: Double, planet: Boolean, quality: Int): File {
        val full = s.render?.optInt("fullWidth") ?: 4096
        val native = if (planet) 2.0 * full / Math.PI else full / Math.PI * Math.tan(Math.toRadians(fov / 2))
        val w = native.coerceIn(1080.0, 4096.0)
        val stamp = SimpleDateFormat("HHmmss", Locale.US).format(Date())
        val out = File(tmp, "${baseName(s)} ${if (planet) "planet" else "view"} $stamp.jpg")
        check(NativeLib.view(JSONObject().put("in", result(s).path).put("out", out.path).put("width", w.toInt()).put("height", (w / aspect).toInt())
            .put("yaw", yaw).put("pitch", pitch).put("fov", fov).put("planet", planet).put("quality", quality).putOpt("geometry", s.geometry()).toString()))
        return out
    }

    fun planet(s: Sphere, quality: Int) = view(s, 0.0, -90.0, 290.0, 1.0, true, quality)

    // ------------------------------------------------------------------ imports

    private fun displayName(u: Uri): String? = context.contentResolver.query(u, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
        ?.use { if (it.moveToFirst()) it.getString(0) else null }

    private fun copy(u: Uri, to: File) {
        (context.contentResolver.openInputStream(u) ?: throw IOException("Cannot open the image.")).use { i -> to.outputStream().use { i.copyTo(it, 1 shl 20) } }
    }

    /** HEIC and other formats that only Android can read become JPG. */
    private fun convert(f: File): Boolean = runCatching {
        val b = ImageDecoder.decodeBitmap(ImageDecoder.createSource(f)) { d, _, _ -> d.allocator = ImageDecoder.ALLOCATOR_SOFTWARE }
        f.outputStream().use { b.compress(Bitmap.CompressFormat.JPEG, 96, it) }.also { b.recycle() }
    }.getOrDefault(false)

    /** Photos from the gallery that are to be stitched. */
    fun importPhotos(uris: List<Uri>, settings: AppSettings): Sphere {
        val s = store.create(CaptureMode.FREE, 1.0, settings)
        try {
            val photos = uris.mapIndexed { k, u ->
                val raw = File(store.photoDir(s.id), "%03d.jpg".format(k))
                copy(u, raw)
                val focal = runCatching { ExifInterface(raw).getAttributeInt(ExifInterface.TAG_FOCAL_LENGTH_IN_35MM_FILM, 0) }.getOrDefault(0)
                if (!JSONObject(NativeLib.info(raw.path)).optBoolean("ok") && !convert(raw))
                    throw IOException("${displayName(u) ?: "An image"} cannot be read.")
                raw.sync()
                Photo(raw.name, focal.toDouble())
            }
            return store.update(s.id) { it.copy(photos = photos) }!!
        } catch (e: Exception) {
            store.delete(s.id)
            throw e
        }
    }

    /** A finished 360 degree image, for viewing and exporting. */
    fun importPanorama(u: Uri, settings: AppSettings): Sphere {
        val s = store.create(CaptureMode.FREE, 1.0, settings)
        try {
            val dir = store.dir(s.id)
            val raw = File(dir, "import")
            copy(u, raw)
            val png = raw.inputStream().use { it.read() == 0x89 }
            val file = File(dir, if (png) "result.png" else "result.jpg")
            raw.sync()
            raw.renameTo(file)
            val info = JSONObject(NativeLib.info(file.path))
            if (!info.optBoolean("ok")) throw IOException("This image format is not supported (use JPG or PNG).")
            val w = info.getInt("width")
            val h = info.getInt("height")
            val sphere = info.optBoolean("photoSphere")
            if (!sphere && Math.abs(w / 2.0 / h - 1) > 0.02) throw IOException("This is not a 360° image (it needs photo sphere metadata or the format 2:1).")
            val render = JSONObject().put("ok", true).put("width", w).put("height", h)
                .put("fullWidth", if (sphere) info.getInt("fullWidth") else w).put("fullHeight", if (sphere) info.getInt("fullHeight") else h)
                .put("left", if (sphere) info.getInt("left") else 0).put("top", if (sphere) info.getInt("top") else 0).put("coverage", 1)
            check(NativeLib.tiles(JSONObject().put("in", file.path).put("out", store.tilesFile(s).path)
                .put("preview", File(dir, "result_preview.jpg").path)
                .put("geometry", s.copy(result = JSONObject().put("render", render)).geometry()).toString()))
            return store.update(s.id) {
                it.copy(name = displayName(u)?.substringBeforeLast('.')?.takeIf { n -> n.any(Char::isLetter) } ?: it.name, imported = true, state = SphereState.DONE,
                    result = JSONObject().put("render", render), resultFile = file.name)
            }!!
        } catch (e: Exception) {
            store.delete(s.id)
            throw e
        }
    }

    private companion object { val PICTURES: String = Environment.DIRECTORY_PICTURES }
}
