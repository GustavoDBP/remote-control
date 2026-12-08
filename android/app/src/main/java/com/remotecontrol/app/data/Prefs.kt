package com.remotecontrol.app.data

import android.content.Context

data class Settings(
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
    val relayActive get() = relayEnabled && relayUrl.isNotBlank() && !relayUrl.contains("PLACEHOLDER")
    val configured get() = key.isNotBlank() && (host.isNotBlank() || relayActive)

    companion object {
        const val DEFAULT_RELAY_URL = "wss://RELAY_HOST_PLACEHOLDER"
    }
}

class Prefs(context: Context) {
    private val sp = context.getSharedPreferences("remote_control", Context.MODE_PRIVATE)

    fun load() = Settings(
        host = sp.getString("host", "") ?: "",
        port = sp.getInt("port", 8765),
        key = sp.getString("key", "") ?: "",
        mac = sp.getString("mac", "") ?: "",
        broadcast = (sp.getString("broadcast", "") ?: "").split(',').filter { it.isNotBlank() },
        relayEnabled = sp.getBoolean("relay_enabled", true),
        // Vazio = a ponte padrão (se ela mudar numa versão nova do app, todo mundo acompanha).
        relayUrl = (sp.getString("relay_url", "") ?: "").ifBlank { Settings.DEFAULT_RELAY_URL },
        relayToken = sp.getString("relay_token", "") ?: "",
    )

    fun save(s: Settings) {
        sp.edit()
            .putString("host", s.host.trim())
            .putInt("port", s.port)
            .putString("key", s.key.trim())
            .putString("mac", s.mac)
            .putString("broadcast", s.broadcast.joinToString(","))
            .putBoolean("relay_enabled", s.relayEnabled)
            .putString("relay_url", if (s.relayUrl == Settings.DEFAULT_RELAY_URL) "" else s.relayUrl.trim())
            .putString("relay_token", s.relayToken.trim())
            .apply()
    }
}
