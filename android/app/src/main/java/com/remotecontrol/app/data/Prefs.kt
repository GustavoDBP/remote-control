package com.remotecontrol.app.data

import android.content.Context

data class Settings(
    val host: String = "",
    val port: Int = 8765,
    val key: String = "",
    /** Guardados da última conexão, para ligar o PC com Wake-on-LAN. */
    val mac: String = "",
    val broadcast: List<String> = emptyList(),
    /** Pede a digital (ou o bloqueio do celular) antes de entrar no PC. */
    val requireBiometric: Boolean = true,
) {
    val configured get() = host.isNotBlank() && key.isNotBlank()
}

class Prefs(context: Context) {
    private val sp = context.getSharedPreferences("remote_control", Context.MODE_PRIVATE)

    fun load() = Settings(
        host = sp.getString("host", "") ?: "",
        port = sp.getInt("port", 8765),
        key = sp.getString("key", "") ?: "",
        mac = sp.getString("mac", "") ?: "",
        broadcast = (sp.getString("broadcast", "") ?: "").split(',').filter { it.isNotBlank() },
        requireBiometric = sp.getBoolean("require_biometric", true),
    )

    fun save(s: Settings) {
        sp.edit()
            .putString("host", s.host.trim())
            .putInt("port", s.port)
            .putString("key", s.key.trim())
            .putString("mac", s.mac)
            .putString("broadcast", s.broadcast.joinToString(","))
            .putBoolean("require_biometric", s.requireBiometric)
            .apply()
    }
}
