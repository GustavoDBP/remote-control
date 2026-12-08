package com.remotecontrol.app.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.BufferedOutputStream
import java.io.IOException
import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.security.MessageDigest
import java.security.SecureRandom
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

class RcException(message: String, val offline: Boolean = false) : Exception(message)

/**
 * Fala com o serviço do PC.
 *
 * Cada pedido vai assinado com HMAC-SHA256 usando a chave de pareamento. A chave nunca é enviada.
 * Texto assinado: MÉTODO \n CAMINHO \n TIMESTAMP \n NONCE \n SHA256(corpo) em hex.
 */
class RcClient(private val connector: Connector, key: String) {
    private val keyBytes = normalizeKey(key).toByteArray(Charsets.UTF_8)
    private val random = SecureRandom()

    /** Diferença entre o relógio do PC e o do celular, em segundos. */
    @Volatile
    private var clockOffset: Long? = null

    suspend fun ping(): JSONObject = withContext(Dispatchers.IO) {
        val j = call("GET", "/api/ping", null, signed = false)
        clockOffset = j.optLong("server_time") - nowSeconds()
        j
    }

    suspend fun status(): Status = parseStatus(signed("GET", "/api/status"))

    suspend fun processes(): List<ProcessInfo> = parseProcesses(signed("GET", "/api/processes"))

    suspend fun events(): List<EventItem> = parseEvents(signed("GET", "/api/events"))

    suspend fun action(action: String, target: String = "", force: Boolean = false): ActionResult {
        val body = JSONObject().put("action", action).put("target", target).put("force", force)
        return result(signed("POST", "/api/action", body))
    }

    /** Foto da tela do PC (JPEG), no máximo [maxWidth] pixels de largura. */
    suspend fun screen(maxWidth: Int = 1600, quality: Int = 70): ByteArray =
        signedRaw("GET", "/api/screen", "?max=$maxWidth&q=$quality")

    /**
     * Abre o streaming da tela (porta da API + 1, ou o canal 1 da nuvem). A primeira linha vai assinada como
     * os outros pedidos, com método "STREAM" e caminho "/stream". Devolve a sessão ainda parada: chame start().
     */
    suspend fun openStream(maxWidth: Int, fps: Int, kbps: Int, listener: StreamSession.Listener): StreamSession =
        withContext(Dispatchers.IO) {
            runPing()  // relógio em dia
            val ts = (nowSeconds() + (clockOffset ?: 0)).toString()
            val nonce = ByteArray(16).also { random.nextBytes(it) }.toHex()
            val canonical = listOf("STREAM", "/stream", ts, nonce, sha256(ByteArray(0)).toHex()).joinToString("\n")
            val hello = JSONObject()
                .put("ts", ts).put("nonce", nonce).put("sig", hmac(canonical).toHex())
                .put("max", maxWidth).put("fps", fps).put("kbps", kbps).put("ack", 1)
                .toString() + "\n"
            StreamSession({ connector.open(1) }, hello, listener)
        }

    suspend fun command(text: String): ActionResult =
        result(signed("POST", "/api/command", JSONObject().put("text", text)))

    private fun result(j: JSONObject) = ActionResult(j.optBoolean("ok"), j.optString("message"))

    private suspend fun signed(method: String, path: String, body: JSONObject? = null): JSONObject =
        withContext(Dispatchers.IO) { withAuthRetry { call(method, path, body, signed = true) } }

    private suspend fun signedRaw(method: String, path: String, query: String): ByteArray =
        withContext(Dispatchers.IO) { withAuthRetry { request(method, path, query, null, signed = true) } }

    private fun <T> withAuthRetry(block: () -> T): T {
        if (clockOffset == null) runPing()
        return try {
            block()
        } catch (e: AuthException) {
            // Pode ser só o relógio: acerta e tenta de novo uma vez.
            runPing()
            try {
                block()
            } catch (again: AuthException) {
                throw RcException(again.message ?: "Chave recusada pelo PC.")
            }
        }
    }

    private fun runPing() {
        val j = call("GET", "/api/ping", null, signed = false)
        clockOffset = j.optLong("server_time") - nowSeconds()
    }

    private class AuthException(message: String) : IOException(message)

    private fun call(method: String, path: String, body: JSONObject?, signed: Boolean): JSONObject {
        val text = String(request(method, path, "", body, signed), Charsets.UTF_8)
        return runCatching { JSONObject(text) }.getOrElse { JSONObject() }
    }

    /**
     * Faz o pedido HTTP pelo caminho que o [connector] escolher (direto ou nuvem) e devolve o corpo.
     * A assinatura cobre o caminho, não a query.
     */
    private fun request(method: String, path: String, query: String, body: JSONObject?, signed: Boolean): ByteArray {
        val bytes = body?.toString()?.toByteArray(Charsets.UTF_8) ?: ByteArray(0)
        var conn: Conn? = null
        try {
            conn = connector.open(0)
            conn.setReadTimeout(45000)  // desbloquear leva alguns segundos
            val head = StringBuilder()
            head.append(method).append(' ').append(path).append(query).append(" HTTP/1.1\r\n")
            head.append("Host: pc\r\nConnection: close\r\nContent-Length: ").append(bytes.size).append("\r\n")
            if (method == "POST") head.append("Content-Type: application/json; charset=utf-8\r\n")
            if (signed) {
                val ts = (nowSeconds() + (clockOffset ?: 0)).toString()
                val nonce = ByteArray(16).also { random.nextBytes(it) }.toHex()
                val canonical = listOf(method, path, ts, nonce, sha256(bytes).toHex()).joinToString("\n")
                head.append("X-RC-Time: ").append(ts).append("\r\n")
                head.append("X-RC-Nonce: ").append(nonce).append("\r\n")
                head.append("X-RC-Signature: ").append(hmac(canonical).toHex()).append("\r\n")
            }
            head.append("\r\n")
            val out = BufferedOutputStream(conn.output, 16 * 1024)
            out.write(head.toString().toByteArray(Charsets.UTF_8))
            out.write(bytes)
            out.flush()

            val (code, data) = HttpResponse.read(conn.input)
            if (code !in 200..299) {
                val json = runCatching { JSONObject(String(data, Charsets.UTF_8)) }.getOrElse { JSONObject() }
                if (code == 401) throw AuthException(json.optString("message", "Chave recusada pelo PC."))
                throw RcException(json.optString("message", "O PC respondeu com erro $code."))
            }
            return data
        } catch (e: AuthException) {
            throw e
        } catch (e: RcException) {
            throw e
        } catch (e: UnknownHostException) {
            throw RcException("Endereço do PC inválido.", offline = true)
        } catch (e: ConnectException) {
            throw RcException("PC fora do ar (desligado, dormindo ou em outra rede).", offline = true)
        } catch (e: NoRouteToHostException) {
            throw RcException("PC fora do ar (desligado, dormindo ou em outra rede).", offline = true)
        } catch (e: SocketTimeoutException) {
            throw RcException("O PC não respondeu a tempo.", offline = true)
        } catch (e: IOException) {
            throw RcException("Falha de rede: ${e.message}", offline = true)
        } finally {
            conn?.close()
        }
    }

    private fun hmac(text: String): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(keyBytes, "HmacSHA256"))
        return mac.doFinal(text.toByteArray(Charsets.UTF_8))
    }

    companion object {
        fun normalizeKey(key: String): String =
            key.filterNot { it == '-' || it.isWhitespace() }.uppercase()

        private fun nowSeconds() = System.currentTimeMillis() / 1000

        private fun sha256(data: ByteArray): ByteArray = MessageDigest.getInstance("SHA-256").digest(data)

        private fun ByteArray.toHex(): String = joinToString("") { "%02x".format(it) }
    }
}
