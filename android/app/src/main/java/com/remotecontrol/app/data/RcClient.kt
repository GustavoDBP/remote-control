package com.remotecontrol.app.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.IOException
import java.net.ConnectException
import java.net.HttpURLConnection
import java.net.NoRouteToHostException
import java.net.SocketTimeoutException
import java.net.URL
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
class RcClient(host: String, port: Int, key: String) {
    private val base = "http://${host.trim()}:$port"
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

    suspend fun action(action: String, target: String = "", force: Boolean = false, method: String = ""): ActionResult {
        val body = JSONObject().put("action", action).put("target", target).put("force", force)
        if (method.isNotEmpty()) body.put("method", method)
        return result(signed("POST", "/api/action", body))
    }

    suspend fun command(text: String): ActionResult =
        result(signed("POST", "/api/command", JSONObject().put("text", text)))

    private fun result(j: JSONObject) = ActionResult(j.optBoolean("ok"), j.optString("message"))

    private suspend fun signed(method: String, path: String, body: JSONObject? = null): JSONObject =
        withContext(Dispatchers.IO) {
            if (clockOffset == null) ping()
            try {
                call(method, path, body, signed = true)
            } catch (e: AuthException) {
                // Pode ser só o relógio: acerta e tenta de novo uma vez.
                ping()
                try {
                    call(method, path, body, signed = true)
                } catch (again: AuthException) {
                    throw RcException(again.message ?: "Chave recusada pelo PC.")
                }
            }
        }

    private class AuthException(message: String) : IOException(message)

    private fun call(method: String, path: String, body: JSONObject?, signed: Boolean): JSONObject {
        val bytes = body?.toString()?.toByteArray(Charsets.UTF_8) ?: ByteArray(0)
        val conn = (URL(base + path).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 4000
            readTimeout = 45000  // desbloquear leva alguns segundos
            setRequestProperty("Accept", "application/json")
        }
        try {
            if (signed) {
                val ts = (nowSeconds() + (clockOffset ?: 0)).toString()
                val nonce = ByteArray(16).also { random.nextBytes(it) }.toHex()
                val canonical = listOf(method, path, ts, nonce, sha256(bytes).toHex()).joinToString("\n")
                conn.setRequestProperty("X-RC-Time", ts)
                conn.setRequestProperty("X-RC-Nonce", nonce)
                conn.setRequestProperty("X-RC-Signature", hmac(canonical).toHex())
            }
            if (method == "POST") {
                conn.doOutput = true
                conn.setRequestProperty("Content-Type", "application/json; charset=utf-8")
                conn.outputStream.use { it.write(bytes) }
            }
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            val text = stream?.bufferedReader(Charsets.UTF_8)?.use { it.readText() } ?: ""
            val json = runCatching { JSONObject(text) }.getOrElse { JSONObject() }
            if (code == 401) throw AuthException(json.optString("message", "Chave recusada pelo PC."))
            if (code !in 200..299) {
                throw RcException(json.optString("message", "O PC respondeu com erro $code."))
            }
            return json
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
            conn.disconnect()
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
