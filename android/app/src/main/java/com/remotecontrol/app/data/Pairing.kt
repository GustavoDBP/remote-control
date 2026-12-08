package com.remotecontrol.app.data

import android.net.Uri

/**
 * Dados do QR code mostrado pelo PC:
 * remotecontrol://pair?h=IP1,IP2&p=PORTA&k=CHAVE&n=NOME[&r=PONTE][&t=TOKEN]
 * r: endereço da ponte na nuvem (sem r = a padrão; r=off = nuvem desligada no PC).
 */
data class PairInfo(
    val hosts: List<String>,
    val port: Int,
    val key: String,
    val name: String,
    val relayEnabled: Boolean = true,
    val relayUrl: String = Settings.DEFAULT_RELAY_URL,
    val relayToken: String = "",
)

fun parsePairUri(raw: String): PairInfo? {
    val uri = runCatching { Uri.parse(raw.trim()) }.getOrNull() ?: return null
    if (uri.scheme != "remotecontrol" || uri.host != "pair") return null
    val hosts = uri.getQueryParameter("h")
        ?.split(',')
        ?.map { it.trim() }
        ?.filter { it.isNotEmpty() }
        .orEmpty()
    val key = uri.getQueryParameter("k").orEmpty()
    val r = uri.getQueryParameter("r").orEmpty()
    val relayEnabled = r != "off"
    if (key.isBlank() || (hosts.isEmpty() && !relayEnabled)) return null
    val port = uri.getQueryParameter("p")?.toIntOrNull() ?: 8765
    return PairInfo(
        hosts = hosts,
        port = port,
        key = key,
        name = uri.getQueryParameter("n").orEmpty(),
        relayEnabled = relayEnabled,
        relayUrl = r.takeIf { relayEnabled && it.isNotBlank() } ?: Settings.DEFAULT_RELAY_URL,
        relayToken = uri.getQueryParameter("t").orEmpty(),
    )
}
