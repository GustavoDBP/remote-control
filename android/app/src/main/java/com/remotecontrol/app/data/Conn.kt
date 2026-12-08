package com.remotecontrol.app.data

import java.io.Closeable
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket

/** Uma conexão de bytes com o PC: direta (TCP na rede local) ou por um canal da ponte na nuvem. */
interface Conn : Closeable {
    val input: InputStream
    val output: OutputStream

    /** true = passa pela nuvem. */
    val viaRelay: Boolean

    /** Tempo máximo esperando dados, em ms (0 = sem limite). Estourou: SocketTimeoutException. */
    fun setReadTimeout(ms: Int)
}

class SocketConn(private val socket: Socket) : Conn {
    override val input: InputStream = socket.getInputStream()
    override val output: OutputStream = socket.getOutputStream()
    override val viaRelay = false

    override fun setReadTimeout(ms: Int) {
        socket.soTimeout = ms
    }

    override fun close() {
        runCatching { socket.close() }
    }

    companion object {
        fun connect(host: String, port: Int, timeoutMs: Int, video: Boolean = false): SocketConn {
            val s = Socket()
            try {
                s.tcpNoDelay = true
                if (video) s.receiveBufferSize = 512 * 1024
                s.connect(InetSocketAddress(host, port), timeoutMs)
                return SocketConn(s)
            } catch (e: Exception) {
                runCatching { s.close() }
                throw e
            }
        }
    }
}
