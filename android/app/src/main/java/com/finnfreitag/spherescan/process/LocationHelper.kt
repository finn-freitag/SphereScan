package com.finnfreitag.spherescan.process

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.pm.PackageManager
import android.hardware.GeomagneticField
import android.location.Location
import android.location.LocationManager
import android.os.Build
import android.os.CancellationSignal
import com.finnfreitag.spherescan.SphereApp
import com.finnfreitag.spherescan.data.Sphere
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withTimeoutOrNull
import kotlin.coroutines.resume

/** Adds the current place to a sphere that has just been photographed. Only used when switched on in the settings. */
object LocationHelper {
    fun allowed(c: Context) = listOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION)
        .any { c.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }

    suspend fun addTo(app: SphereApp, id: String) {
        val s = app.spheres.get(id) ?: return
        if (s.lat != null || !allowed(app)) return
        val l = withTimeoutOrNull(8000) { current(app) } ?: return
        app.spheres.update(id) { it.withLocation(l) }
    }

    private fun Sphere.withLocation(l: Location): Sphere {
        // the compass shows magnetic north, photo spheres use true north
        val declination = GeomagneticField(l.latitude.toFloat(), l.longitude.toFloat(), l.altitude.toFloat(), System.currentTimeMillis()).declination
        return copy(lat = l.latitude, lon = l.longitude, heading = heading?.let { (it + declination + 360) % 360 })
    }

    @SuppressLint("MissingPermission")
    private suspend fun current(c: Context): Location? {
        val lm = c.getSystemService(LocationManager::class.java)
        val p = listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER).filter { runCatching { lm.isProviderEnabled(it) }.getOrDefault(false) }
        val recent = p.mapNotNull { runCatching { lm.getLastKnownLocation(it) }.getOrNull() }
            .filter { System.currentTimeMillis() - it.time < 120_000 && it.accuracy < 50 }.minByOrNull { it.accuracy }
        if (recent != null || Build.VERSION.SDK_INT < 30) return recent
        val provider = p.firstOrNull { it == LocationManager.NETWORK_PROVIDER } ?: p.firstOrNull() ?: return null
        return suspendCancellableCoroutine { cont ->
            val signal = CancellationSignal()
            cont.invokeOnCancellation { signal.cancel() }
            runCatching { lm.getCurrentLocation(provider, signal, c.mainExecutor) { if (cont.isActive) cont.resume(it) } }
                .onFailure { if (cont.isActive) cont.resume(null) }
        }
    }
}
