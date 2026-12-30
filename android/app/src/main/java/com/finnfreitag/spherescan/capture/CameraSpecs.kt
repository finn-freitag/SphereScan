package com.finnfreitag.spherescan.capture

import android.content.Context
import android.graphics.ImageFormat
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.os.Build
import kotlin.math.abs
import kotlin.math.atan
import kotlin.math.hypot

/** Properties of the back camera: field of view for planning, clock for matching photos with sensor readings. */
data class CameraSpecs(
    val focal35: Double,             // of the main camera at 1x, 35 mm equivalent (diagonal)
    val minZoom: Double,
    val maxZoom: Double,
    val wideFocal35: Double,         // of the widest lens behind the same logical camera, 0 = unknown
    val realtimeClock: Boolean,      // image timestamps are in elapsedRealtime (else in System.nanoTime)
) {
    data class Lens(val zoom: Double, val name: String, val hint: String)

    /** The lenses worth offering for a sphere. */
    val lenses: List<Lens> get() = buildList {
        if (minZoom < 0.9) add(Lens(minZoom, "Ultra-wide", "Fastest, few photos"))
        add(Lens(1.0, "Standard", "Best balance"))
        if (maxZoom >= 2) add(Lens(2.0, "Detailed", "Many photos, highest resolution"))
    }

    fun focal35At(zoom: Double): Double {
        val f = focal35 * zoom
        return if (zoom < 0.9 && zoom <= minZoom + 1e-3 && wideFocal35 > 0 && abs(wideFocal35 / f - 1) < 0.2) wideFocal35 else f
    }

    /** Field of view of an upright 3:4 photo (horizontal, vertical), radians. */
    fun fov(zoom: Double): Pair<Double, Double> = fovOf(focal35At(zoom))

    companion object {
        private const val DIAG = 43.2666

        fun fovOf(focal35: Double) = Pair(2 * atan(0.6 * DIAG / 2 / focal35), 2 * atan(0.8 * DIAG / 2 / focal35))

        private fun focal35(ch: CameraCharacteristics): Double {
            val focal = ch.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull()?.toDouble() ?: return 0.0
            val phys = ch.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE) ?: return 0.0
            var w = phys.width.toDouble()
            var h = phys.height.toDouble()
            if (w <= 0 || h <= 0 || focal <= 0) return 0.0
            val active = ch.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
            val pixels = ch.get(CameraCharacteristics.SENSOR_INFO_PIXEL_ARRAY_SIZE)
            if (active != null && pixels != null && pixels.width > 0 && pixels.height > 0) {
                w *= active.width().toDouble() / pixels.width
                h *= active.height().toDouble() / pixels.height
            }
            // the photos are 4:3, cut out of the middle
            if (w / h > 4.0 / 3.0) w = h * 4.0 / 3.0 else h = w * 3.0 / 4.0
            return focal * DIAG / hypot(w, h)
        }

        fun query(context: Context): CameraSpecs {
            val fallback = CameraSpecs(26.0, 1.0, 1.0, 0.0, true)
            return try {
                val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
                // the same choice as CameraX's default back camera
                val id = cm.cameraIdList.firstOrNull {
                    val c = cm.getCameraCharacteristics(it)
                    c.get(CameraCharacteristics.LENS_FACING) == CameraCharacteristics.LENS_FACING_BACK &&
                        c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)?.isOutputSupportedFor(ImageFormat.JPEG) == true
                } ?: return fallback
                val ch = cm.getCameraCharacteristics(id)
                // main cameras have 22 to 32 mm; anything far off is wrong data and would leave gaps between the photos
                val f = focal35(ch).takeIf { it in 18.0..45.0 } ?: 26.0
                val range = if (Build.VERSION.SDK_INT >= 30) ch.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) else null
                val wide = ch.physicalCameraIds.mapNotNull { p -> runCatching { focal35(cm.getCameraCharacteristics(p)) }.getOrNull() }
                    .filter { it > 0 }.minOrNull() ?: 0.0
                CameraSpecs(
                    focal35 = f,
                    minZoom = range?.lower?.toDouble() ?: 1.0,
                    maxZoom = range?.upper?.toDouble() ?: ch.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM)?.toDouble() ?: 1.0,
                    wideFocal35 = wide.takeIf { it < f * 0.9 } ?: 0.0,
                    realtimeClock = ch.get(CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE) ==
                        CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME,
                )
            } catch (e: Exception) { fallback }
        }
    }
}
