package com.finnfreitag.spherescan.viewer

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.io.Closeable
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.PI
import kotlin.math.acos
import kotlin.math.max
import kotlin.math.min

/** Reads the tile pyramid written by the core (format: core/src/image.cpp). */
class TilePack(file: File) : Closeable {
    class Level(val width: Int, val height: Int, val cols: Int, val rows: Int, val first: Int)

    /** One tile and its place on the sphere (radians, azimuth clockwise, elevation up). */
    class Tile(val index: Int, val level: Int, val w: Int, val h: Int, val az0: Double, val az1: Double, val el0: Double, val el1: Double) {
        val center = direction((az0 + az1) / 2, (el0 + el1) / 2)
        /** Angle from the centre to the farthest point. */
        val radius: Double = run {
            var m = 0.0
            for (i in 0..4) for (j in 0..4) {
                val d = direction(az0 + (az1 - az0) * i / 4, el0 + (el1 - el0) * j / 4)
                m = max(m, acos((d[0] * center[0] + d[1] * center[1] + d[2] * center[2]).coerceIn(-1.0, 1.0)))
            }
            min(PI, m * 1.05 + 0.01)
        }
    }

    private val raf = RandomAccessFile(file, "r")
    val width: Int
    val height: Int
    val fullWidth: Int
    val fullHeight: Int
    val left: Int
    val top: Int
    val levels: List<Level>
    val tiles: List<Tile>
    private val offsets: LongArray
    private val lengths: IntArray

    init {
        try {
            val head = read(0, 40)
            if (head.int != 0x54485053 || head.int != 1) throw IOException("not a tile file")   // "SPHT"
            width = head.int; height = head.int
            fullWidth = head.int; fullHeight = head.int
            left = head.int; top = head.int
            val size = head.int
            val n = head.int
            if (width <= 0 || height <= 0 || fullWidth < width || fullHeight < height || size <= 0 || n !in 1..20) throw IOException("damaged tile file")
            val lv = read(40, 16 * n)
            var first = 0
            levels = List(n) {
                Level(lv.int, lv.int, lv.int, lv.int, first).also { l ->
                    if (l.width <= 0 || l.height <= 0 || l.cols !in 1..4096 || l.rows !in 1..4096) throw IOException("damaged tile file")
                    first += l.cols * l.rows
                }
            }
            val table = read(40L + 16 * n, 12 * first)
            offsets = LongArray(first)
            lengths = IntArray(first)
            for (k in 0 until first) { offsets[k] = table.long; lengths[k] = table.int }
            val out = ArrayList<Tile>(first)
            for ((l, v) in levels.withIndex()) for (r in 0 until v.rows) for (c in 0 until v.cols) {
                val w = min(size, v.width - c * size)
                val h = min(size, v.height - r * size)
                fun az(x: Int) = ((x.toDouble() / v.width * width + left) / fullWidth - 0.5) * 2 * PI
                fun el(y: Int) = (0.5 - (y.toDouble() / v.height * height + top) / fullHeight) * PI
                out += Tile(out.size, l, w, h, az(c * size), az(c * size + w), el(r * size), el(r * size + h))
            }
            tiles = out
        } catch (e: Exception) {
            raf.close()
            throw e
        }
    }

    private fun read(pos: Long, n: Int): ByteBuffer {
        val b = ByteArray(n)
        synchronized(raf) {
            raf.seek(pos)
            raf.readFully(b)
        }
        return ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
    }

    fun tilesOf(level: Int): List<Tile> = levels[level].let { tiles.subList(it.first, it.first + it.cols * it.rows) }

    fun decode(t: Tile): Bitmap? {
        val b = read(offsets[t.index], lengths[t.index]).array()
        return BitmapFactory.decodeByteArray(b, 0, b.size)
    }

    override fun close() = synchronized(raf) { raf.close() }

    companion object {
        fun direction(az: Double, el: Double) =
            doubleArrayOf(Math.sin(az) * Math.cos(el), Math.cos(az) * Math.cos(el), Math.sin(el))
    }
}
