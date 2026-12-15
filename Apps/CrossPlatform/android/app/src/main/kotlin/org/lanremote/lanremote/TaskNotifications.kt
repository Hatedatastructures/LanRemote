package org.lanremote.lanremote

import android.Manifest
import android.app.Activity
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel

/** 管理传输、终端任务与会话状态通知，支持按版本去重、锁屏隐藏敏感详情及深链回跳。 */
internal class TaskNotifications(private val HostActivity: Activity) : MethodChannel.MethodCallHandler {
    private val AppContext = HostActivity.applicationContext
    private val Manager = AppContext.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
    private val MainHandler = Handler(Looper.getMainLooper())
    private val LastVersions = LinkedHashMap<String, Long>(64, 0.75f, true)
    private var PendingPermissionReply: MethodChannel.Result? = null
    private var PendingDeepLink: String? = null
    private var DeepLinkChannel: MethodChannel? = null
    private var LiveActionCallback: ((String, String) -> Unit)? = null

    init {
        EnsureChannels()
    }

    fun BindChannel(Channel: MethodChannel) {
        DeepLinkChannel = Channel
        val Callback: (String, String) -> Unit = { Action, Id ->
            MainHandler.post {
                DeepLinkChannel?.invokeMethod("liveAction", mapOf("action" to Action, "id" to Id))
            }
        }
        LiveActionCallback = Callback
        LiveIslandBus.OnAction = Callback
    }

    fun Unbind() {
        if (LiveIslandBus.OnAction === LiveActionCallback) {
            LiveIslandBus.OnAction = null
        }
        LiveActionCallback = null
        DeepLinkChannel = null
        PendingPermissionReply = null
        MainHandler.removeCallbacksAndMessages(null)
    }

    fun HandleIntent(SourceIntent: Intent?) {
        val Link = SourceIntent?.getStringExtra(ExtraDeepLink) ?: return
        PendingDeepLink = Link
        DeepLinkChannel?.invokeMethod("openTaskLink", mapOf("link" to Link), object : MethodChannel.Result {
            override fun success(result: Any?) {
                if (result == true && PendingDeepLink == Link) PendingDeepLink = null
            }
            override fun error(errorCode: String, errorMessage: String?, errorDetails: Any?) = Unit
            override fun notImplemented() = Unit
        })
    }

    fun OnPermissionResult(RequestCode: Int, GrantResults: IntArray) {
        if (RequestCode != PermissionRequestCode) return
        val Granted = GrantResults.isNotEmpty() && GrantResults[0] == PackageManager.PERMISSION_GRANTED
        PendingPermissionReply?.success(Granted)
        PendingPermissionReply = null
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        when (Call.method) {
            "hasPermission" -> Result.success(HasPermission())
            "requestPermission" -> {
                if (Build.VERSION.SDK_INT < 33 || HasPermission()) {
                    Result.success(true)
                    return
                }
                PendingPermissionReply?.success(false)
                PendingPermissionReply = Result
                HostActivity.requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), PermissionRequestCode)
            }
            "consumePendingLink" -> {
                Result.success(PendingDeepLink)
                PendingDeepLink = null
            }
            "notify" -> {
                val Id = Call.argument<String>("id") ?: ""
                if (Id.isEmpty()) {
                    Result.success(false)
                    return
                }
                val Version = (Call.argument<Number>("version") ?: 0).toLong()
                val Previous = LastVersions[Id]
                if (Previous != null && Version > 0 && Version <= Previous) {
                    Result.success(false)
                    return
                }
                if (Version > 0) {
                    LastVersions[Id] = Version
                    while (LastVersions.size > 256) {
                        val Oldest = LastVersions.entries.firstOrNull()?.key ?: break
                        LastVersions.remove(Oldest)
                    }
                }
                if (!HasPermission()) {
                    Result.success(false)
                    return
                }
                val Channel = Call.argument<String>("channel") ?: ChannelTask
                val Title = Call.argument<String>("title") ?: "LanRemote"
                val Body = Call.argument<String>("body") ?: ""
                val Progress = Call.argument<Int>("progress") ?: -1
                val Max = Call.argument<Int>("max") ?: 100
                val Ongoing = Call.argument<Boolean>("ongoing") ?: false
                val DeepLink = Call.argument<String>("deepLink") ?: "lanremote://tasks/$Id"
                ShowNotification(Id, Channel, Title, Body, Progress, Max, Ongoing, DeepLink)
                Result.success(true)
            }
            "cancel" -> {
                val Id = Call.argument<String>("id") ?: ""
                if (Id.isNotEmpty()) {
                    Manager.cancel(Id.hashCode())
                    LastVersions.remove(Id)
                }
                Result.success(null)
            }
            "cancelAll" -> {
                Manager.cancelAll()
                LastVersions.clear()
                LiveSessionService.Stop(HostActivity.applicationContext)
                Result.success(null)
            }
            "liveCapabilities" -> {
                val PromotedSupported = Build.VERSION.SDK_INT >= 36
                val CanPostPromoted = if (Build.VERSION.SDK_INT >= 36) {
                    Manager.canPostPromotedNotifications()
                } else {
                    false
                }
                Result.success(
                    mapOf(
                        "sdkInt" to Build.VERSION.SDK_INT,
                        "promotedSupported" to PromotedSupported,
                        "canPostPromoted" to CanPostPromoted,
                        "hasNotificationPermission" to HasPermission()
                    )
                )
            }
            "openNotificationSettings" -> {
                try {
                    val IntentObj = Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).apply {
                        putExtra(Settings.EXTRA_APP_PACKAGE, HostActivity.packageName)
                    }
                    HostActivity.startActivity(IntentObj)
                    Result.success(true)
                } catch (_: Exception) {
                    Result.success(false)
                }
            }
            "updateLiveActivity" -> {
                if (!HasPermission()) {
                    Result.success(false)
                    return
                }
                val Payload = LivePayload(
                    Id = Call.argument<String>("id") ?: "live",
                    Kind = Call.argument<String>("kind") ?: "session",
                    Title = Call.argument<String>("title") ?: "LanRemote",
                    Body = Call.argument<String>("body") ?: "",
                    ShortText = Call.argument<String>("shortText") ?: "远控中",
                    Progress = Call.argument<Int>("progress") ?: -1,
                    Max = Call.argument<Int>("max") ?: 100,
                    StartedAtMs = (Call.argument<Number>("startedAtMs") ?: System.currentTimeMillis()).toLong(),
                    ShowChronometer = Call.argument<Boolean>("showChronometer") ?: false,
                    PrimaryLabel = Call.argument<String>("primaryLabel") ?: "回到画面",
                    SecondaryLabel = Call.argument<String>("secondaryLabel") ?: "断开连接",
                    DeepLink = Call.argument<String>("deepLink") ?: "lanremote://live"
                )
                try {
                    LiveSessionService.StartOrUpdate(HostActivity.applicationContext, Payload)
                    Result.success(true)
                } catch (_: Exception) {
                    Result.success(false)
                }
            }
            "stopLiveActivity" -> {
                LiveSessionService.Stop(HostActivity.applicationContext)
                Result.success(true)
            }
            else -> Result.notImplemented()
        }
    }

    private fun HasPermission(): Boolean {
        if (Build.VERSION.SDK_INT < 33) return true
        return HostActivity.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) ==
            PackageManager.PERMISSION_GRANTED
    }

    private fun EnsureChannels() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val Definitions = listOf(
            Triple(ChannelSession, "远控会话", NotificationManager.IMPORTANCE_LOW),
            Triple(ChannelTransfer, "文件传输", NotificationManager.IMPORTANCE_LOW),
            Triple(ChannelTask, "终端与批量任务", NotificationManager.IMPORTANCE_DEFAULT)
        )
        for ((Id, Name, Importance) in Definitions) {
            val Channel = NotificationChannel(Id, Name, Importance).apply {
                lockscreenVisibility = Notification.VISIBILITY_PRIVATE
            }
            Manager.createNotificationChannel(Channel)
        }
    }

    private fun ShowNotification(
        Id: String,
        ChannelId: String,
        Title: String,
        Body: String,
        Progress: Int,
        Max: Int,
        Ongoing: Boolean,
        DeepLink: String
    ) {
        val SafeChannel = when (ChannelId) {
            ChannelSession, ChannelTransfer, ChannelTask -> ChannelId
            else -> ChannelTask
        }
        val OpenIntent = Intent(HostActivity, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            putExtra(ExtraDeepLink, DeepLink)
        }
        val PendingFlags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        val TapIntent = PendingIntent.getActivity(HostActivity, Id.hashCode(), OpenIntent, PendingFlags)

        val Builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(HostActivity, SafeChannel)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(HostActivity)
        }
        Builder.setSmallIcon(HostActivity.applicationInfo.icon)
            .setContentTitle(Title)
            .setContentText(Body)
            .setContentIntent(TapIntent)
            .setAutoCancel(!Ongoing)
            .setOngoing(Ongoing)
            .setOnlyAlertOnce(Ongoing)
            .setVisibility(Notification.VISIBILITY_PRIVATE)

        if (Progress >= 0 && Max > 0) {
            Builder.setProgress(Max, Progress.coerceIn(0, Max), false)
        }
        // Android 16+ Live Update promotion
        if (Ongoing && Build.VERSION.SDK_INT >= 36) {
            Builder.extras.putBoolean(LiveSessionService.ExtraRequestPromotedOngoing, true)
        }
        Manager.notify(Id.hashCode(), Builder.build())
    }

    companion object {
        const val PermissionRequestCode = 4501
        const val ChannelSession = "session"
        const val ChannelTransfer = "transfer"
        const val ChannelTask = "task"
        internal const val ExtraDeepLink = "lanremote_deep_link"
    }
}
