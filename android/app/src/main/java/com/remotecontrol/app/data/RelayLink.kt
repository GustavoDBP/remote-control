package com.remotecontrol.app.data

import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okio.ByteString
import okio.ByteString.Companion.toByteString
import org.json.JSONObject
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.SocketTimeoutException
import java.security.MessageDigest
import java.util.ArrayDeque
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/** O que a ponte sabe do PC. */
data class RelayAgent(
    val name: String,
    val version: String,
    val lan: List<String>,
    val port: Int,
    /** O PC e o celular saem para a internet pelo mesmo IP: devem estar na mesma rede. */
    val sameNetwork: Boolean,
)

data class RelayStatus(
    /** Conectado na ponte. */
    val connected: Boolean = false,
    /** PC conectado na ponte (null = ainda não sabemos). */
    val agent: RelayAgent? = null,
    val pcOnline: Boolean = false,
    val error: String? = null,
)

/**
 * Conexão do celular com a ponte na nuvem (pasta relay/ do repositório).
 * Uma conexão WebSocket só, com vários canais dentro: cada pedido à API e o streaming da tela.
 * Reconecta sozinha enquanto estiver ligada.
 */
class RelayLink(url: String, key: String, private val token: String) {
    private val endpoint = url.trim().trimEnd('/') + "/client"
    private val routeId = routeIdFor(key)
    private val http = OkHttpClient.Builder()
        .connectTimeout(10, TimeUnit.SECONDS)
        .readTimeout(0, TimeUnit.SECONDS)
        .pingInterval(15, TimeUnit.SECONDS)
        .build()
    private val timer = Executors.newSingleThreadScheduledExecutor { r -> Thread(r, "rc-relay").apply { isDaemon = true } }

    private val _status = MutableStateFlow(RelayStatus())
    val status: StateFlow<RelayStatus> = _status

    @Volatile private var ws: WebSocket? = null
    @Volatile private var running = false
    private var generation = 0
    private var retry: ScheduledFuture<*>? = null
    private var backoffMs = 1000L
    private val channels = ConcurrentHashMap<Int, RelayConn>()
    private val nextChannel = AtomicInteger(1)

    val ready get() = _status.value.connected && _status.value.pcOnline

    @Synchronized
    fun start() {
        if (running) return
        running = true
        backoffMs = 1000
        connect()
    }

    @Synchronized
    fun stop() {
        running = false
        retry?.cancel(false)
        retry = null
        generation++
        ws?.close(1000, "bye")
        ws = null
        failAll("O app fechou a conexão com a nuvem.")
        _status.value = RelayStatus()
    }

    /** O celular trocou de rede: a conexão antiga pode estar morta. Reconecta na hora. */
    @Synchronized
    fun reconnectNow() {
        if (!running) return
        retry?.cancel(false)
        generation++
        ws?.cancel()
        ws = null
        failAll("A rede do celular mudou.")
        _status.value = _status.value.copy(connected = false, pcOnline = false)
        backoffMs = 1000
        connect()
    }

    fun shutdown() {
        stop()
        timer.shutdownNow()
        http.dispatcher.executorService.shutdown()
    }

    /** Abre um canal até o PC: 0 = API, 1 = streaming da tela. */
    fun open(port: Int): Conn {
        val socket = ws
        if (socket == null || !ready) throw IOException("sem conexão com a nuvem")
        val id = nextChannel.getAndIncrement()
        val conn = RelayConn(id)
        channels[id] = conn
        if (!socket.send(frame(OP_OPEN, id, byteArrayOf(port.toByte())))) {
            channels.remove(id)
            throw IOException("sem conexão com a nuvem")
        }
        return conn
    }

    @Synchronized
    private fun connect() {
        if (!running) return
        val gen = ++generation
        val req = Request.Builder().url(endpoint).header("X-Route-Id", routeId).apply {
            if (token.isNotBlank()) header("X-Relay-Token", token)
        }.build()
        ws = http.newWebSocket(req, Listener(gen))
    }

    @Synchronized
    private fun scheduleRetry(gen: Int) {
        if (!running || gen != generation) return
        ws = null
        retry?.cancel(false)
        retry = timer.schedule(Runnable { connect() }, backoffMs, TimeUnit.MILLISECONDS)
        backoffMs = (backoffMs * 2).coerceAtMost(15_000)
    }

    private fun failAll(why: String) {
        val list = channels.values.toList()
        channels.clear()
        for (c in list) c.remoteClosed(IOException(why))
    }

    private inner class Listener(private val gen: Int) : WebSocketListener() {
        private fun current() = gen == generation

        override fun onOpen(webSocket: WebSocket, response: Response) {
            if (!current()) return
            backoffMs = 1000
            _status.value = _status.value.copy(connected = true, error = null)
        }

        override fun onMessage(webSocket: WebSocket, text: String) {
            if (!current()) return
            val j = runCatching { JSONObject(text) }.getOrNull() ?: return
            if (j.optString("t") != "agent") return
            val online = j.optBoolean("online")
            val info = j.optJSONObject("info")
            val agent = if (online && info != null) {
                val lan = info.optJSONArray("lan")
                RelayAgent(
                    name = info.optString("name"),
                    version = info.optString("version"),
                    lan = (0 until (lan?.length() ?: 0)).map { lan!!.optString(it) }.filter { it.isNotBlank() },
                    port = info.optInt("port", 8765),
                    sameNetwork = j.optBoolean("same_network"),
                )
            } else null
            if (!online) failAll("O PC saiu da nuvem.")
            _status.value = _status.value.copy(
                connected = true,
                pcOnline = online,
                agent = agent ?: _status.value.agent?.takeIf { online },
                error = if (online) null else "O PC não está conectado na nuvem (desligado, dormindo ou sem internet).",
            )
        }

        override fun onMessage(webSocket: WebSocket, bytes: ByteString) {
            if (!current() || bytes.size < 5) return
            val op = bytes[0].toInt() and 0xff
            val ch = ((bytes[1].toInt() and 0xff) shl 24) or ((bytes[2].toInt() and 0xff) shl 16) or
                ((bytes[3].toInt() and 0xff) shl 8) or (bytes[4].toInt() and 0xff)
            val conn = channels[ch] ?: return
            when (op) {
                OP_DATA -> if (!conn.deliver(bytes.substring(5).toByteArray())) {
                    // Ninguém está lendo este canal: fecha para não travar os outros.
                    conn.close()
                }
                OP_CLOSE -> {
                    channels.remove(ch)
                    conn.remoteClosed(null)
                }
            }
        }

        override fun onClosing(webSocket: WebSocket, code: Int, reason: String) {
            webSocket.close(1000, null)
        }

        override fun onClosed(webSocket: WebSocket, code: Int, reason: String) = down("A nuvem fechou a conexão.")

        override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
            val msg = when {
                response?.code == 401 -> "A nuvem recusou o acesso (token errado)."
                response != null -> "A nuvem respondeu ${response.code}."
                else -> "Sem conexão com a nuvem."
            }
            down(msg)
        }

        private fun down(msg: String) {
            if (!current()) return
            failAll(msg)
            _status.value = RelayStatus(connected = false, pcOnline = false, agent = _status.value.agent, error = msg)
            scheduleRetry(gen)
        }
    }

    /** Um canal dentro da ponte, com cara de socket. */
    inner class RelayConn(private val id: Int) : Conn {
        private val lock = Object()
        private val chunks = ArrayDeque<ByteArray>()
        private var buffered = 0
        private var head: ByteArray? = null
        private var headPos = 0
        private var eof = false
        private var error: IOException? = null
        @Volatile private var closed = false
        @Volatile private var timeoutMs = 0

        override val viaRelay = true

        override fun setReadTimeout(ms: Int) {
            timeoutMs = ms
        }

        /** Chega do PC. Segura a leitura da ponte se quem lê está atrasado (até 10 s). */
        fun deliver(data: ByteArray): Boolean = synchronized(lock) {
            if (closed || eof) return true
            val deadline = System.currentTimeMillis() + 10_000
            while (buffered > MAX_BUFFER && !closed) {
                val left = deadline - System.currentTimeMillis()
                if (left <= 0) return false
                lock.wait(left)
            }
            chunks.add(data)
            buffered += data.size
            lock.notifyAll()
            true
        }

        fun remoteClosed(e: IOException?) = synchronized(lock) {
            eof = true
            if (e != null) error = e
            lock.notifyAll()
        }

        override val input = object : InputStream() {
            override fun read(): Int {
                val b = ByteArray(1)
                return if (read(b, 0, 1) <= 0) -1 else b[0].toInt() and 0xff
            }

            override fun read(b: ByteArray, off: Int, len: Int): Int {
                if (len == 0) return 0
                synchronized(lock) {
                    val deadline = if (timeoutMs > 0) System.currentTimeMillis() + timeoutMs else 0L
                    while (true) {
                        val h = head
                        if (h != null && headPos < h.size) {
                            val n = minOf(len, h.size - headPos)
                            System.arraycopy(h, headPos, b, off, n)
                            headPos += n
                            buffered -= n
                            lock.notifyAll()
                            return n
                        }
                        val next = chunks.poll()
                        if (next != null) {
                            head = next
                            headPos = 0
                            continue
                        }
                        if (closed) throw IOException("canal fechado")
                        if (eof) {
                            error?.let { throw it }
                            return -1
                        }
                        if (deadline > 0) {
                            val left = deadline - System.currentTimeMillis()
                            if (left <= 0) throw SocketTimeoutException("o PC não respondeu a tempo")
                            lock.wait(left)
                        } else {
                            lock.wait()
                        }
                    }
                }
            }

            override fun close() = this@RelayConn.close()
        }

        override val output = object : OutputStream() {
            override fun write(b: Int) = write(byteArrayOf(b.toByte()), 0, 1)

            override fun write(b: ByteArray, off: Int, len: Int) {
                if (closed || eof) throw IOException(error?.message ?: "canal fechado")
                val socket = ws ?: throw IOException("sem conexão com a nuvem")
                var pos = off
                while (pos < off + len) {
                    val n = minOf(CHUNK, off + len - pos)
                    if (!socket.send(frame(OP_DATA, id, b.copyOfRange(pos, pos + n)))) {
                        throw IOException("sem conexão com a nuvem")
                    }
                    pos += n
                }
            }

            override fun close() = this@RelayConn.close()
        }

        override fun close() {
            val first = synchronized(lock) {
                val was = closed
                closed = true
                chunks.clear()
                buffered = 0
                lock.notifyAll()
                !was
            }
            if (first && channels.remove(id) != null) ws?.send(frame(OP_CLOSE, id, null))
        }
    }

    companion object {
        private const val OP_OPEN = 1
        private const val OP_DATA = 2
        private const val OP_CLOSE = 3
        private const val CHUNK = 32 * 1024
        private const val MAX_BUFFER = 8 * 1024 * 1024

        private fun frame(op: Int, ch: Int, payload: ByteArray?): ByteString {
            val b = ByteArray(5 + (payload?.size ?: 0))
            b[0] = op.toByte()
            b[1] = (ch ushr 24).toByte()
            b[2] = (ch ushr 16).toByte()
            b[3] = (ch ushr 8).toByte()
            b[4] = ch.toByte()
            payload?.copyInto(b, 5)
            return b.toByteString()
        }

        /** Endereço do PC na ponte: sha256(HMAC-SHA256(chave, "relay-agent") em hex), 32 letras. */
        fun routeIdFor(key: String): String {
            val mac = Mac.getInstance("HmacSHA256")
            mac.init(SecretKeySpec(RcClient.normalizeKey(key).toByteArray(Charsets.UTF_8), "HmacSHA256"))
            val secret = mac.doFinal("relay-agent".toByteArray(Charsets.UTF_8)).joinToString("") { "%02x".format(it) }
            val digest = MessageDigest.getInstance("SHA-256").digest(secret.toByteArray(Charsets.US_ASCII))
            return digest.joinToString("") { "%02x".format(it) }.substring(0, 32)
        }
    }
}
