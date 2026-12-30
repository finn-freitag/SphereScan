package com.finnfreitag.spherescan.capture

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.withSign

/** A guided point: the direction to look at. Azimuth is relative to the first photo. */
data class Target(val azimuth: Double, val elevation: Double)

/**
 * Directions that cover the whole sphere: a ring around the horizon, rings above
 * and below it, straight up and straight down. The first target is straight ahead.
 */
object CapturePlan {
    fun build(hfov: Double, vfov: Double, overlap: Double): List<Target> {
        val step = vfov * (1 - overlap)
        val rings = max(1, ceil((PI / 2 - vfov * 0.30) / step - 0.35).toInt())
        val out = ArrayList<Target>()
        for (r in listOf(0) + (1..rings).flatMap { listOf(it, -it) }) {
            val lat = r * step
            if (abs(lat) + vfov * 0.22 > PI / 2) {
                out += Target(0.0, (PI / 2).withSign(lat))
                continue
            }
            val n = max(3, ceil(2 * PI * cos(max(0.0, abs(lat) - vfov * 0.25)) / (hfov * (1 - overlap))).toInt())
            for (k in 0 until n) out += Target(Rot.wrap(2 * PI * k / n), lat)
        }
        if (out.none { abs(it.elevation) > 1.55 }) {
            out += Target(0.0, PI / 2)
            out += Target(0.0, -PI / 2)
        }
        return out
    }
}

/** Which part of the sphere has been photographed: test points spread evenly over the sphere. */
class CoverageMap {
    val points: Array<DoubleArray> = Array(COUNT) { k ->
        val z = 1 - 2 * (k + 0.5) / COUNT
        Rot.direction(k * PI * (3 - Math.sqrt(5.0)), Math.asin(z))
    }
    private val hits = IntArray(COUNT)
    val covered: Double get() = hits.count { it > 0 }.toDouble() / COUNT
    fun isCovered(k: Int) = hits[k] > 0

    private inline fun inView(r: Rot, focal35: Double, scale: Double, f: (Int) -> Unit) {
        val (h, v) = CameraSpecs.fovOf(focal35)
        val tx = Math.tan(h / 2) * scale
        val ty = Math.tan(v / 2) * scale
        val c = DoubleArray(3)
        for (k in 0 until COUNT) {
            r.toCamera(points[k], c)
            if (c[2] > 0 && abs(c[0]) < tx * c[2] && abs(c[1]) < ty * c[2]) f(k)
        }
    }

    fun add(r: Rot, focal35: Double) = inView(r, focal35, 1.0) { hits[it]++ }
    fun remove(r: Rot, focal35: Double) = inView(r, focal35, 1.0) { if (hits[it] > 0) hits[it]-- }

    /** Share of the current view that has been photographed already. */
    fun overlap(r: Rot, focal35: Double): Double {
        var n = 0
        var m = 0
        inView(r, focal35, 1.0) { n++; if (hits[it] > 0) m++ }
        return if (n == 0) 0.0 else m.toDouble() / n
    }

    companion object { const val COUNT = 3000 }
}
