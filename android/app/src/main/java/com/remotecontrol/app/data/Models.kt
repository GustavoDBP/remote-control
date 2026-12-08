package com.remotecontrol.app.data

import org.json.JSONArray
import org.json.JSONObject

data class ConsoleInfo(
    val sessionId: Int,
    val user: String,
    val domain: String,
    /** "unlocked", "locked", "logon_screen" ou "unknown" */
    val state: String,
)

data class NetInfo(
    val name: String,
    val mac: String,
    val ipv4: List<String>,
    val broadcast: List<String>,
)

data class TrackedProcess(
    val name: String,
    val exe: String,
    val running: Boolean,
    val count: Int,
    val memoryMb: Double,
    val cpuPercent: Double?,
    val startedAt: Long,
)

data class AppInfo(
    val id: String,
    val name: String,
    val running: Boolean,
    val canClose: Boolean,
)

/** Conta do Windows que pode entrar no PC. */
data class PcUser(
    val sid: String,
    val name: String,
    val displayName: String,
    val kind: String,
    val loggedIn: Boolean,
    val locked: Boolean,
    val onScreen: Boolean,
    val lockScreen: Boolean,
    /** "pin" quando o PIN dela está salvo no PC. Vazio = nada salvo. */
    val methods: List<String>,
) {
    val canLogin get() = methods.isNotEmpty()
    val missingText get() = "salve o PIN no PC para entrar"
    val stateText
        get() = when {
            onScreen && !locked -> "na tela"
            loggedIn && locked -> "sessão bloqueada"
            loggedIn -> "sessão aberta"
            lockScreen -> "na tela de bloqueio"
            else -> "fora"
        }
}

data class Status(
    val hostname: String,
    val os: String,
    val version: String,
    val uptimeSeconds: Long,
    val cpuPercent: Double?,
    val memTotalMb: Double,
    val memUsedMb: Double,
    val memPercent: Int,
    val console: ConsoleInfo,
    val network: List<NetInfo>,
    val tracked: List<TrackedProcess>,
    val apps: List<AppInfo>,
    val pinConfigured: Boolean,
    val users: List<PcUser>,
    /** Versão nova do programa do PC, se o PC achou uma. */
    val pcUpdateAvailable: Boolean,
    val pcLatestVersion: String,
    /** Placas de vídeo (dedicada primeiro). Vazio em PCs com versão antiga do programa. */
    val gpus: List<GpuInfo> = emptyList(),
)

data class GpuInfo(
    val name: String,
    val integrated: Boolean,
    val percent: Double?,
    val memUsedMb: Double?,
    val memTotalMb: Double,
    val temperatureC: Double?,
)

data class ProcessInfo(
    val pid: Long,
    val exe: String,
    val session: Int,
    val memoryMb: Double,
    val cpuPercent: Double?,
    val startTime: Long,
)

data class EventItem(
    val id: Long,
    val time: Long,
    val type: String,
    val message: String,
)

data class ActionResult(val ok: Boolean, val message: String)

private fun JSONObject.doubleOrNull(name: String): Double? =
    if (isNull(name) || !has(name)) null else optDouble(name)

private inline fun <T> JSONArray?.mapObjects(block: (JSONObject) -> T): List<T> {
    if (this == null) return emptyList()
    return (0 until length()).mapNotNull { i -> optJSONObject(i)?.let(block) }
}

private fun JSONArray?.strings(): List<String> {
    if (this == null) return emptyList()
    return (0 until length()).map { optString(it) }
}

fun parseStatus(j: JSONObject): Status {
    val mem = j.optJSONObject("memory") ?: JSONObject()
    val c = j.optJSONObject("console") ?: JSONObject()
    return Status(
        hostname = j.optString("hostname", "PC"),
        os = j.optString("os"),
        version = j.optString("version"),
        uptimeSeconds = j.optLong("uptime_seconds"),
        cpuPercent = j.doubleOrNull("cpu_percent"),
        memTotalMb = mem.optDouble("total_mb", 0.0),
        memUsedMb = mem.optDouble("used_mb", 0.0),
        memPercent = mem.optInt("percent", 0),
        console = ConsoleInfo(
            sessionId = c.optInt("session_id"),
            user = c.optString("user"),
            domain = c.optString("domain"),
            state = c.optString("state", "unknown"),
        ),
        network = j.optJSONArray("network").mapObjects {
            NetInfo(
                name = it.optString("name"),
                mac = it.optString("mac"),
                ipv4 = it.optJSONArray("ipv4").strings(),
                broadcast = it.optJSONArray("broadcast").strings(),
            )
        },
        tracked = j.optJSONArray("tracked").mapObjects {
            TrackedProcess(
                name = it.optString("name"),
                exe = it.optString("exe"),
                running = it.optBoolean("running"),
                count = it.optInt("count"),
                memoryMb = it.optDouble("memory_mb", 0.0),
                cpuPercent = it.doubleOrNull("cpu_percent"),
                startedAt = it.optLong("started_at"),
            )
        },
        apps = j.optJSONArray("apps").mapObjects {
            AppInfo(
                id = it.optString("id"),
                name = it.optString("name"),
                running = it.optBoolean("running"),
                canClose = it.optBoolean("can_close"),
            )
        },
        pinConfigured = j.optBoolean("pin_configured"),
        users = j.optJSONArray("users").mapObjects {
            PcUser(
                sid = it.optString("sid"),
                name = it.optString("name"),
                displayName = it.optString("display_name", it.optString("name")),
                kind = it.optString("kind"),
                loggedIn = it.optBoolean("logged_in"),
                locked = it.optBoolean("locked"),
                onScreen = it.optBoolean("on_screen"),
                lockScreen = it.optBoolean("lock_screen"),
                methods = it.optJSONArray("methods").strings(),
            )
        },
        pcUpdateAvailable = j.optJSONObject("update")?.optBoolean("available") ?: false,
        gpus = j.optJSONArray("gpus").mapObjects {
            GpuInfo(
                name = it.optString("name", "GPU"),
                integrated = it.optBoolean("integrated"),
                percent = it.doubleOrNull("percent"),
                memUsedMb = it.doubleOrNull("memory_used_mb"),
                memTotalMb = it.optDouble("memory_total_mb", 0.0),
                temperatureC = it.doubleOrNull("temperature_c"),
            )
        },
        pcLatestVersion = j.optJSONObject("update")?.optString("latest").orEmpty(),
    )
}

fun parseProcesses(j: JSONObject): List<ProcessInfo> =
    j.optJSONArray("processes").mapObjects {
        ProcessInfo(
            pid = it.optLong("pid"),
            exe = it.optString("exe"),
            session = it.optInt("session"),
            memoryMb = it.optDouble("memory_mb", 0.0),
            cpuPercent = it.doubleOrNull("cpu_percent"),
            startTime = it.optLong("start_time"),
        )
    }

fun parseEvents(j: JSONObject): List<EventItem> =
    j.optJSONArray("events").mapObjects {
        EventItem(
            id = it.optLong("id"),
            time = it.optLong("time"),
            type = it.optString("type"),
            message = it.optString("message"),
        )
    }
