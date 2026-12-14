package org.lanremote.lanremote.phonehost

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodChannel

/**
 * Minimal single-line Flutter bridge for the completely decoupled Android PhoneHost module.
 */
class PhoneHostBridge(private val context: Context) {
    companion object {
        private const val METHOD_CHANNEL = "org.lanremote.lanremote/phone_host"
        private const val EVENT_CHANNEL = "org.lanremote.lanremote/phone_host_events"
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private var eventSink: EventChannel.EventSink? = null
    private val stateObserver: (Map<String, Any?>) -> Unit = { snap ->
        mainHandler.post { eventSink?.success(snap) }
    }

    fun attach(engine: FlutterEngine): () -> Unit {
        val messenger = engine.dartExecutor.binaryMessenger
        val method = MethodChannel(messenger, METHOD_CHANNEL)
        val events = EventChannel(messenger, EVENT_CHANNEL)

        // 自动恢复上次开启的「允许电脑远控」前台服务（应用升级或重启后免手动重开）
        val bootPrefs = context.getSharedPreferences("lanremote_phone_host", Context.MODE_PRIVATE)
        if (bootPrefs.getBoolean("host_enabled", false) && PhoneHostService.currentInstance() == null) {
            runCatching {
                val intent = Intent(context, PhoneHostService::class.java).apply {
                    action = PhoneHostService.ACTION_START
                }
                if (Build.VERSION.SDK_INT >= 26) {
                    context.startForegroundService(intent)
                } else {
                    context.startService(intent)
                }
            }
        }

        events.setStreamHandler(object : EventChannel.StreamHandler {
            override fun onListen(arguments: Any?, sink: EventChannel.EventSink?) {
                eventSink = sink
                PhoneHostService.addStateListener(stateObserver)
                sink?.success(PhoneHostService.buildStaticSnapshot(context))
            }

            override fun onCancel(arguments: Any?) {
                PhoneHostService.removeStateListener(stateObserver)
                eventSink = null
            }
        })

        method.setMethodCallHandler { call, result ->
            val prefs = context.getSharedPreferences("lanremote_phone_host", Context.MODE_PRIVATE)
            when (call.method) {
                "getState" -> result.success(PhoneHostService.buildStaticSnapshot(context))
                "setEnabled" -> {
                    val enabled = call.argument<Boolean>("enabled") ?: false
                    prefs.edit().putBoolean("host_enabled", enabled).apply()
                    val intent = Intent(context, PhoneHostService::class.java).apply {
                        action = if (enabled) PhoneHostService.ACTION_START else PhoneHostService.ACTION_STOP
                    }
                    if (enabled && Build.VERSION.SDK_INT >= 26) {
                        context.startForegroundService(intent)
                    } else {
                        context.startService(intent)
                    }
                    // 乐观返回目标开关态，避免前台服务异步拉起前 UI 开关回弹；真实引擎就绪态由 EventChannel 随后推送。
                    val snap = PhoneHostService.buildStaticSnapshot(context).toMutableMap()
                    snap["running"] = enabled
                    result.success(snap)
                }
                "updateSettings" -> {
                    val editor = prefs.edit()
                    call.argument<Boolean>("lanShareEnabled")?.let { editor.putBoolean("lan_share", it) }
                    call.argument<Boolean>("trustedLanDirect")?.let { editor.putBoolean("trusted_lan_direct", it) }
                    call.argument<Boolean>("autoScreenOff")?.let { editor.putBoolean("auto_screen_off", it) }
                    call.argument<String>("accountTagHex")?.let { editor.putString("account_tag_hex", it) }
                    call.argument<String>("accountSecretHex")?.let { editor.putString("account_secret_hex", it) }
                    editor.apply()
                    if (PhoneHostService.currentInstance() != null) {
                        val intent = Intent(context, PhoneHostService::class.java).apply {
                            action = PhoneHostService.ACTION_UPDATE_CONFIG
                        }
                        context.startService(intent)
                    }
                    result.success(PhoneHostService.buildStaticSnapshot(context))
                }
                "disconnectController" -> {
                    PhoneHostService.currentInstance()?.disconnectActiveController()
                    result.success(true)
                }
                "enableWirelessDebugging" -> {
                    val ok = PhoneHostService.tryAutoEnableWirelessDebugging(context)
                    result.success(ok)
                }
                "openDeveloperOptions" -> {
                    runCatching {
                        val intent = Intent(Settings.ACTION_APPLICATION_DEVELOPMENT_SETTINGS).apply {
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        }
                        context.startActivity(intent)
                    }
                    result.success(true)
                }
                "requestBatteryExemption" -> {
                    runCatching {
                        if (Build.VERSION.SDK_INT >= 23) {
                            val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                                data = Uri.parse("package:${context.packageName}")
                                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                            }
                            context.startActivity(intent)
                        }
                    }
                    result.success(true)
                }
                else -> result.notImplemented()
            }
        }

        return {
            PhoneHostService.removeStateListener(stateObserver)
            eventSink = null
            method.setMethodCallHandler(null)
            events.setStreamHandler(null)
        }
    }
}
