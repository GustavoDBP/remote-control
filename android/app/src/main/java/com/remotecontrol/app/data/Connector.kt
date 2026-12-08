package com.remotecontrol.app.data

import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket

enum class Route { LAN, RELAY }

/**
 * Escolhe o caminho até o PC sem o usuário esperar:
 * - Ao abrir o app, testa a rede local e conecta na nuvem ao mesmo tempo.
 * - Se o PC responde na rede local, os pedidos vão direto (mais rápido).
 * - Senão, vão pela nuvem assim que ela estiver pronta. Não espera a rede local desistir.
 * - Quando o celular troca de rede, testa tudo de novo.
 */
class Connector(private val settings: Settings, extraHosts: List<String> = emptyList()) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val relay: RelayLink? =
        if (settings.relayActive) RelayLink(settings.relayUrl, settings.key, settings.relayToken) else null
    private val savedHosts = (listOf(settings.host) + extraHosts).map { it.trim() }.filter { it.isNotEmpty() }.distinct()

    /** Endereço local que respondeu por último (null = rede local indisponível ou ainda testando). */
    @Volatile var lanHost: String? = null
        private set
    @Volatile private var lanPort = settings.port
    @Volatile private var probing: Job? = null
    @Volatile private var lastProbe = 0L
    @Volatile private var started = false

    private val _route = MutableStateFlow<Route?>(null)

    /** Caminho do último pedido. */
    val route: StateFlow<Route?> = _route
    val relayStatus: StateFlow<RelayStatus>? = relay?.status
    val hasRelay get() = relay != null

    init {
        // O PC contou pela nuvem os IPs dele: tenta a conexão direta com eles.
        relay?.let { r ->
            scope.launch {
                var lastLan: List<String> = emptyList()
                r.status.collect { st ->
                    val lan = st.agent?.lan.orEmpty()
                    if (started && lanHost == null && lan.isNotEmpty() && lan != lastLan) probe(force = true)
                    lastLan = lan
                }
            }
        }
    }

    fun start() {
        started = true
        relay?.start()
        probe(force = true)
    }

    fun stop() {
        started = false
        relay?.stop()
        probing?.cancel()
    }

    fun shutdown() {
        stop()
        relay?.shutdown()
        scope.cancel()
    }

    /** O celular trocou de rede (Wi-Fi, dados): o caminho bom pode ter mudado. */
    fun networkChanged() {
        if (!started) return
        lanHost = null
        probing?.cancel()
        probing = null
        probe(force = true)
        relay?.reconnectNow()
    }

    /**
     * Abre uma conexão com o PC: 0 = API, 1 = streaming da tela. Bloqueia (chame fora da thread principal).
     * Lança RcException(offline = true) se não houver caminho.
     */
    fun open(which: Int): Conn {
        if (!started) start()
        val t0 = System.currentTimeMillis()
        var lastError: Exception? = null
        while (true) {
            val host = lanHost
            if (host != null) {
                try {
                    val c = SocketConn.connect(host, lanPort + which, 1500, video = which == 1)
                    _route.value = Route.LAN
                    return c
                } catch (e: IOException) {
                    lastError = e
                    if (lanHost == host) lanHost = null
                    probe(force = true)
                }
            }

            val r = relay
            if (r == null) {
                // Sem nuvem: só o endereço salvo, como nas versões antigas.
                val h = savedHosts.firstOrNull() ?: throw RcException("Configure o endereço do PC.")
                val c = SocketConn.connect(h, settings.port + which, 4000, video = which == 1)
                lanHost = h
                lanPort = settings.port
                _route.value = Route.LAN
                return c
            }

            if (r.ready) {
                try {
                    val c = r.open(which)
                    _route.value = Route.RELAY
                    // Pela nuvem: de vez em quando confere se a rede local voltou (chegou em casa).
                    if (System.currentTimeMillis() - lastProbe > 30_000) probe(force = false)
                    return c
                } catch (e: IOException) {
                    lastError = e
                }
            }

            // Desiste logo quando já sabemos que não há caminho, sem fazer o usuário esperar.
            val st = r.status.value
            val probeDone = probing?.isActive != true
            val elapsed = System.currentTimeMillis() - t0
            val known = probeDone && lanHost == null &&
                ((st.connected && !st.pcOnline) || (!st.connected && st.error != null && elapsed > 1500))
            if (known || elapsed > 10_000) {
                throw RcException(
                    st.error ?: lastError?.message?.let { "Sem conexão com o PC ($it)." } ?: "Sem conexão com o PC.",
                    offline = true,
                )
            }
            Thread.sleep(25)
        }
    }

    /** Testa a rede local em paralelo, em todos os endereços conhecidos. O primeiro que responder vale. */
    private fun probe(force: Boolean) {
        if (!started) return
        if (probing?.isActive == true) return
        if (!force && System.currentTimeMillis() - lastProbe < 30_000) return
        lastProbe = System.currentTimeMillis()
        val agent = relay?.status?.value?.agent
        val candidates = (savedHosts.map { it to settings.port } + agent?.lan.orEmpty().map { it to agent!!.port })
            .distinctBy { it.first }
        if (candidates.isEmpty()) return
        probing = scope.launch {
            val winner = CompletableDeferred<Pair<String, Int>>()
            val jobs = candidates.map { c ->
                launch { if (isOurPc(c.first, c.second)) winner.complete(c) }
            }
            val found = withTimeoutOrNull(2500) { winner.await() }
            jobs.forEach { it.cancel() }
            if (found != null) {
                lanPort = found.second
                lanHost = found.first
            }
        }
    }

    /** Conecta e pergunta /api/ping (sem assinatura) para ter certeza que é o Remote Control. */
    private fun isOurPc(host: String, port: Int): Boolean = try {
        Socket().use { s ->
            s.connect(InetSocketAddress(host, port), 1200)
            s.soTimeout = 1500
            s.getOutputStream().apply {
                write("GET /api/ping HTTP/1.1\r\nHost: $host\r\nConnection: close\r\n\r\n".toByteArray())
                flush()
            }
            val text = s.getInputStream().readBytes().toString(Charsets.UTF_8)
            text.contains("remote-control")
        }
    } catch (_: Exception) {
        false
    }
}
