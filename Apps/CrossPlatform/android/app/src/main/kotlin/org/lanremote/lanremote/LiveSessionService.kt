package org.lanremote.lanremote

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Color
import android.os.Build
import android.os.IBinder

internal data class LivePayload(
    val Id: String,
    val Kind: String,
    val Title: String,
    val Body: String,
    val ShortText: String,
    val Progress: Int,
    val Max: Int,
    val StartedAtMs: Long,
    val ShowChronometer: Boolean,
    val PrimaryLabel: String,
    val SecondaryLabel: String,
    val DeepLink: String
)

/**
 * 纯系统接口实况活动前台服务（零悬浮窗权限、零手搓覆盖层）：
 * - Android 16+ (API 36+)：调用官方 Live Updates API（POST_PROMOTED_NOTIFICATIONS +
 *   android.requestPromotedOngoing + setShortCriticalText + Notification.ProgressStyle），
 *   由系统原生渲染为状态栏灵动岛 / ColorOS 流体云胶囊与锁屏实况卡片；
 * - Android 14/15：走系统标准置顶实况通知卡片 + 实时计时器 + 进度条 + 快捷操作按钮 + 前台保活。
 */
class LiveSessionService : Service() {
    private val Manager by lazy {
        getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
    }
    private var StartedForeground = false

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        EnsureLiveChannel()
    }

    private fun ClearForeground() {
        if (StartedForeground) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) {
                stopForeground(STOP_FOREGROUND_REMOVE)
            } else {
                @Suppress("DEPRECATION")
                stopForeground(true)
            }
            StartedForeground = false
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ActionStop -> {
                ClearForeground()
                stopSelf()
                return START_NOT_STICKY
            }
            ActionUpdate -> {
                val Payload = ReadPayload(intent)
                val Notif = BuildLiveNotification(Payload)
                if (!StartedForeground) {
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                        startForeground(
                            NotificationId,
                            Notif,
                            ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC
                        )
                    } else {
                        startForeground(NotificationId, Notif)
                    }
                    StartedForeground = true
                } else {
                    Manager.notify(NotificationId, Notif)
                }
                return START_NOT_STICKY
            }
            else -> {
                ClearForeground()
                stopSelf()
                return START_NOT_STICKY
            }
        }
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        ClearForeground()
        stopSelf()
        super.onTaskRemoved(rootIntent)
    }

    override fun onTimeout(startId: Int, fgsType: Int) {
        ClearForeground()
        stopSelf(startId)
    }

    override fun onDestroy() {
        ClearForeground()
        super.onDestroy()
    }

    private fun EnsureLiveChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        // Android 16 Live Updates 要求渠道不能为 IMPORTANCE_MIN；采用静默 IMPORTANCE_DEFAULT 避免刷新响铃
        val Channel = NotificationChannel(
            ChannelLiveUpdates,
            "实时远控与传输活动",
            NotificationManager.IMPORTANCE_DEFAULT
        ).apply {
            description = "通过系统实况通知展示进行中的远控会话、文件传输进度与后台终端任务"
            setSound(null, null)
            enableVibration(false)
            setShowBadge(false)
            lockscreenVisibility = Notification.VISIBILITY_PRIVATE
        }
        Manager.createNotificationChannel(Channel)
    }

    private fun ReadPayload(Source: Intent): LivePayload = LivePayload(
        Id = Source.getStringExtra(ExtraId) ?: "live",
        Kind = Source.getStringExtra(ExtraKind) ?: "session",
        Title = Source.getStringExtra(ExtraTitle) ?: "LanRemote",
        Body = Source.getStringExtra(ExtraBody) ?: "",
        ShortText = Source.getStringExtra(ExtraShortText) ?: "远控中",
        Progress = Source.getIntExtra(ExtraProgress, -1),
        Max = Source.getIntExtra(ExtraMax, 100),
        StartedAtMs = Source.getLongExtra(ExtraStartedAt, 0L),
        ShowChronometer = Source.getBooleanExtra(ExtraChronometer, false),
        PrimaryLabel = Source.getStringExtra(ExtraPrimaryLabel) ?: "回到画面",
        SecondaryLabel = Source.getStringExtra(ExtraSecondaryLabel) ?: "断开连接",
        DeepLink = Source.getStringExtra(ExtraDeepLink) ?: "lanremote://live"
    )

    private fun BuildLiveNotification(Payload: LivePayload): Notification {
        val PendingFlags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE

        val OpenIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            putExtra(TaskNotifications.ExtraDeepLink, Payload.DeepLink)
        }
        val OpenPending = PendingIntent.getActivity(this, 7101, OpenIntent, PendingFlags)

        val SecondaryActionName = if (Payload.Kind == "transfer") {
            LiveActionReceiver.ActionCancel
        } else {
            LiveActionReceiver.ActionDisconnect
        }
        val SecondaryIntent = Intent(this, LiveActionReceiver::class.java).apply {
            putExtra(LiveActionReceiver.ExtraAction, SecondaryActionName)
            putExtra(LiveActionReceiver.ExtraId, Payload.Id)
            putExtra(LiveActionReceiver.ExtraDeepLink, Payload.DeepLink)
        }
        val SecondaryPending = PendingIntent.getBroadcast(this, 7102, SecondaryIntent, PendingFlags)

        val Builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, ChannelLiveUpdates)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }

        Builder.setSmallIcon(R.drawable.ic_stat_lanremote)
            .setContentTitle(Payload.Title)
            .setContentText(Payload.Body)
            .setContentIntent(OpenPending)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setAutoCancel(false)
            .setVisibility(Notification.VISIBILITY_PRIVATE)
            .setCategory(
                if (Payload.Progress >= 0) Notification.CATEGORY_PROGRESS
                else Notification.CATEGORY_SERVICE
            )
            .addAction(
                Notification.Action.Builder(
                    null,
                    Payload.PrimaryLabel.ifBlank { "回到画面" },
                    OpenPending
                ).build()
            )
            .addAction(
                Notification.Action.Builder(
                    null,
                    Payload.SecondaryLabel.ifBlank {
                        if (Payload.Kind == "transfer") "取消传输" else "断开连接"
                    },
                    SecondaryPending
                ).build()
            )

        if (Payload.ShowChronometer && Payload.StartedAtMs > 0L) {
            Builder.setWhen(Payload.StartedAtMs)
                .setShowWhen(true)
                .setUsesChronometer(true)
        }

        if (Build.VERSION.SDK_INT >= 36) {
            // Android 16 (API 36+) 官方 Live Updates 接口：交由系统原生渲染胶囊与锁屏实况卡片
            val ShortChip = Payload.ShortText.trim().take(7)
            Builder.extras.putBoolean(ExtraRequestPromotedOngoing, true)
            if (ShortChip.isNotEmpty()) {
                Builder.setShortCriticalText(ShortChip)
            }
            if (Payload.Progress >= 0 && Payload.Max > 0) {
                val SegmentColor = when (Payload.Kind) {
                    "transfer" -> Color.parseColor("#38BDF8")
                    "terminal" -> Color.parseColor("#818CF8")
                    "reconnecting" -> Color.parseColor("#F59E0B")
                    else -> Color.parseColor("#22C55E")
                }
                val Style = Notification.ProgressStyle()
                    .setStyledByProgress(true)
                    .setProgress(Payload.Progress.coerceIn(0, Payload.Max))
                    .addProgressSegment(
                        Notification.ProgressStyle.Segment(Payload.Max).setColor(SegmentColor)
                    )
                Builder.setStyle(Style)
            } else {
                Builder.setStyle(Notification.BigTextStyle().bigText(Payload.Body))
            }
        } else if (Payload.Progress >= 0 && Payload.Max > 0) {
            Builder.setProgress(Payload.Max, Payload.Progress.coerceIn(0, Payload.Max), false)
        } else {
            Builder.setStyle(Notification.BigTextStyle().bigText(Payload.Body))
        }

        return Builder.build()
    }

    companion object {
        const val NotificationId = 0x4C5201
        const val ChannelLiveUpdates = "lanremote_live_updates"

        const val ActionUpdate = "org.lanremote.lanremote.LIVE_UPDATE"
        const val ActionStop = "org.lanremote.lanremote.LIVE_STOP"

        const val ExtraId = "id"
        const val ExtraKind = "kind"
        const val ExtraTitle = "title"
        const val ExtraBody = "body"
        const val ExtraShortText = "shortText"
        const val ExtraProgress = "progress"
        const val ExtraMax = "max"
        const val ExtraStartedAt = "startedAt"
        const val ExtraChronometer = "chronometer"
        const val ExtraPrimaryLabel = "primaryLabel"
        const val ExtraSecondaryLabel = "secondaryLabel"
        const val ExtraDeepLink = "deepLink"
        const val ExtraRequestPromotedOngoing = "android.requestPromotedOngoing"

        internal fun StartOrUpdate(Context: Context, Payload: LivePayload) {
            val IntentObj = Intent(Context, LiveSessionService::class.java).apply {
                action = ActionUpdate
                putExtra(ExtraId, Payload.Id)
                putExtra(ExtraKind, Payload.Kind)
                putExtra(ExtraTitle, Payload.Title)
                putExtra(ExtraBody, Payload.Body)
                putExtra(ExtraShortText, Payload.ShortText)
                putExtra(ExtraProgress, Payload.Progress)
                putExtra(ExtraMax, Payload.Max)
                putExtra(ExtraStartedAt, Payload.StartedAtMs)
                putExtra(ExtraChronometer, Payload.ShowChronometer)
                putExtra(ExtraPrimaryLabel, Payload.PrimaryLabel)
                putExtra(ExtraSecondaryLabel, Payload.SecondaryLabel)
                putExtra(ExtraDeepLink, Payload.DeepLink)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                Context.startForegroundService(IntentObj)
            } else {
                Context.startService(IntentObj)
            }
        }

        fun Stop(Context: Context) {
            try {
                Context.stopService(Intent(Context, LiveSessionService::class.java))
            } catch (_: Exception) {
            }
        }
    }
}
