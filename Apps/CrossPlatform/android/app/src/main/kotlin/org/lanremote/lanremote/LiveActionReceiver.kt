package org.lanremote.lanremote

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent

/** 全局系统实况通知快捷操作总线，避免静态持有 Activity。 */
internal object LiveIslandBus {
    @Volatile
    var OnAction: ((action: String, id: String) -> Unit)? = null

    fun Dispatch(action: String, id: String) {
        OnAction?.invoke(action, id)
    }
}

/** 接收系统实况通知展开卡片上的快捷动作（断开、取消传输、回到画面）。 */
class LiveActionReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val Action = intent.getStringExtra(ExtraAction) ?: return
        val Id = intent.getStringExtra(ExtraId) ?: ""
        if (Action == ActionOpen) {
            val Launch = Intent(context, MainActivity::class.java).apply {
                flags = Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_SINGLE_TOP or
                    Intent.FLAG_ACTIVITY_CLEAR_TOP
                putExtra(TaskNotifications.ExtraDeepLink, intent.getStringExtra(ExtraDeepLink) ?: "lanremote://live/$Id")
            }
            context.startActivity(Launch)
            return
        }
        LiveIslandBus.Dispatch(Action, Id)
        if (Action == ActionDisconnect || Action == ActionCancel) {
            LiveSessionService.Stop(context)
        }
    }

    companion object {
        const val ExtraAction = "org.lanremote.lanremote.EXTRA_LIVE_ACTION"
        const val ExtraId = "org.lanremote.lanremote.EXTRA_LIVE_ID"
        const val ExtraDeepLink = "org.lanremote.lanremote.EXTRA_LIVE_DEEPLINK"
        const val ActionOpen = "open"
        const val ActionDisconnect = "disconnect"
        const val ActionCancel = "cancel"
    }
}
