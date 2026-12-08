package com.remotecontrol.app.data

import android.net.Uri

/** Dados do QR code mostrado pelo PC: remotecontrol://pair?h=IP1,IP2&p=PORTA&k=CHAVE&n=NOME */
data class PairInfo(val hosts: List<String>, val port: Int, val key: String, val name: String)

fun parsePairUri(raw: String): PairInfo? {
    val uri = runCatching { Uri.parse(raw.trim()) }.getOrNull() ?: return null
    if (uri.scheme != "remotecontrol" || uri.host != "pair") return null
    val hosts = uri.getQueryParameter("h")
        ?.split(',')
        ?.map { it.trim() }
        ?.filter { it.isNotEmpty() }
        .orEmpty()
    val key = uri.getQueryParameter("k").orEmpty()
    if (hosts.isEmpty() || key.isBlank()) return null
    val port = uri.getQueryParameter("p")?.toIntOrNull() ?: 8765
    return PairInfo(hosts, port, key, uri.getQueryParameter("n").orEmpty())
}
