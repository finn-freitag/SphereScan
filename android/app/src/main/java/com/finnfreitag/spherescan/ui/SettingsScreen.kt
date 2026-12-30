package com.finnfreitag.spherescan.ui

import android.Manifest
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import com.finnfreitag.spherescan.BuildConfig
import com.finnfreitag.spherescan.NativeLib
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.data.AppSettings
import com.finnfreitag.spherescan.data.OutputFormat
import com.finnfreitag.spherescan.data.ProcessingTarget
import com.finnfreitag.spherescan.process.LocationHelper
import com.finnfreitag.spherescan.process.ServerClient
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun SettingsScreen(onBack: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as SphereApp
    val s by app.settings.state.collectAsState()
    val scope = rememberCoroutineScope()
    var serverTest by remember { mutableStateOf<String?>(null) }
    var confirmReset by remember { mutableStateOf(false) }
    fun set(f: (AppSettings) -> AppSettings) = app.settings.update(f)
    val askLocation = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) {
        set { it.copy(saveLocation = LocationHelper.allowed(context)) }
    }

    Scaffold(topBar = {
        TopAppBar(title = { Text("Settings") }, navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") } })
    }) { pad ->
        Column(Modifier.fillMaxSize().padding(pad).padding(horizontal = 16.dp).verticalScroll(rememberScrollState())) {
            Hint("The defaults are good for almost every place.")

            Section("Taking photos")
            Toggle("Take photos automatically at the points", s.autoCapture) { v -> set { it.copy(autoCapture = v) } }
            Toggle("Shutter sound", s.shutterSound) { v -> set { it.copy(shutterSound = v) } }
            Label("Overlap between photos: ${s.overlapPct} %")
            Slider(s.overlapPct.toFloat(), { v -> set { it.copy(overlapPct = (v / 5).roundToInt() * 5) } }, valueRange = 25f..60f, steps = 6)
            Hint("More overlap means more photos and cleaner joints, useful indoors with things close by.")
            Toggle("Same exposure for all photos", s.lockExposure) { v -> set { it.copy(lockExposure = v) } }
            Hint("Off: the camera adapts to bright and dark directions and the brightness is matched afterwards, which keeps more detail.")
            Toggle("Save the location", s.saveLocation) { v ->
                if (v && !LocationHelper.allowed(context)) askLocation.launch(arrayOf(Manifest.permission.ACCESS_COARSE_LOCATION, Manifest.permission.ACCESS_FINE_LOCATION))
                else set { it.copy(saveLocation = v) }
            }

            Section("Processing")
            Label("Where to stitch")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Chip(s.processing == ProcessingTarget.AUTO, "Automatic") { set { it.copy(processing = ProcessingTarget.AUTO) } }
                Chip(s.processing == ProcessingTarget.DEVICE, "This device") { set { it.copy(processing = ProcessingTarget.DEVICE) } }
                Chip(s.processing == ProcessingTarget.SERVER, "Server") { set { it.copy(processing = ProcessingTarget.SERVER) } }
            }
            Hint("Automatic uses your server when it can be reached, otherwise this device. The server works with larger pictures and makes results in full resolution.")
            Spacer(Modifier.height(8.dp))
            OutlinedTextField(s.serverUrl, { v -> set { it.copy(serverUrl = v.trim()) } }, label = { Text("Server URL") },
                placeholder = { Text("https://sphere.example.com") }, singleLine = true, modifier = Modifier.fillMaxWidth(),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri))
            OutlinedTextField(s.serverToken, { v -> set { it.copy(serverToken = v.trim()) } }, label = { Text("Access token (optional)") },
                singleLine = true, modifier = Modifier.fillMaxWidth(), visualTransformation = PasswordVisualTransformation())
            Row(verticalAlignment = Alignment.CenterVertically) {
                TextButton(enabled = s.serverConfigured, onClick = {
                    serverTest = "Testing…"
                    scope.launch {
                        serverTest = withContext(Dispatchers.IO) {
                            runCatching { ServerClient(s.serverUrl, s.serverToken).info() }
                                .fold({ "Connected: ${it.optString("name")} ${it.optString("version")}" }, { "Failed: ${it.message}" })
                        }
                    }
                }) { Text("Test connection") }
                serverTest?.let { Text(it, style = MaterialTheme.typography.bodySmall) }
            }
            Label("Width of results made on this device")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                for ((w, name) in listOf(0 to "Automatic", 4096 to "4096", 6144 to "6144", 8192 to "8192", -1 to "Full")) {
                    Chip(s.deviceWidth == w, name) { set { it.copy(deviceWidth = w) } }
                }
            }
            Toggle("Correct shifts of close objects (parallax)", s.parallax) { v -> set { it.copy(parallax = v) } }
            Toggle("Straighten the horizon", s.level) { v -> set { it.copy(level = v) } }

            Section("Result")
            Label("File format of new spheres")
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Chip(s.outputFormat == OutputFormat.JPEG, "JPG") { set { it.copy(outputFormat = OutputFormat.JPEG) } }
                Chip(s.outputFormat == OutputFormat.PNG, "PNG") { set { it.copy(outputFormat = OutputFormat.PNG) } }
            }
            Label("JPG quality: ${s.jpegQuality}")
            Slider(s.jpegQuality.toFloat(), { v -> set { it.copy(jpegQuality = v.roundToInt()) } }, valueRange = 70f..100f)

            Spacer(Modifier.height(16.dp))
            OutlinedButton(onClick = { confirmReset = true }) { Text("Reset to defaults") }
            Spacer(Modifier.height(16.dp))
            Hint("SphereScan ${BuildConfig.VERSION_NAME} · core ${runCatching { NativeLib.version() }.getOrDefault("?")}")
            Spacer(Modifier.height(32.dp))
        }
    }
    if (confirmReset) AlertDialog(
        onDismissRequest = { confirmReset = false },
        title = { Text("Reset settings?") },
        text = { Text("All settings return to their defaults. The server address is cleared too.") },
        confirmButton = { TextButton(onClick = { app.settings.reset(); confirmReset = false }) { Text("Reset") } },
        dismissButton = { TextButton(onClick = { confirmReset = false }) { Text("Cancel") } },
    )
}
