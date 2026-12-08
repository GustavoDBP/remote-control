package com.remotecontrol.app.data

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

/** Um PC pareado com o app. */
data class Settings(
    /** Identificador interno do PC no app. */
    val id: String = "",
    /** Nome mostrado no app (o nome do PC, aprendido na primeira conexão). */
    val name: String = "",
    /** Endereço do PC na rede local (opcional quando a nuvem está ligada). */
    val host: String = "",
    val port: Int = 8765,
    val key: String = "",
    /** Guardados da última conexão, para ligar o PC com Wake-on-LAN. */
    val mac: String = "",
    val broadcast: List<String> = emptyList(),
    /** Ponte na nuvem: acha o PC de qualquer rede. */
    val relayEnabled: Boolean = true,
    val relayUrl: String = DEFAULT_RELAY_URL,
    val relayToken: String = "",
) {
    val relayActive get() = relayEnabled && relayUrl.isNotBlank()
    val configured get() = key.isNotBlank() && (host.isNotBlank() || relayActive)
    val displayName get() = name.ifBlank { host.ifBlank { "PC" } }

    companion object {
        const val DEFAULT_RELAY_URL = "wss://relay-production-26615f34.up.railway.app"

        fun newId(): String = UUID.randomUUID().toString()
    }
}

/** Lista de PCs e qual está aberto. */
class Prefs(context: Context) {
    private val sp = context.getSharedPreferences("remote_control", Context.MODE_PRIVATE)

    fun loadAll(): List<Settings> {
        val raw = sp.getString("pcs", null)
        if (raw == null) {
            // Versões antigas guardavam um PC só, solto nas preferências.
            val old = loadLegacy() ?: return emptyList()
            saveAll(listOf(old), old.id)
            return listOf(old)
        }
        val arr = runCatching { JSONArray(raw) }.getOrNull() ?: return emptyList()
        return (0 until arr.length()).mapNotNull { arr.optJSONObject(it)?.let(::fromJson) }
    }

    fun selectedId(): String = sp.getString("selected", "") ?: ""

    fun saveAll(list: List<Settings>, selected: String) {
        val arr = JSONArray()
        for (s in list) arr.put(toJson(s))
        sp.edit().putString("pcs", arr.toString()).putString("selected", selected).apply()
    }

    private fun loadLegacy(): Settings? {
        val key = sp.getString("key", "") ?: ""
        if (key.isBlank()) return null
        return Settings(
            id = Settings.newId(),
            host = sp.getString("host", "") ?: "",
            port = sp.getInt("port", 8765),
            key = key,
            mac = sp.getString("mac", "") ?: "",
            broadcast = (sp.getString("broadcast", "") ?: "").split(',').filter { it.isNotBlank() },
            relayEnabled = sp.getBoolean("relay_enabled", true),
            relayUrl = (sp.getString("relay_url", "") ?: "").ifBlank { Settings.DEFAULT_RELAY_URL },
            relayToken = sp.getString("relay_token", "") ?: "",
        )
    }

    private fun toJson(s: Settings) = JSONObject()
        .put("id", s.id)
        .put("name", s.name)
        .put("host", s.host.trim())
        .put("port", s.port)
        .put("key", s.key.trim())
        .put("mac", s.mac)
        .put("broadcast", JSONArray(s.broadcast))
        .put("relay_enabled", s.relayEnabled)
        // Vazio = a ponte padrão (se ela mudar numa versão nova do app, todo mundo acompanha).
        .put("relay_url", if (s.relayUrl == Settings.DEFAULT_RELAY_URL) "" else s.relayUrl.trim())
        .put("relay_token", s.relayToken.trim())

    private fun fromJson(j: JSONObject): Settings? {
        val key = j.optString("key")
        if (key.isBlank()) return null
        val bc = j.optJSONArray("broadcast")
        return Settings(
            id = j.optString("id").ifBlank { Settings.newId() },
            name = j.optString("name"),
            host = j.optString("host"),
            port = j.optInt("port", 8765),
            key = key,
            mac = j.optString("mac"),
            broadcast = (0 until (bc?.length() ?: 0)).map { bc!!.optString(it) }.filter { it.isNotBlank() },
            relayEnabled = j.optBoolean("relay_enabled", true),
            relayUrl = j.optString("relay_url").ifBlank { Settings.DEFAULT_RELAY_URL },
            relayToken = j.optString("relay_token"),
        )
    }
}
