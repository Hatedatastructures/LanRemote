package org.lanremote.lanremote

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.util.Base64
import android.util.Log
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import io.flutter.view.TextureRegistry
import org.lanremote.lanremote.desktop.DesktopAudioEngine
import org.lanremote.lanremote.desktop.DesktopInputDispatcher
import org.lanremote.lanremote.desktop.DesktopTelemetryTracker
import org.lanremote.lanremote.desktop.DesktopTransportClient
import org.lanremote.lanremote.desktop.DesktopWireProtocol
import org.lanremote.lanremote.desktop.MediaCodecVideoDecoder
import org.lanremote.lanremote.desktop.SessionInputChannel
import java.util.concurrent.CancellationException
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * 原生零拷贝超低延迟远控解码与音频引擎门面（Flutter MethodChannel / EventChannel 协调入口）：
 * - 编排传输层（TCP AES-256-GCM + UDP RS-FEC/NACK）、MediaCodec 硬件低延迟解码、48kHz 音频/语音、
 *   输入合并与陀螺仪体感派发、以及帧率/延迟遥测统计。
 */
internal class NativeDesktopPlayer(
    private val AppContext: Context,
    private val Renderer: TextureRegistry,
) : MethodChannel.MethodCallHandler, EventChannel.StreamHandler {

    companion object {
        private const val Tag = "LrNativeDesktop"
    }

    private val Main = Handler(Looper.getMainLooper())
    private val Closed = AtomicBoolean(false)
    private val LifecycleExec = Executors.newSingleThreadExecutor()
    private val SessionLock = Any()
    private val InputDispatcher: DesktopInputDispatcher = DesktopInputDispatcher(
        AppContext = AppContext,
        Closed = Closed,
        ActiveChannelProvider = { synchronized(SessionLock) { Active?.InputChannel } },
    )

    @Volatile
    private var EventSink: EventChannel.EventSink? = null

    private var Active: DesktopSession? = null

    override fun onListen(Arguments: Any?, Events: EventChannel.EventSink?) {
        EventSink = Events
    }

    override fun onCancel(Arguments: Any?) {
        EventSink = null
    }

    private fun ExecuteLifecycle(Task: () -> Unit) {
        if (Closed.get() || LifecycleExec.isShutdown) return
        try {
            LifecycleExec.execute(Task)
        } catch (_: Throwable) {
        }
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        when (Call.method) {
            "start" -> HandleStart(Call, Result)
            "sendInput" -> {
                InputDispatcher.DispatchPacket(Call.argument<ByteArray>("packet"))
                Result.success(true)
            }
            "setBitrate" -> {
                val Kbps = Call.argument<Int>("kbps") ?: 0
                val Current = synchronized(SessionLock) { Active }
                if (Kbps > 0 && Current != null) Current.SetBitrate(Kbps)
                Result.success(true)
            }
            "setStreamPerformance" -> {
                val FullFps = Call.argument<Boolean>("fullFps") ?: false
                val FullBitrate = Call.argument<Boolean>("fullBitrate") ?: false
                synchronized(SessionLock) { Active }?.SetStreamPerformance(FullFps, FullBitrate)
                Result.success(true)
            }
            "setAudioEnabled" -> {
                val Enabled = Call.argument<Boolean>("enabled") ?: true
                synchronized(SessionLock) { Active }?.SetAudioEnabled(Enabled)
                Result.success(true)
            }
            "setMicEnabled" -> {
                val Enabled = Call.argument<Boolean>("enabled") ?: false
                synchronized(SessionLock) { Active }?.SetMicEnabled(Enabled)
                Result.success(true)
            }
            "setGyroAim" -> {
                val Enabled = Call.argument<Boolean>("enabled") ?: false
                val Sens = (Call.argument<Number>("sensitivity") ?: 1.0).toFloat()
                InputDispatcher.UpdateGyro(Enabled, Sens)
                Result.success(true)
            }
            "requestKeyframe" -> {
                synchronized(SessionLock) { Active }?.RequestKeyframe()
                Result.success(true)
            }
            "stop" -> {
                val RequestedGen = Call.argument<Int>("generation") ?: 0
                val Previous = synchronized(SessionLock) {
                    val Old = Active
                    if (Old != null && (RequestedGen == 0 || Old.Generation == RequestedGen)) {
                        Active = null
                        Old
                    } else {
                        null
                    }
                }
                if (Previous != null) {
                    InputDispatcher.UpdateGyro(false, 1.0f)
                    // 立即同步打断正在进行的 TCP connect，避免返回键卡等 5 秒超时
                    Previous.AbortConnectNow()
                    ExecuteLifecycle { Previous.Stop() }
                }
                Result.success(true)
            }
            else -> Result.notImplemented()
        }
    }

    private fun HandleStart(Call: MethodCall, Result: MethodChannel.Result) {
        if (Closed.get()) {
            Result.error("closed", "原生解码器已关闭", null)
            return
        }
        val Host = Call.argument<String>("host") ?: ""
        val Port = Call.argument<Int>("port") ?: 0
        val UdpPort = Call.argument<Int>("udpPort") ?: 0
        val KeyB64 = Call.argument<String>("key") ?: ""
        val Width = Call.argument<Int>("width") ?: 1920
        val Height = Call.argument<Int>("height") ?: 1080
        val Fps = Call.argument<Int>("fps") ?: 120
        val CodecKind = (Call.argument<String>("codec") ?: "h264").lowercase()
        val AudioEnabled = Call.argument<Boolean>("audioEnabled") ?: true
        val Hdr = Call.argument<Boolean>("hdr") ?: false
        val FullFps = Call.argument<Boolean>("fullFps") ?: false
        val FullBitrate = Call.argument<Boolean>("fullBitrate") ?: false
        val Generation = Call.argument<Int>("generation") ?: 0
        if (Host.isEmpty() || Port <= 0 || KeyB64.isEmpty()) {
            Result.error("args", "无效的原生串流参数", null)
            return
        }
        // SurfaceProducer 必须在主线程创建
        val Producer = Renderer.createSurfaceProducer()
        Producer.setSize(Width, Height)
        val TextureId = Producer.id()

        ExecuteLifecycle {
            var Next: DesktopSession? = null
            try {
                val KeyBytes = Base64.decode(KeyB64, Base64.DEFAULT)
                Next = DesktopSession(
                    Host = Host,
                    Port = Port,
                    UdpPort = UdpPort,
                    KeyBytes = KeyBytes,
                    Width = Width,
                    Height = Height,
                    Fps = Fps,
                    CodecKind = CodecKind,
                    InitialAudioEnabled = AudioEnabled,
                    Hdr = Hdr,
                    InitialFullFps = FullFps,
                    InitialFullBitrate = FullBitrate,
                    Generation = Generation,
                    Producer = Producer,
                )
                val Previous = synchronized(SessionLock) {
                    if (Closed.get()) throw CancellationException("player closed")
                    val Old = Active
                    Active = Next
                    Old
                }
                Previous?.Stop()
                Next.Start()
                Main.post {
                    Result.success(
                        mapOf(
                            "textureId" to TextureId,
                            "decoder" to Next.DecoderName,
                        ),
                    )
                }
            } catch (Error: Throwable) {
                Log.e(Tag, "NativeDesktop start failed: ${Error.message}", Error)
                if (Next != null) {
                    synchronized(SessionLock) {
                        if (Active === Next) Active = null
                    }
                    Next.Stop()
                } else {
                    Main.post { runCatching { Producer.release() } }
                }
                Main.post {
                    Result.error("start", Error.message ?: "原生解码启动失败", null)
                }
            }
        }
    }

    fun Shutdown() {
        if (!Closed.compareAndSet(false, true)) return
        InputDispatcher.Shutdown()
        EventSink = null
        Main.removeCallbacksAndMessages(null)
        val Previous = synchronized(SessionLock) {
            val Old = Active
            Active = null
            Old
        }
        Previous?.AbortConnectNow()
        Previous?.Stop()
        LifecycleExec.shutdownNow()
    }

    private fun EmitEvent(Payload: Map<String, Any?>) {
        if (Closed.get()) return
        Main.post { EventSink?.success(Payload) }
    }

    private inner class DesktopSession(
        Host: String,
        Port: Int,
        UdpPort: Int,
        KeyBytes: ByteArray,
        Width: Int,
        Height: Int,
        Fps: Int,
        CodecKind: String,
        InitialAudioEnabled: Boolean,
        Hdr: Boolean,
        private val InitialFullFps: Boolean,
        private val InitialFullBitrate: Boolean,
        val Generation: Int,
        Producer: TextureRegistry.SurfaceProducer,
    ) {
        private val Running = AtomicBoolean(true)
        private val Stopped = AtomicBoolean(false)
        private val LostEmitted = AtomicBoolean(false)
        private val Telemetry = DesktopTelemetryTracker()

        private val VideoDecoder = MediaCodecVideoDecoder(
            InitialWidth = Width,
            InitialHeight = Height,
            Fps = Fps,
            CodecKind = CodecKind,
            Hdr = Hdr,
            Generation = Generation,
            Producer = Producer,
            Main = Main,
            Running = Running,
            Telemetry = Telemetry,
            Emit = { Payload -> EmitEvent(Payload) },
            OnRequestKeyframe = { RequestKeyframe() },
            OnFatal = { Reason -> NotifyLost(Reason) },
        )

        private val Audio: DesktopAudioEngine = DesktopAudioEngine(
            InitialAudioEnabled = InitialAudioEnabled,
            Running = Running,
            OnVoiceEncoded = { Adpcm -> Transport.SendVoicePacket(Adpcm) },
        )

        private val Transport: DesktopTransportClient = DesktopTransportClient(
            AppContext = AppContext,
            Host = Host,
            Port = Port,
            UdpPort = UdpPort,
            KeyBytes = KeyBytes,
            Running = Running,
            OnVideoPlainFrame = { PlainBuf, PlainLen -> VideoDecoder.EnqueueVideoAu(PlainBuf, PlainLen) },
            OnAudioPcm = { PlainBuf, Offset, Length -> Audio.EnqueuePcm(PlainBuf, Offset, Length) },
            OnAudioAdpcm = { AdpcmBuf, Offset, Length -> Audio.EnqueueAdpcm(AdpcmBuf, Offset, Length) },
            OnRttSampleMs = { SampleMs -> Telemetry.RecordRttSampleMs(SampleMs) },
            OnDisplayChanged = { Change ->
                VideoDecoder.OnDisplayChanged(Change.Width, Change.Height)
                EmitEvent(
                    mapOf(
                        "type" to "displayChanged",
                        "generation" to Generation,
                        "value" to mapOf(
                            "width" to Change.Width,
                            "height" to Change.Height,
                            "displayId" to Change.DisplayId,
                        ),
                    ),
                )
            },
            OnWireBytesReceived = { Bytes -> Telemetry.RecordReceivedBytes(Bytes) },
            OnTransportLost = { Reason -> NotifyLost(Reason) },
        )

        val InputChannel: SessionInputChannel = InputDispatcher.CreateSessionChannel(Running) { Packet ->
            Transport.SendInputPacket(Packet)
        }

        val DecoderName: String
            get() = VideoDecoder.DecoderName

        fun Start() {
            try {
                Transport.ConnectAndHandshake()
                VideoDecoder.ConfigureAndStart()
                if (!Running.get()) throw CancellationException("stopped after codec start")
                VideoDecoder.StartThreads()
                Audio.StartPlayback()
                Transport.StartLoops(
                    InitialAudioEnabled = Audio.IsAudioEnabled(),
                    InitialFullFps = InitialFullFps,
                    InitialFullBitrate = InitialFullBitrate,
                )
            } catch (Error: Throwable) {
                Stop()
                throw Error
            }
        }

        private fun NotifyLost(Reason: String) {
            if (Running.get() && LostEmitted.compareAndSet(false, true)) {
                EmitEvent(mapOf("type" to "lost", "value" to Reason, "generation" to Generation))
                synchronized(SessionLock) {
                    if (Active === this) Active = null
                }
                ExecuteLifecycle { Stop() }
            }
        }

        fun AbortConnectNow() {
            Transport.AbortConnectNow()
        }

        fun SetBitrate(Kbps: Int) {
            if (!Running.get()) return
            val Payload = DesktopWireProtocol.EncodeSetBitrate(Kbps)
            InputDispatcher.ExecuteReliable {
                runCatching { Transport.SendEncrypted(Payload) }
            }
        }

        fun SetStreamPerformance(FullFps: Boolean, FullBitrate: Boolean) {
            if (!Running.get()) return
            val Payload = DesktopWireProtocol.EncodeStreamPerf(FullFps, FullBitrate)
            InputDispatcher.ExecuteReliable {
                runCatching { Transport.SendEncrypted(Payload) }
            }
        }

        fun SetAudioEnabled(Enabled: Boolean) {
            Audio.SetAudioEnabled(Enabled)
            if (!Running.get()) return
            val Payload = DesktopWireProtocol.EncodeAudioToggle(Enabled)
            InputDispatcher.ExecuteReliable {
                runCatching { Transport.SendEncrypted(Payload) }
            }
        }

        fun SetMicEnabled(Enabled: Boolean) {
            Audio.SetMicEnabled(Enabled)
        }

        fun RequestKeyframe() {
            if (!Running.get()) return
            if (Transport.TrySendKeyframeUdp()) return
            InputDispatcher.ExecuteReliable {
                runCatching { Transport.SendEncrypted(DesktopWireProtocol.EncodeRequestKeyframe()) }
            }
        }

        fun Stop() {
            Running.set(false)
            if (!Stopped.compareAndSet(false, true)) {
                VideoDecoder.ReleaseProducerOnce()
                return
            }
            val Threads = ArrayList<Thread>(6)
            Threads.addAll(Audio.BeginStop())
            Threads.addAll(Transport.BeginStop())
            Threads.addAll(VideoDecoder.BeginStop())
            InputChannel.Clear()

            val CurThread = Thread.currentThread()
            for (T in Threads) {
                if (T !== CurThread) runCatching { T.join(800) }
            }
            VideoDecoder.ReleaseCodecAndSurface()
            Transport.ReleaseLowLatencyWifiLock()
        }
    }
}
