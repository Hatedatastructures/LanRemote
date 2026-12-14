package org.lanremote.lanremote.phonehost

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.CountDownTimer
import android.os.PowerManager
import android.view.Gravity
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong

/**
 * Isolated, lock-screen-capable approval dialog displayed on the phone whenever
 * a non-same-account LAN PC attempts to control the phone while TrustedLanDirect is OFF.
 * Shows the kernel-verified real PC IP address, PC name, and fingerprint short code.
 */
class PhoneApprovalActivity : Activity() {
    companion object {
        private const val EXTRA_REQ_ID = "req_id"
        private const val EXTRA_PC_NAME = "pc_name"
        private const val EXTRA_PC_IP = "pc_ip"
        private const val EXTRA_SHORT_CODE = "short_code"
        private const val TIMEOUT_SECONDS = 30L

        private val nextId = AtomicLong(1)
        private val pending = ConcurrentHashMap<Long, CompletableFuture<Boolean>>()

        fun requestUserApproval(
            context: Context,
            pcName: String,
            realPcIp: String,
            shortCode: String
        ): Boolean {
            val reqId = nextId.getAndIncrement()
            val future = CompletableFuture<Boolean>()
            pending[reqId] = future

            // Briefly wake screen if currently asleep so the user sees the security prompt
            val pm = context.getSystemService(Context.POWER_SERVICE) as? PowerManager
            @Suppress("DEPRECATION")
            val wakeLock = pm?.newWakeLock(
                PowerManager.SCREEN_BRIGHT_WAKE_LOCK or PowerManager.ACQUIRE_CAUSES_WAKEUP,
                "LanRemote:PhoneApproval"
            )
            runCatching { wakeLock?.acquire(TIMEOUT_SECONDS * 1000L + 2000L) }

            val intent = Intent(context, PhoneApprovalActivity::class.java).apply {
                addFlags(
                    Intent.FLAG_ACTIVITY_NEW_TASK or
                        Intent.FLAG_ACTIVITY_CLEAR_TOP or
                        Intent.FLAG_ACTIVITY_EXCLUDE_FROM_RECENTS
                )
                putExtra(EXTRA_REQ_ID, reqId)
                putExtra(EXTRA_PC_NAME, pcName)
                putExtra(EXTRA_PC_IP, realPcIp)
                putExtra(EXTRA_SHORT_CODE, shortCode)
            }
            try {
                context.startActivity(intent)
                return future.get(TIMEOUT_SECONDS, TimeUnit.SECONDS)
            } catch (_: Throwable) {
                return false
            } finally {
                pending.remove(reqId)?.complete(false)
                runCatching { if (wakeLock?.isHeld == true) wakeLock.release() }
            }
        }
    }

    private var requestId = 0L
    private var decided = false
    private var timer: CountDownTimer? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (Build.VERSION.SDK_INT >= 27) {
            setShowWhenLocked(true)
            setTurnScreenOn(true)
        } else {
            @Suppress("DEPRECATION")
            window.addFlags(
                WindowManager.LayoutParams.FLAG_SHOW_WHEN_LOCKED or
                    WindowManager.LayoutParams.FLAG_TURN_SCREEN_ON
            )
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        requestId = intent.getLongExtra(EXTRA_REQ_ID, 0L)
        val pcName = intent.getStringExtra(EXTRA_PC_NAME) ?: "未知电脑"
        val pcIp = intent.getStringExtra(EXTRA_PC_IP) ?: "未知 IP"
        val shortCode = intent.getStringExtra(EXTRA_SHORT_CODE) ?: "----"

        val density = resources.displayMetrics.density
        fun dp(v: Int) = (v * density).toInt()

        val backdrop = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(Color.parseColor("#B3000000"))
            setPadding(dp(24), dp(24), dp(24), dp(24))
        }

        val cardBg = GradientDrawable().apply {
            setColor(Color.parseColor("#FFFFFF"))
            cornerRadius = dp(24).toFloat()
        }
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = cardBg
            setPadding(dp(22), dp(22), dp(22), dp(20))
            elevation = dp(12).toFloat()
        }

        val title = TextView(this).apply {
            text = "局域网远控安全确认"
            textSize = 19f
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.parseColor("#111827"))
        }
        val subtitle = TextView(this).apply {
            text = "以下局域网电脑正在请求远控本机，请仔细核对来源 IP 地址后再决定是否放行："
            textSize = 13.5f
            setTextColor(Color.parseColor("#4B5563"))
            setPadding(0, dp(8), 0, dp(14))
        }

        val infoBoxBg = GradientDrawable().apply {
            setColor(Color.parseColor("#F3F6FB"))
            cornerRadius = dp(14).toFloat()
            setStroke(dp(1), Color.parseColor("#D8E2F0"))
        }
        val infoBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = infoBoxBg
            setPadding(dp(14), dp(12), dp(14), dp(12))
        }
        val ipLabel = TextView(this).apply {
            text = "主控电脑 IP 地址（真实来源）"
            textSize = 11.5f
            setTextColor(Color.parseColor("#6B7280"))
        }
        val ipValue = TextView(this).apply {
            text = pcIp
            textSize = 22f
            typeface = Typeface.MONOSPACE
            setTypeface(Typeface.MONOSPACE, Typeface.BOLD)
            setTextColor(Color.parseColor("#0F62FE"))
            setPadding(0, dp(2), 0, dp(8))
        }
        val metaText = TextView(this).apply {
            text = "电脑名称：$pcName\n设备指纹：$shortCode"
            textSize = 13f
            setTextColor(Color.parseColor("#1F2937"))
        }
        infoBox.addView(ipLabel)
        infoBox.addView(ipValue)
        infoBox.addView(metaText)

        val countdownView = TextView(this).apply {
            text = "${TIMEOUT_SECONDS} 秒后未确认将自动拒绝"
            textSize = 12f
            setTextColor(Color.parseColor("#6B7280"))
            gravity = Gravity.CENTER
            setPadding(0, dp(12), 0, dp(14))
        }

        val actions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
        }
        val denyBg = GradientDrawable().apply {
            setColor(Color.parseColor("#F3F4F6"))
            cornerRadius = dp(12).toFloat()
        }
        val allowBg = GradientDrawable().apply {
            setColor(Color.parseColor("#0F62FE"))
            cornerRadius = dp(12).toFloat()
        }
        val denyBtn = Button(this).apply {
            text = "拒绝"
            isAllCaps = false
            textSize = 15f
            setTextColor(Color.parseColor("#111827"))
            background = denyBg
            setOnClickListener { finishWithDecision(false) }
        }
        val allowBtn = Button(this).apply {
            text = "允许远控"
            isAllCaps = false
            textSize = 15f
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
            background = allowBg
            setOnClickListener { finishWithDecision(true) }
        }
        actions.addView(denyBtn, LinearLayout.LayoutParams(0, dp(46), 1f).apply { marginEnd = dp(10) })
        actions.addView(allowBtn, LinearLayout.LayoutParams(0, dp(46), 1f))

        card.addView(title)
        card.addView(subtitle)
        card.addView(infoBox)
        card.addView(countdownView)
        card.addView(actions)

        val cardParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            LinearLayout.LayoutParams.WRAP_CONTENT
        )
        backdrop.addView(card, cardParams)
        setContentView(backdrop)

        timer = object : CountDownTimer(TIMEOUT_SECONDS * 1000L, 1000L) {
            override fun onTick(millisUntilFinished: Long) {
                val sec = (millisUntilFinished + 999L) / 1000L
                countdownView.text = "${sec} 秒后未确认将自动拒绝"
            }

            override fun onFinish() {
                finishWithDecision(false)
            }
        }.start()
    }

    private fun finishWithDecision(allowed: Boolean) {
        if (decided) return
        decided = true
        timer?.cancel()
        pending.remove(requestId)?.complete(allowed)
        finish()
    }

    override fun onDestroy() {
        timer?.cancel()
        if (!decided) {
            pending.remove(requestId)?.complete(false)
        }
        super.onDestroy()
    }
}
