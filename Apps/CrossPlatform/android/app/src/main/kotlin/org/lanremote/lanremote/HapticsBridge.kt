package org.lanremote.lanremote

import android.app.Activity
import android.os.Build
import android.view.HapticFeedbackConstants
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel

/**
 * 原生系统 O-Haptics 触觉引擎：
 * 直接通过主线程 View.performHapticFeedback 调用 ColorOS / Android 框架层
 * 硬件标定的清脆预烘焙波形（OplusPrebakedSegment），与系统开关、导航栏同源。
 */
internal class HapticsBridge(private val HostActivity: Activity) : MethodChannel.MethodCallHandler {
    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        if (Call.method != "play") {
            Result.notImplemented()
            return
        }
        val Kind = Call.argument<String>("kind") ?: "detent"
        Play(Kind)
        Result.success(true)
    }

    private fun Play(Kind: String) {
        val Constant = when (Kind) {
            // 导航切换 / 分段器 / 开关关闭：清脆极短机械刻度感
            "detent", "toggle_off", "tap", "soft" -> HapticFeedbackConstants.CLOCK_TICK
            // 开关开启 / 进入远控 / 扫码锁定：干脆利落主点击
            "toggle_on", "confirm" -> HapticFeedbackConstants.KEYBOARD_TAP
            // 拒绝 / 输错
            "reject" -> if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                HapticFeedbackConstants.REJECT
            } else {
                HapticFeedbackConstants.LONG_PRESS
            }
            else -> HapticFeedbackConstants.CLOCK_TICK
        }
        HostActivity.runOnUiThread {
            val Decor = HostActivity.window?.decorView ?: return@runOnUiThread
            @Suppress("DEPRECATION")
            Decor.performHapticFeedback(
                Constant,
                HapticFeedbackConstants.FLAG_IGNORE_VIEW_SETTING
            )
        }
    }
}
