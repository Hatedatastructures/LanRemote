package org.lanremote.lanremote.desktop

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Process
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * 单会话输入派发通道：对高频移动包做尾部合并（绝不丢弃点击/按下/抬起/CaptureCursor 等离散事件），
 * 并在共享高优保序发送线程上按 FIFO 排空。
 */
internal class SessionInputChannel(
    private val Running: AtomicBoolean,
    private val ExecuteReliable: (() -> Unit) -> Unit,
    private val SendPacket: (ByteArray) -> Unit,
) {
    private val QueueLock = Any()
    private val Queue = ArrayDeque<ByteArray>(32)
    private var DrainScheduled = false

    fun Enqueue(Packet: ByteArray) {
        if (!Running.get()) return
        synchronized(QueueLock) {
            if (!Running.get()) return
            if (Queue.isNotEmpty() && DesktopWireProtocol.TryCoalesceMove(Queue.last(), Packet)) {
                return
            }
            if (Queue.size >= 64) {
                // 超过 64 项的前提是上次追加前已无可淘汰移动，只有队尾可能是移动。
                val Start = if (Queue.size == 64) 0 else Queue.lastIndex
                for (Index in Start..Queue.lastIndex) {
                    if (DesktopWireProtocol.IsCoalescableMove(Queue[Index])) {
                        Queue.removeAt(Index)
                        break
                    }
                }
            }
            Queue.addLast(Packet.copyOf())
            if (DrainScheduled) return
            DrainScheduled = true
        }
        ExecuteReliable { DrainQueue() }
    }

    fun Clear() {
        synchronized(QueueLock) {
            Queue.clear()
            DrainScheduled = false
        }
    }

    private fun DrainQueue() {
        while (Running.get()) {
            val Next = synchronized(QueueLock) {
                if (Queue.isEmpty()) {
                    DrainScheduled = false
                    null
                } else {
                    Queue.removeFirst()
                }
            } ?: return
            SendPacket(Next)
        }
        Clear()
    }
}

/**
 * 原生输入与陀螺仪体感派发器：
 * - 统一管理高优保序可靠发送线程（触摸/鼠标/键鼠/触控笔/手柄/控制指令共用）；
 * - 管理陀螺仪体感瞄准（TYPE_GYROSCOPE -> Kind 10 RawRelativeMove 5 字节包）。
 */
internal class DesktopInputDispatcher(
    AppContext: Context,
    private val Closed: AtomicBoolean,
    private val ActiveChannelProvider: () -> SessionInputChannel?,
) {
    // 关键按下/抬起/点击/按键/控制指令与输入派发统一走无丢弃高优保序线程，配合队列覆盖合并绝不丢包卡键。
    private val ReliableSendExec = Executors.newSingleThreadExecutor { RunnableTask ->
        Thread({
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
            RunnableTask.run()
        }, "LrInputReliable")
    }

    private val Sensors by lazy { AppContext.getSystemService(Context.SENSOR_SERVICE) as? SensorManager }

    @Volatile
    private var GyroEnabled = false

    @Volatile
    private var GyroSensitivity = 14.0f

    private val GyroListener = object : SensorEventListener {
        override fun onSensorChanged(Event: SensorEvent) {
            if (!GyroEnabled || Event.values.size < 3) return
            val Channel = ActiveChannelProvider() ?: return
            // 横屏状态下手机绕 Y 轴偏航控制水平瞄准，绕 X 轴俯仰控制垂直瞄准
            val Dx = (-Event.values[0] * GyroSensitivity).toInt().coerceIn(-120, 120)
            val Dy = (-Event.values[1] * GyroSensitivity).toInt().coerceIn(-120, 120)
            if (Dx == 0 && Dy == 0) return
            Channel.Enqueue(DesktopWireProtocol.EncodeRawRelativeMove(Dx, Dy))
        }

        override fun onAccuracyChanged(Sensor: Sensor?, Accuracy: Int) = Unit
    }

    fun CreateSessionChannel(
        Running: AtomicBoolean,
        SendPacket: (ByteArray) -> Unit,
    ): SessionInputChannel = SessionInputChannel(
        Running = Running,
        ExecuteReliable = { Task -> ExecuteReliable(Task) },
        SendPacket = SendPacket,
    )

    fun ExecuteReliable(Task: () -> Unit) {
        if (Closed.get() || ReliableSendExec.isShutdown) return
        try {
            ReliableSendExec.execute(Task)
        } catch (_: Throwable) {
        }
    }

    fun DispatchPacket(Packet: ByteArray?) {
        if (Packet == null || Packet.size != DesktopWireProtocol.InputPacketBytes) return
        ActiveChannelProvider()?.Enqueue(Packet)
    }

    fun UpdateGyro(Enabled: Boolean, Sensitivity: Float) {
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

    fun Shutdown() {
        UpdateGyro(false, 1.0f)
        ReliableSendExec.shutdownNow()
    }
}
