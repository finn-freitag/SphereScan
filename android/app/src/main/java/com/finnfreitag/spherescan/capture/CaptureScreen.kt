package com.finnfreitag.spherescan.capture

import android.Manifest
import android.content.pm.PackageManager
import android.graphics.BitmapShader
import android.graphics.Paint
import android.graphics.Shader
import android.view.HapticFeedbackConstants
import android.view.WindowManager
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.annotation.OptIn
import androidx.camera.camera2.interop.ExperimentalCamera2Interop
import androidx.camera.view.PreviewView
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.FlashlightOff
import androidx.compose.material.icons.filled.FlashlightOn
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.PointMode
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import com.finnfreitag.spherescan.MainActivity
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.data.CaptureMode
import com.finnfreitag.spherescan.ui.DarkBars
import kotlin.math.PI
import kotlin.math.hypot
import kotlin.math.min
import kotlin.math.tan

private const val VIEW_SHARE = 0.72f   // width of the camera image on the screen; around it: the photos taken so far
private val Accent = Color(0xFFFFC857)
private val Good = Color(0xFF5BE49B)

@Composable
fun CaptureScreen(sphereId: String, onFinish: () -> Unit, onLater: () -> Unit, onDiscard: () -> Unit) {
    val context = LocalContext.current
    var granted by remember { mutableStateOf(context.checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) }
    val ask = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted = it }
    LaunchedEffect(Unit) { if (!granted) ask.launch(Manifest.permission.CAMERA) }
    if (granted) Capture(sphereId, onFinish, onLater, onDiscard) else {
        BackHandler { onDiscard() }
        Column(Modifier.fillMaxSize().padding(32.dp), Arrangement.Center, Alignment.CenterHorizontally) {
            Text("SphereScan needs the camera to take the photos of your sphere.", textAlign = TextAlign.Center)
            Spacer(Modifier.height(16.dp))
            Button(onClick = { ask.launch(Manifest.permission.CAMERA) }) { Text("Allow camera") }
            Text("If nothing happens, allow it in the Android settings of the app.", Modifier.padding(top = 12.dp),
                style = MaterialTheme.typography.bodySmall, textAlign = TextAlign.Center)
        }
    }
}

@OptIn(ExperimentalCamera2Interop::class)
@Composable
private fun Capture(sphereId: String, onFinish: () -> Unit, onLater: () -> Unit, onDiscard: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as SphereApp
    val owner = LocalLifecycleOwner.current
    val view = LocalView.current
    val ctl = remember { CaptureController(context.applicationContext, app.spheres, sphereId, CameraSpecs.query(context), app.settings.state.value) }
    val st by ctl.state.collectAsState()
    var frame by remember { mutableLongStateOf(0L) }
    var leave by remember { mutableStateOf(false) }
    var torch by remember { mutableStateOf(false) }
    var auto by remember { mutableStateOf(ctl.auto) }
    var cameraError by remember { mutableStateOf<String?>(null) }
    val preview = remember {
        PreviewView(context).apply {
            implementationMode = PreviewView.ImplementationMode.COMPATIBLE   // a TextureView: can be clipped and overlaid
            scaleType = PreviewView.ScaleType.FILL_CENTER
        }
    }

    DarkBars()
    DisposableEffect(Unit) {
        ctl.bind(owner, preview) { cameraError = it }
        val window = (context as? MainActivity)?.window
        window?.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        (context as? MainActivity)?.onVolumeKey = { ctl.capture() }
        onDispose {
            window?.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            (context as? MainActivity)?.onVolumeKey = null
            ctl.release()
        }
    }
    LaunchedEffect(Unit) {
        while (true) {
            withFrameNanos { frame = it }
            ctl.tick()
        }
    }
    LaunchedEffect(st.photos) { if (st.photos > 0) view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS) }
    fun back() { if (st.photos == 0) onDiscard() else leave = true }
    BackHandler { back() }

    BoxWithConstraints(Modifier.fillMaxSize().background(Color(0xFF101418))) {
        val w = maxWidth * VIEW_SHARE
        val h = w * 4 / 3
        val density = LocalDensity.current
        // pixels per unit of tan(angle), the same for the camera image and everything drawn
        val f = with(density) { w.toPx() } / 2f / tan(ctl.fov.first / 2).toFloat()
        val center = with(density) { Offset(maxWidth.toPx() / 2, maxHeight.toPx() * 0.44f) }
        val viewSize = with(density) { Offset(w.toPx(), h.toPx()) }

        Canvas(Modifier.fillMaxSize()) {
            frame    // redraw with every frame
            val cam = ctl.tracker.latest()
            if (cam != null && !st.align) {
                drawSphereGrid(cam, f, center)
                drawPhotos(ctl.placed, cam, f, center)
            }
        }
        val border = when {
            st.capturing -> Color.White
            st.onTarget && st.steady -> Good
            else -> Color.White.copy(alpha = 0.55f)
        }
        Box(Modifier.align(Alignment.TopCenter).offset(y = with(density) { center.y.toDp() } - h / 2).size(w, h)
            .clip(RoundedCornerShape(10.dp)).border(2.dp, border, RoundedCornerShape(10.dp))) {
            AndroidView({ preview }, Modifier.fillMaxSize().padding(2.dp).pointerInput(Unit) {
                detectTapGestures { ctl.tapToFocus(preview, it.x, it.y) }
            })
        }
        Canvas(Modifier.fillMaxSize()) {
            frame
            val cam = ctl.tracker.latest()
            val ghost = ctl.alignmentPhoto
            if (ghost?.thumb != null) {
                // continuing a sphere: the last photo over the live image
                drawIntoCanvas {
                    val r = android.graphics.RectF(center.x - viewSize.x / 2, center.y - viewSize.y / 2, center.x + viewSize.x / 2, center.y + viewSize.y / 2)
                    it.nativeCanvas.drawBitmap(ghost.thumb, null, r, Paint(Paint.FILTER_BITMAP_FLAG).apply { alpha = 130 })
                }
            } else if (cam != null) drawGuide(ctl, st, cam, f, center, viewSize)
        }

        val covered = remember(st.coverage, st.photos) { ctl.coverage.points.indices.filter { ctl.coverage.isCovered(it) }.map { ctl.coverage.points[it] } }
        // top: map of the sphere, numbers, close
        Row(Modifier.fillMaxWidth().background(Brush.verticalGradient(listOf(Color.Black.copy(alpha = 0.75f), Color.Transparent))).statusBarsPadding().padding(8.dp), verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = { back() }) { Icon(Icons.Filled.Close, "Stop taking photos", tint = Color.White) }
            Column(Modifier.weight(1f)) {
                Text(if (st.photos == 1) "1 photo" else "${st.photos} photos", color = Color.White, fontWeight = FontWeight.SemiBold)
                val points = if (ctl.targets.isNotEmpty() && st.photos > 0) " · ${st.remaining} ${if (st.remaining == 1) "point" else "points"} left" else ""
                Text("${(st.coverage * 100).toInt()} % of the sphere$points", color = Color.White.copy(alpha = 0.8f), fontSize = 13.sp)
            }
            Canvas(Modifier.size(112.dp, 56.dp).clip(RoundedCornerShape(6.dp)).background(Color.Black.copy(alpha = 0.6f))) {
                frame
                drawMap(ctl, covered)
            }
        }

        // bottom: message and buttons
        Column(Modifier.align(Alignment.BottomCenter).fillMaxWidth().background(Brush.verticalGradient(listOf(Color.Transparent, Color.Black.copy(alpha = 0.75f)))).navigationBarsPadding().padding(bottom = 18.dp),
            horizontalAlignment = Alignment.CenterHorizontally) {
            Text(cameraError ?: st.warning ?: if (st.ready) st.message else "Starting the camera…", Modifier.padding(horizontal = 24.dp).clip(RoundedCornerShape(16.dp))
                .background(Color.Black.copy(alpha = 0.6f)).padding(horizontal = 14.dp, vertical = 7.dp),
                color = if (st.warning != null || cameraError != null) Accent else Color.White, textAlign = TextAlign.Center)
            Spacer(Modifier.height(12.dp))
            if (st.align) {
                Button(onClick = { ctl.confirmAlignment() }) { Text("Matches") }
            } else {
                Row(Modifier.fillMaxWidth(), Arrangement.SpaceEvenly, Alignment.CenterVertically) {
                    IconButton(onClick = { ctl.undo() }, enabled = st.photos > 0 && !st.capturing) {
                        Icon(Icons.AutoMirrored.Filled.Undo, "Remove the last photo", tint = Color.White.copy(alpha = if (st.photos > 0) 1f else 0.3f))
                    }
                    IconButton(onClick = { torch = !torch; ctl.setTorch(torch) }) {
                        Icon(if (torch) Icons.Filled.FlashlightOn else Icons.Filled.FlashlightOff, "Light", tint = if (torch) Accent else Color.White)
                    }
                    Box(Modifier.size(74.dp).border(4.dp, Color.White, CircleShape).padding(8.dp).clip(CircleShape)
                        .background(if (st.capturing || !st.ready) Color.Gray else Color.White).clickable(enabled = !st.capturing && st.ready, onClickLabel = "Take photo") { ctl.capture() })
                    TextButton(onClick = { auto = !auto; ctl.auto = auto }) {
                        Text(if (auto) "Auto" else "Manual", color = if (auto) Good else Color.White)
                    }
                    FilledIconButton(onClick = onFinish, enabled = st.photos > 0 && !st.capturing,
                        colors = IconButtonDefaults.filledIconButtonColors(containerColor = Good, contentColor = Color.Black,
                            disabledContainerColor = Color.White.copy(alpha = 0.15f))) { Icon(Icons.Filled.Check, "Create the sphere") }
                }
            }
        }
    }
    if (leave) {
        AlertDialog(
            onDismissRequest = { leave = false },
            title = { Text("Stop taking photos?") },
            text = { Text("The sphere can be created from the ${(st.coverage * 100).toInt()} % you have photographed so far. You can also continue later.") },
            confirmButton = { TextButton(onClick = { leave = false; onFinish() }) { Text("Create the sphere") } },
            dismissButton = {
                Row {
                    TextButton(onClick = { leave = false; onDiscard() }) { Text("Delete", color = MaterialTheme.colorScheme.error) }
                    TextButton(onClick = { leave = false; onLater() }) { Text("Later") }
                }
            },
        )
    }
}

// ---------------------------------------------------------------------- drawing

private class Projector(val cam: Rot, val f: Float, val c: Offset) {
    private val o = DoubleArray(3)

    /** Screen position of a direction, null if it is not in front of the camera. */
    fun at(d: DoubleArray): Offset? {
        cam.toCamera(d, o)
        return if (o[2] < 0.08) null else Offset(c.x + (o[0] / o[2]).toFloat() * f, c.y + (o[1] / o[2]).toFloat() * f)
    }

    fun camera(d: DoubleArray) = DoubleArray(3).also { cam.toCamera(d, it) }
}

private fun DrawScope.drawSphereGrid(cam: Rot, f: Float, c: Offset) {
    val p = Projector(cam, f, c)
    fun line(horizon: Boolean, dirs: List<DoubleArray>) {
        val pts = dirs.map { p.at(it) }
        for (k in 1 until pts.size) {
            val a = pts[k - 1] ?: continue
            val b = pts[k] ?: continue
            drawLine(if (horizon) Accent.copy(alpha = 0.8f) else Color.White.copy(alpha = 0.13f), a, b, if (horizon) 3f else 2f)
        }
    }
    for (lat in -60..60 step 30) line(lat == 0, (0..72).map { Rot.direction(it * PI / 36, Math.toRadians(lat.toDouble())) })
    for (lon in 0 until 360 step 30) line(false, (-30..30).map { Rot.direction(Math.toRadians(lon.toDouble()), it * PI / 60) })
}

private const val NX = 6
private const val NY = 8

private fun DrawScope.drawPhotos(photos: List<PlacedPhoto>, cam: Rot, f: Float, c: Offset) = drawIntoCanvas { canvas ->
    val reach = 1.1    // rad: diagonal of the screen + of a photo, everything farther away is not visible
    val v = DoubleArray(3)
    for (ph in photos) {
        val bmp = ph.thumb ?: continue
        val r = ph.rot
        val (hf, vf) = CameraSpecs.fovOf(ph.focal35)
        val dot = r.forward[0] * cam.forward[0] + r.forward[1] * cam.forward[1] + r.forward[2] * cam.forward[2]
        if (Math.acos(dot.coerceIn(-1.0, 1.0)) > reach + hypot(hf, vf) / 2) continue
        val tx = tan(hf / 2)
        val ty = tan(vf / 2)
        val n = (NX + 1) * (NY + 1)
        val pos = FloatArray(2 * n)
        val tex = FloatArray(2 * n)
        val front = BooleanArray(n)
        for (y in 0..NY) for (x in 0..NX) {
            val k = y * (NX + 1) + x
            cam.toCamera(r.toWorld(tx * (2.0 * x / NX - 1), ty * (2.0 * y / NY - 1), 1.0), v)
            val len = hypot(hypot(v[0], v[1]), v[2])
            front[k] = v[2] > 0.12 * len
            if (front[k]) {
                pos[2 * k] = c.x + (v[0] / v[2]).toFloat() * f
                pos[2 * k + 1] = c.y + (v[1] / v[2]).toFloat() * f
            }
            tex[2 * k] = bmp.width * x / NX.toFloat()
            tex[2 * k + 1] = bmp.height * y / NY.toFloat()
        }
        val idx = ArrayList<Short>(NX * NY * 6)
        for (y in 0 until NY) for (x in 0 until NX) {
            val a = y * (NX + 1) + x
            val q = intArrayOf(a, a + 1, a + NX + 1, a + NX + 2)
            if (q.all { front[it] }) for (i in intArrayOf(q[0], q[1], q[2], q[1], q[3], q[2])) idx += i.toShort()
        }
        if (idx.isEmpty()) continue
        val paint = Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG).apply { shader = BitmapShader(bmp, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP) }
        canvas.nativeCanvas.drawVertices(android.graphics.Canvas.VertexMode.TRIANGLES, pos.size, pos, 0, tex, 0, null, 0,
            idx.toShortArray(), 0, idx.size, paint)
    }
}

@OptIn(ExperimentalCamera2Interop::class)
private fun DrawScope.drawGuide(ctl: CaptureController, st: GuideState, cam: Rot, f: Float, c: Offset, view: Offset) {
    val p = Projector(cam, f, c)
    val tol = (tan(CaptureController.TOLERANCE) * f).toFloat()
    if (ctl.mode == CaptureMode.GUIDED && ctl.targets.isNotEmpty()) {
        if (st.photos == 0) {
            // level line for the first photo
            val a = p.at(Rot.direction(cam.azimuth - 0.5, 0.0))
            val b = p.at(Rot.direction(cam.azimuth + 0.5, 0.0))
            if (a != null && b != null) drawLine(Accent, a, b, 5f, StrokeCap.Round)
        } else for ((k, t) in ctl.targets.withIndex()) {
            if (ctl.isDone(k)) continue
            val at = p.at(Rot.direction(ctl.azimuthOf(t), t.elevation)) ?: continue
            if (at.x < -50 || at.y < -50 || at.x > size.width + 50 || at.y > size.height + 50) continue
            val next = k == st.nearest
            drawCircle(Color.Black.copy(alpha = 0.35f), tol * (if (next) 0.86f else 0.56f) + 4f, at)
            drawCircle(if (next) Accent else Color.White.copy(alpha = 0.85f), tol * (if (next) 0.86f else 0.56f), at)
        }
        // arrow to the next point when it is not in the camera image
        ctl.targets.getOrNull(st.nearest)?.let { t ->
            val d = p.camera(Rot.direction(ctl.azimuthOf(t), t.elevation))
            val inside = d[2] > 0 && Math.abs(d[0] / d[2]) * f < view.x / 2 && Math.abs(d[1] / d[2]) * f < view.y / 2
            val l = hypot(d[0], d[1])
            if (!inside && l > 1e-3) {
                val u = Offset((d[0] / l).toFloat(), (d[1] / l).toFloat())
                val n = Offset(-u.y, u.x)
                val tip = c + u * (min(view.x, view.y) * 0.40f)
                val base = tip - u * 46f
                for ((col, w) in listOf(Color.Black.copy(alpha = 0.4f) to 18f, Accent to 10f)) {
                    drawLine(col, c + u * (tol * 1.7f), tip, w, StrokeCap.Round)
                    drawLine(col, base + n * 34f, tip, w, StrokeCap.Round)
                    drawLine(col, base - n * 34f, tip, w, StrokeCap.Round)
                }
            }
        }
    }
    // reticle: the point has to be inside
    val col = if (st.onTarget) Good else Color.White
    drawCircle(Color.Black.copy(alpha = 0.35f), tol * 1.35f, c, style = Stroke(9f))
    drawCircle(col, tol * 1.35f, c, style = Stroke(5f))
    if (st.hold > 0) drawArc(Good, -90f, 360 * st.hold, false, c - Offset(tol * 1.7f, tol * 1.7f),
        androidx.compose.ui.geometry.Size(tol * 3.4f, tol * 3.4f), style = Stroke(9f, cap = StrokeCap.Round))
}

/** The whole sphere, unrolled: green = photographed. */
@OptIn(ExperimentalCamera2Interop::class)
private fun DrawScope.drawMap(ctl: CaptureController, covered: List<DoubleArray>) {
    val a0 = ctl.anchor ?: 0.0
    fun at(az: Double, el: Double) = Offset(((Rot.wrap(az - a0) / (2 * PI) + 0.5) * size.width).toFloat(), ((0.5 - el / PI) * size.height).toFloat())
    val r = size.height / 26
    drawPoints(covered.map { at(Math.atan2(it[0], it[1]), Math.asin(it[2])) }, PointMode.Points, Good.copy(alpha = 0.6f), 2 * r, StrokeCap.Round)
    if (ctl.anchor != null) ctl.targets.forEachIndexed { k, t ->
        if (!ctl.isDone(k)) drawCircle(Color.White, r * 0.9f, at(ctl.azimuthOf(t), t.elevation))
    }
    ctl.tracker.latest()?.let { drawCircle(Accent, r * 1.8f, at(it.azimuth, it.elevation), style = Stroke(4f)) }
}
