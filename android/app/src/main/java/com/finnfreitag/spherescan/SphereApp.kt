package com.finnfreitag.spherescan

import android.app.Application
import androidx.lifecycle.DefaultLifecycleObserver
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.ProcessLifecycleOwner
import com.finnfreitag.spherescan.data.SettingsStore
import com.finnfreitag.spherescan.data.SphereState
import com.finnfreitag.spherescan.data.SphereStore
import com.finnfreitag.spherescan.export.Exporter
import com.finnfreitag.spherescan.process.Processor
import java.io.File

class SphereApp : Application() {
    lateinit var settings: SettingsStore
    lateinit var spheres: SphereStore
    lateinit var processor: Processor
    lateinit var exporter: Exporter
    @Volatile var isInForeground = false

    override fun onCreate() {
        super.onCreate()
        settings = SettingsStore(this)
        spheres = SphereStore(this)
        processor = Processor(this, spheres)
        exporter = Exporter(this, spheres)
        // spheres that were processing when the app was killed
        for (s in spheres.spheres.value) if (s.state == SphereState.PROCESSING) {
            spheres.update(s.id) {
                it.copy(state = if (it.resultFile != null) SphereState.DONE else SphereState.FAILED,
                    error = "Processing was interrupted. Please start it again.")
            }
        }
        File(cacheDir, "export").deleteRecursively()
        ProcessLifecycleOwner.get().lifecycle.addObserver(object : DefaultLifecycleObserver {
            override fun onStart(owner: LifecycleOwner) { isInForeground = true }
            override fun onStop(owner: LifecycleOwner) { isInForeground = false }
        })
    }
}
