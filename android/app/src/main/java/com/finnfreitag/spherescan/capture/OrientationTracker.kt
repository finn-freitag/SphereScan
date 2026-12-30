package com.finnfreitag.spherescan.capture

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import kotlin.math.max
import kotlin.math.sqrt

/**
 * Orientation of the back camera from the motion sensors, with a history of the
 * last seconds so that photos get the orientation at the moment of exposure.
 */
class OrientationTracker(context: Context) : SensorEventListener {
    private class Sample(val t: Long, val rot: Rot)

    private val sm = context.getSystemService(Context.SENSOR_SERVICE) as SensorManager
    // the game rotation vector ignores the compass, which is easily disturbed indoors
    private val rotation: Sensor? = sm.getDefaultSensor(Sensor.TYPE_GAME_ROTATION_VECTOR)
        ?: sm.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR) ?: sm.getDefaultSensor(Sensor.TYPE_GEOMAGNETIC_ROTATION_VECTOR)
    private val gyro: Sensor? = sm.getDefaultSensor(Sensor.TYPE_GYROSCOPE)
    private val compass: Sensor? = sm.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR)
    private var thread: HandlerThread? = null
    private val history = ArrayDeque<Sample>()
    private val rates = ArrayDeque<Pair<Long, Double>>()   // angular speed, rad/s
    @Volatile private var compassRot: Rot? = null

    /** Added to every azimuth (to continue a sphere after the sensor started with a new zero direction). */
    @Volatile var yawOffset = 0.0

    val available get() = rotation != null

    fun start() {
        if (thread != null) return
        val t = HandlerThread("orientation").apply { start() }
        thread = t
        val h = Handler(t.looper)
        rotation?.let { sm.registerListener(this, it, 5000, h) }
        gyro?.let { sm.registerListener(this, it, 5000, h) }
        if (compass != null && compass !== rotation) sm.registerListener(this, compass, 60_000, h)
    }

    fun stop() {
        sm.unregisterListener(this)
        thread?.quitSafely()
        thread = null
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    override fun onSensorChanged(e: SensorEvent) {
        if (e.sensor.type == Sensor.TYPE_GYROSCOPE) {
            val r = sqrt((e.values[0] * e.values[0] + e.values[1] * e.values[1] + e.values[2] * e.values[2]).toDouble())
            addRate(e.timestamp, r)
            return
        }
        val q = FloatArray(4)
        SensorManager.getQuaternionFromVector(q, e.values)
        val rot = Rot.fromDevice(q)
        if (e.sensor.type == Sensor.TYPE_ROTATION_VECTOR) {
            // values[4]: estimated heading error in radians, -1 = unknown
            if (e.values.size < 5 || e.values[4] < 0.35f) compassRot = rot
        }
        if (e.sensor.type != rotation?.type) return
        synchronized(history) {
            val last = history.lastOrNull()
            if (last != null && e.timestamp <= last.t) return
            history.addLast(Sample(e.timestamp, rot))
            while (history.size > 1200) history.removeFirst()
            if (gyro == null && last != null) {
                val dt = (e.timestamp - last.t) * 1e-9
                if (dt > 1e-4) addRate(e.timestamp, last.rot.angleTo(rot) / dt)
            }
        }
    }

    private fun addRate(t: Long, r: Double) = synchronized(rates) {
        rates.addLast(Pair(t, r))
        while (rates.size > 1200) rates.removeFirst()
    }

    fun latest(): Rot? = synchronized(history) { history.lastOrNull()?.rot }?.let { Rot.yaw(yawOffset) * it }

    /** Orientation at a time in elapsedRealtimeNanos. */
    fun at(t: Long): Rot? = synchronized(history) {
        if (history.isEmpty()) return null
        var lo = 0
        var hi = history.size - 1
        if (t <= history[0].t) return@synchronized history[0].rot
        if (t >= history[hi].t) return@synchronized history[hi].rot
        while (hi - lo > 1) {
            val m = (lo + hi) / 2
            if (history[m].t <= t) lo = m else hi = m
        }
        val a = history[lo]
        val b = history[hi]
        Rot.slerp(a.rot, b.rot, (t - a.t).toDouble() / (b.t - a.t))
    }?.let { Rot.yaw(yawOffset) * it }

    /** Highest angular speed (rad/s) in a time span. */
    fun maxRate(from: Long, to: Long): Double = synchronized(rates) {
        var m = 0.0
        for ((t, r) in rates) if (t in from..to) m = max(m, r)
        m
    }

    fun recentRate(ms: Long = 250): Double {
        val now = SystemClock.elapsedRealtimeNanos()
        return maxRate(now - ms * 1_000_000, now)
    }

    /** Compass heading (radians) of azimuth 0, if the compass is reliable. */
    fun headingOffset(): Double? {
        val c = compassRot ?: return null
        val g = latest() ?: return null
        // the difference is only defined well when the camera does not look straight up or down
        if (kotlin.math.abs(g.elevation) > 1.1) return null
        return Rot.wrap(c.azimuth - g.azimuth)
    }
}
