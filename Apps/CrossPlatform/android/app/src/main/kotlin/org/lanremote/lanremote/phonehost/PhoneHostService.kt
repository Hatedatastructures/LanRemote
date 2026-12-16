package org.lanremote.lanremote.phonehost

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.os.Process
import android.provider.Settings
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.io.IOException
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/**
 * Isolated ForegroundService hosting Android-as-Controlled-Device LAN remote control:
 *  - Accepts the shell-privileged PhoneDaemonMain over IPv4 loopback TCP.
 *  - Broadcasts LRDISC2 beacon (respecting Account-only vs LAN Share vs TrustedLanDirect).
 *  - Listens on TCP 45865 with ECDH P-256 + AES-256-GCM + Same-Account HMAC / Approval Dialog gate.
 *  - Enforces single active PC controller + one-tap disconnect notification.
 */
class PhoneHostService : Service() {
    companion object {
        const val ACTION_START = "org.lanremote.lanremote.phonehost.START"
        const val ACTION_STOP = "org.lanremote.lanremote.phonehost.STOP"
        const val ACTION_DISCONNECT_CONTROLLER = "org.lanremote.lanremote.phonehost.DISCONNECT_PC"
        const val ACTION_UPDATE_CONFIG = "org.lanremote.lanremote.phonehost.UPDATE_CONFIG"

        private const val CHANNEL_ID = "lanremote_phone_host"
        private const val NOTIF_ID = 45865
        private const val DAEMON_IPC_PORT = 45866

        private val listeners = CopyOnWriteArrayList<(Map<String, Any?>) -> Unit>()

        @Volatile
        private var activeInstance: PhoneHostService? = null

        private val SnapshotRevision = AtomicLong()

        fun addStateListener(listener: (Map<String, Any?>) -> Unit) {
            // onListen 直接读取当前快照，不能再排队回放上一次订阅的旧值。
            listeners.addIfAbsent(listener)
        }

        fun removeStateListener(listener: (Map<String, Any?>) -> Unit) {
            listeners.remove(listener)
        }

        fun hasWriteSecureSettings(context: Context): Boolean =
            context.checkSelfPermission(android.Manifest.permission.WRITE_SECURE_SETTINGS) ==
                PackageManager.PERMISSION_GRANTED

        fun tryAutoEnableWirelessDebugging(context: Context): Boolean {
            if (!hasWriteSecureSettings(context)) return false
            return try {
                Settings.Global.putInt(context.contentResolver, "adb_wifi_enabled", 1)
                true
            } catch (_: Throwable) {
                false
            }
        }

        fun isWirelessDebuggingEnabled(context: Context): Boolean = try {
            Settings.Global.getInt(context.contentResolver, "adb_wifi_enabled", 0) == 1
        } catch (_: Throwable) {
            false
        }

        fun isIgnoringBatteryOptimizations(context: Context): Boolean = try {
            if (Build.VERSION.SDK_INT >= 23) {
                val pm = context.getSystemService(Context.POWER_SERVICE) as? PowerManager
                pm?.isIgnoringBatteryOptimizations(context.packageName) == true
            } else {
                true
            }
        } catch (_: Throwable) {
            false
        }

        fun currentInstance(): PhoneHostService? = activeInstance

        fun buildStaticSnapshot(context: Context): Map<String, Any?> {
            val Revision = SnapshotRevision.incrementAndGet()
            val prefs = context.getSharedPreferences("lanremote_phone_host", Context.MODE_PRIVATE)
            val inst = activeInstance
            val Engine = inst?.daemon?.Active
            return mapOf(
                "revision" to Revision,
                "running" to (inst != null && inst.running.get()),
                "daemonReady" to (Engine?.Info != null),
                "screenOffSupported" to (Engine?.Info?.CanDim == true),
                "screenOffActive" to (Engine?.Dimmed == true),
                "lanShareEnabled" to prefs.getBoolean("lan_share", false),
                "trustedLanDirect" to prefs.getBoolean("trusted_lan_direct", false),
                "autoScreenOff" to prefs.getBoolean("auto_screen_off", true),
                "hasWriteSecureSettings" to hasWriteSecureSettings(context),
                "wirelessDebuggingOn" to isWirelessDebuggingEnabled(context),
                "batteryExempt" to isIgnoringBatteryOptimizations(context),
                "connectedPcName" to (inst?.connectedPcName ?: ""),
                "connectedPcIp" to (inst?.connectedPcIp ?: ""),
                "localIp" to readLocalIpv4(),
                "port" to PhoneHostCrypto.PHONE_CONTROL_PORT,
                "fingerprintShort" to PhoneHostCrypto.shortFingerprintCode(
                    PhoneHostCrypto.getOrCreateHostFingerprint(context)
                ),
                "lastError" to (inst?.lastError ?: "")
            )
        }

        private fun readLocalIpv4(): String {
            return runCatching {
                val ifaces = NetworkInterface.getNetworkInterfaces() ?: return ""
                while (ifaces.hasMoreElements()) {
                    val ni = ifaces.nextElement()
                    if (!ni.isUp || ni.isLoopback) continue
                    for (addr in ni.inetAddresses) {
                        if (addr is Inet4Address && !addr.isLoopbackAddress) {
                            return addr.hostAddress ?: ""
                        }
                    }
                }
                ""
            }.getOrDefault("")
        }
    }

    private val running = AtomicBoolean(false)
    private val daemon = DaemonIpc()
    private val controllerBusy = AtomicBoolean(false)

    @Volatile private var connectedPcName = ""
    @Volatile private var connectedPcIp = ""
    @Volatile private var lastError = ""

    private var beacon: PhoneHostBeacon? = null
    @Volatile private var daemonServer: ServerSocket? = null
    @Volatile private var tcpServer: ServerSocket? = null
    @Volatile private var activeClientSocket: Socket? = null
    @Volatile private var fallback: FrameRelay? = null
    private var wifiLowLatencyLock: WifiManager.WifiLock? = null
    private var cpuWakeLock: PowerManager.WakeLock? = null

    private var daemonAcceptThread: Thread? = null
    private var tcpAcceptThread: Thread? = null
    private var disconnectReceiver: BroadcastReceiver? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        activeInstance = this
        ensureNotificationChannel()
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) {
                if (intent?.action == ACTION_DISCONNECT_CONTROLLER) {
                    disconnectActiveController()
                }
            }
        }
        disconnectReceiver = receiver
        val filter = IntentFilter(ACTION_DISCONNECT_CONTROLLER)
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(receiver, filter, RECEIVER_NOT_EXPORTED)
        } else {
            registerReceiver(receiver, filter)
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopAll()
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_DISCONNECT_CONTROLLER -> {
                disconnectActiveController()
                return START_STICKY
            }
            ACTION_UPDATE_CONFIG -> {
                refreshBeaconConfig()
                publishState()
                return START_STICKY
            }
            else -> {
                startAll()
                return START_STICKY
            }
        }
    }

    override fun onDestroy() {
        stopAll()
        runCatching { disconnectReceiver?.let { unregisterReceiver(it) } }
        disconnectReceiver = null
        if (activeInstance === this) activeInstance = null
        publishState()
        super.onDestroy()
    }

    private fun startAll() {
        if (!running.compareAndSet(false, true)) {
            refreshBeaconConfig()
            publishState()
            return
        }
        // If WRITE_SECURE_SETTINGS was granted during one-time activation, auto-enable Wireless Debugging
        tryAutoEnableWirelessDebugging(this)

        if (Build.VERSION.SDK_INT >= 34) {
            startForeground(NOTIF_ID, buildNotification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
        } else {
            startForeground(NOTIF_ID, buildNotification())
        }
        // Keep PARTIAL_WAKE_LOCK + WIFI_MODE_FULL_LOW_LATENCY alive for the entire hosting lifetime so
        // ColorOS/HyperOS/Doze never sleep Wi-Fi or freeze LanRemote when minimized to background!
        acquirePerformanceLocks()
        startDaemonServer()
        startTcpServer()

        val b = PhoneHostBeacon(this)
        beacon = b
        b.start(readBeaconConfig())
        publishState()
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        // Keep hosting alive in background even if the user swipes the app card away in Recents!
        if (running.get()) {
            updateNotification()
        }
        super.onTaskRemoved(rootIntent)
    }

    private fun stopAll() {
        if (!running.compareAndSet(true, false)) return
        disconnectActiveController()
        releasePerformanceLocks()
        beacon?.stop()
        beacon = null
        runCatching { tcpServer?.close() }
        runCatching { daemonServer?.close() }
        daemon.Close()
        tcpServer = null
        daemonServer = null
        tcpAcceptThread?.interrupt()
        daemonAcceptThread?.interrupt()
        stopForeground(STOP_FOREGROUND_REMOVE)
        publishState()
    }

    fun disconnectActiveController() {
        sendDaemonCommand(PhoneHostCrypto.MSG_UNBIND_DIRECT, ByteArray(0))
        sendDaemonCommand(PhoneHostCrypto.MSG_STOP_STREAM, ByteArray(0))
        runCatching { activeClientSocket?.close() }
        fallback?.Close()
        connectedPcName = ""
        connectedPcIp = ""
        daemon.Active?.Dimmed = false
        // 旧控制线程完成清理后才归还名额，避免它结束下一次连接的发送队列。
        updateNotification()
        publishState()
    }

    private fun refreshBeaconConfig() {
        beacon?.updateConfig(readBeaconConfig())
    }

    private fun readBeaconConfig(): PhoneHostBeacon.Config {
        val prefs = getSharedPreferences("lanremote_phone_host", Context.MODE_PRIVATE)
        val fpHex = PhoneHostCrypto.toHex(PhoneHostCrypto.getOrCreateHostFingerprint(this))
        return PhoneHostBeacon.Config(
            fingerprintHex = fpHex,
            accountTagHex = prefs.getString("account_tag_hex", "") ?: "",
            lanShareEnabled = prefs.getBoolean("lan_share", false),
            trustedLanDirect = prefs.getBoolean("trusted_lan_direct", false),
            daemonReady = daemon.Active?.Info != null
        )
    }

    // Upgrade can leave an old endpoint draining. Bind after setting reuseAddress, and never silently
    // leave a foreground service running without its loopback daemon endpoint.
    private fun startDaemonServer() {
        daemonAcceptThread = Thread({
            var delayMs = 250L
            while (running.get() && !Thread.currentThread().isInterrupted) {
                try {
                    daemon.Listen(DAEMON_IPC_PORT).use { server ->
                        daemonServer = server
                        delayMs = 250L
                        while (running.get() && !Thread.currentThread().isInterrupted) {
                            val Link = daemon.Attach(server.accept())
                            if (!running.get() || Thread.currentThread().isInterrupted) {
                                daemon.Detach(Link)
                                break
                            }
                            fallback?.Reset()
                            try {
                                Thread({ handleDaemonSocket(Link) }, "LanRemotePhoneDaemonConn").apply {
                                    isDaemon = true
                                    start()
                                }
                            } catch (Failure: Throwable) {
                                daemon.Detach(Link)
                                throw Failure
                            }
                        }
                    }
                } catch (failure: IOException) {
                    if (!running.get() || Thread.currentThread().isInterrupted) break
                    android.util.Log.w("LanRemoteHost", "Retrying engine endpoint: ${failure.javaClass.simpleName}")
                    try {
                        Thread.sleep(delayMs)
                    } catch (_: InterruptedException) {
                        break
                    }
                    delayMs = (delayMs * 2).coerceAtMost(4000L)
                }
            }
        }, "LanRemotePhoneDaemonRx").apply { isDaemon = true; start() }
    }

    private fun acquirePerformanceLocks() {
        runCatching {
            if (wifiLowLatencyLock == null) {
                val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
                val mode = if (Build.VERSION.SDK_INT >= 29) {
                    WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                } else {
                    @Suppress("DEPRECATION")
                    WifiManager.WIFI_MODE_FULL_HIGH_PERF
                }
                wifiLowLatencyLock = wm?.createWifiLock(mode, "LanRemote:PhoneHostLowLatency")?.apply {
                    setReferenceCounted(false)
                }
            }
            if (wifiLowLatencyLock?.isHeld == false) wifiLowLatencyLock?.acquire()
        }
        runCatching {
            if (cpuWakeLock == null) {
                val pm = applicationContext.getSystemService(Context.POWER_SERVICE) as? PowerManager
                cpuWakeLock = pm?.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "LanRemote:PhoneHostCpu")?.apply {
                    setReferenceCounted(false)
                }
            }
            if (cpuWakeLock?.isHeld == false) cpuWakeLock?.acquire()
        }
    }

    private fun releasePerformanceLocks() {
        runCatching { if (wifiLowLatencyLock?.isHeld == true) wifiLowLatencyLock?.release() }
        runCatching { if (cpuWakeLock?.isHeld == true) cpuWakeLock?.release() }
    }

    private fun daemonChanged() {
        refreshBeaconConfig()
        updateNotification()
        publishState()
    }

    private fun handleDaemonSocket(Link: DaemonIpc.Connection) {
        runCatching { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY) }
        val Frame = DaemonFrame()
        val Current = { running.get() && daemon.Active === Link }
        try {
            if (Current()) daemonChanged()
            while (Current() && Link.Read(Frame)) {
                val Queue = fallback
                if (!Current()) break
                when (Frame.Type) {
                    PhoneHostCrypto.MSG_HELLO_DAEMON -> {
                        if (Link.Hello(Frame)) {
                            lastError = ""
                            daemonChanged()
                        }
                        continue
                    }
                    PhoneHostCrypto.MSG_VIDEO_FRAME -> {
                        if (Frame.Length > 0) Link.Dimmed = (Frame.Bytes[0].toInt() and 8) != 0
                    }
                    PhoneHostCrypto.MSG_PONG -> {
                        if (Frame.Length > 0) {
                            Link.Dimmed = Frame.Bytes[0].toInt() != 0
                            publishState()
                        }
                    }
                    PhoneHostCrypto.MSG_ERROR -> {
                        lastError = String(Frame.Bytes, 0, Frame.Length, Charsets.UTF_8)
                        publishState()
                    }
                    PhoneHostCrypto.MSG_APP_LIST, PhoneHostCrypto.MSG_AUDIO_FRAME -> Unit
                    else -> continue
                }
                if (Queue?.Offer(Frame, Current) == FrameRelay.Result.RequestKey) {
                    Link.Send(PhoneHostCrypto.MSG_KEYFRAME, ByteArray(0))
                }
            }
        } catch (_: IOException) {
            // 对端退出或被下一条连接替换。
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        } finally {
            if (daemon.Detach(Link) && running.get()) daemonChanged()
        }
    }

    private fun sendDaemonCommand(type: Int, payload: ByteArray): Boolean =
        daemon.Active?.Send(type, payload) == true

    private fun startTcpServer() {
        tcpAcceptThread = Thread({
            var server: ServerSocket? = null
            try {
                server = ServerSocket()
                server.reuseAddress = true
                server.bind(InetSocketAddress(PhoneHostCrypto.PHONE_CONTROL_PORT))
                tcpServer = server
                while (running.get()) {
                    try {
                        val client = server.accept()
                        Thread({ handlePcClient(client) }, "LanRemotePhoneSession").apply {
                            isDaemon = true
                            start()
                        }
                    } catch (e: Throwable) {
                        if (!running.get() || server.isClosed) break
                        runCatching { Thread.sleep(100) }
                    }
                }
            } catch (e: Throwable) {
                if (running.get()) {
                    lastError = "端口 ${PhoneHostCrypto.PHONE_CONTROL_PORT} 监听失败: ${e.message}"
                    publishState()
                }
            } finally {
                runCatching { server?.close() }
            }
        }, "LanRemotePhoneTcpAccept").apply { isDaemon = true; start() }
    }

    private fun handlePcClient(socket: Socket) {
        val realRemoteIp = socket.inetAddress?.hostAddress ?: "未知 IP"
        var acquiredSlot = false
        try {
            socket.tcpNoDelay = true
            runCatching {
                // 限制内核发送缓冲为 256KB，彻底消除 Wi-Fi 高码率下的 TCP Bufferbloat 堆积延迟
                socket.sendBufferSize = 256 * 1024
                socket.receiveBufferSize = 256 * 1024
                socket.trafficClass = 0x10 // IPTOS_LOWDELAY
            }
            socket.soTimeout = 15000
            val input = DataInputStream(BufferedInputStream(socket.getInputStream(), 32768))
            val output = DataOutputStream(BufferedOutputStream(socket.getOutputStream(), 65536))

            val serverFp = PhoneHostCrypto.getOrCreateHostFingerprint(this)
            val serverNonce = PhoneHostCrypto.randomBytes(32)
            val ecdhPair = PhoneHostCrypto.generateEcdhKeyPair()
            val serverPub = PhoneHostCrypto.encodeUncompressedEcPublicKey(
                ecdhPair.public as java.security.interfaces.ECPublicKey
            )

            // 1) Send HELLO: magic(4) + ver(1) + serverFp(32) + serverNonce(32) + serverEcdhPub(65)
            output.write(PhoneHostCrypto.HELLO_MAGIC)
            output.writeByte(PhoneHostCrypto.PROTOCOL_VERSION)
            output.write(serverFp)
            output.write(serverNonce)
            output.write(serverPub)
            output.flush()

            // 2) Read AUTH: clientFp(32) + clientNonce(32) + clientEcdhPub(65) + authMode(1) + proof(32) + flags(1) + nameLen(2) + name
            val clientFp = ByteArray(32).also { input.readFully(it) }
            val clientNonce = ByteArray(32).also { input.readFully(it) }
            val clientPub = ByteArray(65).also { input.readFully(it) }
            val authMode = input.readUnsignedByte()
            val proof = ByteArray(32).also { input.readFully(it) }
            val clientFlags = input.readUnsignedByte()
            val nameLen = input.readUnsignedShort()
            if (nameLen > 128) throw IOException("Client name too long")
            val nameBytes = ByteArray(nameLen).also { input.readFully(it) }
            val pcName = String(nameBytes, Charsets.UTF_8).ifBlank { "Windows PC" }

            // 3) Single-controller exclusive check
            if (!controllerBusy.compareAndSet(false, true)) {
                sendAuthReply(output, PhoneHostCrypto.STATUS_BUSY, 0, 0, false)
                return
            }
            acquiredSlot = true
            activeClientSocket = socket
            if (!running.get()) return

            // 4) Authorization Gate (Same-Account HMAC -> TrustedLanDirect -> Real-IP Approval Dialog)
            val prefs = getSharedPreferences("lanremote_phone_host", Context.MODE_PRIVATE)
            val secretHex = prefs.getString("account_secret_hex", "") ?: ""
            val accountSecret = if (secretHex.length == 64) PhoneHostCrypto.fromHex(secretHex) else null
            val lanShare = prefs.getBoolean("lan_share", false)
            val trustedLan = lanShare && prefs.getBoolean("trusted_lan_direct", false)

            val sameAccountOk = authMode == PhoneHostCrypto.AUTH_MODE_ACCOUNT &&
                PhoneHostCrypto.verifyAccountAuthProof(
                    accountSecret, clientFp, serverFp, serverNonce, clientNonce, proof
                )

            val approved = when {
                sameAccountOk -> true
                trustedLan -> true
                lanShare -> {
                    socket.soTimeout = 35000
                    PhoneApprovalActivity.requestUserApproval(
                        this, pcName, realRemoteIp, PhoneHostCrypto.shortFingerprintCode(clientFp)
                    )
                }
                else -> false
            }

            if (!approved) {
                sendAuthReply(output, PhoneHostCrypto.STATUS_DENIED, 0, 0, false)
                return
            }

            if (!running.get() || socket.isClosed) return
            val Display = daemon.Active?.Info
            if (Display == null) {
                sendAuthReply(output, PhoneHostCrypto.STATUS_DAEMON_MISSING, 0, 0, false)
                return
            }

            // 5) Derive forward-secret AES-256-GCM session keys
            val shared = PhoneHostCrypto.deriveSharedSecret(ecdhPair, clientPub)
            val (keyC2S, keyS2C) = PhoneHostCrypto.deriveDirectionalKeys(shared, serverNonce, clientNonce)

            sendAuthReply(output, PhoneHostCrypto.STATUS_OK, Display.Width, Display.Height, Display.CanDim)

            val channel = EncryptedFrameChannel(input, socket.outputStream, readKey = keyC2S, writeKey = keyS2C)
            acquirePerformanceLocks()
            val Queue = FrameRelay(PhoneHostCrypto.MSG_VIDEO_FRAME)
            fallback = Queue
            if (!running.get() || socket.isClosed) return
            Thread({
                runCatching { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY) }
                val Frame = DaemonFrame()
                try {
                    while (Queue.Take(Frame)) {
                        channel.writeFrameSlice(Frame.Type, Frame.Bytes, Frame.Length)
                    }
                } catch (_: Exception) {
                    // 写端失效时同时唤醒等待空位的读线程。
                } finally {
                    Queue.Close()
                }
            }, "LanRemotePhoneTx").apply {
                isDaemon = true
                priority = Thread.MAX_PRIORITY
                start()
            }
            connectedPcName = pcName
            connectedPcIp = realRemoteIp
            lastError = ""
            socket.soTimeout = 8000 // Heartbeat timeout ensures auto screen-on if PC drops unexpectedly
            updateNotification()
            publishState()
            runCatching { Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY) }

            val autoScreenOff = prefs.getBoolean("auto_screen_off", true) && ((clientFlags and 1) != 0)
            // New clients request a bounded first stream, avoiding an immediate native encoder restart.
            val limit = if ((clientFlags and 2) == 0) 0 else if (Display.Width > Display.Height) 2160 else 1920
            val bitrate = if (limit == 1920) 28000 else 36000
            val startCfg = byteArrayOf(
                (limit shr 8).toByte(), limit.toByte(),
                144.toByte(),
                (bitrate shr 16).toByte(), (bitrate shr 8).toByte(), bitrate.toByte(),
                1.toByte(),
                if (autoScreenOff) 1.toByte() else 0.toByte()
            )
            // Arm direct daemon encrypted media+input channel on TCP 45867 (eliminates loopback 45866 & second-process hop!)
            val directToken = PhoneHostCrypto.randomBytes(32)
            val bindBody = ByteArray(32 + 32 + 32 + 8)
            System.arraycopy(directToken, 0, bindBody, 0, 32)
            System.arraycopy(keyC2S, 0, bindBody, 32, 32)
            System.arraycopy(keyS2C, 0, bindBody, 64, 32)
            System.arraycopy(startCfg, 0, bindBody, 96, 8)
            sendDaemonCommand(PhoneHostCrypto.MSG_BIND_DIRECT, bindBody)
            // Tell PC to connect directly to daemon TCP 45867 with the single-use 32B capability token
            val endpointBody = ByteArray(2 + 32)
            endpointBody[0] = (45867 shr 8).toByte()
            endpointBody[1] = (45867 and 0xFF).toByte()
            System.arraycopy(directToken, 0, endpointBody, 2, 32)
            channel.writeFrame(PhoneHostCrypto.MSG_DIRECT_ENDPOINT, endpointBody)
            // Wait up to 400ms for PC to attach to direct 45867; older clients fall back to 45865 via MSG_START_STREAM!
            socket.soTimeout = 12000

            // 6) Encrypted PC -> Daemon control loop (also acts as keepalive watchdog while direct 45867 carries media/touch)
            while (running.get() && !socket.isClosed) {
                val frame = channel.readFrame()
                if (frame == null) {
                    android.util.Log.i("LanRemoteHost", "Controller closed stream")
                    break
                }
                val (type, body) = frame
                if (type == PhoneHostCrypto.MSG_STOP_STREAM) {
                    android.util.Log.i("LanRemoteHost", "Controller requested stop")
                    break
                }
                if (type == PhoneHostCrypto.MSG_PING) continue
                sendDaemonCommand(type, body)
            }
        } catch (_: EOFException) {
            if (acquiredSlot) android.util.Log.i("LanRemoteHost", "Controller stream interrupted")
        } catch (e: Throwable) {
            if (acquiredSlot) {
                android.util.Log.w("LanRemoteHost", "Control channel ended: " +
                    e.javaClass.simpleName + "/" + e.cause?.javaClass?.simpleName)
                lastError = e.message ?: e.javaClass.simpleName
            }
        } finally {
            runCatching { socket.close() }
            if (acquiredSlot) {
                sendDaemonCommand(PhoneHostCrypto.MSG_UNBIND_DIRECT, ByteArray(0))
                sendDaemonCommand(PhoneHostCrypto.MSG_STOP_STREAM, ByteArray(0))
                activeClientSocket = null
                fallback?.Close()
                fallback = null
                connectedPcName = ""
                connectedPcIp = ""
                daemon.Active?.Dimmed = false
                controllerBusy.set(false)
                updateNotification()
                publishState()
            }
        }
    }

    private fun sendAuthReply(
        output: DataOutputStream,
        status: Int,
        width: Int,
        height: Int,
        canScreenOff: Boolean
    ) {
        output.writeByte(status)
        output.writeShort(width)
        output.writeShort(height)
        output.writeByte(if (canScreenOff) 1 else 0)
        output.flush()
    }

    private fun ensureNotificationChannel() {
        if (Build.VERSION.SDK_INT >= 26) {
            val nm = getSystemService(NotificationManager::class.java)
            if (nm?.getNotificationChannel(CHANNEL_ID) == null) {
                val ch = NotificationChannel(
                    CHANNEL_ID,
                    "手机被控与息屏远控",
                    NotificationManager.IMPORTANCE_LOW
                ).apply {
                    description = "局域网电脑远控本机与息屏状态提醒"
                }
                nm?.createNotificationChannel(ch)
            }
        }
    }

    private fun buildNotification(): Notification {
        val active = connectedPcIp.isNotEmpty()
        val title = if (active) {
            "正在被 $connectedPcName ($connectedPcIp) 远控"
        } else if (daemon.Active?.Info != null) {
            "真息屏被控已就绪 · 等待局域网电脑连接"
        } else {
            "局域网被控等待首次激活（插线 3 秒一键授权）"
        }
        val builder = if (Build.VERSION.SDK_INT >= 26) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }
        builder.setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setContentTitle(title)
            .setContentText(
                if (active) "点击下方按钮可随时断开连接并恢复亮屏"
                else "仅同账号免批直连；非同账号需弹窗核验 IP"
            )
            .setOngoing(true)

        if (active) {
            val disconnectIntent = Intent(ACTION_DISCONNECT_CONTROLLER).setPackage(packageName)
            val pi = PendingIntent.getBroadcast(
                this, 1, disconnectIntent,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            )
            @Suppress("DEPRECATION")
            builder.addAction(0, "立即断开", pi)
        }
        return builder.build()
    }

    private fun updateNotification() {
        if (!running.get()) return
        val nm = getSystemService(NotificationManager::class.java)
        nm?.notify(NOTIF_ID, buildNotification())
    }

    private fun publishState() {
        // 无界面订阅时，不为状态通知枚举网卡和查询系统设置。
        if (listeners.isEmpty()) return
        val snap = buildStaticSnapshot(this)
        for (l in listeners) {
            runCatching { l(snap) }
        }
    }
}
