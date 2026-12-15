package org.lanremote.lanremote

import android.app.PictureInPictureParams
import android.content.pm.PackageManager
import android.util.Rational
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.PixelCopy
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import io.flutter.embedding.android.FlutterFragmentActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodChannel

class MainActivity : FlutterFragmentActivity() {
    private val Documents by lazy { DocumentExport(this) }
    private val Notifications by lazy { TaskNotifications(this) }
    private val Gamepads by lazy { GamepadBridge(applicationContext) }
    private val AudioBridge by lazy { AudioRouteBridge(this) }
    private val Haptics by lazy { HapticsBridge(this) }
    private val NetworkWatcher by lazy { NetworkMonitor(applicationContext) }
    private val PhoneHost by lazy { org.lanremote.lanremote.phonehost.PhoneHostBridge(applicationContext) }
    private val ChannelCleanups = mutableListOf<() -> Unit>()
    private var DisplayChannel: MethodChannel? = null

    private fun EnterSessionPip(): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O ||
            !packageManager.hasSystemFeature(PackageManager.FEATURE_PICTURE_IN_PICTURE) ||
            isFinishing || isDestroyed
        ) return false
        return runCatching {
            enterPictureInPictureMode(
                PictureInPictureParams.Builder().setAspectRatio(Rational(16, 9)).build()
            )
        }.getOrDefault(false)
    }

    private var NativeDesktop: NativeDesktopPlayer? = null
    private var MulticastLock: WifiManager.MulticastLock? = null
    private var AttachedRefreshSurface: SurfaceView? = null
    private var MaxRefreshRateHz: Float = 60f

    private fun SetMulticastLock(Hold: Boolean) {
        try {
            if (Hold) {
                if (MulticastLock == null) {
                    val Wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
                    MulticastLock = Wifi?.createMulticastLock("LanRemoteDiscovery")?.apply {
                        setReferenceCounted(false)
                    }
                }
                if (MulticastLock?.isHeld == false) {
                    MulticastLock?.acquire()
                }
            } else {
                if (MulticastLock?.isHeld == true) {
                    MulticastLock?.release()
                }
            }
        } catch (_: Throwable) {
        }
    }

    private fun ApplySurfaceRefreshRate(TargetSurface: Surface?, RateHz: Float) {
        if (TargetSurface == null || !TargetSurface.isValid || RateHz <= 0f) return
        if (Build.VERSION.SDK_INT >= 31) {
            runCatching {
                TargetSurface.setFrameRate(
                    RateHz,
                    Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                    Surface.CHANGE_FRAME_RATE_ALWAYS
                )
            }
        } else if (Build.VERSION.SDK_INT >= 30) {
            runCatching {
                TargetSurface.setFrameRate(RateHz, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
            }
        }
    }

    private fun FindFirstSurfaceView(Root: View?): SurfaceView? {
        if (Root is SurfaceView) return Root
        if (Root is ViewGroup) {
            for (Index in 0 until Root.childCount) {
                val Found = FindFirstSurfaceView(Root.getChildAt(Index))
                if (Found != null) return Found
            }
        }
        return null
    }

    /// 解锁屏幕原生最高刷新率（如小米平板 144Hz / 一加 ColorOS 120Hz），同时向 Window 与 Flutter SurfaceView 投票，
    /// 避免 HyperOS / MIUI / ColorOS 将 Flutter App 界面回落到 60Hz 或 120Hz。
    private fun ApplyHighestRefreshRate() {
        val ActiveDisplay = if (Build.VERSION.SDK_INT >= 30) display
        else @Suppress("DEPRECATION") windowManager.defaultDisplay
        val Current = ActiveDisplay?.mode ?: return
        val Best = ActiveDisplay.supportedModes
            .filter { it.physicalWidth == Current.physicalWidth && it.physicalHeight == Current.physicalHeight }
            .maxByOrNull { it.refreshRate } ?: return
        MaxRefreshRateHz = Best.refreshRate
        val Params = window.attributes
        if (Params.preferredDisplayModeId != Best.modeId || Params.preferredRefreshRate != Best.refreshRate) {
            Params.preferredDisplayModeId = Best.modeId
            Params.preferredRefreshRate = Best.refreshRate
            window.attributes = Params
        }
        val Decor = window.decorView
        val SurfaceTarget = FindFirstSurfaceView(Decor)
        if (SurfaceTarget != null) {
            ApplySurfaceRefreshRate(SurfaceTarget.holder?.surface, Best.refreshRate)
            if (AttachedRefreshSurface !== SurfaceTarget) {
                AttachedRefreshSurface = SurfaceTarget
                SurfaceTarget.holder.addCallback(object : SurfaceHolder.Callback {
                    override fun surfaceCreated(holder: SurfaceHolder) {
                        ApplySurfaceRefreshRate(holder.surface, MaxRefreshRateHz)
                    }

                    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                        ApplySurfaceRefreshRate(holder.surface, MaxRefreshRateHz)
                    }

                    override fun surfaceDestroyed(holder: SurfaceHolder) {}
                })
            }
        }
    }

    /// 启用挖孔/刘海全面屏边到边延伸（Android 11+ ALWAYS，避免横屏远控左侧出现挖孔黑条）。
    private fun ApplyDisplayCutout() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        if (Build.VERSION.SDK_INT >= 28) {
            val Params = window.attributes
            val TargetMode = if (Build.VERSION.SDK_INT >= 30) {
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
            } else {
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
            if (Params.layoutInDisplayCutoutMode != TargetMode) {
                Params.layoutInDisplayCutoutMode = TargetMode
                window.attributes = Params
            }
        }
    }

    private fun CaptureWindowScreenshot(Reply: MethodChannel.Result) {
        val Decor = window?.decorView
        if (Decor == null || Decor.width <= 0 || Decor.height <= 0 || Build.VERSION.SDK_INT < 26) {
            Reply.success(null)
            return
        }
        val Bmp = Bitmap.createBitmap(Decor.width, Decor.height, Bitmap.Config.ARGB_8888)
        try {
            PixelCopy.request(window, Bmp, { Code ->
                if (Code != PixelCopy.SUCCESS) {
                    Bmp.recycle()
                    Reply.success(null)
                    return@request
                }
                Thread {
                    var SavedName: String? = null
                    try {
                        val Stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
                        val FileName = "LanRemote_$Stamp.png"
                        val Values = ContentValues().apply {
                            put(MediaStore.Images.Media.DISPLAY_NAME, FileName)
                            put(MediaStore.Images.Media.MIME_TYPE, "image/png")
                            if (Build.VERSION.SDK_INT >= 29) {
                                put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/LanRemote")
                                put(MediaStore.Images.Media.IS_PENDING, 1)
                            }
                        }
                        val Resolver = applicationContext.contentResolver
                        val Uri = Resolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, Values)
                        if (Uri != null) {
                            Resolver.openOutputStream(Uri)?.use { Out ->
                                Bmp.compress(Bitmap.CompressFormat.PNG, 100, Out)
                            }
                            if (Build.VERSION.SDK_INT >= 29) {
                                Values.clear()
                                Values.put(MediaStore.Images.Media.IS_PENDING, 0)
                                Resolver.update(Uri, Values, null, null)
                            }
                            SavedName = FileName
                        }
                    } catch (_: Throwable) {
                    } finally {
                        Bmp.recycle()
                        runOnUiThread { Reply.success(SavedName) }
                    }
                }.start()
            }, Handler(Looper.getMainLooper()))
        } catch (_: Throwable) {
            Bmp.recycle()
            Reply.success(null)
        }
    }

    private fun ApplySessionDisplay(KeepScreenOn: Boolean, Immersive: Boolean) {
        if (KeepScreenOn) {
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        } else {
            window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
        ApplyDisplayCutout()
        val Controller = WindowInsetsControllerCompat(window, window.decorView)
        if (Immersive) {
            Controller.systemBarsBehavior =
                WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            Controller.hide(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.captionBar())
        } else {
            Controller.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ApplyDisplayCutout()
        ApplyHighestRefreshRate()
        addOnPictureInPictureModeChangedListener { Info ->
            DisplayChannel?.invokeMethod("sessionPipChanged", Info.isInPictureInPictureMode)
        }
    }

    override fun onStart() {
        super.onStart()
        Gamepads.Start()
        AudioBridge.Start()
    }

    override fun onStop() {
        SetMulticastLock(false)
        AudioBridge.Stop()
        Gamepads.Stop()
        super.onStop()
    }

    override fun onPause() {
        if (Build.VERSION.SDK_INT >= 33) setRecentsScreenshotEnabled(false)
        else window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        super.onPause()
    }

    override fun onResume() {
        super.onResume()
        ApplyDisplayCutout()
        ApplyHighestRefreshRate()
        if (Build.VERSION.SDK_INT < 33) window.clearFlags(WindowManager.LayoutParams.FLAG_SECURE)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            ApplyHighestRefreshRate()
            window.decorView.post { ApplyHighestRefreshRate() }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        Notifications.HandleIntent(intent)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (event != null && Gamepads.HandleKeyEvent(event)) return true
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent?): Boolean {
        if (event != null && Gamepads.HandleKeyEvent(event)) return true
        return super.onKeyUp(keyCode, event)
    }

    override fun onGenericMotionEvent(event: MotionEvent?): Boolean {
        if (event != null && Gamepads.HandleMotionEvent(event)) return true
        return super.onGenericMotionEvent(event)
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray
    ) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        Notifications.OnPermissionResult(requestCode, grantResults)
        AudioBridge.OnPermissionResult(requestCode, grantResults)
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == DocumentExport.Request) Documents.Complete(resultCode, data)
    }

    private fun TeardownChannels() {
        for (Cleanup in ChannelCleanups) {
            runCatching { Cleanup() }
        }
        ChannelCleanups.clear()
    }

    override fun cleanUpFlutterEngine(flutterEngine: FlutterEngine) {
        TeardownChannels()
        Notifications.Unbind()
        NetworkWatcher.onCancel(null)
        AudioBridge.Destroy()
        Gamepads.Stop()
        Documents.Destroy()
        NativeDesktop?.Shutdown()
        NativeDesktop = null
        super.cleanUpFlutterEngine(flutterEngine)
    }

    override fun onDestroy() {
        SetMulticastLock(false)
        MulticastLock = null
        TeardownChannels()
        Notifications.Unbind()
        NetworkWatcher.onCancel(null)
        AudioBridge.Destroy()
        Gamepads.Stop()
        Documents.Destroy()
        NativeDesktop?.Shutdown()
        NativeDesktop = null
        if (isFinishing) {
            LiveSessionService.Stop(applicationContext)
        }
        super.onDestroy()
    }

    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        window.decorView.post { ApplyHighestRefreshRate() }
        TeardownChannels()
        NativeDesktop?.Shutdown()
        NativeDesktop = null

        val Messenger = flutterEngine.dartExecutor.binaryMessenger
        val ConditionsCh = MethodChannel(Messenger, "lanremote/conditions").apply {
            setMethodCallHandler { Call, Reply ->
                if (Call.method == "read") Reply.success(ReadConditions(applicationContext))
                else Reply.notImplemented()
            }
        }
        ChannelCleanups.add { ConditionsCh.setMethodCallHandler(null) }

        val DocumentsCh = MethodChannel(Messenger, "lanremote/documents").apply {
            setMethodCallHandler(Documents)
        }
        ChannelCleanups.add { DocumentsCh.setMethodCallHandler(null) }

        val StoreCh = MethodChannel(
            Messenger,
            "lanremote/mobile_store",
            io.flutter.plugin.common.StandardMethodCodec.INSTANCE,
            Messenger.makeBackgroundTaskQueue()
        ).apply {
            setMethodCallHandler(MobileStore(applicationContext))
        }
        ChannelCleanups.add { StoreCh.setMethodCallHandler(null) }

        val NetworkCh = EventChannel(Messenger, "lanremote/network_events").apply {
            setStreamHandler(NetworkWatcher)
        }
        ChannelCleanups.add { NetworkCh.setStreamHandler(null) }

        val NotifCh = MethodChannel(Messenger, "lanremote/notifications")
        Notifications.BindChannel(NotifCh)
        NotifCh.setMethodCallHandler(Notifications)
        Notifications.HandleIntent(intent)
        ChannelCleanups.add { NotifCh.setMethodCallHandler(null) }

        val GamepadCh = MethodChannel(Messenger, "lanremote/gamepad").apply {
            setMethodCallHandler(Gamepads)
        }
        val GamepadEv = EventChannel(Messenger, "lanremote/gamepad_events").apply {
            setStreamHandler(Gamepads)
        }
        ChannelCleanups.add { GamepadCh.setMethodCallHandler(null) }
        ChannelCleanups.add { GamepadEv.setStreamHandler(null) }

        val AudioCh = MethodChannel(Messenger, "lanremote/audio").apply {
            setMethodCallHandler(AudioBridge)
        }
        val AudioEv = EventChannel(Messenger, "lanremote/audio_events").apply {
            setStreamHandler(AudioBridge)
        }
        ChannelCleanups.add { AudioCh.setMethodCallHandler(null) }
        ChannelCleanups.add { AudioEv.setStreamHandler(null) }

        val HapticsCh = MethodChannel(Messenger, "lanremote/haptics").apply {
            setMethodCallHandler(Haptics)
        }
        ChannelCleanups.add { HapticsCh.setMethodCallHandler(null) }

        val Player = NativeDesktopPlayer(applicationContext, flutterEngine.renderer)
        NativeDesktop = Player
        val DesktopCh = MethodChannel(Messenger, "lanremote/native_desktop").apply {
            setMethodCallHandler(Player)
        }
        val DesktopEv = EventChannel(Messenger, "lanremote/native_desktop_events").apply {
            setStreamHandler(Player)
        }
        ChannelCleanups.add { DesktopCh.setMethodCallHandler(null) }
        ChannelCleanups.add { DesktopEv.setStreamHandler(null) }

        val DisplayCh = MethodChannel(Messenger, "lanremote/display").apply {
            setMethodCallHandler { Call, Reply ->
                when (Call.method) {
                    "enterSessionPip" -> Reply.success(EnterSessionPip())
                    "setSessionDisplay" -> {
                        val KeepScreenOn = Call.argument<Boolean>("keepScreenOn") ?: false
                        val Immersive = Call.argument<Boolean>("immersive") ?: false
                        runOnUiThread {
                            ApplySessionDisplay(KeepScreenOn, Immersive)
                            Reply.success(true)
                        }
                    }
                    "setMulticastLock" -> {
                        val Hold = Call.argument<Boolean>("hold") ?: false
                        SetMulticastLock(Hold)
                        Reply.success(true)
                    }
                    "captureScreenshot" -> {
                        runOnUiThread { CaptureWindowScreenshot(Reply) }
                    }
                    else -> Reply.notImplemented()
                }
            }
        }
        DisplayChannel = DisplayCh
        ChannelCleanups.add {
            DisplayChannel = null
            DisplayCh.setMethodCallHandler(null)
        }
        ChannelCleanups.add(PhoneHost.attach(flutterEngine))
    }
}
