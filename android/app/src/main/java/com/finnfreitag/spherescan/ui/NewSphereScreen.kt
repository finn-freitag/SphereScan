package com.finnfreitag.spherescan.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.capture.CameraSpecs
import com.finnfreitag.spherescan.capture.CapturePlan
import com.finnfreitag.spherescan.data.CaptureMode
import kotlin.math.abs

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun NewSphereScreen(onStart: (String) -> Unit, onBack: () -> Unit) {
    val context = LocalContext.current
    val app = context.applicationContext as SphereApp
    val s by app.settings.state.collectAsState()
    val specs = remember { CameraSpecs.query(context) }
    val lens = specs.lenses.minByOrNull { abs(it.zoom - s.zoom) }!!

    Scaffold(topBar = {
        TopAppBar(title = { Text("New sphere") }, navigationIcon = { IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Back") } })
    }) { pad ->
        Column(Modifier.fillMaxSize().padding(pad).padding(horizontal = 16.dp).verticalScroll(rememberScrollState())) {
            Text("How do you want to take the photos?", style = MaterialTheme.typography.titleMedium)
            Choice(s.captureMode == CaptureMode.GUIDED, "Guided", "Move from point to point, the photos are taken automatically. For complete spheres.") {
                app.settings.update { it.copy(captureMode = CaptureMode.GUIDED) }
            }
            Choice(s.captureMode == CaptureMode.FREE, "Freehand", "Photograph what you like in any order. For parts of the sphere.") {
                app.settings.update { it.copy(captureMode = CaptureMode.FREE) }
            }
            if (specs.lenses.size > 1) {
                Spacer(Modifier.height(16.dp))
                Text("Lens", style = MaterialTheme.typography.titleMedium)
                for (l in specs.lenses) {
                    val (h, v) = specs.fov(l.zoom)
                    val n = CapturePlan.build(h, v, s.overlapPct / 100.0).size
                    Choice(l == lens, "${l.name} (${"%.1f".format(l.zoom).trimEnd('0').trimEnd(',', '.')}×)", "${l.hint} – $n photos for the whole sphere") {
                        app.settings.update { it.copy(zoom = l.zoom) }
                    }
                }
            }
            Spacer(Modifier.height(16.dp))
            Text("For the best result", style = MaterialTheme.typography.titleMedium)
            for (t in listOf(
                "Turn around the phone, not the phone around you: keep it in the same place in the air and walk around it.",
                "Begin with a direction that has something interesting – it becomes the front of the sphere.",
                "Finish neighbouring points quickly when people or cars are moving.",
                "You can stop at any time. The sphere is then made from the part you have.",
            )) Text("•  $t", Modifier.padding(top = 6.dp), style = MaterialTheme.typography.bodyMedium)
            Spacer(Modifier.height(20.dp))
            Button(onClick = { onStart(app.spheres.create(s.captureMode, lens.zoom, s).id) }, Modifier.fillMaxWidth().navigationBarsPadding()) { Text("Start") }
            Spacer(Modifier.height(16.dp))
        }
    }
}

@Composable
private fun Choice(selected: Boolean, title: String, text: String, onClick: () -> Unit) {
    Card(Modifier.fillMaxWidth().padding(top = 8.dp).clickable(onClick = onClick), colors = CardDefaults.cardColors(
        containerColor = if (selected) MaterialTheme.colorScheme.secondaryContainer else MaterialTheme.colorScheme.surfaceContainerHigh)) {
        Row(Modifier.padding(end = 14.dp, top = 8.dp, bottom = 10.dp), verticalAlignment = Alignment.CenterVertically) {
            RadioButton(selected, onClick)
            Column {
                Text(title, style = MaterialTheme.typography.titleSmall)
                Text(text, style = MaterialTheme.typography.bodySmall)
            }
        }
    }
}
