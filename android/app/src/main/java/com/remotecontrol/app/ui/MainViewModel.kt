package com.remotecontrol.app.ui

import android.app.Application
import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.remotecontrol.app.data.AppUpdate
import com.remotecontrol.app.data.Connector
import com.remotecontrol.app.data.EventItem
import com.remotecontrol.app.data.Prefs
import com.remotecontrol.app.data.ProcessInfo
import com.remotecontrol.app.data.RcClient
import com.remotecontrol.app.data.RcException
import com.remotecontrol.app.data.Route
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
import kotlinx.coroutines.flow.collectLatest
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
    /** Caminho até o PC: rede local (direto) ou nuvem. */
    val route: Route? = null,
)

class MainViewModel(app: Application) : AndroidViewModel(app) {
    private val prefs = Prefs(app)
    private val _state = MutableStateFlow(UiState())
    val state: StateFlow<UiState> = _state

    private val _messages = MutableSharedFlow<String>(extraBufferCapacity = 8)
    val messages: SharedFlow<String> = _messages

    private var client: RcClient? = null
    private var connector: Connector? = null
    private var routeWatch: Job? = null
    private var polling: Job? = null
    private var idleStop: Job? = null
    private var foreground = false

    // Troca de rede (Wi-Fi <-> dados): testa de novo a conexão direta e reconecta na nuvem.
    private val connectivity = app.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
    private var currentNetwork: Network? = null
    private val networkCallback = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(network: Network) {
            val changed = currentNetwork != null && currentNetwork != network
            currentNetwork = network
            if (changed) connector?.networkChanged()
        }

        override fun onLost(network: Network) {
            if (network == currentNetwork) {
                currentNetwork = null
                connector?.networkChanged()
            }
        }
    }

    init {
        val s = prefs.load()
        _state.update { it.copy(settings = s, showSettings = !s.configured) }
        buildClient(s)
        runCatching { connectivity.registerDefaultNetworkCallback(networkCallback) }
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
        useConnector(if (s.configured) Connector(s) else null, s.key)
    }

    private fun useConnector(c: Connector?, key: String) {
        if (connector !== c) connector?.shutdown()
        connector = c
        client = c?.let { RcClient(it, key) }
        routeWatch?.cancel()
        routeWatch = c?.let { conn ->
            viewModelScope.launch { conn.route.collectLatest { r -> _state.update { it.copy(route = r) } } }
        }
        if (foreground) c?.start()
    }

    override fun onCleared() {
        runCatching { connectivity.unregisterNetworkCallback(networkCallback) }
        connector?.shutdown()
    }

    fun setForeground(foreground: Boolean) {
        this.foreground = foreground
        polling?.cancel()
        polling = null
        idleStop?.cancel()
        if (!foreground) {
            // Fora da tela por um minuto: solta a nuvem (volta rápido se o usuário voltar antes).
            idleStop = viewModelScope.launch {
                delay(60_000)
                connector?.stop()
            }
            return
        }
        connector?.start()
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

    /** Testa a conexão com os dados digitados e salva se der certo. Sem endereço: só pela nuvem. */
    fun saveSettings(host: String, port: Int, key: String, useRelay: Boolean, onDone: (Boolean) -> Unit) {
        val cur = _state.value.settings
        pair(listOf(host.trim()).filter { it.isNotEmpty() }, port, key, useRelay, cur.relayUrl, cur.relayToken, onDone)
    }

    /**
     * Testa os endereços do QR code (rede local) e a nuvem ao mesmo tempo, e salva se o PC responder.
     */
    fun pair(
        hosts: List<String>,
        port: Int,
        key: String,
        relayEnabled: Boolean,
        relayUrl: String,
        relayToken: String,
        onDone: (Boolean) -> Unit,
    ) {
        viewModelScope.launch {
            val ordered = hosts.filter { it.isNotBlank() }.sortedBy { if (isPrivateLan(it)) 0 else 1 }
            val candidate = _state.value.settings.copy(
                host = ordered.firstOrNull().orEmpty(),
                port = port,
                key = key.trim(),
                relayEnabled = relayEnabled,
                relayUrl = relayUrl.ifBlank { Settings.DEFAULT_RELAY_URL },
                relayToken = relayToken,
            )
            if (!candidate.configured) {
                _messages.emit("Digite o endereço do PC ou leia o QR code.")
                onDone(false)
                return@launch
            }
            val test = Connector(candidate, ordered)
            test.start()
            try {
                val status = RcClient(test, candidate.key).status()
                // Guarda o endereço local que respondeu (se for pela nuvem, fica o primeiro do QR code).
                val s = candidate.copy(host = test.lanHost ?: candidate.host)
                prefs.save(s)
                _state.update {
                    it.copy(settings = s, status = status, online = true, error = null, showSettings = false)
                }
                useConnector(test, s.key)
                rememberWakeInfo(status)
                _messages.emit("Conectado a ${status.hostname}" + if (test.route.value == Route.RELAY) " pela nuvem." else ".")
                onDone(true)
            } catch (e: Exception) {
                test.shutdown()
                _messages.emit(e.message ?: "Erro")
                onDone(false)
            }
        }
    }

    private fun isPrivateLan(ip: String): Boolean {
        val p = ip.split('.').mapNotNull { it.toIntOrNull() }
        if (p.size != 4) return false
        return p[0] == 10 || (p[0] == 192 && p[1] == 168) || (p[0] == 172 && p[1] in 16..31)
    }
}
