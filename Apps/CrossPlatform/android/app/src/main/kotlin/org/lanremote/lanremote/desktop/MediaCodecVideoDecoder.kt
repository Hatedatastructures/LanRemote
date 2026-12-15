package org.lanremote.lanremote.desktop

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.util.Log
import android.view.Surface
import io.flutter.view.TextureRegistry
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CancellationException
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

private const val DecoderTag = "LrNativeDesktop"

/**
 * 零拷贝 MediaCodec 硬件低延迟视频解码与呈现管线：
 * - 支持 H.265 (HEVC) / H.264 (AVC)、HDR BT.2020/PQ、高通/联发科低延迟厂商扩展键与 Surface 锁高刷；
 * - 极浅 4 帧队列 + 丢帧即门控等待关键帧并节流请求 IDR，杜绝花屏；
 * - 输出线程跳帧呈最新并追踪动态 crop / 对齐缓冲区尺寸，通知 Flutter 层零拷贝像素裁切。
 */
internal class MediaCodecVideoDecoder(
    private val InitialWidth: Int,
    private val InitialHeight: Int,
    private val Fps: Int,
    private val CodecKind: String,
    private val Hdr: Boolean,
    private val Generation: Int,
    private val Producer: TextureRegistry.SurfaceProducer,
    private val Main: Handler,
    private val Running: AtomicBoolean,
    private val Telemetry: DesktopTelemetryTracker,
    private val Emit: (Map<String, Any?>) -> Unit,
    private val OnRequestKeyframe: () -> Unit,
    private val OnFatal: (String) -> Unit,
) {
    private data class VideoPacket(
        val Data: ByteArray,
        val Length: Int,
        val PtsUs: Long,
        val IsKey: Boolean,
        val EnqueueNs: Long,
    )

    private val VideoQueueLock = Any()
    // 极浅队列（上限 4 帧）吸收 Wi-Fi 6 A-MPDU 突发聚合避免误丢 GOP 触发 IDR 卡顿；
    // 输出线程同步丢旧呈最新帧，端到端仍保持单帧最低延迟。
    private val VideoQueue = ArrayBlockingQueue<VideoPacket>(4)
    private val VideoPool = ArrayBlockingQueue<ByteArray>(8)
    // 丢弃任何非关键帧后立即置位并请求主机瞬发 IDR，严禁将失步 P 帧喂入解码器，彻底杜绝花屏
    private val WaitForKeyframe = AtomicBoolean(true)
    private val LastKeyRequestNs = AtomicLong(0L)
    private val ProducerReleased = AtomicBoolean(false)
    // 严格单调时间戳防乱序：TCP 切入 UDP 瞬间或超大帧回退时，绝不将晚到的旧帧喂入 MediaCodec 造成花屏
    private var LastEnqueuedPtsUs: Long = -1L

    @Volatile private var Codec: MediaCodec? = null
    @Volatile private var FeedThread: Thread? = null
    @Volatile private var OutputThread: Thread? = null
    @Volatile var DecoderName: String = ""
        private set
    @Volatile private var VideoWidth: Int = InitialWidth
    @Volatile private var VideoHeight: Int = InitialHeight
    @Volatile private var BufferWidth: Int = InitialWidth
    @Volatile private var BufferHeight: Int = InitialHeight
    @Volatile private var CropLeft: Int = 0
    @Volatile private var CropTop: Int = 0

    private val HandlesCrop: Boolean =
        runCatching { Producer.handlesCropAndRotation() }.getOrDefault(false)

    private fun BorrowVideoBuffer(MinSize: Int): ByteArray =
        VideoPool.poll()?.takeIf { it.size >= MinSize } ?: ByteArray(maxOf(MinSize, 131072))

    private fun RecycleVideoBuffer(Buf: ByteArray) {
        if (Buf.size <= 1024 * 1024) VideoPool.offer(Buf)
    }

    private fun DrainVideoQueueLocked(CountDropped: Boolean) {
        while (true) {
            val Old = VideoQueue.poll() ?: break
            RecycleVideoBuffer(Old.Data)
            if (CountDropped) Telemetry.RecordDropped()
        }
    }

    private fun RequestRecoveryKeyframe() {
        WaitForKeyframe.set(true)
        val Now = System.nanoTime()
        val Prev = LastKeyRequestNs.get()
        if (Now - Prev >= 150_000_000L && LastKeyRequestNs.compareAndSet(Prev, Now)) {
            OnRequestKeyframe()
        }
    }

    private fun LockSurfaceFrameRate(TargetSurface: Surface) {
        if (Build.VERSION.SDK_INT < 30) return
        runCatching {
            val TargetHz = Fps.coerceIn(30, 144).toFloat()
            if (Build.VERSION.SDK_INT >= 31) {
                TargetSurface.setFrameRate(
                    TargetHz,
                    Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                    Surface.CHANGE_FRAME_RATE_ALWAYS,
                )
            } else {
                TargetSurface.setFrameRate(TargetHz, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
            }
        }
    }

    private fun CreateMediaFormat(Mime: String, IncludeVendor: Boolean): MediaFormat {
        val Format = MediaFormat.createVideoFormat(Mime, InitialWidth, InitialHeight)
        Format.setInteger(MediaFormat.KEY_PRIORITY, 0)
        // 使用高通/联发科可接受的实际高刷值，避免 Short.MAX_VALUE 触发降级丢掉低延迟属性
        Format.setInteger(MediaFormat.KEY_OPERATING_RATE, maxOf(Fps, 120).coerceAtMost(240))
        Format.setInteger(MediaFormat.KEY_FRAME_RATE, Fps.coerceIn(30, 144))
        Format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, DesktopWireProtocol.MaxFrameBytes)
        if (Build.VERSION.SDK_INT >= 24) {
            Format.setInteger(MediaFormat.KEY_COLOR_STANDARD, if (Hdr) MediaFormat.COLOR_STANDARD_BT2020 else MediaFormat.COLOR_STANDARD_BT709)
            Format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, if (Hdr) MediaFormat.COLOR_TRANSFER_ST2084 else MediaFormat.COLOR_TRANSFER_SDR_VIDEO)
            Format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)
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

    fun ConfigureAndStart() {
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
            var UsedVendor = true
            try {
                Decoder.configure(CreateMediaFormat(Mime, true), TargetSurface, null, 0)
            } catch (_: Throwable) {
                UsedVendor = false
                Decoder.reset()
                Decoder.configure(CreateMediaFormat(Mime, false), TargetSurface, null, 0)
            }
            if (!Running.get()) throw CancellationException("stopped before codec start")
            Decoder.setOnFrameRenderedListener({ _, _, TimeNs ->
                Telemetry.RecordPresentation(TimeNs)
            }, Main)
            Decoder.start()
            Codec = Decoder
            Log.i(
                DecoderTag,
                "Started native decoder=$DecoderName mime=$Mime vendorLL=$UsedVendor ${InitialWidth}x${InitialHeight}@${Fps}Hz",
            )
        } catch (Error: Throwable) {
            runCatching { Decoder.stop() }
            runCatching { Decoder.release() }
            throw Error
        }
    }

    fun StartThreads() {
        val Decoder = Codec ?: return
        OutputThread = Thread({ RunOutputLoop(Decoder) }, "LrNativeOut").apply { start() }
        FeedThread = Thread({ RunFeedLoop(Decoder) }, "LrNativeFeed").apply { start() }
    }

    fun EnqueueVideoAu(PlainBuf: ByteArray, PlainLen: Int, Path: String) {
        if (PlainLen <= DesktopWireProtocol.VideoHeaderBytes || PlainBuf[0] != DesktopWireProtocol.MsgVideoAu) return
        Telemetry.RecordVideo(Path, PlainLen - DesktopWireProtocol.VideoHeaderBytes)
        val PtsUs = DesktopWireProtocol.ReadLongBe(PlainBuf, 1)
        val IsKey = (PlainBuf[9].toInt() and 1) != 0
        val AuLen = PlainLen - DesktopWireProtocol.VideoHeaderBytes
        if (AuLen <= 0) return
        var NeedRecoveryKey = false
        synchronized(VideoQueueLock) {
            if (LastEnqueuedPtsUs >= 0L && PtsUs <= LastEnqueuedPtsUs) {
                return
            }
            if (WaitForKeyframe.get()) {
                if (!IsKey) {
                    Telemetry.RecordDropped()
                    return
                }
                WaitForKeyframe.set(false)
            }
            val Pooled = BorrowVideoBuffer(AuLen)
            System.arraycopy(PlainBuf, DesktopWireProtocol.VideoHeaderBytes, Pooled, 0, AuLen)
            val Pkt = VideoPacket(Pooled, AuLen, PtsUs, IsKey, System.nanoTime())
            if (IsKey) {
                DrainVideoQueueLocked(CountDropped = false)
                if (!VideoQueue.offer(Pkt)) {
                    RecycleVideoBuffer(Pooled)
                    NeedRecoveryKey = true
                } else {
                    LastEnqueuedPtsUs = PtsUs
                }
            } else if (!VideoQueue.offer(Pkt)) {
                RecycleVideoBuffer(Pooled)
                DrainVideoQueueLocked(CountDropped = true)
                Telemetry.RecordDropped()
                NeedRecoveryKey = true
            } else {
                LastEnqueuedPtsUs = PtsUs
            }
        }
        if (NeedRecoveryKey) RequestRecoveryKeyframe()
    }

    fun OnDisplayChanged(NewW: Int, NewH: Int) {
        synchronized(VideoQueueLock) {
            DrainVideoQueueLocked(CountDropped = false)
            WaitForKeyframe.set(true)
        }
        if (NewW >= 64 && NewH >= 64) {
            VideoWidth = NewW
            VideoHeight = NewH
        }
    }

    fun BeginStop(): List<Thread> {
        synchronized(VideoQueueLock) { VideoQueue.clear() }
        val FeedT = FeedThread
        val OutT = OutputThread
        FeedThread = null
        OutputThread = null
        return listOfNotNull(FeedT, OutT).onEach { it.interrupt() }
    }

    fun ReleaseCodecAndSurface() {
        val Dec = Codec
        Codec = null
        if (Dec != null) {
            runCatching { Dec.stop() }
            runCatching { Dec.release() }
        }
        Telemetry.ClearPendingTimestamps()
        ReleaseProducerOnce()
    }

    fun ReleaseProducerOnce() {
        if (!ProducerReleased.compareAndSet(false, true)) return
        if (Looper.myLooper() == Looper.getMainLooper()) {
            runCatching { Producer.release() }
        } else {
            Main.post { runCatching { Producer.release() } }
        }
    }

    private fun RunFeedLoop(Decoder: MediaCodec) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        try {
            while (Running.get()) {
                val Pkt = VideoQueue.poll(10, TimeUnit.MILLISECONDS) ?: continue
                try {
                    if (WaitForKeyframe.get() && !Pkt.IsKey) {
                        Telemetry.RecordDropped()
                        continue
                    }
                    val InIndex = Decoder.dequeueInputBuffer(15_000L)
                    if (InIndex < 0) {
                        Telemetry.RecordDropped()
                        RequestRecoveryKeyframe()
                        continue
                    }
                    val InBuf = Decoder.getInputBuffer(InIndex) ?: continue
                    InBuf.clear()
                    if (InBuf.capacity() < Pkt.Length) {
                        Decoder.queueInputBuffer(InIndex, 0, 0, Pkt.PtsUs, 0)
                        Telemetry.RecordDropped()
                        RequestRecoveryKeyframe()
                        continue
                    }
                    InBuf.put(Pkt.Data, 0, Pkt.Length)
                    Telemetry.RecordFrameEnqueued(Pkt.PtsUs, Pkt.EnqueueNs)
                    val Flags = if (Pkt.IsKey) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
                    Decoder.queueInputBuffer(InIndex, 0, Pkt.Length, Pkt.PtsUs, Flags)
                } finally {
                    RecycleVideoBuffer(Pkt.Data)
                }
            }
        } catch (_: InterruptedException) {
        } catch (Error: Throwable) {
            if (Running.get()) {
                Log.w(DecoderTag, "Native feed loop ended: ${Error.message}")
                OnFatal(Error.message ?: "decoder-feed-error")
            }
        }
    }

    private fun EmitVideoMetadata() {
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

    private fun HandleOutputFormatChanged(Decoder: MediaCodec, FirstFrame: Boolean) {
        val OutFmt = Decoder.outputFormat
        val RawW = if (OutFmt.containsKey(MediaFormat.KEY_WIDTH)) OutFmt.getInteger(MediaFormat.KEY_WIDTH) else VideoWidth
        val RawH = if (OutFmt.containsKey(MediaFormat.KEY_HEIGHT)) OutFmt.getInteger(MediaFormat.KEY_HEIGHT) else VideoHeight
        val HasCrop = OutFmt.containsKey("crop-right") && OutFmt.containsKey("crop-left") &&
            OutFmt.containsKey("crop-bottom") && OutFmt.containsKey("crop-top")
        val Left = if (HasCrop) OutFmt.getInteger("crop-left").coerceAtLeast(0) else 0
        val Top = if (HasCrop) OutFmt.getInteger("crop-top").coerceAtLeast(0) else 0
        val W = if (HasCrop) OutFmt.getInteger("crop-right") - Left + 1 else RawW
        val H = if (HasCrop) OutFmt.getInteger("crop-bottom") - Top + 1 else RawH
        val BufW = maxOf(RawW, Left + W)
        val BufH = maxOf(RawH, Top + H)
        if (W <= 0 || H <= 0) return

        val Changed = W != VideoWidth || H != VideoHeight || BufW != BufferWidth ||
            BufH != BufferHeight || Left != CropLeft || Top != CropTop
        VideoWidth = W
        VideoHeight = H
        BufferWidth = BufW
        BufferHeight = BufH
        CropLeft = Left
        CropTop = Top
        Log.i(DecoderTag, "Native output format crop=${Left},${Top} ${W}x${H} buf=${BufW}x${BufH} handlesCrop=$HandlesCrop")
        Main.post {
            if (!ProducerReleased.get()) {
                // Flutter Impeller ImageReaderSurfaceProducer 不会自动裁切高通/联发科 32px 对齐尾部填充，
                // 通知视图层按真实缓冲区与 crop 矩形做零拷贝像素级裁切，彻底消除任务栏底部多余条带。
                runCatching { Producer.setSize(if (HandlesCrop) W else BufW, if (HandlesCrop) H else BufH) }
            }
        }
        if (Changed && !FirstFrame) EmitVideoMetadata()
    }

    private fun RunOutputLoop(Decoder: MediaCodec) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        val Info = MediaCodec.BufferInfo()
        var FirstFrame = true
        Telemetry.ResetWindowClock()
        try {
            while (Running.get()) {
                val OutIndex = Decoder.dequeueOutputBuffer(Info, 4_000L)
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
                            Telemetry.RecordDropped()
                            LatestIndex = NextIdx
                            LatestPts = Info.presentationTimeUs
                        } else {
                            if (NextIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) DeferredFormatChange = true
                            break
                        }
                    }
                    val NowNs = System.nanoTime()
                    Decoder.releaseOutputBuffer(LatestIndex, true)
                    if (DeferredFormatChange) HandleOutputFormatChanged(Decoder, FirstFrame)
                    Telemetry.OnFrameRendered(LatestPts, NowNs)
                    if (FirstFrame) {
                        FirstFrame = false
                        EmitVideoMetadata()
                    }
                } else if (OutIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    HandleOutputFormatChanged(Decoder, FirstFrame)
                }
                Telemetry.MaybeEmitStats(FirstFrame, VideoWidth, VideoHeight, CodecKind, DecoderName, Generation, Emit)
            }
        } catch (Error: Throwable) {
            if (Running.get()) {
                Log.w(DecoderTag, "Native output loop ended: ${Error.message}")
                OnFatal(Error.message ?: "decoder-error")
            }
        }
    }
}
