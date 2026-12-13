package org.lanremote.lanremote

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaRecorder
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.util.Base64
import android.util.Log
import android.view.Surface
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import io.flutter.view.TextureRegistry
import java.io.BufferedInputStream
import java.io.DataInputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CancellationException
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * 原生零拷贝超低延迟远控解码与音频引擎（对标 Moonlight / UU 远程）：
 * - 支持 H.265 (HEVC) / H.264 硬件低延迟解码 + Surface.setFrameRate 锁高刷（120Hz/144Hz）
 * - 网络接收 / 解码喂帧 / 最新帧呈现 / 48kHz 低延迟 AudioTrack 四线程完全解耦
 * - 500ms 亚毫秒级 RTT 往返测速 + 零重连实时动态码率调节 + 即时静音开关
 */
internal class NativeDesktopPlayer(
    private val AppContext: Context,
    private val Renderer: TextureRegistry,
) : MethodChannel.MethodCallHandler, EventChannel.StreamHandler {

    companion object {
        private const val Tag = "LrNativeDesktop"
        private const val HostToClientDir = 0x4C524843 // "LRHC"
        private const val ClientToHostDir = 0x4C524348 // "LRCH"
        private const val MsgVideoAu: Byte = 0x01
        private const val MsgInput: Byte = 0x02
        private const val MsgRequestKeyframe: Byte = 0x03
        private const val MsgAudioPcm: Byte = 0x04
        private const val MsgPing: Byte = 0x05
        private const val MsgAudioToggle: Byte = 0x06
        private const val MsgSetBitrate: Byte = 0x07
        private const val MsgDisplayChanged: Byte = 0x08
        private const val MsgAudioAdpcm: Byte = 0x09
        private const val MsgVoiceUplink: Byte = 0x0A
        private const val MaxFrameBytes = 8 * 1024 * 1024
        private const val AudioSampleRate = 48000
        private val ImaIndexTable = intArrayOf(-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)
        private val ImaStepTable = intArrayOf(
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
            73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
            494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
            2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
            11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
        )

        private fun DecodeStereoImaBlock(Src: ByteArray, SrcOffset: Int, SrcLen: Int, Dst: ByteArray): Int {
            if (SrcLen < 6) return 0
            var PredL = (Src[SrcOffset].toInt() and 0xFF) or (Src[SrcOffset + 1].toInt() shl 8)
            var IdxL = (Src[SrcOffset + 2].toInt() and 0xFF).coerceIn(0, 88)
            var PredR = (Src[SrcOffset + 3].toInt() and 0xFF) or (Src[SrcOffset + 4].toInt() shl 8)
            var IdxR = (Src[SrcOffset + 5].toInt() and 0xFF).coerceIn(0, 88)
            var OutPos = 0
            fun EmitSample(S: Int) {
                Dst[OutPos++] = (S and 0xFF).toByte()
                Dst[OutPos++] = ((S shr 8) and 0xFF).toByte()
            }
            EmitSample(PredL)
            EmitSample(PredR)
            val Nibbles = SrcLen - 6
            for (I in 0 until Nibbles) {
                val B = Src[SrcOffset + 6 + I].toInt() and 0xFF
                val CodeL = B and 0x0F
                val StepL = ImaStepTable[IdxL]
                var DiffL = StepL shr 3
                if ((CodeL and 4) != 0) DiffL += StepL
                if ((CodeL and 2) != 0) DiffL += StepL shr 1
                if ((CodeL and 1) != 0) DiffL += StepL shr 2
                PredL = (PredL + if ((CodeL and 8) != 0) -DiffL else DiffL).coerceIn(-32768, 32767)
                IdxL = (IdxL + ImaIndexTable[CodeL]).coerceIn(0, 88)

                val CodeR = (B shr 4) and 0x0F
                val StepR = ImaStepTable[IdxR]
                var DiffR = StepR shr 3
                if ((CodeR and 4) != 0) DiffR += StepR
                if ((CodeR and 2) != 0) DiffR += StepR shr 1
                if ((CodeR and 1) != 0) DiffR += StepR shr 2
                PredR = (PredR + if ((CodeR and 8) != 0) -DiffR else DiffR).coerceIn(-32768, 32767)
                IdxR = (IdxR + ImaIndexTable[CodeR]).coerceIn(0, 88)

                EmitSample(PredL)
                EmitSample(PredR)
            }
            return OutPos
        }
    }

    private data class VideoPacket(
        val Data: ByteArray,
        val Length: Int,
        val PtsUs: Long,
        val IsKey: Boolean,
        val EnqueueNs: Long,
    )

    private data class AudioPacket(
        val Data: ByteArray,
        val Length: Int,
    )

    private val Main = Handler(Looper.getMainLooper())
    private val Closed = AtomicBoolean(false)
    // 高频可合并的指针/触控移动走超浅覆盖队列（8 槽丢旧保新 + 高优线程），彻底消除滑动粘滞与积压；
    // 关键按下/抬起/点击/按键/控制指令走无丢弃高优保序队列，绝不丢包卡键。
    private val SendExec = ThreadPoolExecutor(
        1,
        1,
        0L,
        TimeUnit.MILLISECONDS,
        ArrayBlockingQueue(8),
        { RunnableTask ->
            Thread({
                Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
                RunnableTask.run()
            }, "LrInputMove")
        },
        ThreadPoolExecutor.DiscardOldestPolicy(),
    )
    private val ReliableSendExec = Executors.newSingleThreadExecutor { RunnableTask ->
        Thread({
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
            RunnableTask.run()
        }, "LrInputReliable")
    }
    private val LifecycleExec = Executors.newSingleThreadExecutor()

    @Volatile
    private var EventSink: EventChannel.EventSink? = null

    private var Active: Session? = null
    private val SessionLock = Any()
    private val Sensors by lazy { AppContext.getSystemService(Context.SENSOR_SERVICE) as? SensorManager }
    @Volatile
    private var GyroEnabled = false
    @Volatile
    private var GyroSensitivity = 14.0f
    private val GyroListener = object : SensorEventListener {
        override fun onSensorChanged(Event: SensorEvent) {
            if (!GyroEnabled || Event.values.size < 3) return
            val Current = synchronized(SessionLock) { Active } ?: return
            // 横屏状态下手机绕 Y 轴偏航控制水平瞄准，绕 X 轴俯仰控制垂直瞄准
            val Dx = (-Event.values[0] * GyroSensitivity).toInt().coerceIn(-120, 120)
            val Dy = (-Event.values[1] * GyroSensitivity).toInt().coerceIn(-120, 120)
            if (Dx == 0 && Dy == 0) return
            val Pkt = ByteArray(5)
            Pkt[0] = 10 // InputKind::RawRelativeMove
            Pkt[1] = ((Dx shr 8) and 0xFF).toByte()
            Pkt[2] = (Dx and 0xFF).toByte()
            Pkt[3] = ((Dy shr 8) and 0xFF).toByte()
            Pkt[4] = (Dy and 0xFF).toByte()
            Current.SendInput(Pkt)
        }
        override fun onAccuracyChanged(Sensor: Sensor?, Accuracy: Int) = Unit
    }

    private fun UpdateGyro(Enabled: Boolean, Sensitivity: Float) {
        GyroSensitivity = (Sensitivity * 14.0f).coerceIn(3.0f, 60.0f)
        if (GyroEnabled == Enabled) return
        GyroEnabled = Enabled
        val Mgr = Sensors ?: return
        if (Enabled) {
            val Gyro = Mgr.getDefaultSensor(Sensor.TYPE_GYROSCOPE) ?: return
            Mgr.registerListener(GyroListener, Gyro, SensorManager.SENSOR_DELAY_GAME)
        } else {
            Mgr.unregisterListener(GyroListener)
        }
    }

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

    private fun ExecuteSend(Task: () -> Unit) {
        if (Closed.get() || SendExec.isShutdown) return
        try {
            SendExec.execute(Task)
        } catch (_: Throwable) {
        }
    }

    private fun ExecuteReliableSend(Task: () -> Unit) {
        if (Closed.get() || ReliableSendExec.isShutdown) return
        try {
            ReliableSendExec.execute(Task)
        } catch (_: Throwable) {
        }
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        when (Call.method) {
            "start" -> {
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
                    var Next: Session? = null
                    try {
                        val KeyBytes = Base64.decode(KeyB64, Base64.DEFAULT)
                        Next = Session(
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
                            Generation = Generation,
                            Producer = Producer,
                            Emit = { Payload -> EmitEvent(Payload) },
                            OnFatal = { Dead ->
                                synchronized(SessionLock) {
                                    if (Active === Dead) Active = null
                                }
                                ExecuteLifecycle { Dead.Stop() }
                            },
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
                            Main.post {
                                runCatching { Producer.release() }
                            }
                        }
                        Main.post {
                            Result.error("start", Error.message ?: "原生解码启动失败", null)
                        }
                    }
                }
            }

            "sendInput" -> {
                val Packet = Call.argument<ByteArray>("packet")
                val Current = synchronized(SessionLock) { Active }
                if (Packet != null && Packet.size == 5 && Current != null) {
                    Current.SendInput(Packet)
                }
                Result.success(true)
            }

            "setBitrate" -> {
                val Kbps = Call.argument<Int>("kbps") ?: 0
                val Current = synchronized(SessionLock) { Active }
                if (Kbps > 0 && Current != null) {
                    Current.SetBitrate(Kbps)
                }
                Result.success(true)
            }

            "setAudioEnabled" -> {
                val Enabled = Call.argument<Boolean>("enabled") ?: true
                val Current = synchronized(SessionLock) { Active }
                Current?.SetAudioEnabled(Enabled)
                Result.success(true)
            }

            "setMicEnabled" -> {
                val Enabled = Call.argument<Boolean>("enabled") ?: false
                val Current = synchronized(SessionLock) { Active }
                Current?.SetMicEnabled(Enabled)
                Result.success(true)
            }

            "setGyroAim" -> {
                val Enabled = Call.argument<Boolean>("enabled") ?: false
                val Sens = (Call.argument<Number>("sensitivity") ?: 1.0).toFloat()
                UpdateGyro(Enabled, Sens)
                Result.success(true)
            }

            "requestKeyframe" -> {
                val Current = synchronized(SessionLock) { Active }
                Current?.RequestKeyframe()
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
                    UpdateGyro(false, 1.0f)
                    // 立即同步打断正在进行的 TCP connect，避免返回键卡等 5 秒超时
                    Previous.AbortConnectNow()
                    ExecuteLifecycle { Previous.Stop() }
                }
                Result.success(true)
            }

            else -> Result.notImplemented()
        }
    }

    fun Shutdown() {
        if (!Closed.compareAndSet(false, true)) return
        UpdateGyro(false, 1.0f)
        EventSink = null
        Main.removeCallbacksAndMessages(null)
        val Previous = synchronized(SessionLock) {
            val Old = Active
            Active = null
            Old
        }
        Previous?.AbortConnectNow()
        Previous?.Stop()
        SendExec.shutdownNow()
        ReliableSendExec.shutdownNow()
        LifecycleExec.shutdownNow()
    }

    private fun EmitEvent(Payload: Map<String, Any?>) {
        if (Closed.get()) return
        Main.post {
            EventSink?.success(Payload)
        }
    }

    private inner class Session(
        private val Host: String,
        private val Port: Int,
        private val UdpPort: Int,
        KeyBytes: ByteArray,
        private val Width: Int,
        private val Height: Int,
        private val Fps: Int,
        private val CodecKind: String,
        InitialAudioEnabled: Boolean,
        private val Hdr: Boolean,
        internal val Generation: Int,
        private val Producer: TextureRegistry.SurfaceProducer,
        private val Emit: (Map<String, Any?>) -> Unit,
        private val OnFatal: (Session) -> Unit,
    ) {
        private val KeySpec = SecretKeySpec(KeyBytes, "AES")
        private val Running = AtomicBoolean(true)
        private val Stopped = AtomicBoolean(false)
        private val LostEmitted = AtomicBoolean(false)
        private val ProducerReleased = AtomicBoolean(false)
        private val VideoQueueLock = Any()
        private val MicLock = Any()
        private val InputQueueLock = Any()
        private val InputQueue = ArrayDeque<ByteArray>(32)
        private val InputDrainScheduled = AtomicBoolean(false)
        private val AudioEnabled = AtomicBoolean(InitialAudioEnabled)
        private val SendCounter = AtomicLong(0)
        private val EnqueueNs = ConcurrentHashMap<Long, Long>()
        // 极浅队列（上限 4 帧）吸收 Wi-Fi 6 A-MPDU 突发聚合避免误丢 GOP 触发 IDR 卡顿；
        // 输出线程同步丢旧呈最新帧，端到端仍保持单帧最低延迟。
        private val VideoQueue = ArrayBlockingQueue<VideoPacket>(4)
        private val VideoPool = ArrayBlockingQueue<ByteArray>(8)
        private val AudioQueue = ArrayBlockingQueue<AudioPacket>(8)
        private val AudioPool = ArrayBlockingQueue<ByteArray>(16)

        private fun BorrowVideoBuffer(MinSize: Int): ByteArray {
            val Reused = VideoPool.poll()
            if (Reused != null && Reused.size >= MinSize) return Reused
            return ByteArray(maxOf(MinSize, 131072))
        }

        private fun RecycleVideoBuffer(Buf: ByteArray) {
            if (Buf.size <= 1024 * 1024) VideoPool.offer(Buf)
        }

        private fun BorrowAudioBuffer(MinSize: Int): ByteArray {
            val Reused = AudioPool.poll()
            if (Reused != null && Reused.size >= MinSize) return Reused
            return ByteArray(maxOf(MinSize, 2048))
        }

        private fun RecycleAudioBuffer(Buf: ByteArray) {
            if (Buf.size <= 16384) AudioPool.offer(Buf)
        }
        private val SendLock = Any()
        private val EncCipher = Cipher.getInstance("AES/GCM/NoPadding")
        private val EncNonce = ByteArray(12)
        private var WireOutBuf = ByteArray(256)

        @Volatile
        private var LowLatencyWifiLock: WifiManager.WifiLock? = null
        @Volatile
        private var Sock: Socket? = null
        @Volatile
        private var Out: OutputStream? = null
        @Volatile
        private var Codec: MediaCodec? = null
        @Volatile
        private var InputThread: Thread? = null
        @Volatile
        private var FeedThread: Thread? = null
        @Volatile
        private var OutputThread: Thread? = null
        @Volatile
        private var AudioThread: Thread? = null
        @Volatile
        private var PingThread: Thread? = null
        @Volatile
        private var UdpFec: UdpFecClient? = null
        @Volatile
        private var MicThread: Thread? = null
        @Volatile
        private var ActiveRecorder: AudioRecord? = null
        @Volatile
        private var ActiveTrack: AudioTrack? = null
        private val MicEnabled = AtomicBoolean(false)
        private val KeyBytesCopy = KeyBytes.copyOf()

        @Volatile
        var DecoderName: String = ""
            private set

        @Volatile
        private var VideoWidth: Int = Width

        @Volatile
        private var VideoHeight: Int = Height

        @Volatile
        private var BufferWidth: Int = Width

        @Volatile
        private var BufferHeight: Int = Height

        @Volatile
        private var CropLeft: Int = 0

        @Volatile
        private var CropTop: Int = 0

        private val HandlesCrop: Boolean =
            runCatching { Producer.handlesCropAndRotation() }.getOrDefault(false)

        @Volatile
        private var SmoothedRttMs: Double = 0.0

        private val DecodedCount = AtomicLong(0)
        private val DroppedCount = AtomicLong(0)
        private val ReceivedBytes = AtomicLong(0)
        // 丢弃任何非关键帧后立即置位并请求主机瞬发 IDR，严禁将失步 P 帧喂入解码器，彻底杜绝花屏
        private val WaitForKeyframe = AtomicBoolean(true)
        private val LastKeyRequestNs = AtomicLong(0L)

        private fun RequestRecoveryKeyframe() {
            WaitForKeyframe.set(true)
            val Now = System.nanoTime()
            val Prev = LastKeyRequestNs.get()
            if (Now - Prev >= 150_000_000L && LastKeyRequestNs.compareAndSet(Prev, Now)) {
                RequestKeyframe()
            }
        }

        private fun FillNonce(Buf: ByteArray, Dir: Int, Counter: Long) {
            Buf[0] = (Dir ushr 24).toByte()
            Buf[1] = (Dir ushr 16).toByte()
            Buf[2] = (Dir ushr 8).toByte()
            Buf[3] = Dir.toByte()
            for (I in 0 until 8) {
                Buf[4 + I] = (Counter ushr (56 - I * 8)).toByte()
            }
        }

        private fun WriteLongBe(Buf: ByteArray, Offset: Int, Val: Long) {
            for (I in 0 until 8) {
                Buf[Offset + I] = (Val ushr (56 - I * 8)).toByte()
            }
        }

        private fun SendEncrypted(Plain: ByteArray) {
            synchronized(SendLock) {
                val Stream = Out ?: return
                if (!Running.get()) return
                val Seq = SendCounter.getAndIncrement()
                FillNonce(EncNonce, ClientToHostDir, Seq)
                EncCipher.init(Cipher.ENCRYPT_MODE, KeySpec, GCMParameterSpec(128, EncNonce))
                val Needed = 4 + EncCipher.getOutputSize(Plain.size)
                if (WireOutBuf.size < Needed) WireOutBuf = ByteArray(Needed)
                val Len = EncCipher.doFinal(Plain, 0, Plain.size, WireOutBuf, 4)
                WireOutBuf[0] = (Len ushr 24).toByte()
                WireOutBuf[1] = (Len ushr 16).toByte()
                WireOutBuf[2] = (Len ushr 8).toByte()
                WireOutBuf[3] = Len.toByte()
                // 单次合并写入（Header + Ciphertext），杜绝 TCP_NODELAY 下每次触摸/点击拆成 2 个 Wi-Fi 空口包
                Stream.write(WireOutBuf, 0, 4 + Len)
            }
        }

        @Suppress("DEPRECATION")
        private fun AcquireLowLatencyWifiLock() {
            runCatching {
                val Wifi = AppContext.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
                    ?: return
                val Mode = if (Build.VERSION.SDK_INT >= 29) {
                    WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                } else {
                    WifiManager.WIFI_MODE_FULL_HIGH_PERF
                }
                val Lock = Wifi.createWifiLock(Mode, "LanRemote:EsportsLowLatency")
                Lock.setReferenceCounted(false)
                Lock.acquire()
                LowLatencyWifiLock = Lock
            }
        }

        private fun ReleaseLowLatencyWifiLock() {
            val Lock = LowLatencyWifiLock
            LowLatencyWifiLock = null
            if (Lock != null) {
                runCatching { if (Lock.isHeld) Lock.release() }
            }
        }

        private fun LockSurfaceFrameRate(TargetSurface: Surface) {
            if (Build.VERSION.SDK_INT >= 30) {
                runCatching {
                    val TargetHz = Fps.coerceIn(30, 144).toFloat()
                    if (Build.VERSION.SDK_INT >= 31) {
                        TargetSurface.setFrameRate(
                            TargetHz,
                            Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                            Surface.CHANGE_FRAME_RATE_ALWAYS,
                        )
                    } else {
                        TargetSurface.setFrameRate(
                            TargetHz,
                            Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                        )
                    }
                }
            }
        }

        private fun ConfigureCodec(): MediaCodec {
            val Mime = if (CodecKind == "h265" || CodecKind == "hevc") {
                MediaFormat.MIMETYPE_VIDEO_HEVC
            } else {
                MediaFormat.MIMETYPE_VIDEO_AVC
            }
            val Decoder = MediaCodec.createDecoderByType(Mime)
            try {
                DecoderName = Decoder.name
                val TargetSurface = Producer.surface
                LockSurfaceFrameRate(TargetSurface)

                fun CreateFormat(IncludeVendor: Boolean): MediaFormat {
                    val Format = MediaFormat.createVideoFormat(Mime, Width, Height)
                    Format.setInteger(MediaFormat.KEY_PRIORITY, 0)
                    // 使用高通/联发科可接受的实际高刷值，避免 Short.MAX_VALUE 触发降级丢掉低延迟属性
                    Format.setInteger(MediaFormat.KEY_OPERATING_RATE, maxOf(Fps, 120).coerceAtMost(240))
                    Format.setInteger(MediaFormat.KEY_FRAME_RATE, Fps.coerceIn(30, 144))
                    Format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 8 * 1024 * 1024)
                    if (Build.VERSION.SDK_INT >= 24) {
                        if (Hdr) {
                            Format.setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT2020)
                            Format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_ST2084)
                            Format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)
                        } else {
                            Format.setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT709)
                            Format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO)
                            Format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)
                        }
                    }
                    if (Build.VERSION.SDK_INT >= 30) {
                        Format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    }
                    if (IncludeVendor) {
                        Format.setInteger("vendor.low-latency.enable", 1)
                        Format.setInteger("vendor.mtk.ext.vdec.low-latency", 1)
                        Format.setInteger("vendor.qti-ext-dec-low-latency.enable", 1)
                        Format.setInteger("vendor.qti-ext-dec-picture-order.enable", 1)
                    }
                    return Format
                }

                var UsedVendor = true
                try {
                    Decoder.configure(CreateFormat(true), TargetSurface, null, 0)
                } catch (_: Throwable) {
                    UsedVendor = false
                    Decoder.reset()
                    Decoder.configure(CreateFormat(false), TargetSurface, null, 0)
                }
                if (!Running.get()) throw CancellationException("stopped before codec start")
                Decoder.start()
                Log.i(
                    Tag,
                    "Started native decoder=$DecoderName mime=$Mime vendorLL=$UsedVendor ${Width}x${Height}@${Fps}Hz",
                )
                return Decoder
            } catch (Error: Throwable) {
                runCatching { Decoder.stop() }
                runCatching { Decoder.release() }
                throw Error
            }
        }

        fun Start() {
            val Client = Socket()
            Sock = Client
            try {
                if (!Running.get()) throw CancellationException("stopped before connect")
                AcquireLowLatencyWifiLock()
                Client.tcpNoDelay = true
                Client.trafficClass = 0xB8 // DSCP EF 最高优先级 Wi-Fi WMM 队列（音视频与触控极低抖动）
                Client.receiveBufferSize = 1024 * 1024
                Client.sendBufferSize = 64 * 1024
                Client.connect(InetSocketAddress(Host, Port), 5000)
                if (!Running.get()) throw CancellationException("stopped during connect")
                Client.soTimeout = 0
                Out = Client.getOutputStream()

                // 发送空明文 AEAD 握手包供主机校验会话密钥
                SendEncrypted(ByteArray(0))
                if (!Running.get()) throw CancellationException("stopped after handshake")

                val Decoder = ConfigureCodec()
                Codec = Decoder
                if (!Running.get()) throw CancellationException("stopped after codec start")

                // 同步初始声音开关状态给主机
                SendEncrypted(byteArrayOf(MsgAudioToggle, if (AudioEnabled.get()) 1 else 0))

                // 直连 Socket InputStream，消除 64KB BufferedInputStream 中间缓冲滞留
                val InputStream = DataInputStream(Client.getInputStream())

                OutputThread = Thread({ RunOutputLoop(Decoder) }, "LrNativeOut").apply { start() }
                FeedThread = Thread({ RunFeedLoop(Decoder) }, "LrNativeFeed").apply { start() }
                AudioThread = Thread({ RunAudioLoop() }, "LrNativeAudio").apply { start() }
                InputThread = Thread({ RunInputLoop(InputStream) }, "LrNativeIn").apply { start() }
                PingThread = Thread({ RunPingLoop() }, "LrNativePing").apply { start() }
                // 异步握手升级至 UDP + GF(2^8) RS-FEC + NACK + 动态码率通道；防火墙拦截时无缝保留 TCP 链路
                if (UdpPort > 0) {
                    val Udp = UdpFecClient(
                        host = Host,
                        udpPort = UdpPort,
                        keyBytes = KeyBytesCopy,
                        onPlainPacket = { Plain, Len -> HandleVideoPlainFrame(Plain, Len) },
                        onAudioAdpcm = { Adpcm, Off, Len -> HandleUdpAudioAdpcm(Adpcm, Off, Len) },
                        onRttMs = { SampleMs ->
                            if (SampleMs in 0.0..5000.0) {
                                SmoothedRttMs = if (SmoothedRttMs <= 0.0) SampleMs else SmoothedRttMs * 0.5 + SampleMs * 0.5
                            }
                        },
                    )
                    UdpFec = Udp
                    Thread({
                        if (Running.get() && !Udp.startHandshake()) {
                            if (UdpFec === Udp) UdpFec = null
                        }
                    }, "LrUdpUpgrade").start()
                }
            } catch (Error: Throwable) {
                Stop()
                throw Error
            }
        }

        private fun NotifyLost(Reason: String) {
            if (Running.get() && LostEmitted.compareAndSet(false, true)) {
                Emit(mapOf("type" to "lost", "value" to Reason, "generation" to Generation))
                OnFatal(this)
            }
        }

        fun AbortConnectNow() {
            Running.set(false)
            runCatching { Sock?.close() }
        }

        private fun IsCoalescableMove(Packet: ByteArray): Boolean {
            val Kind = Packet[0].toInt() and 0xFF
            return when (Kind) {
                1, 7, 10 -> true // Move, RelativeMove, RawRelativeMove (注意: Kind 8 为离散 CaptureCursor 不可合并/丢弃)
                12 -> ((Packet[1].toInt() ushr 4) and 0x0F) == 2 // Touch Move
                13 -> {
                    val Phase = (Packet[1].toInt() ushr 4) and 0x0F
                    Phase == 2 || Phase == 4 // Pen Move / Hover
                }
                else -> false
            }
        }

        private fun ReadBe16Signed(Buf: ByteArray, Off: Int): Int {
            val Raw = ((Buf[Off].toInt() and 0xFF) shl 8) or (Buf[Off + 1].toInt() and 0xFF)
            return if (Raw >= 32768) Raw - 65536 else Raw
        }

        private fun WriteBe16(Buf: ByteArray, Off: Int, Value: Int) {
            Buf[Off] = ((Value ushr 8) and 0xFF).toByte()
            Buf[Off + 1] = (Value and 0xFF).toByte()
        }

        fun SendInput(Packet: ByteArray) {
            if (!Running.get()) return
            val Copy = Packet.copyOf()
            val Coalescable = IsCoalescableMove(Copy)
            synchronized(InputQueueLock) {
                if (Coalescable && InputQueue.isNotEmpty()) {
                    val Tail = InputQueue.last()
                    val Kind = Copy[0].toInt() and 0xFF
                    if ((Tail[0].toInt() and 0xFF) == Kind) {
                        if (Kind == 7 || Kind == 10) {
                            val Dx = (ReadBe16Signed(Tail, 1) + ReadBe16Signed(Copy, 1)).coerceIn(-32768, 32767)
                            val Dy = (ReadBe16Signed(Tail, 3) + ReadBe16Signed(Copy, 3)).coerceIn(-32768, 32767)
                            WriteBe16(Tail, 1, Dx)
                            WriteBe16(Tail, 3, Dy)
                            return@synchronized
                        }
                        if (Kind == 1 || ((Kind == 12 || Kind == 13) && Tail[1] == Copy[1])) {
                            System.arraycopy(Copy, 0, Tail, 0, 5)
                            return@synchronized
                        }
                    }
                }
                if (InputQueue.size >= 64) {
                    val Iter = InputQueue.iterator()
                    while (Iter.hasNext()) {
                        if (IsCoalescableMove(Iter.next())) {
                            Iter.remove()
                            break
                        }
                    }
                }
                InputQueue.addLast(Copy)
            }
            if (InputDrainScheduled.compareAndSet(false, true)) {
                ExecuteReliableSend { DrainInputQueue() }
            }
        }

        private fun DrainInputQueue() {
            val TcpFallback = ByteArray(6)
            TcpFallback[0] = MsgInput
            while (Running.get()) {
                val Next = synchronized(InputQueueLock) {
                    if (InputQueue.isEmpty()) {
                        InputDrainScheduled.set(false)
                        null
                    } else {
                        InputQueue.removeFirst()
                    }
                } ?: return
                val Udp = UdpFec
                if (Udp != null && Udp.active.get() && Udp.sendInput(Next)) {
                    continue
                }
                System.arraycopy(Next, 0, TcpFallback, 1, 5)
                runCatching { SendEncrypted(TcpFallback) }
            }
            synchronized(InputQueueLock) {
                InputQueue.clear()
                InputDrainScheduled.set(false)
            }
        }

        fun SetBitrate(Kbps: Int) {
            if (!Running.get()) return
            val Clamped = Kbps.coerceIn(1000, 500000)
            val Payload = byteArrayOf(
                MsgSetBitrate,
                ((Clamped ushr 24) and 0xFF).toByte(),
                ((Clamped ushr 16) and 0xFF).toByte(),
                ((Clamped ushr 8) and 0xFF).toByte(),
                (Clamped and 0xFF).toByte(),
            )
            ExecuteReliableSend {
                try {
                    SendEncrypted(Payload)
                } catch (_: Throwable) {
                }
            }
        }

        fun SetAudioEnabled(Enabled: Boolean) {
            AudioEnabled.set(Enabled)
            if (!Enabled) AudioQueue.clear()
            if (!Running.get()) return
            val Payload = byteArrayOf(MsgAudioToggle, if (Enabled) 1 else 0)
            ExecuteReliableSend {
                try {
                    SendEncrypted(Payload)
                } catch (_: Throwable) {
                }
            }
        }

        fun SetMicEnabled(Enabled: Boolean) {
            synchronized(MicLock) {
                MicEnabled.set(Enabled)
                if (!Enabled) {
                    runCatching { ActiveRecorder?.stop() }
                } else if (MicThread == null && Running.get()) {
                    MicThread = Thread({ RunMicUplinkLoop() }, "LrNativeMic").apply { start() }
                }
            }
        }

        private fun HandleVideoPlainFrame(PlainBuf: ByteArray, PlainLen: Int) {
            if (PlainLen <= 10 || PlainBuf[0] != MsgVideoAu) return
            ReceivedBytes.addAndGet(PlainLen.toLong())
            val PtsUs = ReadLongBe(PlainBuf, 1)
            val IsKey = (PlainBuf[9].toInt() and 1) != 0
            val AuLen = PlainLen - 10
            if (AuLen <= 0) return
            var NeedRecoveryKey = false
            synchronized(VideoQueueLock) {
                if (WaitForKeyframe.get()) {
                    if (!IsKey) {
                        DroppedCount.incrementAndGet()
                        return
                    }
                    WaitForKeyframe.set(false)
                }
                val Pooled = BorrowVideoBuffer(AuLen)
                System.arraycopy(PlainBuf, 10, Pooled, 0, AuLen)
                val Pkt = VideoPacket(Pooled, AuLen, PtsUs, IsKey, System.nanoTime())
                if (IsKey) {
                    while (true) {
                        val Old = VideoQueue.poll() ?: break
                        RecycleVideoBuffer(Old.Data)
                    }
                    if (!VideoQueue.offer(Pkt)) {
                        RecycleVideoBuffer(Pooled)
                        NeedRecoveryKey = true
                    }
                } else if (!VideoQueue.offer(Pkt)) {
                    RecycleVideoBuffer(Pooled)
                    while (true) {
                        val Old = VideoQueue.poll() ?: break
                        RecycleVideoBuffer(Old.Data)
                        DroppedCount.incrementAndGet()
                    }
                    DroppedCount.incrementAndGet()
                    NeedRecoveryKey = true
                }
            }
            if (NeedRecoveryKey) {
                RequestRecoveryKeyframe()
            }
        }

        private fun HandleUdpAudioAdpcm(Adpcm: ByteArray, Off: Int, Len: Int) {
            if (Len <= 6 || !AudioEnabled.get()) return
            val Frames = (Len - 6) + 1
            val Pooled = BorrowAudioBuffer(Frames * 4)
            val Decoded = DecodeStereoImaBlock(Adpcm, Off, Len, Pooled)
            if (Decoded <= 0) {
                RecycleAudioBuffer(Pooled)
                return
            }
            val Pkt = AudioPacket(Pooled, Decoded)
            if (!AudioQueue.offer(Pkt)) {
                AudioQueue.poll()?.let { RecycleAudioBuffer(it.Data) }
                if (!AudioQueue.offer(Pkt)) RecycleAudioBuffer(Pooled)
            }
        }

        private fun RunMicUplinkLoop() {
            var Recorder: AudioRecord? = null
            try {
                val MinBuf = AudioRecord.getMinBufferSize(
                    AudioSampleRate,
                    AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT,
                ).coerceAtLeast(1920)
                Recorder = AudioRecord(
                    MediaRecorder.AudioSource.VOICE_COMMUNICATION,
                    AudioSampleRate,
                    AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT,
                    MinBuf * 2,
                )
                if (Recorder.state != AudioRecord.STATE_INITIALIZED) return
                ActiveRecorder = Recorder
                Recorder.startRecording()
                val Pcm = ShortArray(480) // 10ms @ 48kHz mono
                var Pred = 0
                var StepIdx = 0
                while (Running.get() && MicEnabled.get()) {
                    val Read = Recorder.read(Pcm, 0, Pcm.size)
                    if (Read < 0) break
                    if (Read != Pcm.size) continue
                    // 编码 48kHz 单声道 IMA-ADPCM（243B/10ms，与 Windows VoiceOutputRouter 严格对齐）
                    val Out = ByteArray(3 + (Read - 1 + 1) / 2)
                    Pred = Pcm[0].toInt()
                    Out[0] = (Pred and 0xFF).toByte()
                    Out[1] = ((Pred ushr 8) and 0xFF).toByte()
                    Out[2] = StepIdx.toByte()
                    for (I in 0 until Read - 1) {
                        val Step = ImaStepTable[StepIdx]
                        var Diff = Pcm[1 + I].toInt() - Pred
                        var Code = 0
                        if (Diff < 0) { Code = 8; Diff = -Diff }
                        var Delta = Step shr 3
                        if (Diff >= Step) { Code = Code or 4; Diff -= Step; Delta += Step }
                        if (Diff >= (Step shr 1)) { Code = Code or 2; Diff -= (Step shr 1); Delta += (Step shr 1) }
                        if (Diff >= (Step shr 2)) { Code = Code or 1; Delta += (Step shr 2) }
                        Pred = (Pred + if ((Code and 8) != 0) -Delta else Delta).coerceIn(-32768, 32767)
                        StepIdx = (StepIdx + ImaIndexTable[Code]).coerceIn(0, 88)
                        if ((I and 1) == 0) Out[3 + I / 2] = (Code and 0x0F).toByte()
                        else Out[3 + I / 2] = (Out[3 + I / 2].toInt() or ((Code and 0x0F) shl 4)).toByte()
                    }
                    val Udp = UdpFec
                    if (Udp != null && Udp.active.get()) {
                        Udp.sendVoice(Out)
                    } else {
                        val TcpPkt = ByteArray(1 + Out.size)
                        TcpPkt[0] = MsgVoiceUplink
                        System.arraycopy(Out, 0, TcpPkt, 1, Out.size)
                        runCatching { SendEncrypted(TcpPkt) }
                    }
                }
            } catch (_: Throwable) {
            } finally {
                ActiveRecorder = null
                runCatching { Recorder?.stop() }
                runCatching { Recorder?.release() }
                synchronized(MicLock) { MicThread = null }
            }
        }

        fun RequestKeyframe() {
            if (!Running.get()) return
            val Udp = UdpFec
            if (Udp != null && Udp.active.get()) {
                Udp.requestKeyframe()
                return
            }
            ExecuteReliableSend {
                try {
                    SendEncrypted(byteArrayOf(MsgRequestKeyframe))
                } catch (_: Throwable) {
                }
            }
        }

        private fun ReadLongBe(Buf: ByteArray, Offset: Int): Long {
            var Result = 0L
            for (I in 0 until 8) {
                Result = (Result shl 8) or (Buf[Offset + I].toLong() and 0xFFL)
            }
            return Result
        }

        private fun RunPingLoop() {
            val PingBuf = ByteArray(9)
            PingBuf[0] = MsgPing
            try {
                while (Running.get()) {
                    val NowUs = System.nanoTime() / 1000L
                    WriteLongBe(PingBuf, 1, NowUs)
                    SendEncrypted(PingBuf)
                    Thread.sleep(200)
                }
            } catch (_: InterruptedException) {
            } catch (_: Throwable) {
            }
        }

        private fun RunInputLoop(Input: DataInputStream) {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
            val DecCipher = Cipher.getInstance("AES/GCM/NoPadding")
            val NonceBuf = ByteArray(12)
            var CipherBuf = ByteArray(256 * 1024)
            var PlainBuf = ByteArray(256 * 1024)
            var RecvCounter = 0L
            try {
                while (Running.get()) {
                    val CipherLen = Input.readInt()
                    if (CipherLen < 16 || CipherLen > MaxFrameBytes) {
                        throw IllegalStateException("invalid direct frame size $CipherLen")
                    }
                    if (CipherBuf.size < CipherLen) {
                        CipherBuf = ByteArray(minOf(MaxFrameBytes, maxOf(CipherLen, CipherBuf.size * 2)))
                    }
                    Input.readFully(CipherBuf, 0, CipherLen)
                    ReceivedBytes.addAndGet((CipherLen + 4).toLong())
                    FillNonce(NonceBuf, HostToClientDir, RecvCounter++)
                    DecCipher.init(Cipher.DECRYPT_MODE, KeySpec, GCMParameterSpec(128, NonceBuf))
                    val ExpectedPlain = CipherLen - 16
                    if (PlainBuf.size < ExpectedPlain) {
                        PlainBuf = ByteArray(minOf(MaxFrameBytes, maxOf(ExpectedPlain, PlainBuf.size * 2)))
                    }
                    val PlainLen = DecCipher.doFinal(CipherBuf, 0, CipherLen, PlainBuf, 0)
                    if (PlainLen <= 0) continue

                    when (PlainBuf[0]) {
                        MsgVideoAu -> {
                            HandleVideoPlainFrame(PlainBuf, PlainLen)
                        }

                        MsgAudioPcm -> {
                            if (PlainLen <= 1 || !AudioEnabled.get()) continue
                            val Len = PlainLen - 1
                            val Pooled = BorrowAudioBuffer(Len)
                            System.arraycopy(PlainBuf, 1, Pooled, 0, Len)
                            val Pkt = AudioPacket(Pooled, Len)
                            if (!AudioQueue.offer(Pkt)) {
                                AudioQueue.poll()?.let { RecycleAudioBuffer(it.Data) }
                                if (!AudioQueue.offer(Pkt)) RecycleAudioBuffer(Pooled)
                            }
                        }

                        MsgAudioAdpcm -> {
                            if (PlainLen <= 7 || !AudioEnabled.get()) continue
                            val Frames = (PlainLen - 7) + 1
                            val PcmBytes = Frames * 4
                            val Pooled = BorrowAudioBuffer(PcmBytes)
                            val Decoded = DecodeStereoImaBlock(PlainBuf, 1, PlainLen - 1, Pooled)
                            if (Decoded <= 0) {
                                RecycleAudioBuffer(Pooled)
                                continue
                            }
                            val Pkt = AudioPacket(Pooled, Decoded)
                            if (!AudioQueue.offer(Pkt)) {
                                AudioQueue.poll()?.let { RecycleAudioBuffer(it.Data) }
                                if (!AudioQueue.offer(Pkt)) RecycleAudioBuffer(Pooled)
                            }
                        }

                        MsgPing -> {
                            if (PlainLen == 9) {
                                val SentUs = ReadLongBe(PlainBuf, 1)
                                val NowUs = System.nanoTime() / 1000L
                                if (NowUs >= SentUs) {
                                    val SampleMs = (NowUs - SentUs) / 1000.0
                                    if (SampleMs < 5000.0) {
                                        SmoothedRttMs = if (SmoothedRttMs <= 0.0) {
                                            SampleMs
                                        } else {
                                            SmoothedRttMs * 0.5 + SampleMs * 0.5
                                        }
                                    }
                                }
                            }
                        }

                        MsgDisplayChanged -> {
                            if (PlainLen >= 13) {
                                val NewW = ((PlainBuf[1].toInt() and 0xFF) shl 24) or
                                    ((PlainBuf[2].toInt() and 0xFF) shl 16) or
                                    ((PlainBuf[3].toInt() and 0xFF) shl 8) or
                                    (PlainBuf[4].toInt() and 0xFF)
                                val NewH = ((PlainBuf[5].toInt() and 0xFF) shl 24) or
                                    ((PlainBuf[6].toInt() and 0xFF) shl 16) or
                                    ((PlainBuf[7].toInt() and 0xFF) shl 8) or
                                    (PlainBuf[8].toInt() and 0xFF)
                                val DisplayId = ((PlainBuf[9].toInt() and 0xFF) shl 24) or
                                    ((PlainBuf[10].toInt() and 0xFF) shl 16) or
                                    ((PlainBuf[11].toInt() and 0xFF) shl 8) or
                                    (PlainBuf[12].toInt() and 0xFF)
                                synchronized(VideoQueueLock) {
                                    while (true) {
                                        val Old = VideoQueue.poll() ?: break
                                        RecycleVideoBuffer(Old.Data)
                                    }
                                    WaitForKeyframe.set(true)
                                }
                                if (NewW >= 64 && NewH >= 64) {
                                    VideoWidth = NewW
                                    VideoHeight = NewH
                                }
                                Emit(
                                    mapOf(
                                        "type" to "displayChanged",
                                        "generation" to Generation,
                                        "value" to mapOf(
                                            "width" to NewW,
                                            "height" to NewH,
                                            "displayId" to DisplayId,
                                        ),
                                    ),
                                )
                            }
                        }
                    }
                }
            } catch (Error: Throwable) {
                if (Running.get()) {
                    Log.w(Tag, "Native input loop ended: ${Error.message}")
                    NotifyLost(Error.message ?: "stream-ended")
                }
            }
        }

        private fun RunFeedLoop(Decoder: MediaCodec) {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
            try {
                while (Running.get()) {
                    val Pkt = VideoQueue.poll(10, TimeUnit.MILLISECONDS) ?: continue
                    try {
                        if (WaitForKeyframe.get() && !Pkt.IsKey) {
                            DroppedCount.incrementAndGet()
                            continue
                        }
                        val InIndex = Decoder.dequeueInputBuffer(15_000L)
                        if (InIndex < 0) {
                            DroppedCount.incrementAndGet()
                            RequestRecoveryKeyframe()
                            continue
                        }
                        val InBuf = Decoder.getInputBuffer(InIndex) ?: continue
                        InBuf.clear()
                        if (InBuf.capacity() < Pkt.Length) {
                            Decoder.queueInputBuffer(InIndex, 0, 0, Pkt.PtsUs, 0)
                            DroppedCount.incrementAndGet()
                            RequestRecoveryKeyframe()
                            continue
                        }
                        InBuf.put(Pkt.Data, 0, Pkt.Length)
                        if (EnqueueNs.size > 128) EnqueueNs.clear()
                        EnqueueNs[Pkt.PtsUs] = Pkt.EnqueueNs
                        val Flags = if (Pkt.IsKey) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
                        Decoder.queueInputBuffer(InIndex, 0, Pkt.Length, Pkt.PtsUs, Flags)
                    } finally {
                        RecycleVideoBuffer(Pkt.Data)
                    }
                }
            } catch (_: InterruptedException) {
            } catch (Error: Throwable) {
                if (Running.get()) {
                    Log.w(Tag, "Native feed loop ended: ${Error.message}")
                    NotifyLost(Error.message ?: "decoder-feed-error")
                }
            }
        }

        private fun BuildAudioTrack(): AudioTrack? {
            val MinBuf = AudioTrack.getMinBufferSize(
                AudioSampleRate,
                AudioFormat.CHANNEL_OUT_STEREO,
                AudioFormat.ENCODING_PCM_16BIT,
            )
            if (MinBuf <= 0) return null
            val TargetBuf = maxOf(MinBuf, 3840) // 最小 20ms 低延迟缓冲
            val Builder = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                        .build(),
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(AudioSampleRate)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                        .build(),
                )
                .setBufferSizeInBytes(TargetBuf)
                .setTransferMode(AudioTrack.MODE_STREAM)
            if (Build.VERSION.SDK_INT >= 26) {
                Builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
            }
            val Created = Builder.build()
            if (Created.state != AudioTrack.STATE_INITIALIZED) {
                runCatching { Created.release() }
                return null
            }
            Created.play()
            return Created
        }

        private fun RunAudioLoop() {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO)
            var Track: AudioTrack? = null
            var TrackPlaying = false
            try {
                Track = BuildAudioTrack()
                ActiveTrack = Track
                TrackPlaying = Track != null
                while (Running.get()) {
                    val Enabled = AudioEnabled.get()
                    if (!Enabled && TrackPlaying) {
                        runCatching { Track?.pause() }
                        runCatching { Track?.flush() }
                        TrackPlaying = false
                    } else if (Enabled && !TrackPlaying) {
                        if (Track == null) {
                            Track = BuildAudioTrack()
                            ActiveTrack = Track
                        } else {
                            runCatching { Track.play() }
                        }
                        TrackPlaying = Track != null
                    }
                    val Chunk = AudioQueue.poll(40, TimeUnit.MILLISECONDS) ?: continue
                    try {
                        if (!AudioEnabled.get()) continue
                        val CurrentTrack = Track ?: BuildAudioTrack()?.also {
                            Track = it
                            ActiveTrack = it
                            TrackPlaying = true
                        } ?: continue
                        val Written = CurrentTrack.write(Chunk.Data, 0, Chunk.Length, AudioTrack.WRITE_BLOCKING)
                        if (Written < 0) {
                            // 蓝牙/外放切换导致 AudioTrack 失效时自动重建，避免永久无声
                            runCatching { CurrentTrack.pause() }
                            runCatching { CurrentTrack.flush() }
                            runCatching { CurrentTrack.release() }
                            Track = BuildAudioTrack()
                            ActiveTrack = Track
                            TrackPlaying = Track != null
                        }
                    } finally {
                        RecycleAudioBuffer(Chunk.Data)
                    }
                }
            } catch (_: InterruptedException) {
            } catch (Error: Throwable) {
                Log.w(Tag, "Native audio loop ended: ${Error.message}")
            } finally {
                ActiveTrack = null
                runCatching { Track?.pause() }
                runCatching { Track?.flush() }
                runCatching { Track?.release() }
            }
        }

        private fun HandleOutputFormatChanged(Decoder: MediaCodec, FirstFrame: Boolean) {
            val OutFmt = Decoder.outputFormat
            val RawW = if (OutFmt.containsKey(MediaFormat.KEY_WIDTH)) {
                OutFmt.getInteger(MediaFormat.KEY_WIDTH)
            } else {
                VideoWidth
            }
            val RawH = if (OutFmt.containsKey(MediaFormat.KEY_HEIGHT)) {
                OutFmt.getInteger(MediaFormat.KEY_HEIGHT)
            } else {
                VideoHeight
            }
            val HasCrop = OutFmt.containsKey("crop-right") && OutFmt.containsKey("crop-left") &&
                OutFmt.containsKey("crop-bottom") && OutFmt.containsKey("crop-top")
            val Left = if (HasCrop) OutFmt.getInteger("crop-left").coerceAtLeast(0) else 0
            val Top = if (HasCrop) OutFmt.getInteger("crop-top").coerceAtLeast(0) else 0
            val W = if (HasCrop) {
                OutFmt.getInteger("crop-right") - Left + 1
            } else {
                RawW
            }
            val H = if (HasCrop) {
                OutFmt.getInteger("crop-bottom") - Top + 1
            } else {
                RawH
            }
            val BufW = maxOf(RawW, Left + W)
            val BufH = maxOf(RawH, Top + H)
            if (W > 0 && H > 0) {
                val Changed = W != VideoWidth || H != VideoHeight || BufW != BufferWidth ||
                    BufH != BufferHeight || Left != CropLeft || Top != CropTop
                VideoWidth = W
                VideoHeight = H
                BufferWidth = BufW
                BufferHeight = BufH
                CropLeft = Left
                CropTop = Top
                Log.i(
                    Tag,
                    "Native output format crop=${Left},${Top} ${W}x${H} buf=${BufW}x${BufH} handlesCrop=$HandlesCrop",
                )
                Main.post {
                    if (!ProducerReleased.get()) {
                        // Flutter Impeller ImageReaderSurfaceProducer 不会自动裁切高通/联发科 32px 对齐尾部填充，
                        // 通知视图层按真实缓冲区与 crop 矩形做零拷贝像素级裁切，彻底消除任务栏底部多余条带。
                        runCatching {
                            Producer.setSize(
                                if (HandlesCrop) W else BufW,
                                if (HandlesCrop) H else BufH,
                            )
                        }
                    }
                }
                if (Changed && !FirstFrame) {
                    Emit(
                        mapOf(
                            "type" to "video",
                            "value" to mapOf(
                                "width" to W,
                                "height" to H,
                                "bufWidth" to BufW,
                                "bufHeight" to BufH,
                                "cropLeft" to Left,
                                "cropTop" to Top,
                                "handlesCrop" to HandlesCrop,
                            ),
                            "generation" to Generation,
                        ),
                    )
                }
            }
        }

        private fun RunOutputLoop(Decoder: MediaCodec) {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
            val Info = MediaCodec.BufferInfo()
            var FirstFrame = true
            var PrevRenderNs = 0L
            var WindowStartNs = System.nanoTime()
            var LastEmitNs = WindowStartNs
            var WindowFrames = 0
            var WindowBytesStart = 0L
            var DecodeSumMs = 0.0
            var DecodeSamples = 0
            val Deltas = ArrayList<Double>(256)
            val RecentFrameNs = LongArray(32)
            var RecentCount = 0
            var RecentHead = 0
            var InActiveBurst = false

            try {
                while (Running.get()) {
                    var OutIndex = Decoder.dequeueOutputBuffer(Info, 4_000L)
                    var BurstArrived = false
                    var BurstJustStarted = false
                    if (OutIndex >= 0) {
                        // 若解码器输出队列已就绪多帧，直接跳到最新一帧呈现，消除多余排队延迟；
                        // 同步捕获内嵌的 INFO_OUTPUT_FORMAT_CHANGED，防止动态切分辨率时丢失 crop 更新。
                        var LatestIndex = OutIndex
                        var LatestPts = Info.presentationTimeUs
                        var DeferredFormatChange = false
                        while (true) {
                            val NextIdx = Decoder.dequeueOutputBuffer(Info, 0L)
                            if (NextIdx >= 0) {
                                Decoder.releaseOutputBuffer(LatestIndex, false)
                                DroppedCount.incrementAndGet()
                                LatestIndex = NextIdx
                                LatestPts = Info.presentationTimeUs
                            } else {
                                if (NextIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                                    DeferredFormatChange = true
                                }
                                break
                            }
                        }

                        val NowNs = System.nanoTime()
                        Decoder.releaseOutputBuffer(LatestIndex, true)
                        if (DeferredFormatChange) {
                            HandleOutputFormatChanged(Decoder, FirstFrame)
                        }
                        DecodedCount.incrementAndGet()
                        WindowFrames++
                        RecentFrameNs[RecentHead] = NowNs
                        RecentHead = (RecentHead + 1) and 31
                        if (RecentCount < 32) RecentCount++

                        val StartNs = EnqueueNs.remove(LatestPts)
                        if (StartNs != null && NowNs >= StartNs) {
                            DecodeSumMs += (NowNs - StartNs) / 1_000_000.0
                            DecodeSamples++
                        }

                        val IsBurstFrame = PrevRenderNs > 0L && (NowNs - PrevRenderNs) <= 150_000_000L
                        if (IsBurstFrame) {
                            if (!InActiveBurst) {
                                InActiveBurst = true
                                BurstJustStarted = true
                            }
                            BurstArrived = true
                        } else {
                            InActiveBurst = false
                        }
                        if (PrevRenderNs > 0L) {
                            val DeltaMs = (NowNs - PrevRenderNs) / 1_000_000.0
                            if (DeltaMs > 0.5 && DeltaMs < 1000.0) {
                                Deltas.add(DeltaMs)
                            }
                        }
                        PrevRenderNs = NowNs

                        if (FirstFrame) {
                            FirstFrame = false
                            Emit(
                                mapOf(
                                    "type" to "video",
                                    "value" to mapOf(
                                        "width" to VideoWidth,
                                        "height" to VideoHeight,
                                        "bufWidth" to BufferWidth,
                                        "bufHeight" to BufferHeight,
                                        "cropLeft" to CropLeft,
                                        "cropTop" to CropTop,
                                        "handlesCrop" to HandlesCrop,
                                    ),
                                    "generation" to Generation,
                                ),
                            )
                        }
                    } else if (OutIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                        HandleOutputFormatChanged(Decoder, FirstFrame)
                    }

                    // 将统计上报移出 OutIndex >= 0 分支：第 2 帧突发首达零节流即刻上报，持续运动 >=33ms，静默期每 200ms 平滑衰减。
                    val StatNowNs = System.nanoTime()
                    val SinceEmitNs = StatNowNs - LastEmitNs
                    if (!FirstFrame && (BurstJustStarted || (BurstArrived && SinceEmitNs >= 33_000_000L) || SinceEmitNs >= 200_000_000L)) {
                        val ElapsedNs = StatNowNs - WindowStartNs
                        val ElapsedSec = maxOf(0.05, ElapsedNs / 1_000_000_000.0)
                        var ActiveFps = 0.0
                        if (RecentCount > 0) {
                            val NewestIdx = (RecentHead + 31) and 31
                            val NewestNs = RecentFrameNs[NewestIdx]
                            if (StatNowNs - NewestNs <= 350_000_000L) {
                                var BurstCount = 1
                                var BurstOldestNs = NewestNs
                                var PrevNs = NewestNs
                                for (K in 1 until RecentCount) {
                                    val Idx = (RecentHead + 31 - K) and 31
                                    val T = RecentFrameNs[Idx]
                                    if (PrevNs - T > 150_000_000L) break
                                    BurstOldestNs = T
                                    PrevNs = T
                                    BurstCount++
                                }
                                if (BurstCount >= 2 && NewestNs > BurstOldestNs) {
                                    ActiveFps = minOf(240.0, (BurstCount - 1) * 1_000_000_000.0 / (NewestNs - BurstOldestNs))
                                }
                            }
                            if (ActiveFps <= 0.0) {
                                var Frames1s = 0
                                for (K in 0 until RecentCount) {
                                    val Idx = (RecentHead + 31 - K) and 31
                                    if (StatNowNs - RecentFrameNs[Idx] <= 1_000_000_000L) Frames1s++
                                }
                                ActiveFps = Frames1s.toDouble()
                            }
                        }
                        val PresentFps = Math.round(ActiveFps).toInt()
                        var Low1Fps = 0
                        var MaxGapMs = 0
                        var P95Ms = 0
                        if (Deltas.isNotEmpty()) {
                            val Sorted = Deltas.sorted()
                            MaxGapMs = Math.round(Sorted.last()).toInt()
                            P95Ms = Math.round(Sorted[((Sorted.size - 1) * 0.95).toInt()]).toInt()
                            val WorstCount = maxOf(1, Math.ceil(Sorted.size * 0.01).toInt())
                            var WorstSum = 0.0
                            for (I in (Sorted.size - WorstCount) until Sorted.size) {
                                WorstSum += Sorted[I]
                            }
                            Low1Fps = Math.round(1000.0 / maxOf(1.0, WorstSum / WorstCount)).toInt()
                        }
                        val AvgDecMs = if (DecodeSamples > 0) {
                            Math.round((DecodeSumMs / DecodeSamples) * 10.0) / 10.0
                        } else 0.0
                        val CurBytes = ReceivedBytes.get()
                        val DeltaBytes = maxOf(0L, CurBytes - WindowBytesStart)
                        val Mbps = Math.round((DeltaBytes * 8.0 / (ElapsedSec * 1_000_000.0)) * 10.0) / 10.0
                        val MbPerMin = DeltaBytes * 60.0 / (ElapsedSec * 1024.0 * 1024.0)
                        val RttRounded = Math.round(SmoothedRttMs * 10.0) / 10.0
                        val AgeMs = if (PrevRenderNs > 0L) ((StatNowNs - PrevRenderNs) / 1_000_000L).toInt() else 0
                        Emit(
                            mapOf(
                                "type" to "stats",
                                "value" to mapOf(
                                    "width" to VideoWidth,
                                    "height" to VideoHeight,
                                    "fps" to PresentFps,
                                    "presentFps" to PresentFps,
                                    "low1Fps" to Low1Fps,
                                    "maxGapMs" to MaxGapMs,
                                    "p95Ms" to P95Ms,
                                    "decodeMs" to AvgDecMs,
                                    "rttMs" to RttRounded,
                                    "mbps" to Mbps,
                                    "codec" to CodecKind.uppercase(),
                                    "jbMs" to 0.0,
                                    "dropped" to DroppedCount.get(),
                                    "decoder" to DecoderName,
                                    "lost" to 0,
                                    "lossPercent" to 0,
                                    "mbPerMinute" to MbPerMin,
                                    "age" to AgeMs,
                                    "frames" to DecodedCount.get(),
                                ),
                                "generation" to Generation,
                            ),
                        )
                        LastEmitNs = StatNowNs
                        if (ElapsedNs >= 1_000_000_000L) {
                            Deltas.clear()
                            WindowStartNs = StatNowNs
                            WindowFrames = 0
                            WindowBytesStart = CurBytes
                            DecodeSumMs = 0.0
                            DecodeSamples = 0
                        }
                    }
                }
            } catch (Error: Throwable) {
                if (Running.get()) {
                    Log.w(Tag, "Native output loop ended: ${Error.message}")
                    NotifyLost(Error.message ?: "decoder-error")
                }
            }
        }

        private fun ReleaseProducerOnce() {
            if (!ProducerReleased.compareAndSet(false, true)) return
            if (Looper.myLooper() == Looper.getMainLooper()) {
                runCatching { Producer.release() }
            } else {
                Main.post { runCatching { Producer.release() } }
            }
        }

        fun Stop() {
            Running.set(false)
            if (!Stopped.compareAndSet(false, true)) {
                ReleaseProducerOnce()
                return
            }
            synchronized(MicLock) {
                MicEnabled.set(false)
                runCatching { ActiveRecorder?.stop() }
            }
            runCatching { ActiveTrack?.stop() }
            UdpFec?.stop()
            UdpFec = null
            val S = Sock
            Sock = null
            synchronized(SendLock) { Out = null }
            runCatching { S?.shutdownInput() }
            runCatching { S?.close() }
            synchronized(VideoQueueLock) { VideoQueue.clear() }
            AudioQueue.clear()
            synchronized(InputQueueLock) { InputQueue.clear() }

            val MicT = synchronized(MicLock) {
                val T = MicThread
                MicThread = null
                T
            }
            val Threads = listOfNotNull(PingThread, InputThread, FeedThread, OutputThread, AudioThread, MicT)
            PingThread = null
            InputThread = null
            FeedThread = null
            OutputThread = null
            AudioThread = null
            val CurThread = Thread.currentThread()
            for (T in Threads) {
                T.interrupt()
            }
            for (T in Threads) {
                if (T !== CurThread) runCatching { T.join(800) }
            }

            val Dec = Codec
            Codec = null
            if (Dec != null) {
                runCatching { Dec.stop() }
                runCatching { Dec.release() }
            }
            EnqueueNs.clear()
            ReleaseLowLatencyWifiLock()
            ReleaseProducerOnce()
        }
    }
}
