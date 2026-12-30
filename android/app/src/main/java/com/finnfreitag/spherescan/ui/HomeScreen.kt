package com.finnfreitag.spherescan.ui

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Matrix
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.ViewInAr
import androidx.compose.material3.Card
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.exifinterface.media.ExifInterface
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.data.Sphere
import com.finnfreitag.spherescan.data.SphereState
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun HomeScreen(onNew: () -> Unit, onOpen: (String) -> Unit, onSettings: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as SphereApp
    val spheres by app.spheres.spheres.collectAsState()
    val progress by app.processor.progress.collectAsState()
    val scope = rememberCoroutineScope()
    var menu by remember { mutableStateOf(false) }
    var importing by remember { mutableStateOf(false) }

    fun import(block: () -> Sphere) {
        importing = true
        scope.launch {
            runCatching { withContext(Dispatchers.IO) { block() } }
                .onSuccess { onOpen(it.id) }
                .onFailure { Toast.makeText(context, it.message ?: "Import failed.", Toast.LENGTH_LONG).show() }
            importing = false
        }
    }
    val pickPhotos = rememberLauncherForActivityResult(ActivityResultContracts.PickMultipleVisualMedia(200)) { u ->
        if (u.isNotEmpty()) import { app.exporter.importPhotos(u, app.settings.state.value) }
    }
    val pickPanorama = rememberLauncherForActivityResult(ActivityResultContracts.PickVisualMedia()) { u ->
        if (u != null) import { app.exporter.importPanorama(u, app.settings.state.value) }
    }
    val imagesOnly = PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly)

    Scaffold(
        topBar = {
            TopAppBar(title = { Text("SphereScan") }, actions = {
                IconButton(onClick = onSettings) { Icon(Icons.Filled.Settings, "Settings") }
                Box {
                    IconButton(onClick = { menu = true }) { Icon(Icons.Filled.MoreVert, "More") }
                    DropdownMenu(menu, { menu = false }) {
                        DropdownMenuItem(text = { Text("Open a 360° image") }, onClick = { menu = false; pickPanorama.launch(imagesOnly) })
                        DropdownMenuItem(text = { Text("Stitch photos from the gallery") }, onClick = { menu = false; pickPhotos.launch(imagesOnly) })
                    }
                }
            })
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(onClick = onNew, icon = { Icon(Icons.Filled.Add, "New sphere") }, text = { Text("New sphere") })
        }
    ) { pad ->
        Box(Modifier.fillMaxSize().padding(pad)) {
            if (spheres.isEmpty()) {
                Column(Modifier.fillMaxSize().padding(32.dp), Arrangement.Center, Alignment.CenterHorizontally) {
                    Icon(Icons.Filled.ViewInAr, null, Modifier.size(72.dp), tint = MaterialTheme.colorScheme.primary)
                    Spacer(Modifier.height(16.dp))
                    Text("Capture everything around you", style = MaterialTheme.typography.titleMedium, textAlign = TextAlign.Center)
                    Spacer(Modifier.height(8.dp))
                    Text("Follow the points in all directions. SphereScan joins your photos to a 360° sphere you can look around in.",
                        textAlign = TextAlign.Center, style = MaterialTheme.typography.bodyMedium)
                }
            } else {
                LazyColumn(Modifier.fillMaxSize(), contentPadding = PaddingValues(12.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    items(spheres, key = { it.id }) { s ->
                        SphereCard(app, s, progress?.takeIf { it.sphereId == s.id }?.fraction) { onOpen(s.id) }
                    }
                    item { Spacer(Modifier.height(80.dp)) }
                }
            }
            if (importing) Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.scrim.copy(alpha = 0.4f)).clickable(enabled = false) {},
                contentAlignment = Alignment.Center) { CircularProgressIndicator() }
        }
    }
}

@Composable
private fun SphereCard(app: SphereApp, s: Sphere, fraction: Double?, onClick: () -> Unit) {
    val thumb by produceState<ImageBitmap?>(null, s.id, s.result, s.photos.size, s.state) {
        value = withContext(Dispatchers.IO) { loadPreview(app, s, 900) }
    }
    Card(Modifier.fillMaxWidth().clickable(onClick = onClick)) {
        Box(Modifier.fillMaxWidth().aspectRatio(2.4f).background(MaterialTheme.colorScheme.surfaceVariant)) {
            thumb?.let { Image(it, null, Modifier.fillMaxSize(), contentScale = ContentScale.Crop) }
        }
        Column(Modifier.padding(horizontal = 14.dp, vertical = 10.dp)) {
            Text(s.name, style = MaterialTheme.typography.titleMedium, maxLines = 1)
            Text(when (s.state) {
                SphereState.CAPTURING -> "${s.photos.size} photos – not finished"
                SphereState.PROCESSING -> "Processing…"
                SphereState.DONE -> sizeText(s)
                SphereState.FAILED -> s.error ?: "Failed"
            }, style = MaterialTheme.typography.bodySmall, maxLines = 2)
            if (fraction != null) LinearProgressIndicator({ fraction.toFloat() }, Modifier.fillMaxWidth().padding(top = 6.dp))
        }
    }
}

fun sizeText(s: Sphere): String {
    val r = s.render ?: return ""
    val part = if (s.complete) "360° × 180°" else "%.0f° × %.0f°".format(360.0 * r.optInt("width") / r.optInt("fullWidth").coerceAtLeast(1),
        180.0 * r.optInt("height") / r.optInt("fullHeight").coerceAtLeast(1))
    return "${r.optInt("width")} × ${r.optInt("height")} px · $part"
}

fun loadPreview(app: SphereApp, s: Sphere, maxWidth: Int): ImageBitmap? {
    val f: File = app.spheres.previewFile(s) ?: s.photos.firstOrNull()?.let { app.spheres.photoFile(s, it) }?.takeIf { it.exists() } ?: return null
    val o = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeFile(f.path, o)
    var sample = 1
    while (o.outWidth / (sample * 2) >= maxWidth) sample *= 2
    val b = BitmapFactory.decodeFile(f.path, BitmapFactory.Options().apply { inSampleSize = sample }) ?: return null
    val deg = runCatching { ExifInterface(f).rotationDegrees }.getOrDefault(0)
    return (if (deg == 0) b else Bitmap.createBitmap(b, 0, 0, b.width, b.height, Matrix().apply { postRotate(deg.toFloat()) }, true)).asImageBitmap()
}
