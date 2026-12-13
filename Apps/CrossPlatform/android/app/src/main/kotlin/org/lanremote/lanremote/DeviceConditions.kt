package org.lanremote.lanremote

import android.content.Context
import android.hardware.display.DisplayManager
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.os.BatteryManager
import android.os.Build
import android.os.PowerManager
import android.view.Display
import kotlin.math.roundToInt

internal fun ReadConditions(ContextValue: Context): Map<String, Any?> {
    val Network = ContextValue.getSystemService(ConnectivityManager::class.java)
    val Link = Network.getNetworkCapabilities(Network.activeNetwork)
    val Route = when {
        Link == null -> "offline"
        Link.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) -> "wifi"
        Link.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) -> "ethernet"
        Link.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) -> "cellular"
        else -> "other"
    }
    val Power = ContextValue.getSystemService(PowerManager::class.java)
    val Battery = ContextValue.getSystemService(BatteryManager::class.java)
        .getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)
    val Thermal = if (Build.VERSION.SDK_INT >= 29) Power.currentThermalStatus else null
    val Displays = ContextValue.getSystemService(DisplayManager::class.java)
    val DefaultDisplay = Displays?.getDisplay(Display.DEFAULT_DISPLAY)
    val MaxRefresh = DefaultDisplay?.supportedModes
        ?.filter {
            val Current = DefaultDisplay.mode
            it.physicalWidth == Current.physicalWidth && it.physicalHeight == Current.physicalHeight
        }
        ?.maxOfOrNull { it.refreshRate }
        ?: DefaultDisplay?.refreshRate
        ?: 60f
    return mapOf(
        "network" to Route,
        "battery" to Battery.takeIf { it in 0..100 },
        "hot" to Thermal?.let { it >= PowerManager.THERMAL_STATUS_SEVERE },
        "saving" to Power.isPowerSaveMode,
        "refreshRate" to MaxRefresh.roundToInt().coerceIn(60, 240)
    )
}
