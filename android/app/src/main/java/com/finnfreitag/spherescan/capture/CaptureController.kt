package com.finnfreitag.spherescan.capture

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Matrix
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.media.MediaActionSound
import android.os.SystemClock
import android.view.Surface
import androidx.camera.camera2.interop.Camera2CameraControl
import androidx.camera.camera2.interop.Camera2Interop
import androidx.camera.camera2.interop.CaptureRequestOptions
import androidx.camera.camera2.interop.ExperimentalCamera2Interop
import androidx.camera.core.Camera
import androidx.camera.core.CameraSelector
import androidx.camera.core.FocusMeteringAction
import androidx.camera.core.ImageCapture
import androidx.camera.core.ImageCaptureException
import androidx.camera.core.ImageProxy
import androidx.camera.core.Preview
import androidx.camera.core.resolutionselector.AspectRatioStrategy
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import androidx.exifinterface.media.ExifInterface
import androidx.lifecycle.LifecycleOwner
import com.finnfreitag.spherescan.data.AppSettings
import com.finnfreitag.spherescan.data.CaptureMode
import com.finnfreitag.spherescan.data.Photo
import com.finnfreitag.spherescan.data.Sphere
import com.finnfreitag.spherescan.data.SphereStore
import com.finnfreitag.spherescan.data.sync
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import java.io.File
import java.util.concurrent.Executors
import kotlin.math.abs
import kotlin.math.acos

data class GuideState(
    val photos: Int = 0,
    val remaining: Int = 0,          // guided points still open
    val nearest: Int = -1,           // guided point to go to next
    val onTarget: Boolean = false,
    val steady: Boolean = false,
    val ready: Boolean = false,      // the camera delivers images
    val hold: Float = 0f,            // 0..1 until the photo is taken automatically
    val capturing: Boolean = false,
    val coverage: Double = 0.0,
    val message: String = "",
    val warning: String? = null,     // shown for a moment
    val align: Boolean = false,      // continuing: the view has to be matched with the last photo first
)

/** A photo in the live view: its picture and where it is on the sphere. */
class PlacedPhoto(val photo: Photo, val rot: Rot, val focal35: Double, val thumb: Bitmap?)

/** Drives the camera and the guidance for one sphere. */
@SuppressLint("UnsafeOptInUsageError")
@ExperimentalCamera2Interop
class CaptureController(
    private val context: Context,
    private val store: SphereStore,
    sphereId: String,
    val specs: CameraSpecs,
    private val settings: AppSettings,
) {
    private var sphere: Sphere = store.get(sphereId)!!
    val mode = sphere.mode
    val focal35 = specs.focal35At(sphere.zoom)
    val fov = specs.fov(sphere.zoom)
    val tracker = OrientationTracker(context)
    val coverage = CoverageMap()
    val targets: List<Target> = if (mode == CaptureMode.GUIDED && tracker.available)
        CapturePlan.build(fov.first, fov.second, settings.overlapPct / 100.0) else emptyList()

    /** Azimuth of the first photo (radians), null before it is taken. */
    @Volatile var anchor: Double? = sphere.anchor?.let(Math::toRadians)
        private set
    @Volatile var placed: List<PlacedPhoto> = emptyList()
        private set
    @Volatile var auto = if (mode == CaptureMode.GUIDED) settings.autoCapture else false

    private val _state = MutableStateFlow(GuideState())
    val state: StateFlow<GuideState> = _state

    private val io = Executors.newSingleThreadExecutor()
    private val main = ContextCompat.getMainExecutor(context)
    private val sound = MediaActionSound().apply { load(MediaActionSound.SHUTTER_CLICK) }
    private var camera: Camera? = null
    private var imageCapture: ImageCapture? = null
    @Volatile private var frames = false
    private var boundAt = 0L
    private var provider: ProcessCameraProvider? = null
    private class Exposure(val time: Long, val skew: Long)
    private val exposures = LinkedHashMap<Long, Exposure>()    // by sensor timestamp
    @Volatile private var busy = false
    private var released = false
    private var steadySince = 0L
    private var lastShot = 0L
    private var retries = 0
    private var warningUntil = 0L
    private var warning: String? = null
    private var needAlign = sphere.photos.any { it.q != null }

    init {
        tracker.start()
        // photos taken earlier
        io.execute {
            val list = sphere.photos.mapNotNull { p ->
                val q = p.q ?: return@mapNotNull null
                PlacedPhoto(p, Rot.of(q), p.focal35, thumb(store.photoFile(sphere, p)))
            }
            main.execute {
                placed = list + placed
                list.forEach { coverage.add(it.rot, it.focal35) }
            }
        }
    }

    // ------------------------------------------------------------------ camera

    fun bind(owner: LifecycleOwner, view: PreviewView, onError: (String) -> Unit) {
        val future = ProcessCameraProvider.getInstance(context)
        future.addListener({
            if (released) return@addListener
            try {
                val p = future.get()
                provider = p
                val ratio = AspectRatioStrategy.RATIO_4_3_FALLBACK_AUTO_STRATEGY
                val callback = object : CameraCaptureSession.CaptureCallback() {
                    override fun onCaptureCompleted(session: CameraCaptureSession, request: CaptureRequest, result: TotalCaptureResult) {
                        val t = result.get(CaptureResult.SENSOR_TIMESTAMP) ?: return
                        frames = true
                        synchronized(exposures) {
                            exposures[t] = Exposure(result.get(CaptureResult.SENSOR_EXPOSURE_TIME) ?: 0, result.get(CaptureResult.SENSOR_ROLLING_SHUTTER_SKEW) ?: 0)
                            while (exposures.size > 300) exposures.remove(exposures.keys.first())
                        }
                    }
                }
                val preview = Preview.Builder().setResolutionSelector(ResolutionSelector.Builder().setAspectRatioStrategy(ratio).build())
                    .setTargetRotation(Surface.ROTATION_0)
                    .also { Camera2Interop.Extender(it).setSessionCaptureCallback(callback) }
                    .build().also { it.surfaceProvider = view.surfaceProvider }
                val capture = ImageCapture.Builder()
                    .setCaptureMode(ImageCapture.CAPTURE_MODE_MAXIMIZE_QUALITY)
                    .setJpegQuality(96)
                    .setResolutionSelector(ResolutionSelector.Builder().setAspectRatioStrategy(ratio)
                        .setResolutionStrategy(ResolutionStrategy.HIGHEST_AVAILABLE_STRATEGY).build())
                    .setTargetRotation(Surface.ROTATION_0)     // the app is portrait only: photos are always upright 3:4
                    .build()
                p.unbindAll()
                camera = p.bindToLifecycle(owner, CameraSelector.DEFAULT_BACK_CAMERA, preview, capture)
                imageCapture = capture
                boundAt = SystemClock.elapsedRealtime()
                camera?.cameraControl?.setZoomRatio(sphere.zoom.toFloat())
                if (sphere.photos.isNotEmpty()) lockCamera()
            } catch (e: Exception) {
                onError(e.message ?: "The camera is not available.")
            }
        }, main)
    }

    /** Same white balance (and exposure, if wanted) for all further photos. */
    private fun lockCamera() {
        val c = camera ?: return
        val o = CaptureRequestOptions.Builder().setCaptureRequestOption(CaptureRequest.CONTROL_AWB_LOCK, true)
        if (settings.lockExposure) o.setCaptureRequestOption(CaptureRequest.CONTROL_AE_LOCK, true)
        Camera2CameraControl.from(c.cameraControl).setCaptureRequestOptions(o.build())
    }

    private fun unlockCamera() {
        camera?.let { Camera2CameraControl.from(it.cameraControl).setCaptureRequestOptions(CaptureRequestOptions.Builder().build()) }
    }

    fun setTorch(on: Boolean) {
        camera?.cameraControl?.enableTorch(on)
    }

    fun tapToFocus(view: PreviewView, x: Float, y: Float) {
        camera?.cameraControl?.startFocusAndMetering(FocusMeteringAction.Builder(view.meteringPointFactory.createPoint(x, y)).build())
    }

    fun release() {
        released = true
        tracker.stop()
        provider?.unbindAll()
        sound.release()
        io.shutdown()
    }

    // ------------------------------------------------------------------ guidance

    fun azimuthOf(t: Target) = t.azimuth + (anchor ?: 0.0)

    fun isDone(k: Int) = placed.any { it.photo.target == k }

    private fun warn(text: String, ms: Long = 2500) {
        warning = text
        warningUntil = SystemClock.elapsedRealtime() + ms
    }

    /** Called for every frame of the live view (main thread). */
    fun tick() {
        val now = SystemClock.elapsedRealtime()
        if (now > warningUntil) warning = null
        val cam = tracker.latest()
        val s = _state.value.copy(photos = sphere.photos.size, warning = warning, coverage = coverage.covered, capturing = busy)
        if (cam == null) {
            _state.value = s.copy(ready = ready(), message = if (tracker.available) "Starting the motion sensors…"
                else "No motion sensors: take overlapping photos in all directions")
            return
        }
        if (needAlign) {
            _state.value = s.copy(ready = ready(), align = true, message = "Point the camera so that the view matches the last photo, then tap “Matches”",
                remaining = targets.indices.count { !isDone(it) })
            return
        }
        val rate = tracker.recentRate()
        val still = rate < STEADY_RATE
        if (still) { if (steadySince == 0L) steadySince = now } else steadySince = 0
        val steadyFor = if (still) now - steadySince else 0

        var nearest = -1
        var onTarget = false
        var remaining = 0
        var message: String
        if (mode == CaptureMode.GUIDED && targets.isNotEmpty()) {
            if (anchor == null) {
                // the first photo defines the horizon point; the guided points appear around it
                onTarget = abs(cam.elevation) < Math.toRadians(4.0) && abs(cam.roll) < Math.toRadians(8.0)
                remaining = targets.size
                message = when {
                    abs(cam.roll) >= Math.toRadians(8.0) && abs(cam.elevation) < 1.2 -> "Hold the phone upright"
                    cam.elevation > Math.toRadians(4.0) -> "Tilt down to the horizon line"
                    cam.elevation < Math.toRadians(-4.0) -> "Tilt up to the horizon line"
                    else -> "Tap the shutter to start with this direction"
                }
            } else {
                var best = Double.MAX_VALUE
                var angle = 0.0
                for ((k, t) in targets.withIndex()) {
                    if (isDone(k)) continue
                    remaining++
                    val a = angleTo(cam, t)
                    val score = a + 0.35 * abs(t.elevation - cam.elevation)    // prefer staying in the same ring
                    if (score < best) { best = score; nearest = k; angle = a }
                }
                val t = targets.getOrNull(nearest)
                val rollOk = t == null || abs(t.elevation) > 1.2 || abs(cam.roll) < Math.toRadians(14.0)
                onTarget = t != null && angle < TOLERANCE && rollOk
                message = when {
                    t == null -> "All points done – tap ✓ to create the sphere"
                    angle < TOLERANCE && !rollOk -> "Hold the phone upright"
                    onTarget -> "Hold still…"
                    t.elevation > 1.55 -> "Now straight up"
                    t.elevation < -1.55 -> "Now straight down – move your feet out of the way"
                    else -> "Move to the point"
                }
            }
        } else {
            val o = if (placed.isEmpty()) 1.0 else coverage.overlap(cam, focal35)
            val want = settings.overlapPct / 100.0
            onTarget = placed.isEmpty() || o in (want * 0.75)..(want + 0.3)
            message = when {
                placed.isEmpty() -> "Take the first photo"
                o < 0.15 -> "Too far away – keep some overlap with the photos you have"
                o > 0.85 -> "Turn to an area that is not covered yet"
                else -> "Good position"
            }
        }
        val automatic = auto && anchor != null && onTarget && !busy && placed.isNotEmpty()
        val hold = if (automatic) (steadyFor / HOLD_MS.toFloat()).coerceIn(0f, 1f) else 0f
        if (busy) message = "Hold still…"
        _state.value = s.copy(ready = ready(), nearest = nearest, onTarget = onTarget, steady = still, remaining = remaining, hold = hold,
            message = message, align = false)
        if (automatic && steadyFor >= HOLD_MS && now - lastShot > 500) capture()
    }

    private fun angleTo(cam: Rot, t: Target): Double {
        val d = Rot.direction(azimuthOf(t), t.elevation)
        return acos((d[0] * cam.forward[0] + d[1] * cam.forward[1] + d[2] * cam.forward[2]).coerceIn(-1.0, 1.0))
    }

    /** Continuing an older sphere: the user has brought the view in line with the last photo. */
    fun confirmAlignment() {
        val last = placed.lastOrNull()?.rot
        val cam = tracker.latest()
        if (last != null && cam != null) tracker.yawOffset += Rot.wrap(yawBetween(cam, last))
        needAlign = false
        steadySince = 0
    }

    /** Turn around the vertical axis that brings a onto b as well as possible (works for any elevation). */
    private fun yawBetween(a: Rot, b: Rot): Double {
        var c = 0.0
        var s = 0.0
        for ((p, q) in listOf(a.forward to b.forward, a.right to b.right, a.down to b.down)) {
            c += p[0] * q[0] + p[1] * q[1]
            s += p[1] * q[0] - p[0] * q[1]
        }
        return Math.atan2(s, c)
    }

    val alignmentPhoto get() = if (needAlign) placed.lastOrNull() else null

    // ------------------------------------------------------------------ taking photos

    private fun ready() = imageCapture != null && (frames || SystemClock.elapsedRealtime() - boundAt > 5000)

    fun capture() {
        val ic = imageCapture ?: return
        if (busy || needAlign || released || !ready()) return
        busy = true
        lastShot = SystemClock.elapsedRealtime()
        val automatic = auto && placed.isNotEmpty()
        val requested = SystemClock.elapsedRealtimeNanos()
        ic.takePicture(io, object : ImageCapture.OnImageCapturedCallback() {
            override fun onCaptureStarted() {
                if (settings.shutterSound && !released) sound.play(MediaActionSound.SHUTTER_CLICK)
            }

            override fun onCaptureSuccess(image: ImageProxy) {
                try {
                    image.use { handle(it, requested, automatic) }
                } catch (e: Exception) {
                    main.execute { warn("Could not save the photo: ${e.message}", 5000); done() }
                }
            }

            override fun onError(e: ImageCaptureException) {
                main.execute { warn("Could not take the photo: ${e.message}", 5000); done() }
            }
        })
    }

    private fun done() {
        busy = false
        lastShot = SystemClock.elapsedRealtime()
        steadySince = 0
    }

    private fun handle(img: ImageProxy, requested: Long, automatic: Boolean) {
        val stamp = img.imageInfo.timestamp
        val exp = synchronized(exposures) { exposures[stamp] }
        // image clock -> sensor clock (elapsedRealtime)
        val offset = if (specs.realtimeClock) 0L else SystemClock.elapsedRealtimeNanos() - System.nanoTime()
        var start = stamp + offset
        val now = SystemClock.elapsedRealtimeNanos()
        if (start < requested - 1_000_000_000L || start > now) start = requested + 60_000_000L   // unusable clock
        val end = start + (exp?.time ?: 0) + (exp?.skew ?: 0)
        val rot = if (tracker.available) tracker.at((start + end) / 2) else null
        val blur = tracker.maxRate(start, start + (exp?.time ?: 0)) * (exp?.time ?: 0) * 1e-9
        val blurry = blur > MAX_BLUR
        if (blurry && automatic && retries < 2) {
            retries++
            main.execute { warn("Blurred – hold still, taking it again"); done() }
            return
        }
        retries = 0
        val buf = img.planes[0].buffer
        val bytes = ByteArray(buf.remaining()).also { buf.get(it) }
        val degrees = img.imageInfo.rotationDegrees
        val name = "%03d.jpg".format((sphere.photos.maxOfOrNull { it.file.substringBefore('.').toIntOrNull() ?: 0 } ?: -1) + 1)
        val file = File(store.photoDir(sphere.id), name)
        file.writeBytes(bytes)
        val orientation = when (degrees) {
            90 -> ExifInterface.ORIENTATION_ROTATE_90
            180 -> ExifInterface.ORIENTATION_ROTATE_180
            270 -> ExifInterface.ORIENTATION_ROTATE_270
            else -> ExifInterface.ORIENTATION_NORMAL
        }
        val exif = ExifInterface(file)
        if (exif.getAttributeInt(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL) != orientation) {
            exif.setAttribute(ExifInterface.TAG_ORIENTATION, orientation.toString())
            exif.saveAttributes()
        }
        file.sync()
        val small = thumb(file)
        main.execute {
            if (!released || store.get(sphere.id) != null) {
                val target = if (rot != null && anchor != null) targets.indices.filter { !isDone(it) }
                    .minByOrNull { angleTo(rot, targets[it]) }?.takeIf { angleTo(rot, targets[it]) < TOLERANCE * 2.5 } ?: -1
                    else if (targets.isNotEmpty() && rot != null && abs(rot.elevation) < TOLERANCE * 2.5) 0 else -1
                val photo = Photo(name, focal35, rot?.toList(), target)
                var heading: Double? = null
                if (anchor == null && rot != null) {
                    anchor = rot.azimuth
                    heading = tracker.headingOffset()?.let { (Math.toDegrees(it) + 360) % 360 }
                }
                sphere = store.update(sphere.id) {
                    it.copy(photos = it.photos + photo, anchor = it.anchor ?: anchor?.let(Math::toDegrees), heading = it.heading ?: heading)
                } ?: sphere
                if (rot != null) {
                    placed = placed + PlacedPhoto(photo, rot, focal35, small)
                    coverage.add(rot, focal35)
                }
                if (sphere.photos.size == 1) lockCamera()
                if (blurry) warn("This photo may be blurred – undo it to take it again")
            }
            done()
        }
    }

    /** Small upright copy for the live view. */
    private fun thumb(file: File): Bitmap? {
        val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.path, o)
        if (o.outWidth <= 0) return null
        var sample = 1
        while (maxOf(o.outWidth, o.outHeight) / (sample * 2) >= 360) sample *= 2
        val b = BitmapFactory.decodeFile(file.path, BitmapFactory.Options().apply { inSampleSize = sample }) ?: return null
        val deg = runCatching { ExifInterface(file).rotationDegrees }.getOrDefault(0)
        return if (deg == 0) b else Bitmap.createBitmap(b, 0, 0, b.width, b.height, Matrix().apply { postRotate(deg.toFloat()) }, true)
    }

    /** Removes the last photo. */
    fun undo() {
        if (busy || sphere.photos.isEmpty()) return
        val last = sphere.photos.last()
        placed.lastOrNull { it.photo.file == last.file }?.let {
            coverage.remove(it.rot, it.focal35)
            placed = placed - it
        }
        store.photoFile(sphere, last).delete()
        sphere = store.update(sphere.id) { it.copy(photos = it.photos.dropLast(1), anchor = if (it.photos.size <= 1) null else it.anchor,
            heading = if (it.photos.size <= 1) null else it.heading) } ?: sphere
        if (sphere.photos.isEmpty()) {
            anchor = null
            needAlign = false
            unlockCamera()
        }
        lastShot = SystemClock.elapsedRealtime() + 1500     // time to move away before the same point is taken again
        steadySince = 0
    }

    companion object {
        val TOLERANCE = Math.toRadians(2.6)
        const val STEADY_RATE = 0.07             // rad/s
        const val HOLD_MS = 450L
        val MAX_BLUR = Math.toRadians(0.14)      // rotation during the exposure
    }
}
