package com.finnfreitag.spherescan.viewer

import android.annotation.SuppressLint
import android.content.Context
import android.opengl.GLSurfaceView
import android.view.Choreographer
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.finnfreitag.spherescan.capture.OrientationTracker
import com.finnfreitag.spherescan.capture.Rot
import java.io.File
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.tan

/** Interactive view of a panorama: drag, fling, pinch, double tap, or turning the phone. */
@SuppressLint("ViewConstructor", "ClickableViewAccessibility")
class SphereView(context: Context, private val pack: TilePack) : GLSurfaceView(context), Choreographer.FrameCallback {
    val camera = ViewCamera()
    private val sphereRenderer = SphereRenderer(pack, camera) { requestRender() }
    private val whole = pack.width == pack.fullWidth
    private val azRange = ((pack.left + pack.width / 2.0) / pack.fullWidth - 0.5) * 360 to pack.width * 180.0 / pack.fullWidth   // middle, half
    private val elMax = 90 - 180.0 * pack.top / pack.fullHeight
    private val elMin = 90 - 180.0 * (pack.top + pack.height) / pack.fullHeight
    private var vx = 0.0     // degrees per second
    private var vy = 0.0
    private var last = 0L
    private var ticking = false
    private var tracker: OrientationTracker? = null
    private var touched = false

    /** Slow turning until the first touch. */
    var autoRotate = false
        set(v) { field = v; tick() }
    var onTap: (() -> Unit)? = null

    /** The view follows the phone. */
    var followPhone = false
        set(v) {
            if (field == v) return
            field = v
            if (v) {
                autoRotate = false
                tracker = OrientationTracker(context).also { it.start() }
                started = false
            } else {
                tracker?.stop()
                tracker = null
                camera.device?.let { d ->
                    camera.yaw = Math.toDegrees(Math.atan2(d[2][0], d[2][1]))
                    camera.pitch = Math.toDegrees(Math.asin(d[2][2].coerceIn(-1.0, 1.0)))
                }
                camera.device = null
            }
            tick()
        }
    private var started = false

    init {
        setEGLContextClientVersion(3)
        preserveEGLContextOnPause = true
        setRenderer(sphereRenderer)
        renderMode = RENDERMODE_WHEN_DIRTY
        home()
    }

    fun home() {
        camera.yaw = if (whole) 0.0 else azRange.first
        camera.pitch = if (elMin <= 0 && elMax >= 0) 0.0 else (elMin + elMax) / 2
        camera.fov = 90.0
        clamp()
        requestRender()
    }

    fun setPlanet(on: Boolean) {
        if (camera.planet == on) return
        followPhone = false
        autoRotate = false
        camera.planet = on
        if (on) { camera.pitch = -90.0; camera.fov = 290.0 } else home()
        clamp()
        requestRender()
    }

    private fun clamp() {
        camera.yaw = Math.toDegrees(Rot.wrap(Math.toRadians(camera.yaw)))
        val longest = pack.fullWidth / 360.0       // picture pixels per degree
        // stop zooming where one picture pixel covers four screen pixels
        val minFov = (maxOf(width, height, 1) / longest / 4).coerceIn(4.0, 60.0)
        camera.fov = if (camera.planet) camera.fov.coerceIn(120.0, 325.0) else camera.fov.coerceIn(minFov, 125.0)
        camera.pitch = camera.pitch.coerceIn(-90.0, 90.0)
        if (!whole && !camera.planet) {
            // a part of a sphere: at most a small piece of the view lies outside the picture
            val t = tan(Math.toRadians(camera.fov / 2)) / maxOf(width, height, 1)
            val h = 0.8 * Math.toDegrees(Math.atan(t * width))
            val v = 0.8 * Math.toDegrees(Math.atan(t * height))
            val az = (azRange.second - h).coerceAtLeast(0.0)
            camera.yaw = camera.yaw.coerceIn(azRange.first - az, azRange.first + az)
            // a picture that reaches a pole has no edge there
            val lo = if (elMin <= -89.9) -90.0 else elMin + v
            val hi = if (elMax >= 89.9) 90.0 else elMax - v
            camera.pitch = if (lo > hi) (elMin + elMax) / 2 else camera.pitch.coerceIn(lo, hi)
        }
    }

    private val gestures = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onDown(e: MotionEvent): Boolean { vx = 0.0; vy = 0.0; return true }
        override fun onScroll(e1: MotionEvent?, e2: MotionEvent, dx: Float, dy: Float): Boolean {
            turn(dx * perPixel(), -dy * perPixel())
            return true
        }
        override fun onFling(e1: MotionEvent?, e2: MotionEvent, x: Float, y: Float): Boolean {
            if (followPhone) return true
            vx = -x * perPixel()
            vy = y * perPixel()
            tick()
            return true
        }
        override fun onSingleTapConfirmed(e: MotionEvent): Boolean { onTap?.invoke(); return true }
        override fun onDoubleTap(e: MotionEvent): Boolean {
            camera.fov = if (camera.planet) 290.0 else if (camera.fov > 50) 40.0 else 90.0
            clamp()
            requestRender()
            return true
        }
    })
    private val pinch = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
        override fun onScale(d: ScaleGestureDetector): Boolean {
            val div = if (camera.planet) 4 else 2
            camera.fov = Math.toDegrees(Math.atan(tan(Math.toRadians(camera.fov / div)) / d.scaleFactor)) * div
            clamp()
            requestRender()
            return true
        }
    })

    /** Degrees per screen pixel in the middle of the view. */
    private fun perPixel(): Double {
        val long = maxOf(width, height, 1)
        val half = Math.toRadians(camera.fov) / (if (camera.planet) 4 else 2)
        return Math.toDegrees(tan(half) * 2 / long) * (if (camera.planet) 2 else 1)
    }

    private fun turn(dx: Double, dy: Double) {
        if (followPhone) {
            tracker?.let { it.yawOffset += Math.toRadians(dx) }
            return
        }
        // near the poles the same movement of the finger turns farther
        camera.yaw += if (camera.planet) dx else dx / Math.cos(Math.toRadians(camera.pitch.coerceIn(-75.0, 75.0)))
        camera.pitch += dy
        clamp()
        requestRender()
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (e.actionMasked == MotionEvent.ACTION_DOWN) {
            touched = true
            autoRotate = false
            parent?.requestDisallowInterceptTouchEvent(true)
        }
        pinch.onTouchEvent(e)
        if (!pinch.isInProgress) gestures.onTouchEvent(e)
        return true
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        clamp()
        requestRender()
    }

    private fun tick() {
        if (ticking || !isAttachedToWindow) return
        ticking = true
        last = 0
        Choreographer.getInstance().postFrameCallback(this)
    }

    override fun doFrame(t: Long) {
        ticking = false
        if (!isAttachedToWindow) return
        val dt = if (last == 0L) 0.016 else ((t - last) * 1e-9).coerceIn(0.0, 0.1)
        last = t
        var more = false
        val tr = tracker
        if (tr != null) {
            tr.latest()?.let { r ->
                if (!started) {        // continue where the view was
                    tr.yawOffset += Rot.wrap(Math.toRadians(camera.yaw) - r.azimuth)
                    started = true
                } else {
                    camera.device = arrayOf(r.right, DoubleArray(3) { -r.down[it] }, r.forward)
                    requestRender()
                }
            }
            more = true
        } else {
            if (autoRotate) {
                camera.yaw += 4 * dt
                if (!whole) autoRotate = false
                more = autoRotate
                clamp()
                requestRender()
            }
            if (abs(vx) > 0.5 || abs(vy) > 0.5) {
                turn(vx * dt, vy * dt)
                val k = exp(-3.2 * dt)
                vx *= k
                vy *= k
                more = true
            }
        }
        if (more) {
            ticking = true
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        tick()
    }

    override fun onPause() {
        tracker?.stop()
        super.onPause()
    }

    override fun onResume() {
        super.onResume()
        tracker?.let { started = false; it.start() }
        tick()
    }

    fun release() {
        followPhone = false
        autoRotate = false
        sphereRenderer.close()
    }
}

/** [SphereView] in Compose. [key] changes when the file has been written again. */
@Composable
fun Sphere360(file: File, key: Any?, modifier: Modifier = Modifier, setup: (SphereView) -> Unit = {}) {
    val context = LocalContext.current
    val owner = LocalLifecycleOwner.current
    val view = remember(file, key) { runCatching { SphereView(context, TilePack(file)) }.getOrNull() } ?: return
    DisposableEffect(view) {
        setup(view)
        val o = LifecycleEventObserver { _, e ->
            if (e == Lifecycle.Event.ON_PAUSE) view.onPause()
            if (e == Lifecycle.Event.ON_RESUME) view.onResume()
        }
        owner.lifecycle.addObserver(o)
        onDispose {
            owner.lifecycle.removeObserver(o)
            view.release()
        }
    }
    androidx.compose.runtime.key(view) { AndroidView({ view }, modifier) }
}
