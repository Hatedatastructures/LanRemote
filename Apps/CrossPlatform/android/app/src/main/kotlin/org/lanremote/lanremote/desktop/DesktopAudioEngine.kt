package org.lanremote.lanremote.desktop

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTrack
import android.media.MediaRecorder
import android.os.Build
import android.os.Process
import android.util.Log
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * 原生低延迟音频引擎：
 * - 48kHz 立体声 AudioTrack 低延迟播放 + 蓝牙/外放切换自动重建；
 * - 立体声 IMA-ADPCM 下行解码（缓冲池复用零 GC）；
 * - 48kHz 单声道 AudioRecord 麦克风采集与 IMA-ADPCM 上行编码（243B/10ms，与 Windows VoiceOutputRouter 对齐）。
 */
internal class DesktopAudioEngine(
    InitialAudioEnabled: Boolean,
    private val Running: AtomicBoolean,
    private val OnVoiceEncoded: (ByteArray) -> Unit,
) {
    companion object {
        private const val Tag = "LrNativeDesktop"
        private const val AudioSampleRate = 48000
        private val ImaIndexTable = intArrayOf(-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)
        private val ImaStepTable = intArrayOf(
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
            73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
            494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
            2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
            11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
        )

        fun DecodeStereoImaBlock(Src: ByteArray, SrcOffset: Int, SrcLen: Int, Dst: ByteArray): Int {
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

    private data class AudioPacket(
        val Data: ByteArray,
        val Length: Int,
    )

    private val AudioEnabled = AtomicBoolean(InitialAudioEnabled)
    private val MicEnabled = AtomicBoolean(false)
    private val MicLock = Any()
    private val AudioQueue = ArrayBlockingQueue<AudioPacket>(8)
    private val AudioPool = ArrayBlockingQueue<ByteArray>(16)

    @Volatile
    private var AudioThread: Thread? = null

    @Volatile
    private var MicThread: Thread? = null

    @Volatile
    private var ActiveRecorder: AudioRecord? = null

    @Volatile
    private var ActiveTrack: AudioTrack? = null

    private fun BorrowAudioBuffer(MinSize: Int): ByteArray {
        val Reused = AudioPool.poll()
        if (Reused != null && Reused.size >= MinSize) return Reused
        return ByteArray(maxOf(MinSize, 2048))
    }

    private fun RecycleAudioBuffer(Buf: ByteArray) {
        if (Buf.size <= 16384) AudioPool.offer(Buf)
    }

    fun IsAudioEnabled(): Boolean = AudioEnabled.get()

    fun StartPlayback() {
        AudioThread = Thread({ RunAudioLoop() }, "LrNativeAudio").apply { start() }
    }

    fun SetAudioEnabled(Enabled: Boolean) {
        AudioEnabled.set(Enabled)
        if (!Enabled) AudioQueue.clear()
    }

    fun EnqueuePcm(Src: ByteArray, Offset: Int, Length: Int) {
        if (Length <= 0 || !AudioEnabled.get()) return
        val Pooled = BorrowAudioBuffer(Length)
        System.arraycopy(Src, Offset, Pooled, 0, Length)
        OfferAudioPacket(Pooled, Length)
    }

    fun EnqueueAdpcm(Adpcm: ByteArray, Offset: Int, Length: Int) {
        if (Length <= 6 || !AudioEnabled.get()) return
        val Frames = (Length - 6) + 1
        val Pooled = BorrowAudioBuffer(Frames * 4)
        val Decoded = DecodeStereoImaBlock(Adpcm, Offset, Length, Pooled)
        if (Decoded <= 0) {
            RecycleAudioBuffer(Pooled)
            return
        }
        OfferAudioPacket(Pooled, Decoded)
    }

    private fun OfferAudioPacket(Pooled: ByteArray, Length: Int) {
        val Pkt = AudioPacket(Pooled, Length)
        if (!AudioQueue.offer(Pkt)) {
            AudioQueue.poll()?.let { RecycleAudioBuffer(it.Data) }
            if (!AudioQueue.offer(Pkt)) RecycleAudioBuffer(Pooled)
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

    fun BeginStop(): List<Thread> {
        synchronized(MicLock) {
            MicEnabled.set(false)
            runCatching { ActiveRecorder?.stop() }
        }
        runCatching { ActiveTrack?.stop() }
        AudioQueue.clear()
        val MicT = synchronized(MicLock) {
            val T = MicThread
            MicThread = null
            T
        }
        val AudioT = AudioThread
        AudioThread = null
        val Threads = listOfNotNull(AudioT, MicT)
        for (T in Threads) T.interrupt()
        return Threads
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
            var StepIdx = 0
            while (Running.get() && MicEnabled.get()) {
                val Read = Recorder.read(Pcm, 0, Pcm.size)
                if (Read < 0) break
                if (Read != Pcm.size) continue
                // 编码 48kHz 单声道 IMA-ADPCM（243B/10ms，与 Windows VoiceOutputRouter 严格对齐）
                val Out = ByteArray(3 + (Read - 1 + 1) / 2)
                var Pred = Pcm[0].toInt()
                Out[0] = (Pred and 0xFF).toByte()
                Out[1] = ((Pred ushr 8) and 0xFF).toByte()
                Out[2] = StepIdx.toByte()
                for (I in 0 until Read - 1) {
                    val Step = ImaStepTable[StepIdx]
                    var Diff = Pcm[1 + I].toInt() - Pred
                    var Code = 0
                    if (Diff < 0) {
                        Code = 8
                        Diff = -Diff
                    }
                    var Delta = Step shr 3
                    if (Diff >= Step) {
                        Code = Code or 4
                        Diff -= Step
                        Delta += Step
                    }
                    if (Diff >= (Step shr 1)) {
                        Code = Code or 2
                        Diff -= (Step shr 1)
                        Delta += (Step shr 1)
                    }
                    if (Diff >= (Step shr 2)) {
                        Code = Code or 1
                        Delta += (Step shr 2)
                    }
                    Pred = (Pred + if ((Code and 8) != 0) -Delta else Delta).coerceIn(-32768, 32767)
                    StepIdx = (StepIdx + ImaIndexTable[Code]).coerceIn(0, 88)
                    if ((I and 1) == 0) {
                        Out[3 + I / 2] = (Code and 0x0F).toByte()
                    } else {
                        Out[3 + I / 2] = (Out[3 + I / 2].toInt() or ((Code and 0x0F) shl 4)).toByte()
                    }
                }
                OnVoiceEncoded(Out)
            }
        } catch (_: Throwable) {
        } finally {
            ActiveRecorder = null
            runCatching { Recorder?.stop() }
            runCatching { Recorder?.release() }
            synchronized(MicLock) { MicThread = null }
        }
    }
}
