package org.lanremote.lanremote.phonehost

import android.content.Context
import android.net.wifi.WifiManager
import android.os.Build
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.MulticastSocket
import java.net.NetworkInterface
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Isolated LAN UDP 45863 beacon broadcaster & LRPROBE2 responder for Android PhoneHost.
 * Strictly obeys the user's discovery visibility contract:
 *  - Account-only mode: emits AccountTag without lan_share/lan_open (invisible to other accounts).
 *  - LAN Share mode: emits lan_share=1 (visible in LAN Share; requires approval dialog unless lan_open=1).
 *  - Trusted LAN Direct mode: emits lan_share=1 + lan_open=1 (auto-approved on trusted home LAN).
 */
class PhoneHostBeacon(private val context: Context) {
    companion object {
        private const val DISCOVERY_PORT = 45863
        private const val MULTICAST_GROUP = "239.255.76.82"
        private const val PROBE_MAGIC = "LRPROBE2"
        private const val BEACON_MAGIC = "LRDISC2"

        // 只读取厂商公开的商品名，不广播用户自定义的蓝牙名称或个人设备名称。
        // 首次发送时在发现线程读取一次。没有可读属性的机型继续使用品牌和型号。
        private val marketName: String? by lazy {
            val keys = when (Build.BRAND.lowercase()) {
                "oneplus", "oppo", "realme" -> listOf("ro.vendor.oplus.market.name", "ro.oplus.market.name")
                else -> listOf("ro.product.marketname", "ro.product.vendor.marketname", "ro.product.odm.marketname")
            }
            keys.firstNotNullOfOrNull { key ->
                runCatching {
                    val process = ProcessBuilder("/system/bin/getprop", key).start()
                    try {
                        process.inputStream.bufferedReader(Charsets.UTF_8).use { it.readLine() }?.trim()
                    } finally {
                        process.errorStream.close()
                        process.outputStream.close()
                        process.destroy()
                    }
                }.getOrNull()?.takeIf {
                    it.isNotBlank() && !it.equals("unknown", true) && !it.equals(Build.MODEL, true) &&
                        it.none { ch -> ch.isISOControl() } && it.toByteArray(Charsets.UTF_8).size <= 96
                }
            }
        }

        fun defaultDeviceName(): String {
            val brand = Build.BRAND?.replaceFirstChar { it.uppercase() } ?: "Android"
            val model = Build.MODEL ?: "Phone"
            return if (model.startsWith(brand, ignoreCase = true)) model else "$brand $model"
        }
    }

    data class Config(
        val deviceName: String = defaultDeviceName(),
        val fingerprintHex: String = "",
        val accountTagHex: String = "",
        val lanShareEnabled: Boolean = false,
        val trustedLanDirect: Boolean = false,
        val daemonReady: Boolean = false
    )

    private val running = AtomicBoolean(false)
    @Volatile
    private var config = Config()
    private var listenSocket: MulticastSocket? = null
    private var sendSocket: DatagramSocket? = null
    private var listenThread: Thread? = null
    private var broadcastThread: Thread? = null
    private var multicastLock: WifiManager.MulticastLock? = null

    fun updateConfig(next: Config) {
        config = next
        if (running.get()) {
            Thread { sendOnce() }.start()
        }
    }

    fun start(initial: Config) {
        config = initial
        if (!running.compareAndSet(false, true)) {
            updateConfig(initial)
            return
        }
        acquireMulticastLock(true)
        try {
            val s = DatagramSocket().apply { broadcast = true }
            sendSocket = s
        } catch (_: Throwable) {
        }

        // Listener thread responds immediately to Windows LRPROBE2 unicast/multicast probes
        listenThread = Thread({
            try {
                val ms = MulticastSocket(DISCOVERY_PORT).apply {
                    reuseAddress = true
                    broadcast = true
                }
                listenSocket = ms
                runCatching { ms.joinGroup(InetAddress.getByName(MULTICAST_GROUP)) }
                val buf = ByteArray(512)
                while (running.get()) {
                    val pkt = DatagramPacket(buf, buf.size)
                    ms.receive(pkt)
                    val text = String(pkt.data, pkt.offset, pkt.length, Charsets.UTF_8)
                    if (text.startsWith(PROBE_MAGIC)) {
                        val payload = buildBeaconBytes() ?: continue
                        runCatching {
                            val reply = DatagramPacket(payload, payload.size, pkt.address, pkt.port)
                            sendSocket?.send(reply) ?: ms.send(reply)
                        }
                    }
                }
            } catch (_: Throwable) {
            }
        }, "LanRemotePhoneBeaconRx").apply { isDaemon = true; start() }

        // Periodic broadcaster sends LRDISC2 every 2.5s
        broadcastThread = Thread({
            while (running.get()) {
                sendOnce()
                try {
                    Thread.sleep(2500)
                } catch (_: InterruptedException) {
                    break
                }
            }
        }, "LanRemotePhoneBeaconTx").apply { isDaemon = true; start() }
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        runCatching { listenSocket?.close() }
        runCatching { sendSocket?.close() }
        listenSocket = null
        sendSocket = null
        listenThread?.interrupt()
        broadcastThread?.interrupt()
        listenThread = null
        broadcastThread = null
        acquireMulticastLock(false)
    }

    private fun buildBeaconBytes(): ByteArray? {
        val cfg = config
        if (cfg.fingerprintHex.length != 64) return null
        // Strict visibility gate: if neither logged into an account nor LAN Share enabled, stay silent
        if (cfg.accountTagHex.length != 32 && !cfg.lanShareEnabled) {
            return null
        }
        val tagField = if (cfg.accountTagHex.length == 32) cfg.accountTagHex else "-"
        val cleanName = cfg.deviceName.replace('\n', ' ').replace('\r', ' ').trim().ifEmpty { defaultDeviceName() }
        val sb = StringBuilder()
        sb.append(BEACON_MAGIC).append('\n')
        sb.append(PhoneHostCrypto.PHONE_CONTROL_PORT).append('\n')
        sb.append(cfg.fingerprintHex).append('\n')
        sb.append(tagField).append('\n')
        sb.append("Android").append('\n')
        sb.append(cleanName).append('\n')
        val flags = mutableListOf<String>()
        if (cfg.lanShareEnabled) {
            flags.add("lan_share=1")
            if (cfg.trustedLanDirect) flags.add("lan_open=1")
        }
        flags.add(if (cfg.daemonReady) "phone_ready=1" else "phone_ready=0")
        sb.append(flags.joinToString(",")).append('\n')
        // 保持旧版的型号行和标志行不变，扩展行超出发现报文上限时省略。
        val original = sb.toString().toByteArray(Charsets.UTF_8)
        val label = marketName ?: return original
        val extra = "market=$label\n".toByteArray(Charsets.UTF_8)
        return if (original.size + extra.size <= 512) original + extra else original
    }

    private fun sendOnce() {
        val socket = sendSocket ?: return
        val payload = buildBeaconBytes() ?: return
        runCatching {
            val mcast = InetAddress.getByName(MULTICAST_GROUP)
            socket.send(DatagramPacket(payload, payload.size, mcast, DISCOVERY_PORT))
        }
        runCatching {
            val globalBcast = InetAddress.getByName("255.255.255.255")
            socket.send(DatagramPacket(payload, payload.size, globalBcast, DISCOVERY_PORT))
        }
        runCatching {
            val ifaces = NetworkInterface.getNetworkInterfaces() ?: return
            while (ifaces.hasMoreElements()) {
                val ni = ifaces.nextElement()
                if (!ni.isUp || ni.isLoopback) continue
                for (ia in ni.interfaceAddresses) {
                    val addr = ia.address
                    val bcast = ia.broadcast
                    if (addr is Inet4Address && bcast != null) {
                        runCatching {
                            socket.send(DatagramPacket(payload, payload.size, bcast, DISCOVERY_PORT))
                        }
                    }
                }
            }
        }
    }

    private fun acquireMulticastLock(hold: Boolean) {
        runCatching {
            if (hold) {
                if (multicastLock == null) {
                    val wifi = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
                    multicastLock = wifi?.createMulticastLock("LanRemotePhoneHostBeacon")?.apply {
                        setReferenceCounted(false)
                    }
                }
                if (multicastLock?.isHeld == false) multicastLock?.acquire()
            } else {
                if (multicastLock?.isHeld == true) multicastLock?.release()
            }
        }
    }
}
