package com.remotecontrol.app.data

import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.EOFException
import java.io.IOException
import java.io.OutputStream
import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.SocketTimeoutException
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/**
 * Conexão de streaming com o PC: recebe o vídeo H.264 e manda mouse e teclado.
 * O protocolo está descrito em windows/src/stream.h.
 */
class StreamSession(
    /** Abre a conexão com o PC (direta ou pela nuvem). Chamado na thread de leitura. */
    private val opener: () -> Conn,
    private val hello: String,
    private val listener: Listener,
) {
    interface Listener {
        /** Tamanho do vídeo e da tela do PC; desktop = "Winlogon" (tela de bloqueio) ou "Default". */
        fun onInfo(info: StreamInfo)

        /** Um quadro de vídeo (Annex-B). Chamado na thread de leitura. */
        fun onFrame(data: ByteArray, key: Boolean, ptsUs: Long)

        /** Onde está o cursor do PC (0..1 sobre a tela inteira). Chamado na thread de leitura. */
        fun onCursor(x: Float, y: Float) = Unit

        fun onError(message: String)
        fun onClosed()
    }

    @Volatile private var conn: Conn? = null

    /** true = o vídeo está passando pela nuvem. */
    @Volatile var viaRelay = false
        private set
    @Volatile private var closed = false
    @Volatile private var serverError = false
    private val queue = LinkedBlockingQueue<ByteArray>()

    fun start() {
        thread(name = "rc-stream-read", isDaemon = true) { readLoop() }
    }

    fun close() {
        closed = true
        queue.offer(ByteArray(0))
        runCatching { conn?.close() }
    }

    // ---- app -> PC ----

    fun mouseAbs(x: Int, y: Int) = send(MOUSE_ABS, u16(x), u16(y))
    fun mouseRel(dx: Int, dy: Int) = send(MOUSE_REL, u16(dx.coerceIn(-32768, 32767)), u16(dy.coerceIn(-32768, 32767)))
    fun button(button: Int, down: Boolean) = send(BUTTON, byteArrayOf(button.toByte(), if (down) 1 else 0))
    fun wheel(delta: Int, horizontal: Boolean = false) =
        send(WHEEL, u16(delta.coerceIn(-32768, 32767)), byteArrayOf(if (horizontal) 1 else 0))

    /** flags: bit0 apertada, bit1 estendida, bit2 usar scancode. */
    fun key(vk: Int, scan: Int, flags: Int) = send(KEY, u16(vk), u16(scan), byteArrayOf(flags.toByte()))
    fun tapVk(vk: Int, extended: Boolean = false) {
        val ext = if (extended) 2 else 0
        key(vk, 0, 1 or ext)
        key(vk, 0, ext)
    }

    fun text(s: String) {
        if (s.isNotEmpty()) send(TEXT, s.toByteArray(Charsets.UTF_8))
    }

    fun requestKeyframe() = send(KEYFRAME)

    private fun send(type: Int, vararg parts: ByteArray) {
        if (closed) return
        val len = parts.sumOf { it.size }
        val b = ByteArray(3 + len)
        b[0] = type.toByte()
        b[1] = (len shr 8).toByte()
        b[2] = len.toByte()
        var pos = 3
        for (p in parts) {
            System.arraycopy(p, 0, b, pos, p.size)
            pos += p.size
        }
        queue.offer(b)
    }

    private fun u16(v: Int) = byteArrayOf((v shr 8).toByte(), v.toByte())

    // ---- threads ----

    private fun readLoop() {
        try {
            val c = opener()
            conn = c
            viaRelay = c.viaRelay
            if (closed) {
                c.close()
                return
            }
            c.setReadTimeout(15000)
            val out = BufferedOutputStream(c.output, 16 * 1024)
            out.write(hello.toByteArray(Charsets.UTF_8))
            out.flush()
            thread(name = "rc-stream-write", isDaemon = true) { writeLoop(out) }

            val input = DataInputStream(BufferedInputStream(c.input, 256 * 1024))
            var frames = 0
            while (!closed) {
                val type = input.readUnsignedByte()
                val len = input.readInt()
                if (len < 0 || len > 32 * 1024 * 1024) throw IOException("mensagem inválida do PC")
                val body = ByteArray(len)
                input.readFully(body)
                when (type) {
                    VIDEO -> if (len > 9) {
                        val key = (body[0].toInt() and 1) == 1
                        val pts = ByteBuffer.wrap(body, 1, 8).long
                        // Avisa o PC que chegou: ele segura quadros novos se muitos estiverem a caminho.
                        frames++
                        send(ACK, byteArrayOf((frames ushr 24).toByte(), (frames ushr 16).toByte(), (frames ushr 8).toByte(), frames.toByte()))
                        listener.onFrame(body.copyOfRange(9, len), key, pts)
                    }
                    INFO -> {
                        val j = JSONObject(String(body, Charsets.UTF_8))
                        listener.onInfo(
                            StreamInfo(
                                width = j.optInt("width"),
                                height = j.optInt("height"),
                                screenWidth = j.optInt("screen_width"),
                                screenHeight = j.optInt("screen_height"),
                                desktop = j.optString("desktop"),
                            ),
                        )
                    }
                    ERROR -> {
                        serverError = true
                        val msg = runCatching { JSONObject(String(body, Charsets.UTF_8)).optString("message") }
                            .getOrNull().orEmpty()
                        listener.onError(msg.ifEmpty { "Erro no PC." })
                    }
                    CURSOR -> if (len >= 4) {
                        val x = ((body[0].toInt() and 0xff) shl 8) or (body[1].toInt() and 0xff)
                        val y = ((body[2].toInt() and 0xff) shl 8) or (body[3].toInt() and 0xff)
                        listener.onCursor(x / 65535f, y / 65535f)
                    }
                    else -> Unit  // pong
                }
            }
        } catch (e: Exception) {
            if (!closed && !serverError) listener.onError(friendly(e))
        } finally {
            close()
            listener.onClosed()
        }
    }

    private fun writeLoop(out: OutputStream) {
        var lastPing = 0L
        try {
            while (!closed) {
                val msg = queue.poll(1, TimeUnit.SECONDS)
                if (msg != null && msg.isNotEmpty()) {
                    out.write(msg)
                    // Junta o que já estiver na fila num envio só.
                    while (true) {
                        val more = queue.poll() ?: break
                        out.write(more)
                    }
                    out.flush()
                }
                val now = System.currentTimeMillis()
                if (now - lastPing > 2000) {
                    out.write(byteArrayOf(PING.toByte(), 0, 0))
                    out.flush()
                    lastPing = now
                }
            }
        } catch (_: Exception) {
            close()
        }
    }

    private fun friendly(e: Exception): String = when (e) {
        is RcException -> e.message ?: "Sem conexão com o PC."
        is ConnectException ->
            "Não consegui abrir a tela do PC. Atualize o programa do PC (versão nova) e confira o firewall."
        is NoRouteToHostException -> "PC fora do ar (desligado, dormindo ou em outra rede)."
        is SocketTimeoutException -> "O PC parou de responder."
        is EOFException -> "O PC fechou a conexão."
        else -> "Falha de rede: ${e.message}"
    }

    companion object {
        private const val VIDEO = 1
        private const val INFO = 2
        private const val ERROR = 3
        private const val CURSOR = 5

        private const val MOUSE_ABS = 1
        private const val MOUSE_REL = 2
        private const val BUTTON = 3
        private const val WHEEL = 4
        private const val KEY = 5
        private const val TEXT = 6
        private const val KEYFRAME = 7
        private const val PING = 8
        private const val ACK = 9
    }
}

data class StreamInfo(
    val width: Int,
    val height: Int,
    val screenWidth: Int,
    val screenHeight: Int,
    val desktop: String,
) {
    val onLockScreen get() = desktop.equals("Winlogon", ignoreCase = true)
}
