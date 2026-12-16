package org.lanremote.lanremote.desktop

import java.io.DataInputStream
import java.io.OutputStream
import java.util.concurrent.atomic.AtomicLong
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

internal data class DisplayChange(
    val Width: Int,
    val Height: Int,
    val DisplayId: Int,
)

/**
 * 原生桌面直连 TCP 协议常量、大端编解码、输入包合并规则与控制指令序列化。
 */
internal object DesktopWireProtocol {
    const val HostToClientDir = 0x4C524843 // "LRHC"
    const val ClientToHostDir = 0x4C524348 // "LRCH"

    const val MsgVideoAu: Byte = 0x01
    const val MsgInput: Byte = 0x02
    const val MsgRequestKeyframe: Byte = 0x03
    const val MsgAudioPcm: Byte = 0x04
    const val MsgPing: Byte = 0x05
    const val MsgAudioToggle: Byte = 0x06
    const val MsgSetBitrate: Byte = 0x07
    const val MsgDisplayChanged: Byte = 0x08
    const val MsgAudioAdpcm: Byte = 0x09
    const val MsgVoiceUplink: Byte = 0x0A
    const val MsgStreamPerf: Byte = 0x0E

    const val MaxFrameBytes = 8 * 1024 * 1024
    const val VideoHeaderBytes = 10
    const val InputPacketBytes = 5

    fun FillNonce(Buf: ByteArray, Dir: Int, Counter: Long) {
        Buf[0] = (Dir ushr 24).toByte()
        Buf[1] = (Dir ushr 16).toByte()
        Buf[2] = (Dir ushr 8).toByte()
        Buf[3] = Dir.toByte()
        for (I in 0 until 8) {
            Buf[4 + I] = (Counter ushr (56 - I * 8)).toByte()
        }
    }

    fun ReadIntBe(Buf: ByteArray, Offset: Int): Int =
        ((Buf[Offset].toInt() and 0xFF) shl 24) or
            ((Buf[Offset + 1].toInt() and 0xFF) shl 16) or
            ((Buf[Offset + 2].toInt() and 0xFF) shl 8) or
            (Buf[Offset + 3].toInt() and 0xFF)

    fun ReadLongBe(Buf: ByteArray, Offset: Int): Long {
        var Result = 0L
        for (I in 0 until 8) {
            Result = (Result shl 8) or (Buf[Offset + I].toLong() and 0xFFL)
        }
        return Result
    }

    fun WriteLongBe(Buf: ByteArray, Offset: Int, Value: Long) {
        for (I in 0 until 8) {
            Buf[Offset + I] = (Value ushr (56 - I * 8)).toByte()
        }
    }

    fun ReadBe16Signed(Buf: ByteArray, Offset: Int): Int {
        val Raw = ((Buf[Offset].toInt() and 0xFF) shl 8) or (Buf[Offset + 1].toInt() and 0xFF)
        return if (Raw >= 32768) Raw - 65536 else Raw
    }

    fun WriteBe16(Buf: ByteArray, Offset: Int, Value: Int) {
        Buf[Offset] = ((Value ushr 8) and 0xFF).toByte()
        Buf[Offset + 1] = (Value and 0xFF).toByte()
    }

    fun EncodeSetBitrate(Kbps: Int): ByteArray {
        val Clamped = Kbps.coerceIn(1000, 500000)
        return byteArrayOf(
            MsgSetBitrate,
            ((Clamped ushr 24) and 0xFF).toByte(),
            ((Clamped ushr 16) and 0xFF).toByte(),
            ((Clamped ushr 8) and 0xFF).toByte(),
            (Clamped and 0xFF).toByte(),
        )
    }

    fun EncodeAudioToggle(Enabled: Boolean): ByteArray =
        byteArrayOf(MsgAudioToggle, if (Enabled) 1 else 0)

    fun EncodeStreamPerf(FullFps: Boolean, FullBitrate: Boolean): ByteArray =
        byteArrayOf(MsgStreamPerf, ((if (FullFps) 1 else 0) or (if (FullBitrate) 2 else 0)).toByte())

    fun EncodeRequestKeyframe(): ByteArray = byteArrayOf(MsgRequestKeyframe)

    fun EncodePingInto(NowUs: Long, Target9: ByteArray) {
        Target9[0] = MsgPing
        WriteLongBe(Target9, 1, NowUs)
    }

    fun EncodeVoiceUplinkTcp(Adpcm: ByteArray): ByteArray {
        val TcpPkt = ByteArray(1 + Adpcm.size)
        TcpPkt[0] = MsgVoiceUplink
        System.arraycopy(Adpcm, 0, TcpPkt, 1, Adpcm.size)
        return TcpPkt
    }

    fun EncodeRawRelativeMove(Dx: Int, Dy: Int): ByteArray {
        val Pkt = ByteArray(InputPacketBytes)
        Pkt[0] = 10 // InputKind::RawRelativeMove
        WriteBe16(Pkt, 1, Dx)
        WriteBe16(Pkt, 3, Dy)
        return Pkt
    }

    fun ParseDisplayChanged(PlainBuf: ByteArray, PlainLen: Int): DisplayChange? {
        if (PlainLen < 13) return null
        return DisplayChange(
            Width = ReadIntBe(PlainBuf, 1),
            Height = ReadIntBe(PlainBuf, 5),
            DisplayId = ReadIntBe(PlainBuf, 9),
        )
    }

    fun IsCoalescableMove(Packet: ByteArray): Boolean {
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

    fun TryCoalesceMove(Tail: ByteArray, Incoming: ByteArray): Boolean {
        val Kind = Incoming[0].toInt() and 0xFF
        if ((Tail[0].toInt() and 0xFF) != Kind) return false
        if (Kind == 7 || Kind == 10) {
            val X = ReadBe16Signed(Tail, 1)
            val Y = ReadBe16Signed(Tail, 3)
            val NextX = ReadBe16Signed(Incoming, 1)
            val NextY = ReadBe16Signed(Incoming, 3)
            val Dx = X + NextX
            val Dy = Y + NextY
            // 与 C++ MergePointerMove 保持一致，普通相对移动会在屏幕边缘逐次夹紧。
            if (Kind == 7 && (X * NextX < 0 || Y * NextY < 0)) return false
            if (Dx !in -4096..4096 || Dy !in -4096..4096 || (Dx == 0 && Dy == 0)) return false
            WriteBe16(Tail, 1, Dx)
            WriteBe16(Tail, 3, Dy)
            return true
        }
        if (Kind == 12 || Kind == 13) {
            // 高半字节分别是阶段和触点槽位（笔为按键标志），低半字节属于坐标。
            if (!IsCoalescableMove(Incoming) ||
                (Tail[1].toInt() xor Incoming[1].toInt()) and 0xf0 != 0 ||
                (Tail[3].toInt() xor Incoming[3].toInt()) and 0xf0 != 0) return false
        } else if (Kind != 1) {
            return false
        }
        System.arraycopy(Incoming, 0, Tail, 0, InputPacketBytes)
        return true
    }
}

/**
 * 上行 AES-256-GCM 帧编码器：复用发送缓冲并单次合并写出帧头与密文，避免 TCP_NODELAY 拆包。
 * 调用方需持有发送锁。
 */
internal class DesktopFrameWriter(private val KeySpec: SecretKeySpec) {
    private val SendCounter = AtomicLong(0)
    private val EncCipher = Cipher.getInstance("AES/GCM/NoPadding")
    private val EncNonce = ByteArray(12)
    private var WireOutBuf = ByteArray(256)

    fun WriteEncrypted(Stream: OutputStream, Plain: ByteArray) {
        val Seq = SendCounter.getAndIncrement()
        DesktopWireProtocol.FillNonce(EncNonce, DesktopWireProtocol.ClientToHostDir, Seq)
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

/**
 * 下行 AES-256-GCM 帧解码器：在接收线程复用密文/明文缓冲，热路径零分配。
 */
internal class DesktopFrameReader(private val KeySpec: SecretKeySpec) {
    private val DecCipher = Cipher.getInstance("AES/GCM/NoPadding")
    private val NonceBuf = ByteArray(12)
    private var CipherBuf = ByteArray(256 * 1024)
    private var PlainBuf = ByteArray(256 * 1024)
    private var RecvCounter = 0L

    val PlainBuffer: ByteArray
        get() = PlainBuf

    fun ReadDecrypted(Input: DataInputStream, OnWireBytes: (Long) -> Unit): Int {
        val CipherLen = Input.readInt()
        if (CipherLen < 16 || CipherLen > DesktopWireProtocol.MaxFrameBytes) {
            throw IllegalStateException("invalid direct frame size $CipherLen")
        }
        if (CipherBuf.size < CipherLen) {
            CipherBuf = ByteArray(minOf(DesktopWireProtocol.MaxFrameBytes, maxOf(CipherLen, CipherBuf.size * 2)))
        }
        Input.readFully(CipherBuf, 0, CipherLen)
        OnWireBytes((CipherLen + 4).toLong())
        DesktopWireProtocol.FillNonce(NonceBuf, DesktopWireProtocol.HostToClientDir, RecvCounter++)
        DecCipher.init(Cipher.DECRYPT_MODE, KeySpec, GCMParameterSpec(128, NonceBuf))
        val ExpectedPlain = CipherLen - 16
        if (PlainBuf.size < ExpectedPlain) {
            PlainBuf = ByteArray(minOf(DesktopWireProtocol.MaxFrameBytes, maxOf(ExpectedPlain, PlainBuf.size * 2)))
        }
        return DecCipher.doFinal(CipherBuf, 0, CipherLen, PlainBuf, 0)
    }
}
