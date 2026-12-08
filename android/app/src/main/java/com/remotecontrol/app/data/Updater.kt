package com.remotecontrol.app.data

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.provider.Settings
import androidx.core.content.FileProvider
import com.remotecontrol.app.BuildConfig
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

data class AppUpdate(
    val version: String,
    val apkUrl: String,
    val shaUrl: String,
)

/** Atualizações do app pelas Releases do GitHub. */
object Updater {
    private const val REPO = "GustavoDBP/remote-control"

    val currentVersion: String get() = BuildConfig.VERSION_NAME

    /** Devolve a versão nova, ou null se já está na mais recente. */
    suspend fun check(): AppUpdate? = withContext(Dispatchers.IO) {
        val text = get("https://api.github.com/repos/$REPO/releases/latest").toString(Charsets.UTF_8)
        val j = JSONObject(text)
        val version = j.optString("tag_name").removePrefix("v")
        var apk = ""
        var sha = ""
        val assets = j.optJSONArray("assets")
        if (assets != null) {
            for (i in 0 until assets.length()) {
                val a = assets.getJSONObject(i)
                when (a.optString("name")) {
                    "RemoteControl.apk" -> apk = a.optString("browser_download_url")
                    "RemoteControl.apk.sha256" -> sha = a.optString("browser_download_url")
                }
            }
        }
        if (apk.isBlank() || sha.isBlank() || compareVersions(version, currentVersion) <= 0) null
        else AppUpdate(version, apk, sha)
    }

    /** Baixa, confere o SHA-256 e abre o instalador do Android. */
    suspend fun downloadAndInstall(context: Context, update: AppUpdate) {
        val file = withContext(Dispatchers.IO) {
            val expected = get(update.shaUrl).toString(Charsets.UTF_8).trim().take(64).lowercase()
            val bytes = get(update.apkUrl)
            val actual = MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
            if (expected != actual) throw RcException("O arquivo baixado não confere. Tente de novo.")
            val dir = File(context.cacheDir, "updates").apply { mkdirs() }
            File(dir, "RemoteControl.apk").apply { writeBytes(bytes) }
        }
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.files", file)
        val intent = Intent(Intent.ACTION_VIEW)
            .setDataAndType(uri, "application/vnd.android.package-archive")
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        context.startActivity(intent)
    }

    /** O Android exige permitir "instalar apps desconhecidos" para este app uma vez. */
    fun canInstall(context: Context): Boolean =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.O || context.packageManager.canRequestPackageInstalls()

    fun openInstallPermission(context: Context) {
        context.startActivity(
            Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:${context.packageName}"))
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
        )
    }

    fun compareVersions(a: String, b: String): Int {
        val x = a.split('.').map { it.takeWhile(Char::isDigit).toIntOrNull() ?: 0 }
        val y = b.split('.').map { it.takeWhile(Char::isDigit).toIntOrNull() ?: 0 }
        for (i in 0 until maxOf(x.size, y.size)) {
            val p = x.getOrElse(i) { 0 }
            val q = y.getOrElse(i) { 0 }
            if (p != q) return p.compareTo(q)
        }
        return 0
    }

    private fun get(url: String): ByteArray {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = 10000
            readTimeout = 60000
            instanceFollowRedirects = true
            setRequestProperty("Accept", "application/vnd.github+json, application/octet-stream, */*")
            setRequestProperty("User-Agent", "RemoteControl-Android/${BuildConfig.VERSION_NAME}")
        }
        try {
            val code = conn.responseCode
            if (code == 404) throw RcException("Nenhuma versão publicada ainda.")
            if (code !in 200..299) throw RcException("O GitHub respondeu $code.")
            return conn.inputStream.use { it.readBytes() }
        } catch (e: java.io.IOException) {
            throw RcException("Sem conexão com o GitHub: ${e.message}")
        } finally {
            conn.disconnect()
        }
    }
}
