package com.finnfreitag.spherescan

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.navigation.NavType
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.compose.rememberNavController
import androidx.navigation.navArgument
import com.finnfreitag.spherescan.capture.CaptureScreen
import com.finnfreitag.spherescan.process.ProcessingService
import com.finnfreitag.spherescan.ui.HomeScreen
import com.finnfreitag.spherescan.ui.NewSphereScreen
import com.finnfreitag.spherescan.ui.SettingsScreen
import com.finnfreitag.spherescan.ui.SphereScreen
import com.finnfreitag.spherescan.ui.ViewerScreen

class MainActivity : ComponentActivity() {
    /** Volume keys are the shutter while taking photos. */
    var onVolumeKey: (() -> Unit)? = null
    private val openSphere = mutableStateOf<String?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        if (savedInstanceState == null) openSphere.value = intent?.getStringExtra(ProcessingService.EXTRA_SPHERE)
        setContent { SphereTheme { AppNav(openSphere.value) { openSphere.value = null } } }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        intent.getStringExtra(ProcessingService.EXTRA_SPHERE)?.let { openSphere.value = it }
    }

    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        val f = onVolumeKey
        if (f != null && (e.keyCode == KeyEvent.KEYCODE_VOLUME_DOWN || e.keyCode == KeyEvent.KEYCODE_VOLUME_UP)) {
            if (e.action == KeyEvent.ACTION_DOWN && e.repeatCount == 0) f()
            return true
        }
        return super.dispatchKeyEvent(e)
    }
}

@Composable
fun SphereTheme(content: @Composable () -> Unit) {
    val dark = isSystemInDarkTheme()
    val ctx = LocalContext.current
    val scheme = if (Build.VERSION.SDK_INT >= 31) {
        if (dark) dynamicDarkColorScheme(ctx) else dynamicLightColorScheme(ctx)
    } else if (dark) darkColorScheme(primary = Color(0xFF7CC4E0)) else lightColorScheme(primary = Color(0xFF0B4F6C))
    MaterialTheme(colorScheme = scheme, content = content)
}

@Composable
fun AppNav(openSphere: String?, opened: () -> Unit) {
    val nav = rememberNavController()
    LaunchedEffect(openSphere) {
        if (openSphere != null) {
            nav.navigate("sphere/$openSphere") { popUpTo("home") }
            opened()
        }
    }
    val app = LocalContext.current.applicationContext as SphereApp
    NavHost(nav, startDestination = "home") {
        composable("home") {
            HomeScreen(onNew = { nav.navigate("new") }, onOpen = { nav.navigate("sphere/$it") }, onSettings = { nav.navigate("settings") })
        }
        composable("new") {
            NewSphereScreen(onStart = { id -> nav.navigate("capture/$id") { popUpTo("home") } }, onBack = { nav.popBackStack() })
        }
        composable("capture/{id}") { e ->
            val id = e.arguments?.getString("id")!!
            CaptureScreen(
                sphereId = id,
                onFinish = { nav.navigate("sphere/$id?process=true") { popUpTo("home") } },
                onLater = { nav.popBackStack("home", inclusive = false) },
                onDiscard = {
                    nav.popBackStack("home", inclusive = false)
                    app.spheres.delete(id)
                },
            )
        }
        composable("sphere/{id}?process={process}",
            arguments = listOf(navArgument("process") { type = NavType.BoolType; defaultValue = false })) { e ->
            val id = e.arguments?.getString("id")!!
            SphereScreen(
                sphereId = id,
                autoProcess = e.arguments?.getBoolean("process") == true,
                onBack = { nav.popBackStack("home", inclusive = false) },
                onCapture = { nav.navigate("capture/$id") { popUpTo("home") } },
                onView = { nav.navigate("viewer/$id") },
            )
        }
        composable("viewer/{id}") { e -> ViewerScreen(e.arguments?.getString("id")!!, onBack = { nav.popBackStack() }) }
        composable("settings") { SettingsScreen(onBack = { nav.popBackStack() }) }
    }
}

/** Asks for notifications (finished in the background) once processing starts. */
fun needsNotificationPermission(ctx: android.content.Context) = Build.VERSION.SDK_INT >= 33 &&
    ctx.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
