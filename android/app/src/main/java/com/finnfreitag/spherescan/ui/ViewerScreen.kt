package com.finnfreitag.spherescan.ui

import android.view.WindowManager
import android.widget.Toast
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.CenterFocusStrong
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.PhotoCamera
import androidx.compose.material.icons.filled.Public
import androidx.compose.material.icons.filled.ScreenRotation
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import com.finnfreitag.spherescan.MainActivity
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.process.ProcessingService
import com.finnfreitag.spherescan.viewer.Sphere360
import com.finnfreitag.spherescan.viewer.SphereView
import com.finnfreitag.spherescan.viewer.ViewCamera
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** The sphere on the whole screen. */
@Composable
fun ViewerScreen(sphereId: String, onBack: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as SphereApp
    val sphere = remember { app.spheres.get(sphereId) }
    val scope = rememberCoroutineScope()
    if (sphere == null) {
        LaunchedEffect(Unit) { onBack() }
        return
    }
    var view by remember { mutableStateOf<SphereView?>(null) }
    var controls by remember { mutableStateOf(true) }
    var follow by remember { mutableStateOf(false) }
    var planet by remember { mutableStateOf(false) }
    var menu by remember { mutableStateOf(false) }
    var straighten by remember { mutableStateOf(false) }
    var askFront by remember { mutableStateOf<Double?>(null) }
    var pitch by remember { mutableFloatStateOf(sphere.pitch.toFloat()) }
    var roll by remember { mutableFloatStateOf(sphere.roll.toFloat()) }
    DarkBars()
    DisposableEffect(Unit) {
        val w = (context as? MainActivity)?.window
        w?.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        onDispose { w?.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) }
    }

    fun preview() {
        val yaw = sphere.render?.optDouble("yaw", 0.0) ?: 0.0
        view?.let {
            it.camera.level = ViewCamera.relevel(yaw, sphere.pitch, sphere.roll, pitch.toDouble(), roll.toDouble())
            it.requestRender()
        }
    }

    Box(Modifier.fillMaxSize().background(Color.Black)) {
        Sphere360(app.spheres.tilesFile(sphere), sphere.result, Modifier.fillMaxSize()) { v ->
            view = v
            v.onTap = { controls = !controls }
        }
        if (controls) {
            Row(Modifier.fillMaxWidth().background(Color.Black.copy(alpha = 0.45f)).statusBarsPadding().padding(4.dp), verticalAlignment = Alignment.CenterVertically) {
                Button(Icons.AutoMirrored.Filled.ArrowBack, "Back") { onBack() }
                Text(sphere.name, Modifier.weight(1f), color = Color.White, maxLines = 1)
                Box {
                    Button(Icons.Filled.MoreVert, "More") { menu = true }
                    DropdownMenu(menu, { menu = false }) {
                        if (!sphere.imported && sphere.complete) {
                            DropdownMenuItem(text = { Text("Use this direction as the front") }, onClick = { menu = false; askFront = view?.camera?.yaw })
                            DropdownMenuItem(text = { Text("Straighten the horizon") }, onClick = {
                                menu = false
                                view?.followPhone = false
                                follow = false
                                if (planet) { view?.setPlanet(false); planet = false }
                                straighten = true
                            })
                        }
                        DropdownMenuItem(text = { Text("Save this view as a photo") }, onClick = {
                            menu = false
                            view?.let { save(app, scope, context, sphere, it) }
                        })
                    }
                }
            }
            if (straighten) {
                Column(Modifier.align(Alignment.BottomCenter).fillMaxWidth().background(Color.Black.copy(alpha = 0.6f)).navigationBarsPadding().padding(16.dp)) {
                    for ((name, value, set) in listOf(Triple("Forward / back", pitch) { v: Float -> pitch = v }, Triple("Sideways", roll) { v: Float -> roll = v })) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text("$name  ${"%.1f".format(value)}°", Modifier.width(150.dp), color = Color.White)
                            Slider(value, { set(it); preview() }, Modifier.weight(1f), valueRange = -15f..15f)
                        }
                    }
                    Row {
                        TextButton(onClick = {
                            straighten = false
                            pitch = sphere.pitch.toFloat()
                            roll = sphere.roll.toFloat()
                            view?.camera?.level = null
                            view?.requestRender()
                        }) { Text("Cancel", color = Color.White) }
                        Box(Modifier.weight(1f))
                        TextButton(onClick = {
                            app.spheres.update(sphereId) { it.copy(pitch = pitch.toDouble(), roll = roll.toDouble()) }
                            ProcessingService.start(context, sphereId, false)
                            onBack()
                        }) { Text("Apply", color = Color.White) }
                    }
                }
            } else Row(Modifier.align(Alignment.BottomCenter).fillMaxWidth().background(Color.Black.copy(alpha = 0.45f)).navigationBarsPadding().padding(6.dp),
                horizontalArrangement = androidx.compose.foundation.layout.Arrangement.SpaceEvenly) {
                Button(Icons.Filled.ScreenRotation, "Look around by moving the phone", follow) {
                    if (planet) { view?.setPlanet(false); planet = false }
                    follow = !follow
                    view?.followPhone = follow
                }
                Button(Icons.Filled.Public, "Little planet", planet) {
                    follow = false
                    planet = !planet
                    view?.setPlanet(planet)
                }
                Button(Icons.Filled.CenterFocusStrong, "Back to the front") {
                    follow = false
                    planet = false
                    view?.followPhone = false
                    view?.setPlanet(false)
                    view?.home()
                }
                Button(Icons.Filled.PhotoCamera, "Save this view as a photo") { view?.let { save(app, scope, context, sphere, it) } }
            }
        }
    }
    askFront?.let { yaw ->
        AlertDialog(
            onDismissRequest = { askFront = null },
            title = { Text("New front") },
            text = { Text("The sphere is rendered again so that this direction is in the middle of the image and shown first.") },
            confirmButton = { TextButton(onClick = {
                val now = sphere.render?.optDouble("yaw", 0.0) ?: 0.0
                app.spheres.update(sphereId) { it.copy(yaw = now + yaw) }
                ProcessingService.start(context, sphereId, false)
                askFront = null
                onBack()
            }) { Text("OK") } },
            dismissButton = { TextButton(onClick = { askFront = null }) { Text("Cancel") } },
        )
    }
}

private fun save(app: SphereApp, scope: kotlinx.coroutines.CoroutineScope, context: android.content.Context,
                 s: com.finnfreitag.spherescan.data.Sphere, v: SphereView) {
    val c = v.camera
    val axes = c.axes()
    val yaw = if (c.device == null) c.yaw else Math.toDegrees(Math.atan2(axes[2][0], axes[2][1]))
    val pitch = if (c.device == null) c.pitch else Math.toDegrees(Math.asin(axes[2][2].coerceIn(-1.0, 1.0)))
    val fov = c.horizontalFov(v.width, v.height)
    val aspect = v.width.toDouble() / v.height
    scope.launch {
        val r = runCatching {
            withContext(Dispatchers.IO) {
                app.exporter.saveToGallery(app.exporter.view(s, yaw, pitch, fov, aspect, c.planet, app.settings.state.value.jpegQuality))
            }
        }
        Toast.makeText(context, r.fold({ "Saved to Pictures/SphereScan" }, { "Saving failed: ${it.message}" }), Toast.LENGTH_SHORT).show()
    }
}

@Composable
private fun Button(icon: androidx.compose.ui.graphics.vector.ImageVector, text: String, active: Boolean = false, onClick: () -> Unit) =
    IconButton(onClick = onClick) { Icon(icon, text, tint = if (active) Color(0xFFFFC857) else Color.White) }
