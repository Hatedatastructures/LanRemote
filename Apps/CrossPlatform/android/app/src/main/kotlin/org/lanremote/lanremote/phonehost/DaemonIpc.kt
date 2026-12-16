package org.lanremote.lanremote.phonehost

import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.IOException
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.atomic.AtomicReference

/** 手机应用与同机媒体进程之间的回环连接。接受线程按连接顺序替换，旧读线程只清理自己的连接。 */
internal class DaemonIpc {
    data class Display(val Width: Int, val Height: Int, val CanDim: Boolean)

    class Connection(private val Peer: Socket) {
        private val Input = DataInputStream(BufferedInputStream(Peer.getInputStream(), 262144))
        private val Output = DataOutputStream(BufferedOutputStream(Peer.getOutputStream(), 32768))
        @Volatile var Info: Display? = null
            private set
        @Volatile var Dimmed = false

        fun Read(Frame: DaemonFrame) = Frame.Read(Input)

        fun Hello(Frame: DaemonFrame): Boolean {
            if (Frame.Length < 5) return false
            val Data = Frame.Bytes
            fun Dimension(I: Int) = ((Data[I].toInt() and 255) shl 8) or (Data[I + 1].toInt() and 255)
            Info = Display(Dimension(0), Dimension(2), Data[4].toInt() != 0)
            return true
        }

        fun Send(Type: Int, Payload: ByteArray): Boolean = try {
            synchronized(Output) {
                Output.writeByte(Type)
                Output.writeInt(Payload.size)
                Output.write(Payload)
                Output.flush()
            }
            true
        } catch (_: IOException) {
            false
        }

        fun Close() {
            runCatching { Peer.close() }
        }
    }

    private val Owner = AtomicReference<Connection?>()
    val Active: Connection? get() = Owner.get()

    fun Listen(Port: Int): ServerSocket {
        val Server = ServerSocket()
        try {
            Server.reuseAddress = true
            Server.bind(InetSocketAddress("127.0.0.1", Port), 4)
            return Server
        } catch (Failure: Exception) {
            Server.close()
            throw Failure
        }
    }

    /** 同一接受线程上调用，在启动读线程前交接所有权。准备失败不替换已有连接。 */
    fun Attach(Peer: Socket): Connection {
        val Next = try {
            Peer.tcpNoDelay = true
            runCatching { Peer.receiveBufferSize = 256 * 1024 }
            Connection(Peer)
        } catch (Failure: Exception) {
            Peer.close()
            throw Failure
        }
        Owner.getAndSet(Next)?.Close()
        return Next
    }

    fun Detach(Link: Connection): Boolean {
        val Removed = Owner.compareAndSet(Link, null)
        Link.Close()
        return Removed
    }

    fun Close() {
        Owner.getAndSet(null)?.Close()
    }
}
