package com.finnfreitag.spherescan.viewer

import android.graphics.Bitmap
import android.opengl.GLES30
import android.opengl.GLSurfaceView
import android.opengl.GLUtils
import android.util.Log
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10
import kotlin.math.PI
import kotlin.math.acos
import kotlin.math.atan
import kotlin.math.hypot
import kotlin.math.min
import kotlin.math.tan

/**
 * Draws the tiles of a panorama on the inside of a sphere. Only tiles in view are
 * loaded, at the resolution the screen needs, so size of the panorama does not matter.
 */
class SphereRenderer(private val pack: TilePack, private val camera: ViewCamera, private val requestRender: () -> Unit) : GLSurfaceView.Renderer {
    private var program = 0
    private var grid = 0
    private var gridIndices = 0
    private var indexCount = 0
    private val uniforms = HashMap<String, Int>()
    private var width = 1
    private var height = 1

    private val textures = LinkedHashMap<Int, Int>(64, 0.75f, true)       // tile -> texture, least recently used first
    private val loaded = ConcurrentLinkedQueue<Pair<TilePack.Tile, Bitmap>>()
    private val pending: MutableSet<Int> = ConcurrentHashMap.newKeySet()
    @Volatile private var wanted: Set<Int> = emptySet()
    private val loader = Executors.newFixedThreadPool(2)
    private val coarse = pack.levels.lastIndex
    @Volatile private var closed = false

    fun close() {
        closed = true
        loader.shutdownNow()
        // a tile may still be read right now
        Thread {
            loader.awaitTermination(5, java.util.concurrent.TimeUnit.SECONDS)
            pack.close()
        }.start()
    }

    override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
        textures.clear()      // a new context has lost everything
        pending.clear()
        loaded.clear()
        uniforms.clear()
        program = GLES30.glCreateProgram()
        for ((type, src) in listOf(GLES30.GL_VERTEX_SHADER to VERTEX, GLES30.GL_FRAGMENT_SHADER to FRAGMENT)) {
            val s = GLES30.glCreateShader(type)
            GLES30.glShaderSource(s, src)
            GLES30.glCompileShader(s)
            GLES30.glAttachShader(program, s)
        }
        GLES30.glBindAttribLocation(program, 0, "a")
        GLES30.glLinkProgram(program)
        val ok = IntArray(1)
        GLES30.glGetProgramiv(program, GLES30.GL_LINK_STATUS, ok, 0)
        if (ok[0] == 0) {
            Log.e("SphereScan", "shader: " + GLES30.glGetProgramInfoLog(program))
            program = 0
            return
        }
        for (u in listOf("rect", "tile", "view", "scale", "planet", "tex")) uniforms[u] = GLES30.glGetUniformLocation(program, u)

        val n = GRID
        val v = ByteBuffer.allocateDirect((n + 1) * (n + 1) * 8).order(ByteOrder.nativeOrder()).asFloatBuffer()
        for (y in 0..n) for (x in 0..n) { v.put(x / n.toFloat()); v.put(y / n.toFloat()) }
        v.rewind()
        val i = ByteBuffer.allocateDirect(n * n * 12).order(ByteOrder.nativeOrder()).asShortBuffer()
        for (y in 0 until n) for (x in 0 until n) {
            val a = y * (n + 1) + x
            for (k in intArrayOf(a, a + 1, a + n + 1, a + 1, a + n + 2, a + n + 1)) i.put(k.toShort())
        }
        i.rewind()
        indexCount = n * n * 6
        val b = IntArray(2)
        GLES30.glGenBuffers(2, b, 0)
        grid = b[0]
        gridIndices = b[1]
        GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, grid)
        GLES30.glBufferData(GLES30.GL_ARRAY_BUFFER, (n + 1) * (n + 1) * 8, v, GLES30.GL_STATIC_DRAW)
        GLES30.glBindBuffer(GLES30.GL_ELEMENT_ARRAY_BUFFER, gridIndices)
        GLES30.glBufferData(GLES30.GL_ELEMENT_ARRAY_BUFFER, n * n * 12, i, GLES30.GL_STATIC_DRAW)
        GLES30.glDisable(GLES30.GL_DEPTH_TEST)
        GLES30.glDisable(GLES30.GL_CULL_FACE)
        GLES30.glClearColor(0f, 0f, 0f, 1f)      // like areas without photos
    }

    override fun onSurfaceChanged(gl: GL10?, w: Int, h: Int) {
        width = w.coerceAtLeast(1)
        height = h.coerceAtLeast(1)
        GLES30.glViewport(0, 0, width, height)
    }

    override fun onDrawFrame(gl: GL10?) {
        GLES30.glClear(GLES30.GL_COLOR_BUFFER_BIT)
        if (program == 0) return
        val v = camera.snapshot(width, height)
        // finished tiles become textures, a few per frame to keep it smooth
        for (k in 0 until 6) {
            val (t, bmp) = loaded.poll() ?: break
            val id = IntArray(1)
            GLES30.glGenTextures(1, id, 0)
            GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, id[0])
            for ((p, q) in listOf(GLES30.GL_TEXTURE_MIN_FILTER to GLES30.GL_LINEAR, GLES30.GL_TEXTURE_MAG_FILTER to GLES30.GL_LINEAR,
                GLES30.GL_TEXTURE_WRAP_S to GLES30.GL_CLAMP_TO_EDGE, GLES30.GL_TEXTURE_WRAP_T to GLES30.GL_CLAMP_TO_EDGE))
                GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, p, q)
            GLUtils.texImage2D(GLES30.GL_TEXTURE_2D, 0, bmp, 0)
            bmp.recycle()
            textures.put(t.index, id[0])?.let { GLES30.glDeleteTextures(1, intArrayOf(it), 0) }
            pending -= t.index
        }
        if (loaded.isNotEmpty()) requestRender()

        // finest level needed: about one picture pixel per screen pixel in the middle
        val density = v.scaleX * width / 2       // screen pixels per radian
        var level = 0
        while (level < coarse && pack.levels[level + 1].width.toDouble() / pack.width * pack.fullWidth / (2 * PI) >= density * 0.8) ++level
        val reach = v.reach()
        fun visible(t: TilePack.Tile): Boolean {
            val d = v.forwardOnPano
            return acos((t.center[0] * d[0] + t.center[1] * d[1] + t.center[2] * d[2]).coerceIn(-1.0, 1.0)) < t.radius + reach
        }
        val need = ArrayList<TilePack.Tile>()
        need += pack.tilesOf(coarse)             // always complete: the background while details are loading
        if (level != coarse) need += pack.tilesOf(level).filter { visible(it) }
        wanted = need.mapTo(HashSet()) { it.index }
        for (t in need) if (t.index !in textures && pending.add(t.index)) load(t)

        GLES30.glUseProgram(program)
        GLES30.glBindBuffer(GLES30.GL_ARRAY_BUFFER, grid)
        GLES30.glBindBuffer(GLES30.GL_ELEMENT_ARRAY_BUFFER, gridIndices)
        GLES30.glEnableVertexAttribArray(0)
        GLES30.glVertexAttribPointer(0, 2, GLES30.GL_FLOAT, false, 0, 0)
        GLES30.glUniformMatrix3fv(uniforms["view"]!!, 1, true, v.matrix, 0)
        GLES30.glUniform2f(uniforms["scale"]!!, v.scaleX.toFloat(), v.scaleY.toFloat())
        GLES30.glUniform1i(uniforms["planet"]!!, if (v.planet) 1 else 0)
        GLES30.glActiveTexture(GLES30.GL_TEXTURE0)
        GLES30.glUniform1i(uniforms["tex"]!!, 0)
        // from coarse to fine: what is not loaded yet shows the coarser picture
        val list = textures.keys.toList().map { pack.tiles[it] }.filter { it.level >= level && (it.level == coarse || visible(it)) }.sortedByDescending { it.level }
        for (t in list) draw(t)
        val limit = wanted.size + 48
        val it = textures.entries.iterator()
        while (textures.size > limit && it.hasNext()) {
            val e = it.next()
            if (e.key in wanted) continue
            GLES30.glDeleteTextures(1, intArrayOf(e.value), 0)
            it.remove()
        }
    }

    private fun load(t: TilePack.Tile) {
        try {
            loader.execute {
                val bmp = if (closed || t.index !in wanted) null else runCatching { pack.decode(t) }.getOrNull()
                if (bmp == null) pending -= t.index else {
                    loaded += Pair(t, bmp)
                    requestRender()
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun draw(t: TilePack.Tile) {
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, textures[t.index] ?: return)
        GLES30.glUniform4f(uniforms["rect"]!!, t.az0.toFloat(), t.az1.toFloat(), t.el0.toFloat(), t.el1.toFloat())
        GLES30.glUniform2f(uniforms["tile"]!!, t.w.toFloat(), t.h.toFloat())
        GLES30.glDrawElements(GLES30.GL_TRIANGLES, indexCount, GLES30.GL_UNSIGNED_SHORT, 0)
    }

    private companion object {
        const val GRID = 32

        const val VERTEX = """#version 300 es
precision highp float;
precision highp int;
in vec2 a;
uniform vec4 rect;      // azimuth from, to, elevation of the upper and the lower edge
uniform mat3 view;      // direction in the panorama -> eye (x right, y up, z forward)
uniform vec2 scale;
uniform int planet;
out vec3 dir;           // direction, azimuth relative to the middle of the tile
out float ahead;
void main() {
    // slightly larger than the tile, the fragment shader cuts exactly
    vec2 g = (a - 0.5) * 1.04 + 0.5;
    float az = mix(rect.x, rect.y, g.x), el = clamp(mix(rect.z, rect.w, g.y), -1.5707963, 1.5707963);
    float rel = az - 0.5 * (rect.x + rect.y);
    dir = vec3(sin(rel) * cos(el), cos(rel) * cos(el), sin(el));
    vec3 e = view * vec3(sin(az) * cos(el), cos(az) * cos(el), sin(el));
    ahead = e.z;
    if (planet == 1) gl_Position = vec4(e.xy * scale / max(1.0 + e.z, 1e-3), 0.0, 1.0);
    else gl_Position = vec4(e.xy * scale, 0.0, e.z);
}
"""

        const val FRAGMENT = """#version 300 es
precision highp float;
precision highp int;
in vec3 dir;
in float ahead;
uniform vec4 rect;
uniform vec2 tile;
uniform int planet;
uniform sampler2D tex;
out vec4 color;
void main() {
    if (planet == 1 && ahead < -0.93) discard;    // around the point opposite to the centre
    float rel = atan(dir.x, dir.y), el = atan(dir.z, length(dir.xy));
    vec2 p = vec2(rel / (rect.y - rect.x) + 0.5, (rect.z - el) / (rect.z - rect.w)) * tile;
    if (p.x < -0.5 || p.y < -0.5 || p.x > tile.x + 0.5 || p.y > tile.y + 0.5) discard;
    color = vec4(texture(tex, (p + 1.0) / (tile + 2.0)).rgb, 1.0);
}
"""
    }
}

/** What the viewer looks at. Changed on the main thread, read by the renderer. */
class ViewCamera {
    /** Degrees. fov: along the longer screen side. */
    @Volatile var yaw = 0.0
    @Volatile var pitch = 0.0
    @Volatile var fov = 90.0
    @Volatile var planet = false
    /** Change of the horizon compared with the saved panorama (preview while straightening), row major, new -> saved. */
    @Volatile var level: DoubleArray? = null
    /** Orientation of the phone (camera right, up, forward), replaces yaw and pitch. */
    @Volatile var device: Array<DoubleArray>? = null

    class Snapshot(val matrix: FloatArray, val scaleX: Double, val scaleY: Double, val planet: Boolean, val forwardOnPano: DoubleArray) {
        /** Angle from the middle to the corners of the screen. */
        fun reach(): Double = hypot(1 / scaleX, 1 / scaleY).let { if (planet) min(PI, 2 * atan(it)) else atan(it) }
    }

    /** Horizontal field of view for a screen of the given size, degrees. */
    fun horizontalFov(w: Int, h: Int): Double {
        val long = maxOf(w, h).toDouble()
        val half = Math.toRadians(fov) / (if (planet) 4 else 2)
        return Math.toDegrees(atan(tan(half) * w / long)) * (if (planet) 4 else 2)
    }

    fun axes(): Array<DoubleArray> {
        device?.let { return it }
        val y = Math.toRadians(yaw)
        val p = Math.toRadians(pitch)
        val f = TilePack.direction(y, p)
        val r = doubleArrayOf(Math.cos(y), -Math.sin(y), 0.0)
        val u = doubleArrayOf(r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0])
        return arrayOf(r, u, f)
    }

    fun snapshot(w: Int, h: Int): Snapshot {
        val planet = planet
        val half = Math.toRadians(horizontalFov(w, h)) / (if (planet) 4 else 2)
        val sx = 1 / tan(half)
        val b = axes()
        val m = level
        // eye = B d', d = M d'  =>  eye = B Mt d
        val rows = if (m == null) b else Array(3) { i -> DoubleArray(3) { j -> (0..2).sumOf { k -> b[i][k] * m[3 * j + k] } } }
        return Snapshot(FloatArray(9) { rows[it / 3][it % 3].toFloat() }, sx, sx * w / h, planet, rows[2])
    }

    companion object {
        /** Panorama (yaw, pitch, roll as in the core's render options) -> world, row major. */
        private fun toWorld(yaw: Double, pitch: Double, roll: Double): DoubleArray {
            val y = Math.toRadians(-yaw)
            val p = Math.toRadians(pitch)
            val r = Math.toRadians(roll)
            val rz = doubleArrayOf(Math.cos(y), -Math.sin(y), 0.0, Math.sin(y), Math.cos(y), 0.0, 0.0, 0.0, 1.0)
            val rx = doubleArrayOf(1.0, 0.0, 0.0, 0.0, Math.cos(p), -Math.sin(p), 0.0, Math.sin(p), Math.cos(p))
            val ry = doubleArrayOf(Math.cos(r), 0.0, Math.sin(r), 0.0, 1.0, 0.0, -Math.sin(r), 0.0, Math.cos(r))
            return mul(mul(rz, rx), ry)
        }

        private fun mul(a: DoubleArray, b: DoubleArray) = DoubleArray(9) { i -> (0..2).sumOf { a[i / 3 * 3 + it] * b[3 * it + i % 3] } }

        /** new panorama direction -> direction in the saved one, for another pitch and roll. */
        fun relevel(yaw: Double, oldPitch: Double, oldRoll: Double, pitch: Double, roll: Double): DoubleArray {
            val o = toWorld(yaw, oldPitch, oldRoll)
            val t = DoubleArray(9) { o[3 * (it % 3) + it / 3] }
            return mul(t, toWorld(yaw, pitch, roll))
        }
    }
}
