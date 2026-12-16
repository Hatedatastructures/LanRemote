package org.lanremote.lanremote

/** 每个手柄槽位在当前订阅中已上报的状态。仅由界面线程访问。 */
internal class GamepadState {
    private var Buttons = 0
    private val Axes = IntArray(6) { -1 }

    fun Reset() {
        Buttons = 0
        Axes.fill(-1)
    }

    fun Button(Bit: Int, Down: Boolean): Int? {
        val Next = if (Down) Buttons or Bit else Buttons and Bit.inv()
        if (Next == Buttons) return null
        Buttons = Next
        return Next
    }

    /** 通道 1 到 6，数值是无符号 16 位编码或 8 位扳机值。首次上报的零值也有效。 */
    fun AxisChanged(Channel: Int, Value: Int): Boolean {
        val Index = Channel - 1
        if (Axes[Index] == Value) return false
        Axes[Index] = Value
        return true
    }
}
