package org.lanremote.lanremote

import android.Manifest
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel

/** 远控音频与麦克风状态治理：默认静音、按需申请录音权限，来电或拔出耳机自动回落静音。 */
internal class AudioRouteBridge(private val HostActivity: Activity) :
    MethodChannel.MethodCallHandler,
    EventChannel.StreamHandler {

    private val Manager = HostActivity.applicationContext.getSystemService(Context.AUDIO_SERVICE) as AudioManager
    private val MainHandler = Handler(Looper.getMainLooper())
    private var Sink: EventChannel.EventSink? = null
    private var MicMuted = true
    private var FocusRequest: AudioFocusRequest? = null
    private var PendingPermissionReply: MethodChannel.Result? = null
    private var ReceiverRegistered = false

    private val NoisyReceiver = object : BroadcastReceiver() {
        override fun onReceive(ContextValue: Context?, SourceIntent: Intent?) {
            if (SourceIntent?.action == AudioManager.ACTION_AUDIO_BECOMING_NOISY) {
                ForceMute("route_disconnected")
            }
        }
    }

    private val FocusListener = AudioManager.OnAudioFocusChangeListener { Change ->
        if (Change == AudioManager.AUDIOFOCUS_LOSS ||
            Change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT ||
            Change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK
        ) {
            // 来电或其他应用抢占音频焦点时自动静音，且结束后绝不自动恢复开麦。
            ForceMute("audio_focus_lost")
        }
    }

    fun Start() {
        if (!ReceiverRegistered) {
            val Filter = IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY)
            if (Build.VERSION.SDK_INT >= 33) {
                HostActivity.registerReceiver(NoisyReceiver, Filter, Context.RECEIVER_NOT_EXPORTED)
            } else {
                HostActivity.registerReceiver(NoisyReceiver, Filter)
            }
            ReceiverRegistered = true
        }
    }

    fun Stop() {
        if (ReceiverRegistered) {
            try {
                HostActivity.unregisterReceiver(NoisyReceiver)
            } catch (_: Exception) {
            }
            ReceiverRegistered = false
        }
        ReleaseFocus()
        MicMuted = true
    }

    fun Destroy() {
        Stop()
        Sink = null
        PendingPermissionReply = null
        MainHandler.removeCallbacksAndMessages(null)
    }

    fun OnPermissionResult(RequestCode: Int, GrantResults: IntArray) {
        if (RequestCode != PermissionRequestCode) return
        val Granted = GrantResults.isNotEmpty() && GrantResults[0] == PackageManager.PERMISSION_GRANTED
        PendingPermissionReply?.success(Granted)
        PendingPermissionReply = null
    }

    override fun onListen(Arguments: Any?, Events: EventChannel.EventSink) {
        Sink = Events
        EmitState("ready")
    }

    override fun onCancel(Arguments: Any?) {
        Sink = null
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        when (Call.method) {
            "status" -> Result.success(StateMap("query"))
            "requestMicPermission" -> {
                if (HasMicPermission()) {
                    Result.success(true)
                    return
                }
                PendingPermissionReply?.success(false)
                PendingPermissionReply = Result
                HostActivity.requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), PermissionRequestCode)
            }
            "setMicMuted" -> {
                val TargetMuted = Call.argument<Boolean>("muted") ?: true
                if (!TargetMuted && !HasMicPermission()) {
                    Result.success(StateMap("permission_required"))
                    return
                }
                MicMuted = TargetMuted
                if (!MicMuted) RequestFocus() else ReleaseFocus()
                EmitState(if (MicMuted) "muted_by_user" else "unmuted_by_user")
                Result.success(StateMap("updated"))
            }
            else -> Result.notImplemented()
        }
    }

    private fun HasMicPermission(): Boolean {
        return HostActivity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) ==
            PackageManager.PERMISSION_GRANTED
    }

    private fun ForceMute(Reason: String) {
        if (!MicMuted) {
            MicMuted = true
            ReleaseFocus()
            EmitState(Reason)
        }
    }

    private fun RequestFocus() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            ReleaseFocus()
            val Request = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_EXCLUSIVE)
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                        .build()
                )
                .setOnAudioFocusChangeListener(FocusListener)
                .build()
            FocusRequest = Request
            Manager.requestAudioFocus(Request)
        }
    }

    private fun ReleaseFocus() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            FocusRequest?.let { Manager.abandonAudioFocusRequest(it) }
            FocusRequest = null
        }
    }

    private fun StateMap(Reason: String): Map<String, Any> = mapOf(
        "muted" to MicMuted,
        "hasMicPermission" to HasMicPermission(),
        "reason" to Reason
    )

    private fun EmitState(Reason: String) {
        MainHandler.post { Sink?.success(StateMap(Reason)) }
    }

    companion object {
        const val PermissionRequestCode = 4502
    }
}
