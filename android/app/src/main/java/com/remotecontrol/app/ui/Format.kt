package com.remotecontrol.app.ui

import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

fun formatUptime(seconds: Long): String {
    val d = seconds / 86400
    val h = (seconds % 86400) / 3600
    val m = (seconds % 3600) / 60
    return when {
        d > 0 -> "$d d $h h"
        h > 0 -> "$h h $m min"
        else -> "$m min"
    }
}

fun formatMb(mb: Double): String =
    if (mb >= 1024) String.format(Locale("pt", "BR"), "%.1f GB", mb / 1024) else "${mb.toInt()} MB"

fun formatPercent(p: Double?): String =
    if (p == null) "–" else String.format(Locale("pt", "BR"), "%.0f%%", p)

fun formatTime(unix: Long): String =
    SimpleDateFormat("dd/MM HH:mm:ss", Locale("pt", "BR")).format(Date(unix * 1000))

fun formatSince(unix: Long): String {
    if (unix <= 0) return ""
    val secs = System.currentTimeMillis() / 1000 - unix
    return if (secs < 0) "" else "aberto há " + formatUptime(secs)
}
