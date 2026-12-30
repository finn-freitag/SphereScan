package com.finnfreitag.spherescan.capture

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.acos
import kotlin.math.asin
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * Rotations as unit quaternions (w, x, y, z), camera -> world.
 * World: x east, y north, z up. Camera: x right, y down, z forward (upright photo).
 * Directions on the sphere: azimuth = atan2(x, y) (clockwise), elevation = asin(z). Radians.
 */
class Rot(val w: Double, val x: Double, val y: Double, val z: Double) {
    // columns of the matrix: directions of the camera axes in the world
    val right = doubleArrayOf(1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y))
    val down = doubleArrayOf(2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x))
    val forward = doubleArrayOf(2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y))

    val azimuth get() = atan2(forward[0], forward[1])
    val elevation get() = asin(forward[2].coerceIn(-1.0, 1.0))

    /** Sideways tilt of the camera, 0 = upright. Meaningless when looking straight up or down. */
    val roll: Double get() {
        // horizontal direction to the right of the viewing direction
        val h = sqrt(forward[0] * forward[0] + forward[1] * forward[1])
        if (h < 1e-6) return 0.0
        val rx = forward[1] / h
        val ry = -forward[0] / h
        return atan2(-right[2], right[0] * rx + right[1] * ry)
    }

    operator fun times(o: Rot) = Rot(
        w * o.w - x * o.x - y * o.y - z * o.z, w * o.x + x * o.w + y * o.z - z * o.y,
        w * o.y - x * o.z + y * o.w + z * o.x, w * o.z + x * o.y - y * o.x + z * o.w,
    )

    /** World direction -> camera coordinates (x right, y down, z forward). */
    fun toCamera(d: DoubleArray, out: DoubleArray) {
        out[0] = right[0] * d[0] + right[1] * d[1] + right[2] * d[2]
        out[1] = down[0] * d[0] + down[1] * d[1] + down[2] * d[2]
        out[2] = forward[0] * d[0] + forward[1] * d[1] + forward[2] * d[2]
    }

    /** Camera coordinates -> world direction. */
    fun toWorld(cx: Double, cy: Double, cz: Double) = DoubleArray(3) { right[it] * cx + down[it] * cy + forward[it] * cz }

    fun angleTo(o: Rot): Double = 2 * acos(abs(w * o.w + x * o.x + y * o.y + z * o.z).coerceAtMost(1.0))

    fun toList() = listOf(w, x, y, z)

    companion object {
        fun of(q: List<Double>): Rot {
            val n = sqrt(q.sumOf { it * it }).takeIf { it > 0 } ?: 1.0
            return Rot(q[0] / n, q[1] / n, q[2] / n, q[3] / n)
        }

        /** Turns the world clockwise (seen from above) by [a]: adds [a] to every azimuth. */
        fun yaw(a: Double) = Rot(cos(a / 2), 0.0, 0.0, -sin(a / 2))

        /** Android device orientation (w, x, y, z; portrait) -> back camera. */
        fun fromDevice(q: FloatArray) = of(q.map { it.toDouble() }) * Rot(0.0, 1.0, 0.0, 0.0)

        fun slerp(a: Rot, b: Rot, t: Double): Rot {
            var d = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z
            val s = if (d < 0) -1.0 else 1.0
            d = abs(d)
            val (ka, kb) = if (d > 0.9995) Pair(1 - t, t) else {
                val th = acos(d)
                Pair(sin((1 - t) * th) / sin(th), sin(t * th) / sin(th))
            }
            return of(listOf(ka * a.w + s * kb * b.w, ka * a.x + s * kb * b.x, ka * a.y + s * kb * b.y, ka * a.z + s * kb * b.z))
        }

        fun direction(azimuth: Double, elevation: Double) =
            doubleArrayOf(sin(azimuth) * cos(elevation), cos(azimuth) * cos(elevation), sin(elevation))

        fun wrap(a: Double): Double {
            var r = a % (2 * PI)
            if (r > PI) r -= 2 * PI
            if (r <= -PI) r += 2 * PI
            return r
        }
    }
}
