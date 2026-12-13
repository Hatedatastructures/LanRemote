package org.lanremote.lanremote

import android.content.Context
import android.hardware.input.InputManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodCall
import io.flutter.plugin.common.MethodChannel
import kotlin.math.abs
import kotlin.math.roundToInt

/** 外接蓝牙/USB 手柄输入桥接：支持最多 4 槽位、断线自动归零与震动降级回退。 */
internal class GamepadBridge(private val AppContext: Context) :
    MethodChannel.MethodCallHandler,
    EventChannel.StreamHandler,
    InputManager.InputDeviceListener {

    private val InputMgr = AppContext.getSystemService(Context.INPUT_SERVICE) as InputManager
    private val MainHandler = Handler(Looper.getMainLooper())
    private val DeviceSlots = linkedMapOf<Int, Int>()
    private val ButtonMasks = mutableMapOf<Int, Int>()
    private val LastAxes = mutableMapOf<Int, Int>()
    private var Registered = false
    private var Sink: EventChannel.EventSink? = null

    fun Start() {
        if (!Registered) {
            InputMgr.registerInputDeviceListener(this, MainHandler)
            Registered = true
        }
        RefreshDevices()
    }

    fun Stop() {
        if (Registered) {
            InputMgr.unregisterInputDeviceListener(this)
            Registered = false
        }
        DeviceSlots.clear()
        ButtonMasks.clear()
        LastAxes.clear()
        MainHandler.removeCallbacksAndMessages(null)
    }

    override fun onListen(Arguments: Any?, Events: EventChannel.EventSink) {
        Sink = Events
        RefreshDevices()
    }

    override fun onCancel(Arguments: Any?) {
        Sink = null
    }

    override fun onMethodCall(Call: MethodCall, Result: MethodChannel.Result) {
        when (Call.method) {
            "listDevices" -> {
                RefreshDevices()
                val Devices = DeviceSlots.entries.mapNotNull { (DeviceId, Slot) ->
                    val Dev = InputDevice.getDevice(DeviceId) ?: return@mapNotNull null
                    mapOf("deviceId" to DeviceId, "slot" to Slot, "name" to (Dev.name ?: "Gamepad $Slot"))
                }
                Result.success(Devices)
            }
            "rumble" -> {
                val DurationMs = (Call.argument<Number>("durationMs") ?: 80).toLong().coerceIn(20L, 1200L)
                val Strength = (Call.argument<Number>("strength") ?: 128).toInt().coerceIn(1, 255)
                Result.success(TriggerRumble(DurationMs, Strength))
            }
            else -> Result.notImplemented()
        }
    }

    override fun onInputDeviceAdded(DeviceId: Int) {
        if (IsGamepad(DeviceId)) {
            val Slot = AssignSlot(DeviceId)
            if (Slot != null) {
                EmitEvent(mapOf("type" to "connected", "slot" to Slot, "deviceId" to DeviceId))
            }
        }
    }

    override fun onInputDeviceRemoved(DeviceId: Int) {
        val Slot = DeviceSlots.remove(DeviceId) ?: return
        ButtonMasks.remove(Slot)
        for (Ch in 1..6) LastAxes.remove((Slot shl 4) or Ch)
        // 断线立即推送全归零事件，杜绝方向或按键粘连。
        EmitEvent(mapOf("type" to "disconnected", "slot" to Slot, "channel" to -1, "value" to 0))
    }

    override fun onInputDeviceChanged(DeviceId: Int) = Unit

    fun HandleKeyEvent(Event: KeyEvent): Boolean {
        if (!IsGamepadSource(Event.source)) return false
        val Slot = AssignSlot(Event.deviceId) ?: return false
        val Bit = KeyToButtonBit(Event.keyCode) ?: return false
        val Pressed = Event.action == KeyEvent.ACTION_DOWN
        val Current = ButtonMasks[Slot] ?: 0
        val Next = if (Pressed) (Current or Bit) else (Current and Bit.inv())
        if (Next != Current) {
            ButtonMasks[Slot] = Next
            EmitEvent(mapOf("type" to "input", "slot" to Slot, "channel" to 0, "value" to Next))
        }
        return true
    }

    fun HandleMotionEvent(Event: MotionEvent): Boolean {
        if (!IsGamepadSource(Event.source) || Event.action != MotionEvent.ACTION_MOVE) return false
        val Slot = AssignSlot(Event.deviceId) ?: return false
        EmitAxis(Slot, 1, NormalizeStick(Event.getAxisValue(MotionEvent.AXIS_X)))
        EmitAxis(Slot, 2, NormalizeStick(-Event.getAxisValue(MotionEvent.AXIS_Y)))
        EmitAxis(Slot, 3, NormalizeStick(Event.getAxisValue(MotionEvent.AXIS_Z)))
        EmitAxis(Slot, 4, NormalizeStick(-Event.getAxisValue(MotionEvent.AXIS_RZ)))
        EmitAxis(Slot, 5, ((Event.getAxisValue(MotionEvent.AXIS_LTRIGGER).coerceIn(0f, 1f)) * 255f).roundToInt())
        EmitAxis(Slot, 6, ((Event.getAxisValue(MotionEvent.AXIS_RTRIGGER).coerceIn(0f, 1f)) * 255f).roundToInt())
        return true
    }

    private fun RefreshDevices() {
        for (DeviceId in InputDevice.getDeviceIds()) {
            if (IsGamepad(DeviceId)) AssignSlot(DeviceId)
        }
    }

    private fun AssignSlot(DeviceId: Int): Int? {
        DeviceSlots[DeviceId]?.let { return it }
        for (Candidate in 0 until 4) {
            if (!DeviceSlots.containsValue(Candidate)) {
                DeviceSlots[DeviceId] = Candidate
                return Candidate
            }
        }
        return null
    }

    private fun IsGamepad(DeviceId: Int): Boolean {
        val Dev = InputDevice.getDevice(DeviceId) ?: return false
        return IsGamepadSource(Dev.sources)
    }

    private fun IsGamepadSource(Source: Int): Boolean {
        return (Source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (Source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
    }

    private fun NormalizeStick(Axis: Float): Int {
        val Clamped = if (abs(Axis) < 0.08f) 0f else Axis.coerceIn(-1f, 1f)
        return (Clamped * 32767f).roundToInt() and 0xffff
    }

    private fun EmitAxis(Slot: Int, Channel: Int, Value: Int) {
        if (Sink == null) return
        val Key = (Slot shl 4) or Channel
        if (LastAxes[Key] == Value) return
        LastAxes[Key] = Value
        EmitEvent(mapOf("type" to "input", "slot" to Slot, "channel" to Channel, "value" to Value))
    }

    private fun EmitEvent(Payload: Map<String, Any>) {
        val Target = Sink ?: return
        if (Looper.myLooper() == Looper.getMainLooper()) {
            Target.success(Payload)
        } else {
            MainHandler.post { Sink?.success(Payload) }
        }
    }

    private fun KeyToButtonBit(KeyCode: Int): Int? = when (KeyCode) {
        KeyEvent.KEYCODE_DPAD_UP -> 0x0001
        KeyEvent.KEYCODE_DPAD_DOWN -> 0x0002
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x0004
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x0008
        KeyEvent.KEYCODE_BUTTON_START -> 0x0010
        KeyEvent.KEYCODE_BUTTON_SELECT -> 0x0020
        KeyEvent.KEYCODE_BUTTON_THUMBL -> 0x0040
        KeyEvent.KEYCODE_BUTTON_THUMBR -> 0x0080
        KeyEvent.KEYCODE_BUTTON_L1 -> 0x0100
        KeyEvent.KEYCODE_BUTTON_R1 -> 0x0200
        KeyEvent.KEYCODE_BUTTON_A -> 0x1000
        KeyEvent.KEYCODE_BUTTON_B -> 0x2000
        KeyEvent.KEYCODE_BUTTON_X -> 0x4000
        KeyEvent.KEYCODE_BUTTON_Y -> 0x8000
        else -> null
    }

    private fun TriggerRumble(DurationMs: Long, Strength: Int): Boolean {
        return try {
            val VibratorInstance: Vibrator? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                val Mgr = AppContext.getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as? VibratorManager
                Mgr?.defaultVibrator
            } else {
                @Suppress("DEPRECATION")
                AppContext.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
            }
            if (VibratorInstance == null || !VibratorInstance.hasVibrator()) return false
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                VibratorInstance.vibrate(VibrationEffect.createOneShot(DurationMs, Strength))
            } else {
                @Suppress("DEPRECATION")
                VibratorInstance.vibrate(DurationMs)
            }
            true
        } catch (_: Exception) {
            false
        }
    }
}
