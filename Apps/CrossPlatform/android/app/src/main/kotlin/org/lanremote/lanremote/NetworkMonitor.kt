package org.lanremote.lanremote

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.os.Handler
import android.os.Looper
import io.flutter.plugin.common.EventChannel

/** 监听 Android 网络切换事件（Wi-Fi / 蜂窝 / 以太网 / 离线）并推送至 Flutter 会话层。 */
internal class NetworkMonitor(private val AppContext: Context) : EventChannel.StreamHandler {
    private val MainHandler = Handler(Looper.getMainLooper())
    private var Sink: EventChannel.EventSink? = null
    private var Callback: ConnectivityManager.NetworkCallback? = null

    override fun onListen(Arguments: Any?, Events: EventChannel.EventSink) {
        onCancel(null)
        Sink = Events
        val Manager = AppContext.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
        if (Manager == null) {
            Emit("unknown")
            return
        }
        Emit(ReadKind(Manager))
        val Watcher = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(Network: Network) = Emit(ReadKind(Manager))
            override fun onLost(Network: Network) = Emit(ReadKind(Manager))
            override fun onCapabilitiesChanged(Network: Network, Caps: NetworkCapabilities) = Emit(ReadKind(Manager))
        }
        try {
            Manager.registerDefaultNetworkCallback(Watcher)
            Callback = Watcher
        } catch (_: Exception) {
            Emit(ReadKind(Manager))
        }
    }

    override fun onCancel(Arguments: Any?) {
        val Manager = AppContext.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
        val Watcher = Callback
        Callback = null
        if (Manager != null && Watcher != null) {
            try {
                Manager.unregisterNetworkCallback(Watcher)
            } catch (_: Exception) {
            }
        }
        Sink = null
        MainHandler.removeCallbacksAndMessages(null)
    }

    private fun ReadKind(Manager: ConnectivityManager): String {
        val Active = Manager.activeNetwork ?: return "offline"
        val Caps = Manager.getNetworkCapabilities(Active) ?: return "offline"
        return when {
            Caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) -> "wifi"
            Caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) -> "cellular"
            Caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) -> "ethernet"
            else -> "other"
        }
    }

    private fun Emit(Kind: String) {
        MainHandler.post {
            Sink?.success(mapOf("network" to Kind, "timestampMs" to System.currentTimeMillis()))
        }
    }
}
