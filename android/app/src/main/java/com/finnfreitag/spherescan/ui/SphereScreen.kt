package com.finnfreitag.spherescan.ui

import android.Manifest
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.CameraAlt
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.Edit
import androidx.compose.material.icons.filled.Fullscreen
import androidx.compose.material.icons.filled.Public
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.filled.ViewInAr
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.data.CropMode
import com.finnfreitag.spherescan.data.OutputFormat
import com.finnfreitag.spherescan.data.Sphere
import com.finnfreitag.spherescan.data.SphereState
import com.finnfreitag.spherescan.needsNotificationPermission
import com.finnfreitag.spherescan.process.LocationHelper
import com.finnfreitag.spherescan.process.ProcessingService
import com.finnfreitag.spherescan.viewer.Sphere360
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun SphereScreen(sphereId: String, autoProcess: Boolean, onBack: () -> Unit, onCapture: () -> Unit, onView: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as SphereApp
    val spheres by app.spheres.spheres.collectAsState()
    val settings by app.settings.state.collectAsState()
    val sphere = spheres.firstOrNull { it.id == sphereId }
    val progress by app.processor.progress.collectAsState()
    val scope = rememberCoroutineScope()
    var started by rememberSaveable { mutableStateOf(false) }
    var confirmDelete by remember { mutableStateOf(false) }
    var rename by remember { mutableStateOf<String?>(null) }
    var cube by remember { mutableStateOf(false) }
    var working by remember { mutableStateOf<String?>(null) }       // name of the running export
    var workDone by remember { mutableStateOf(0f) }
    val askNotify = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) {}
    BackHandler { onBack() }

    fun process(full: Boolean) {
        if (needsNotificationPermission(context)) askNotify.launch(Manifest.permission.POST_NOTIFICATIONS)
        ProcessingService.start(context, sphereId, full)
    }
    LaunchedEffect(autoProcess) {
        if (autoProcess && !started) {
            started = true
            if (settings.saveLocation) LocationHelper.addTo(app, sphereId)
            process(true)
        }
    }
    if (sphere == null) {
        LaunchedEffect(Unit) { onBack() }
        return
    }
    fun again(f: (Sphere) -> Sphere) {
        app.spheres.update(sphereId, f)
        process(false)
    }
    /** Runs an export in the background and reports the result. */
    fun export(name: String, done: String?, block: suspend ((Double) -> Unit) -> Unit) {
        working = name
        workDone = 0f
        scope.launch {
            val r = runCatching { withContext(Dispatchers.IO) { block { workDone = it.toFloat() } } }
            working = null
            r.onSuccess { if (done != null) Toast.makeText(context, done, Toast.LENGTH_LONG).show() }
                .onFailure { Toast.makeText(context, "$name failed: ${it.message}", Toast.LENGTH_LONG).show() }
        }
    }

    val busy = sphere.state == SphereState.PROCESSING
    val ready = sphere.state == SphereState.DONE && app.spheres.resultFile(sphere) != null
    Scaffold(topBar = {
        TopAppBar(
            title = { Text(sphere.name, maxLines = 1) },
            navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") } },
            actions = {
                IconButton(onClick = { rename = sphere.name }) { Icon(Icons.Filled.Edit, "Rename") }
                IconButton(onClick = { confirmDelete = true }, enabled = !busy && working == null) { Icon(Icons.Filled.Delete, "Delete") }
            }
        )
    }) { pad ->
        Column(Modifier.fillMaxSize().padding(pad)) {
            // the sphere itself, not scrolled with the options
            val tiles = app.spheres.tilesFile(sphere)
            if (ready && tiles.length() > 0) {
                Box(Modifier.fillMaxWidth().height(300.dp).background(Color.Black)) {
                    Sphere360(tiles, sphere.result, Modifier.fillMaxSize()) { it.autoRotate = true; it.onTap = onView }
                    IconButton(onClick = onView, Modifier.align(Alignment.BottomEnd).padding(8.dp).background(Color.Black.copy(alpha = 0.5f), CircleShape)) {
                        Icon(Icons.Filled.Fullscreen, "Full screen", tint = Color.White)
                    }
                }
            } else {
                val preview by produceState<ImageBitmap?>(null, sphere.state, sphere.photos.size) {
                    value = withContext(Dispatchers.IO) { loadPreview(app, sphere, 1200) }
                }
                preview?.let { Image(it, null, Modifier.fillMaxWidth().height(220.dp), contentScale = ContentScale.Crop) }
            }
            Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp)) {
                if (busy) {
                    val p = progress?.takeIf { it.sphereId == sphereId }
                    Text(p?.stage?.ifBlank { null } ?: "Waiting…", style = MaterialTheme.typography.titleMedium)
                    Spacer(Modifier.height(6.dp))
                    if (p != null) LinearProgressIndicator({ p.fraction.toFloat() }, Modifier.fillMaxWidth())
                    else LinearProgressIndicator(Modifier.fillMaxWidth())
                    Spacer(Modifier.height(4.dp))
                    Hint(if (p?.where == "server") "Processing on your server" else "Processing on this device – you can leave the app meanwhile")
                    Spacer(Modifier.height(8.dp))
                    OutlinedButton(onClick = { ProcessingService.cancel(context) }) { Text("Cancel") }
                    Spacer(Modifier.height(8.dp))
                }
                sphere.error?.let { if (!busy) Text(it, Modifier.padding(bottom = 8.dp), color = MaterialTheme.colorScheme.error) }

                if (!busy && !ready) {
                    Text(if (sphere.photos.size == 1) "1 photo" else "${sphere.photos.size} photos", style = MaterialTheme.typography.titleMedium)
                    Spacer(Modifier.height(12.dp))
                    Button(onClick = { process(true) }, Modifier.fillMaxWidth(), enabled = sphere.photos.isNotEmpty()) {
                        Text(if (sphere.state == SphereState.FAILED) "Try again" else "Create the sphere")
                    }
                    Spacer(Modifier.height(8.dp))
                    // photos from the gallery have no known direction to continue from
                    if (sphere.photos.isEmpty() || sphere.photos.any { it.q != null }) OutlinedButton(onClick = onCapture, Modifier.fillMaxWidth()) {
                        Icon(Icons.Filled.CameraAlt, null); Spacer(Modifier.width(8.dp)); Text("Take more photos")
                    }
                }

                if (ready) {
                    val a = sphere.analyze
                    Text(sizeText(sphere), style = MaterialTheme.typography.bodyMedium)
                    if (a != null) Hint("${a.optInt("imagesUsed")} of ${a.optInt("imagesTotal")} photos used" +
                        (if (sphere.processedOn == "server") " · made on your server" else "") +
                        (if (a.optInt("nativeWidth") > (sphere.render?.optInt("fullWidth") ?: 0) * 1.15) " · the photos allow up to ${a.optInt("nativeWidth")} px width" else ""))
                    a?.optJSONArray("warnings")?.let { w -> for (i in 0 until w.length()) Text("⚠ " + w.getString(i), style = MaterialTheme.typography.bodySmall) }
                    Spacer(Modifier.height(10.dp))
                    working?.let {
                        Text("$it…", style = MaterialTheme.typography.bodyMedium)
                        if (workDone > 0) LinearProgressIndicator({ workDone }, Modifier.fillMaxWidth()) else LinearProgressIndicator(Modifier.fillMaxWidth())
                    }
                    val idle = !busy && working == null
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Action("Save", Icons.Filled.Download, idle) {
                            export("Saving", "Saved to Pictures/SphereScan") { app.exporter.saveToGallery(sphere) }
                        }
                        Action("Share", Icons.Filled.Share, idle) {
                            export("Sharing", null) {
                                val i = app.exporter.shareIntent(app.exporter.shareable(sphere))
                                withContext(Dispatchers.Main) { context.startActivity(i) }
                            }
                        }
                        Action("Cube (6 images)", Icons.Filled.ViewInAr, idle) { cube = true }
                        Action("Little planet", Icons.Filled.Public, idle) {
                            export("Little planet", "Saved to Pictures/SphereScan") {
                                app.exporter.saveToGallery(app.exporter.planet(sphere, settings.jpegQuality))
                            }
                        }
                    }

                    if (!sphere.imported) {
                        Section("Result")
                        Label("File format")
                        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            for (f in OutputFormat.entries) Chip(sphere.format == f, if (f == OutputFormat.PNG) "PNG (lossless, large)" else "JPG", idle) {
                                if (sphere.format != f) again { it.copy(format = f) }
                            }
                        }
                        Label("Size")
                        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            val native = a?.optInt("nativeWidth") ?: 0
                            for ((w, name) in listOf(0 to "Automatic", 4096 to "4096", 8192 to "8192", -1 to (if (native > 0) "Full ($native)" else "Full"))) {
                                if (w > 0 && native in 1..w) continue
                                Chip(sphere.width == w, name, idle) { if (sphere.width != w) again { it.copy(width = w) } }
                            }
                        }
                        Label("Light")
                        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            Chip(!sphere.evenLight, "Adapted (bright everywhere)", idle) { if (sphere.evenLight) again { it.copy(evenLight = false) } }
                            Chip(sphere.evenLight, "Same exposure", idle) { if (!sphere.evenLight) again { it.copy(evenLight = true) } }
                        }
                        Label("Area")
                        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            for (c in CropMode.entries) Chip(sphere.crop == c, c.label, idle) { if (sphere.crop != c) again { it.copy(crop = c) } }
                        }
                        Toggle("Fill small gaps", sphere.fill) { v -> if (idle) again { it.copy(fill = v) } }
                        Spacer(Modifier.height(8.dp))
                        Hint("Choose the front and straighten the horizon in the full screen view.")
                        Spacer(Modifier.height(12.dp))
                        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            if (sphere.photos.any { it.q != null }) OutlinedButton(onClick = onCapture, enabled = idle) { Text("Take more photos") }
                            OutlinedButton(onClick = { process(true) }, enabled = idle) { Text("Stitch again") }
                        }
                    }
                    Spacer(Modifier.height(24.dp))
                }
            }
        }
    }

    if (cube) CubeDialog(sphere, settings.jpegQuality, onDismiss = { cube = false }) { size, png, target ->
        cube = false
        val q = settings.jpegQuality
        when (target) {
            CubeTarget.ZIP -> export("Cube", "Saved to Downloads/SphereScan") { app.exporter.saveCubeZip(sphere, size, png, q, it) }
            CubeTarget.IMAGES -> export("Cube", "Saved to Pictures/SphereScan") { app.exporter.saveCubeImages(sphere, size, png, q, it) }
            CubeTarget.SHARE -> export("Cube", null) {
                val i = app.exporter.shareIntent(app.exporter.cubeZip(sphere, size, png, q, it))
                withContext(Dispatchers.Main) { context.startActivity(i) }
            }
        }
    }
    if (confirmDelete) AlertDialog(
        onDismissRequest = { confirmDelete = false },
        title = { Text("Delete this sphere?") },
        text = { Text("The photos and the result are removed from the app. Images you have saved to the gallery stay.") },
        confirmButton = { TextButton(onClick = { confirmDelete = false; onBack(); app.spheres.delete(sphereId) }) { Text("Delete", color = MaterialTheme.colorScheme.error) } },
        dismissButton = { TextButton(onClick = { confirmDelete = false }) { Text("Cancel") } },
    )
    rename?.let { n ->
        AlertDialog(
            onDismissRequest = { rename = null },
            title = { Text("Name") },
            text = { OutlinedTextField(n, { rename = it }, singleLine = true) },
            confirmButton = { TextButton(enabled = n.isNotBlank(), onClick = { app.spheres.update(sphereId) { it.copy(name = n.trim()) }; rename = null }) { Text("OK") } },
            dismissButton = { TextButton(onClick = { rename = null }) { Text("Cancel") } },
        )
    }
}

@Composable
private fun Action(text: String, icon: androidx.compose.ui.graphics.vector.ImageVector, enabled: Boolean, onClick: () -> Unit) =
    AssistChip(onClick = onClick, enabled = enabled, label = { Text(text) }, leadingIcon = { Icon(icon, null) })

enum class CubeTarget { ZIP, IMAGES, SHARE }

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun CubeDialog(s: Sphere, quality: Int, onDismiss: () -> Unit, onExport: (Int, Boolean, CubeTarget) -> Unit) {
    // a face covers 90 degrees; in its middle the sphere has width / pi pixels
    val best = Math.ceil((s.render?.optInt("fullWidth") ?: 4096) / Math.PI / 16).toInt() * 16
    var size by remember { mutableStateOf(0) }
    var png by remember { mutableStateOf(s.format == OutputFormat.PNG) }
    var target by remember { mutableStateOf(CubeTarget.ZIP) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Export as a cube") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState())) {
                Text("Six square images: front, back, left, right, top and bottom. Placed as the walls of a cube in 3D space they show the whole sphere to a camera in the centre.",
                    style = MaterialTheme.typography.bodyMedium)
                Label("Size of each image")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Chip(size == 0, "Full detail ($best)") { size = 0 }
                    for (n in listOf(1024, 2048, 4096)) Chip(size == n, "$n") { size = n }
                }
                Label("Format")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Chip(!png, "JPG") { png = false }
                    Chip(png, "PNG") { png = true }
                }
                Label("Export to")
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Chip(target == CubeTarget.ZIP, "ZIP file") { target = CubeTarget.ZIP }
                    Chip(target == CubeTarget.IMAGES, "Gallery") { target = CubeTarget.IMAGES }
                    Chip(target == CubeTarget.SHARE, "Share") { target = CubeTarget.SHARE }
                }
                Spacer(Modifier.height(6.dp))
                Hint(if (target == CubeTarget.IMAGES) "Saves only the six images."
                    else "The ZIP also has the finished cube as a 3D model (OBJ) for Blender, Unity, three.js and others, and notes on where each image goes.")
            }
        },
        confirmButton = { TextButton(onClick = { onExport(size, png, target) }) { Text("Export") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancel") } },
    )
}
