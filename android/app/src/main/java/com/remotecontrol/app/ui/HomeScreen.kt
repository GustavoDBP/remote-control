package com.remotecontrol.app.ui

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent
import android.speech.RecognizerIntent
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.Send
import androidx.compose.material.icons.filled.Bedtime
import androidx.compose.material.icons.filled.Cancel
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.LockOpen
import androidx.compose.material.icons.filled.Mic
import androidx.compose.material.icons.filled.Power
import androidx.compose.material.icons.filled.PowerSettingsNew
import androidx.compose.material.icons.filled.RestartAlt
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.fragment.app.FragmentActivity
import com.remotecontrol.app.data.AppInfo
import com.remotecontrol.app.data.Biometric
import com.remotecontrol.app.data.PcUser
import com.remotecontrol.app.data.Status
import com.remotecontrol.app.data.TrackedProcess
import kotlinx.coroutines.launch

@Composable
fun HomeScreen(state: UiState, vm: MainViewModel) {
    var confirm by remember { mutableStateOf<Confirmation?>(null) }
    var pickUser by remember { mutableStateOf(false) }
    val busy = state.busy != null
    val activity = LocalContext.current.findFragmentActivity()
    val scope = rememberCoroutineScope()

    // Pede a digital antes de qualquer login (se a opção estiver ligada).
    val withBiometric: (String, () -> Unit) -> Unit = { subtitle, block ->
        if (!state.settings.requireBiometric || activity == null) {
            block()
        } else {
            scope.launch {
                when (Biometric.confirm(activity, "Entrar no PC", subtitle)) {
                    Biometric.Result.OK -> block()
                    Biometric.Result.NOT_SET_UP -> {
                        vm.notify("O celular não tem digital nem bloqueio de tela: entrando sem confirmar.")
                        block()
                    }
                    Biometric.Result.CANCELED -> Unit
                }
            }
        }
    }
    val loginAs: (PcUser?) -> Unit = { u ->
        withBiometric(if (u != null) "Entrar como ${u.displayName}" else "Fazer login") { vm.unlock(u) }
    }
    val startLogin: () -> Unit = {
        val usable = state.status?.users.orEmpty().filter { it.canLogin }
        when {
            usable.size > 1 -> pickUser = true
            usable.size == 1 -> loginAs(usable[0])
            else -> loginAs(null)
        }
    }

    LazyColumn(
        contentPadding = androidx.compose.foundation.layout.PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        item { StatusCard(state, onWake = vm::wakeOnLan) }
        val pcUpdate = state.status?.takeIf { it.pcUpdateAvailable && state.online == true }
        if (state.appUpdate != null || pcUpdate != null) {
            item {
                SectionCard(title = "Atualizações") {
                    state.appUpdate?.let { up ->
                        Spacer(Modifier.height(8.dp))
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text("App: versão ${up.version}", Modifier.weight(1f))
                            Button(onClick = vm::installAppUpdate, enabled = !state.updatingApp) {
                                Text(if (state.updatingApp) "Baixando…" else "Atualizar app")
                            }
                        }
                    }
                    pcUpdate?.let { s ->
                        Spacer(Modifier.height(8.dp))
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text("PC: versão ${s.pcLatestVersion}", Modifier.weight(1f))
                            Button(onClick = vm::updatePc, enabled = !busy) { Text("Atualizar PC") }
                        }
                    }
                }
            }
        }
        item {
            CommandCard(enabled = !busy && state.online == true, onSend = { text ->
                if (looksLikeLogin(text)) withBiometric("\"$text\"") { vm.sendCommand(text) } else vm.sendCommand(text)
            })
        }
        item {
            ActionsCard(
                enabled = !busy && state.online == true,
                state = state.status?.console?.state,
                onLogin = startLogin,
                onAction = { action, label -> vm.runAction(action, label) },
                onConfirm = { confirm = it },
            )
        }
        val status = state.status
        if (status != null && status.users.size > 1) {
            item { UsersCard(status.users, enabled = !busy && state.online == true, onLogin = loginAs) }
        }
        if (status != null && status.apps.isNotEmpty()) {
            item {
                AppsCard(status.apps, enabled = !busy && state.online == true,
                    onOpen = { vm.runAction("open_app", "Abrindo ${it.name}", it.id) },
                    onClose = { app ->
                        confirm = Confirmation(
                            "Fechar ${app.name}?",
                            "O programa será encerrado à força. O que não foi salvo se perde.",
                            "Fechar",
                        ) { vm.runAction("close_app", "Fechando ${app.name}", app.id) }
                    })
            }
        }
        if (status != null && status.tracked.isNotEmpty()) {
            item { TrackedCard(status.tracked) }
        }
    }
    confirm?.let { ConfirmDialog(it) { confirm = null } }
    if (pickUser) {
        UserPicker(state.status?.users.orEmpty(), onDismiss = { pickUser = false }) {
            pickUser = false
            loginAs(it)
        }
    }
}

/** Mesmas palavras que o PC entende como "fazer login". */
private fun looksLikeLogin(text: String): Boolean {
    val t = java.text.Normalizer.normalize(text.lowercase(), java.text.Normalizer.Form.NFD)
        .replace(Regex("\\p{Mn}+"), "")
    val words = t.split(Regex("[^a-z0-9]+")).filter { it.isNotEmpty() }
    return t.contains("fazer login") || words.any { w ->
        listOf("desbloque", "destrav", "login", "logar", "loga", "entra", "unlock").any { w.startsWith(it) }
    }
}

private fun android.content.Context.findFragmentActivity(): FragmentActivity? {
    var c: android.content.Context? = this
    while (c is android.content.ContextWrapper) {
        if (c is FragmentActivity) return c
        c = c.baseContext
    }
    return null
}

@Composable
private fun UserPicker(users: List<PcUser>, onDismiss: () -> Unit, onPick: (PcUser) -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Entrar como") },
        text = {
            Column {
                users.forEach { u ->
                    TextButton(onClick = { onPick(u) }, enabled = u.canLogin, modifier = Modifier.fillMaxWidth()) {
                        Column(Modifier.fillMaxWidth()) {
                            Text(u.displayName, style = MaterialTheme.typography.titleSmall)
                            Text(
                                if (u.canLogin) u.stateText else "nada salvo no PC",
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                }
            }
        },
        confirmButton = {},
        dismissButton = { TextButton(onClick = onDismiss) { Text("Cancelar") } },
    )
}

@Composable
private fun UsersCard(users: List<PcUser>, enabled: Boolean, onLogin: (PcUser) -> Unit) {
    SectionCard(title = "Usuários") {
        users.forEach { u ->
            Spacer(Modifier.height(8.dp))
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(u.displayName, style = MaterialTheme.typography.bodyLarge)
                    val how = when {
                        "password" in u.methods -> "entra com senha"
                        "pin" in u.methods -> "entra com PIN"
                        else -> "salve a senha no PC para entrar"
                    }
                    Text(
                        "${u.stateText} • $how",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                val here = u.onScreen && !u.locked
                FilledTonalButton(onClick = { onLogin(u) }, enabled = enabled && u.canLogin && !here) {
                    Text(if (here) "Na tela" else "Entrar")
                }
            }
        }
    }
}

@Composable
private fun Dot(color: Color) {
    Box(Modifier.size(10.dp).clip(CircleShape).background(color))
}

@Composable
private fun StatusCard(state: UiState, onWake: () -> Unit) {
    val s: Status? = state.status
    SectionCard(title = s?.hostname ?: state.settings.host) {
        Spacer(Modifier.height(8.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            val (color, text) = when (state.online) {
                true -> OnlineGreen to "Online"
                false -> OfflineRed to "Offline"
                null -> Color.Gray to "Conectando…"
            }
            Dot(color)
            Spacer(Modifier.width(8.dp))
            Text(text, style = MaterialTheme.typography.bodyMedium)
            if (s != null && state.online == true) {
                Spacer(Modifier.width(8.dp))
                Text("• ligado há ${formatUptime(s.uptimeSeconds)}", style = MaterialTheme.typography.bodyMedium)
            }
        }
        if (state.online == false) {
            state.error?.let {
                Spacer(Modifier.height(4.dp))
                Text(it, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
            }
            Spacer(Modifier.height(8.dp))
            OutlinedButton(onClick = onWake) {
                Icon(Icons.Filled.Power, null)
                Spacer(Modifier.width(8.dp))
                Text("Ligar o PC (Wake-on-LAN)")
            }
        } else if (state.online == null && state.error != null) {
            Text(state.error, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
        }
        if (s == null) return@SectionCard

        Spacer(Modifier.height(12.dp))
        val c = s.console
        val (icon, color, line) = when (c.state) {
            "unlocked" -> Triple(Icons.Filled.LockOpen, OnlineGreen, "${c.user} • desbloqueado")
            "locked" -> Triple(Icons.Filled.Lock, LockedAmber, "${c.user} • tela bloqueada")
            "logon_screen" -> Triple(Icons.Filled.Lock, LockedAmber, "Ninguém logado (tela de login)")
            else -> Triple(Icons.Filled.Lock, Color.Gray, c.user.ifBlank { "Estado desconhecido" })
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Icon(icon, null, tint = color)
            Spacer(Modifier.width(8.dp))
            Text(line, style = MaterialTheme.typography.titleSmall)
        }
        if (!s.pinConfigured) {
            Text(
                "Ninguém pode entrar pelo celular ainda: no PC, abra o Remote Control e salve a senha na aba \"Usuários\".",
                color = MaterialTheme.colorScheme.error,
                style = MaterialTheme.typography.bodySmall,
            )
        }
        Spacer(Modifier.height(12.dp))
        Meter("CPU", ((s.cpuPercent ?: 0.0) / 100).toFloat(), formatPercent(s.cpuPercent))
        Spacer(Modifier.height(8.dp))
        Meter("RAM", s.memPercent / 100f, "${formatMb(s.memUsedMb)} de ${formatMb(s.memTotalMb)}")
        Spacer(Modifier.height(8.dp))
        Text(s.os, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

@Composable
private fun Meter(label: String, fraction: Float, text: String) {
    Column {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            Text(label, style = MaterialTheme.typography.bodySmall)
            Text(text, style = MaterialTheme.typography.bodySmall)
        }
        Spacer(Modifier.height(4.dp))
        LinearProgressIndicator(
            progress = { fraction.coerceIn(0f, 1f) },
            modifier = Modifier.fillMaxWidth(),
        )
    }
}

@Composable
private fun CommandCard(enabled: Boolean, onSend: (String) -> Unit) {
    var text by rememberSaveable { mutableStateOf("") }
    val context = androidx.compose.ui.platform.LocalContext.current
    val speech = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) { res ->
        val spoken = res.data?.getStringArrayListExtra(RecognizerIntent.EXTRA_RESULTS)?.firstOrNull()
        if (res.resultCode == Activity.RESULT_OK && !spoken.isNullOrBlank()) {
            text = spoken
            onSend(spoken)
        }
    }
    val send = {
        if (text.isNotBlank()) {
            onSend(text.trim())
            text = ""
        }
    }
    SectionCard(title = "Comando") {
        Spacer(Modifier.height(8.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = text,
                onValueChange = { text = it },
                modifier = Modifier.weight(1f),
                placeholder = { Text("ex.: abre o claude") },
                singleLine = true,
                enabled = enabled,
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                keyboardActions = KeyboardActions(onSend = { send() }),
            )
            IconButton(enabled = enabled, onClick = {
                val intent = Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH)
                    .putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
                    .putExtra(RecognizerIntent.EXTRA_LANGUAGE, "pt-BR")
                    .putExtra(RecognizerIntent.EXTRA_PROMPT, "Diga um comando")
                try {
                    speech.launch(intent)
                } catch (e: ActivityNotFoundException) {
                    android.widget.Toast.makeText(context, "Reconhecimento de voz indisponível", android.widget.Toast.LENGTH_SHORT).show()
                }
            }) { Icon(Icons.Filled.Mic, "Falar") }
            IconButton(enabled = enabled && text.isNotBlank(), onClick = { send() }) {
                Icon(Icons.AutoMirrored.Filled.Send, "Enviar")
            }
        }
    }
}

@Composable
private fun ActionButton(
    label: String,
    icon: ImageVector,
    enabled: Boolean,
    modifier: Modifier = Modifier,
    primary: Boolean = false,
    onClick: () -> Unit,
) {
    val content: @Composable () -> Unit = {
        Icon(icon, null, Modifier.size(18.dp))
        Spacer(Modifier.width(6.dp))
        Text(label, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
    if (primary) {
        Button(onClick = onClick, enabled = enabled, modifier = modifier) { content() }
    } else {
        FilledTonalButton(onClick = onClick, enabled = enabled, modifier = modifier) { content() }
    }
}

@Composable
private fun ActionsCard(
    enabled: Boolean,
    state: String?,
    onLogin: () -> Unit,
    onAction: (String, String) -> Unit,
    onConfirm: (Confirmation) -> Unit,
) {
    SectionCard(title = "Ações") {
        Spacer(Modifier.height(8.dp))
        val m = Modifier
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            ActionButton("Fazer login", Icons.Filled.LockOpen, enabled, m.weight(1f), primary = state != "unlocked") {
                onLogin()
            }
            ActionButton("Bloquear", Icons.Filled.Lock, enabled, m.weight(1f)) {
                onAction("lock", "Bloqueando")
            }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            ActionButton("Suspender", Icons.Filled.Bedtime, enabled, m.weight(1f)) {
                onConfirm(Confirmation("Suspender o PC?", "O PC vai dormir. Para acordar, use Wake-on-LAN ou o teclado.", "Suspender") {
                    onAction("sleep", "Suspendendo")
                })
            }
            ActionButton("Reiniciar", Icons.Filled.RestartAlt, enabled, m.weight(1f)) {
                onConfirm(Confirmation("Reiniciar o PC?", "Programas abertos serão fechados.", "Reiniciar") {
                    onAction("restart", "Reiniciando")
                })
            }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            ActionButton("Desligar", Icons.Filled.PowerSettingsNew, enabled, m.weight(1f)) {
                onConfirm(Confirmation("Desligar o PC?", "Programas abertos serão fechados.", "Desligar") {
                    onAction("shutdown", "Desligando")
                })
            }
            ActionButton("Cancelar", Icons.Filled.Cancel, enabled, m.weight(1f)) {
                onAction("cancel_shutdown", "Cancelando desligamento")
            }
        }
    }
}

@Composable
private fun AppsCard(apps: List<AppInfo>, enabled: Boolean, onOpen: (AppInfo) -> Unit, onClose: (AppInfo) -> Unit) {
    SectionCard(title = "Apps") {
        apps.forEachIndexed { i, app ->
            if (i > 0) HorizontalDivider()
            Row(Modifier.fillMaxWidth().padding(vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                Dot(if (app.running) OnlineGreen else Color.Gray)
                Spacer(Modifier.width(10.dp))
                Text(app.name, Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis)
                if (app.running && app.canClose) {
                    OutlinedButton(onClick = { onClose(app) }, enabled = enabled) { Text("Fechar") }
                    Spacer(Modifier.width(8.dp))
                }
                FilledTonalButton(onClick = { onOpen(app) }, enabled = enabled) { Text("Abrir") }
            }
        }
    }
}

@Composable
private fun TrackedCard(tracked: List<TrackedProcess>) {
    SectionCard(title = "Processos acompanhados") {
        tracked.forEachIndexed { i, t ->
            if (i > 0) HorizontalDivider()
            Row(Modifier.fillMaxWidth().padding(vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                Dot(if (t.running) OnlineGreen else Color.Gray)
                Spacer(Modifier.width(10.dp))
                Column(Modifier.weight(1f)) {
                    Text(t.name, style = MaterialTheme.typography.bodyLarge)
                    val detail = if (t.running) {
                        listOf(
                            "${t.count} proc.",
                            formatMb(t.memoryMb),
                            "CPU ${formatPercent(t.cpuPercent)}",
                            formatSince(t.startedAt),
                        ).filter { it.isNotBlank() }.joinToString(" • ")
                    } else {
                        "fechado"
                    }
                    Text(detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
        }
    }
}
