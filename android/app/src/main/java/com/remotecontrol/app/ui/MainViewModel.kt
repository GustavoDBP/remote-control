package com.remotecontrol.app.ui

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.remotecontrol.app.data.AppUpdate
import com.remotecontrol.app.data.EventItem
import com.remotecontrol.app.data.Prefs
import com.remotecontrol.app.data.ProcessInfo
import com.remotecontrol.app.data.RcClient
import com.remotecontrol.app.data.RcException
import com.remotecontrol.app.data.Settings
import com.remotecontrol.app.data.Status
import com.remotecontrol.app.data.Updater
import com.remotecontrol.app.data.WakeOnLan
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

enum class Tab { HOME, PROCESSES, EVENTS }

data class UiState(
    val settings: Settings = Settings(),
    val showSettings: Boolean = false,
    val tab: Tab = Tab.HOME,
    val status: Status? = null,
    /** null = ainda não sabemos */
    val online: Boolean? = null,
    val error: String? = null,
    val processes: List<ProcessInfo> = emptyList(),
    val events: List<EventItem> = emptyList(),
    /** Ação em andamento (texto mostrado na tela). */
    val busy: String? = null,
    /** Versão nova do app no GitHub, se houver. */
    val appUpdate: AppUpdate? = null,
    val updatingApp: Boolean = false,
    val checkingUpdates: Boolean = false,
)

class MainViewModel(app: Application) : AndroidViewModel(app) {
    private val prefs = Prefs(app)
    private val _state = MutableStateFlow(UiState())
    val state: StateFlow<UiState> = _state

    private val _messages = MutableSharedFlow<String>(extraBufferCapacity = 8)
    val messages: SharedFlow<String> = _messages

    private var client: RcClient? = null
    private var polling: Job? = null

    init {
        val s = prefs.load()
        _state.update { it.copy(settings = s, showSettings = !s.configured) }
        buildClient(s)
        viewModelScope.launch {
            // Olha em silêncio se há versão nova do app.
            runCatching { Updater.check() }.onSuccess { up -> _state.update { it.copy(appUpdate = up) } }
        }
    }

    /** Botão "Buscar atualizações": confere o app e pede ao PC para conferir o dele. */
    fun checkUpdates() {
        if (_state.value.checkingUpdates) return
        viewModelScope.launch {
            _state.update { it.copy(checkingUpdates = true) }
            try {
                val up = Updater.check()
                _state.update { it.copy(appUpdate = up) }
                _messages.emit(
                    if (up != null) "App: versão ${up.version} disponível."
                    else "O app já está na versão mais nova (${Updater.currentVersion}).",
                )
            } catch (e: Exception) {
                _messages.emit("App: ${e.message}")
            }
            client?.let { c ->
                try {
                    _messages.emit("PC: " + c.action("check_update").message)
                } catch (e: Exception) {
                    _messages.emit("PC: ${e.message}")
                }
            }
            _state.update { it.copy(checkingUpdates = false) }
            refreshOnce()
        }
    }

    fun installAppUpdate() {
        val up = _state.value.appUpdate ?: return
        val ctx = getApplication<Application>()
        if (!Updater.canInstall(ctx)) {
            viewModelScope.launch { _messages.emit("Permita \"instalar apps\" para o Remote Control e toque em atualizar de novo.") }
            Updater.openInstallPermission(ctx)
            return
        }
        if (_state.value.updatingApp) return
        viewModelScope.launch {
            _state.update { it.copy(updatingApp = true) }
            try {
                Updater.downloadAndInstall(ctx, up)
            } catch (e: Exception) {
                _messages.emit(e.message ?: "Erro ao atualizar")
            } finally {
                _state.update { it.copy(updatingApp = false) }
            }
        }
    }

    fun updatePc() = runAction("update_pc", "Atualizando o PC")

    /** Streaming da tela com controle remoto. */
    suspend fun openStream(
        maxWidth: Int,
        fps: Int,
        kbps: Int,
        listener: com.remotecontrol.app.data.StreamSession.Listener,
    ): com.remotecontrol.app.data.StreamSession =
        (client ?: throw RcException("Configure o PC primeiro.")).openStream(maxWidth, fps, kbps, listener)

    /** Entra no PC como [user] (null = quem estiver na tela de bloqueio). */
    fun unlock(user: com.remotecontrol.app.data.PcUser?) =
        runAction("unlock", if (user != null) "Entrando como ${user.displayName}" else "Fazendo login", user?.sid.orEmpty())

    private fun buildClient(s: Settings) {
        client = if (s.configured) RcClient(s.host, s.port, s.key) else null
    }

    fun setForeground(foreground: Boolean) {
        polling?.cancel()
        polling = null
        if (!foreground) return
        polling = viewModelScope.launch {
            while (isActive) {
                refreshOnce()
                delay(if (_state.value.online == false) 6000 else 3000)
            }
        }
    }

    fun selectTab(tab: Tab) {
        _state.update { it.copy(tab = tab) }
        viewModelScope.launch { refreshOnce() }
    }

    fun openSettings(show: Boolean) {
        if (!show && !_state.value.settings.configured) return
        _state.update { it.copy(showSettings = show) }
    }

    fun refresh() {
        viewModelScope.launch { refreshOnce() }
    }

    private suspend fun refreshOnce() {
        val c = client ?: return
        try {
            val status = c.status()
            rememberWakeInfo(status)
            _state.update { it.copy(status = status, online = true, error = null) }
            when (_state.value.tab) {
                Tab.PROCESSES -> {
                    val list = c.processes()
                    _state.update { it.copy(processes = list) }
                }
                Tab.EVENTS -> {
                    val list = c.events()
                    _state.update { it.copy(events = list) }
                }
                Tab.HOME -> Unit
            }
        } catch (e: RcException) {
            _state.update { it.copy(online = if (e.offline) false else it.online, error = e.message) }
        } catch (e: Exception) {
            _state.update { it.copy(error = e.message ?: e.toString()) }
        }
    }

    /** Guarda o MAC da placa de rede que o celular usa para falar com o PC. */
    private fun rememberWakeInfo(status: Status) {
        val s = _state.value.settings
        val nic = status.network.firstOrNull { s.host in it.ipv4 }
            ?: status.network.firstOrNull { it.mac.isNotBlank() }
            ?: return
        if (nic.mac.isBlank() || (nic.mac == s.mac && nic.broadcast == s.broadcast)) return
        val updated = s.copy(mac = nic.mac, broadcast = nic.broadcast)
        prefs.save(updated)
        _state.update { it.copy(settings = updated) }
    }

    fun runAction(action: String, label: String, target: String = "", force: Boolean = false) {
        val c = client ?: return
        if (_state.value.busy != null) return
        viewModelScope.launch {
            _state.update { it.copy(busy = label) }
            try {
                val r = c.action(action, target, force)
                _messages.emit(r.message)
            } catch (e: Exception) {
                _messages.emit(e.message ?: "Erro")
            } finally {
                _state.update { it.copy(busy = null) }
            }
            refreshOnce()
        }
    }

    fun sendCommand(text: String) {
        val c = client ?: return
        if (text.isBlank() || _state.value.busy != null) return
        viewModelScope.launch {
            _state.update { it.copy(busy = "\"$text\"") }
            try {
                val r = c.command(text)
                _messages.emit(r.message)
            } catch (e: Exception) {
                _messages.emit(e.message ?: "Erro")
            } finally {
                _state.update { it.copy(busy = null) }
            }
            refreshOnce()
        }
    }

    fun wakeOnLan() {
        val s = _state.value.settings
        if (s.mac.isBlank()) {
            viewModelScope.launch { _messages.emit("Conecte ao PC uma vez com ele ligado para o app aprender o MAC.") }
            return
        }
        viewModelScope.launch {
            try {
                WakeOnLan.send(s.mac, s.broadcast)
                _messages.emit("Sinal para ligar enviado. Pode levar um minuto.")
            } catch (e: Exception) {
                _messages.emit("Falha ao enviar: ${e.message}")
            }
        }
    }

    /** Testa a conexão com os dados digitados e salva se der certo. */
    fun saveSettings(host: String, port: Int, key: String, onDone: (Boolean) -> Unit) =
        pair(listOf(host.trim()), port, key, onDone)

    /**
     * Tenta cada endereço (o QR code do PC traz todos) e salva o primeiro que responder.
     * Endereços da rede de casa vêm antes dos do Tailscale.
     */
    fun pair(hosts: List<String>, port: Int, key: String, onDone: (Boolean) -> Unit) {
        viewModelScope.launch {
            var lastError: String? = null
            val ordered = hosts.filter { it.isNotBlank() }.sortedBy { if (isPrivateLan(it)) 0 else 1 }
            for (host in ordered) {
                val test = RcClient(host, port, key)
                try {
                    val status = test.status()
                    val s = _state.value.settings.copy(host = host, port = port, key = key.trim())
                    prefs.save(s)
                    client = test
                    _state.update {
                        it.copy(settings = s, status = status, online = true, error = null, showSettings = false)
                    }
                    rememberWakeInfo(status)
                    _messages.emit("Conectado a ${status.hostname}.")
                    onDone(true)
                    return@launch
                } catch (e: Exception) {
                    lastError = e.message
                }
            }
            _messages.emit(
                if (ordered.size > 1) "Nenhum endereço do PC respondeu. O celular está no mesmo Wi-Fi? ($lastError)"
                else lastError ?: "Erro",
            )
            onDone(false)
        }
    }

    private fun isPrivateLan(ip: String): Boolean {
        val p = ip.split('.').mapNotNull { it.toIntOrNull() }
        if (p.size != 4) return false
        return p[0] == 10 || (p[0] == 192 && p[1] == 168) || (p[0] == 172 && p[1] in 16..31)
    }
}
