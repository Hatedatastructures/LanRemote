package org.lanremote.lanremote.desktop

import android.content.Context
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Process
import android.util.Log
import org.lanremote.lanremote.fec.UdpFecClient
import java.io.DataInputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.CancellationException
import java.util.concurrent.atomic.AtomicBoolean
import javax.crypto.spec.SecretKeySpec

/**
 * 原生桌面 TCP + UDP RS-FEC 双链路传输客户端：
 * - 管理低延迟 Wi-Fi 锁、DSCP EF / TCP_NODELAY 套接字、AES-256-GCM 双向加解密帧收发；
 * - 异步升级至 UDP + GF(2^8) RS-FEC + NACK 通道，防火墙阻断时无缝回退 TCP；
 * - 负责 200ms 心跳 RTT 测速、输入/语音双链路路由与即时打断建连。
 */
internal class DesktopTransportClient(
    private val AppContext: Context,
    private val Host: String,
    private val Port: Int,
    private val UdpPort: Int,
    KeyBytes: ByteArray,
    private val Running: AtomicBoolean,
    private val OnVideoPlainFrame: (ByteArray, Int, String) -> Unit,
    private val OnAudioPcm: (ByteArray, Int, Int) -> Unit,
    private val OnAudioAdpcm: (ByteArray, Int, Int) -> Unit,
    private val OnRttSampleMs: (String, Double) -> Unit,
    private val OnDisplayChanged: (DisplayChange) -> Unit,
    private val OnLoss: (Int, Int, Int) -> Unit,
    private val OnTransportLost: (String) -> Unit,
) {
    companion object {
        private const val Tag = "LrNativeDesktop"
    }

    private val KeyBytesCopy = KeyBytes.copyOf()
    private val KeySpec = SecretKeySpec(KeyBytesCopy, "AES")
    private val FrameWriter = DesktopFrameWriter(KeySpec)
    private val SendLock = Any()
    private val TcpInputScratch = ByteArray(1 + DesktopWireProtocol.InputPacketBytes).apply {
        this[0] = DesktopWireProtocol.MsgInput
    }

    @Volatile
    private var LowLatencyWifiLock: WifiManager.WifiLock? = null

    @Volatile
    private var Sock: Socket? = null

    @Volatile
    private var Out: OutputStream? = null

    @Volatile
    private var InputThread: Thread? = null

    @Volatile
    private var PingThread: Thread? = null

    @Volatile
    private var UdpFec: UdpFecClient? = null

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

    fun ReleaseLowLatencyWifiLock() {
        val Lock = LowLatencyWifiLock
        LowLatencyWifiLock = null
        if (Lock != null) {
            runCatching { if (Lock.isHeld) Lock.release() }
        }
    }

    fun ConnectAndHandshake() {
        val Client = Socket()
        Sock = Client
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
    }

    fun StartLoops(
        InitialAudioEnabled: Boolean,
        InitialFullFps: Boolean = false,
        InitialFullBitrate: Boolean = false,
    ) {
        val Client = Sock ?: return
        // 同步初始声音开关与性能模式状态给主机
        SendEncrypted(DesktopWireProtocol.EncodeAudioToggle(InitialAudioEnabled))
        if (InitialFullFps || InitialFullBitrate) {
            SendEncrypted(DesktopWireProtocol.EncodeStreamPerf(InitialFullFps, InitialFullBitrate))
        }
        // 直连 Socket InputStream，消除 64KB BufferedInputStream 中间缓冲滞留
        val InputStream = DataInputStream(Client.getInputStream())
        InputThread = Thread({ RunInputLoop(InputStream) }, "LrNativeIn").apply { start() }
        PingThread = Thread({ RunPingLoop() }, "LrNativePing").apply { start() }

        // 异步握手升级至 UDP + GF(2^8) RS-FEC + NACK + 动态码率通道；防火墙拦截时无缝保留 TCP 链路
        if (UdpPort > 0) {
            val Udp = UdpFecClient(
                host = Host,
                udpPort = UdpPort,
                keyBytes = KeyBytesCopy,
                onPlainPacket = { Data, Size -> OnVideoPlainFrame(Data, Size, "UDP LAN") },
                OnLoss = OnLoss,
                onAudioAdpcm = OnAudioAdpcm,
                onRttMs = { Sample -> OnRttSampleMs("UDP LAN", Sample) },
            )
            UdpFec = Udp
            Thread({
                if (Running.get() && !Udp.startHandshake()) {
                    if (UdpFec === Udp) UdpFec = null
                }
            }, "LrUdpUpgrade").start()
        }
    }

    fun SendEncrypted(Plain: ByteArray) {
        synchronized(SendLock) {
            val Stream = Out ?: return
            if (!Running.get()) return
            FrameWriter.WriteEncrypted(Stream, Plain)
        }
    }

    fun SendInputPacket(Packet5: ByteArray) {
        val Udp = UdpFec
        if (Udp != null && Udp.active.get()) {
            val Sent = if (DesktopWireProtocol.IsCoalescableMove(Packet5)) {
                Udp.sendInput(Packet5)
            } else {
                Udp.sendReliableInput(Packet5)
            }
            if (Sent) return
        }
        synchronized(SendLock) {
            val Stream = Out ?: return
            if (!Running.get()) return
            System.arraycopy(Packet5, 0, TcpInputScratch, 1, DesktopWireProtocol.InputPacketBytes)
            runCatching { FrameWriter.WriteEncrypted(Stream, TcpInputScratch) }
        }
    }

    fun SendVoicePacket(Adpcm: ByteArray) {
        val Udp = UdpFec
        if (Udp != null && Udp.active.get()) {
            Udp.sendVoice(Adpcm)
            return
        }
        runCatching { SendEncrypted(DesktopWireProtocol.EncodeVoiceUplinkTcp(Adpcm)) }
    }

    fun TrySendKeyframeUdp(): Boolean {
        val Udp = UdpFec
        if (Udp != null && Udp.active.get()) {
            Udp.requestKeyframe()
            return true
        }
        return false
    }

    fun AbortConnectNow() {
        Running.set(false)
        runCatching { Sock?.close() }
    }

    fun BeginStop(): List<Thread> {
        UdpFec?.stop()
        UdpFec = null
        val S = Sock
        Sock = null
        runCatching { S?.shutdownInput() }
        runCatching { S?.close() }
        synchronized(SendLock) { Out = null }
        val PingT = PingThread
        val InT = InputThread
        PingThread = null
        InputThread = null
        val Threads = listOfNotNull(PingT, InT)
        for (T in Threads) T.interrupt()
        return Threads
    }

    private fun RunPingLoop() {
        val PingBuf = ByteArray(9)
        try {
            while (Running.get()) {
                // UDP 通道激活时由 UDP 250ms Ping 统一测速，暂停冗余 TCP Ping 防止双链路 RTT 抖动串扰。
                if (UdpFec?.active?.get() == true) {
                    Thread.sleep(500)
                    continue
                }
                DesktopWireProtocol.EncodePingInto(System.nanoTime() / 1000L, PingBuf)
                SendEncrypted(PingBuf)
                Thread.sleep(200)
            }
        } catch (_: InterruptedException) {
        } catch (_: Throwable) {
        }
    }

    private fun RunInputLoop(Input: DataInputStream) {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        val Reader = DesktopFrameReader(KeySpec)
        try {
            while (Running.get()) {
                val PlainLen = Reader.ReadDecrypted(Input) {}
                if (PlainLen <= 0) continue
                val PlainBuf = Reader.PlainBuffer
                when (PlainBuf[0]) {
                    DesktopWireProtocol.MsgVideoAu -> OnVideoPlainFrame(PlainBuf, PlainLen, "TCP LAN")
                    DesktopWireProtocol.MsgAudioPcm -> if (PlainLen > 1) OnAudioPcm(PlainBuf, 1, PlainLen - 1)
                    DesktopWireProtocol.MsgAudioAdpcm -> if (PlainLen > 7) OnAudioAdpcm(PlainBuf, 1, PlainLen - 1)
                    DesktopWireProtocol.MsgPing -> if (PlainLen == 9) {
                        val SentUs = DesktopWireProtocol.ReadLongBe(PlainBuf, 1)
                        val NowUs = System.nanoTime() / 1000L
                        if (NowUs >= SentUs) {
                            val SampleMs = (NowUs - SentUs) / 1000.0
                            if (SampleMs < 5000.0) OnRttSampleMs("TCP LAN", SampleMs)
                        }
                    }
                    DesktopWireProtocol.MsgDisplayChanged -> {
                        val Change = DesktopWireProtocol.ParseDisplayChanged(PlainBuf, PlainLen)
                        if (Change != null) OnDisplayChanged(Change)
                    }
                }
            }
        } catch (Error: Throwable) {
            if (Running.get()) {
                Log.w(Tag, "Native input loop ended: ${Error.message}")
                OnTransportLost(Error.message ?: "stream-ended")
            }
        }
    }
}
