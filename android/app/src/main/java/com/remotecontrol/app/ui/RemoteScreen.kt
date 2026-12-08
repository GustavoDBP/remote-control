package com.remotecontrol.app.ui

import android.graphics.SurfaceTexture
import android.view.InputDevice
import android.view.Surface
import android.view.TextureView
import androidx.compose.foundation.background
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.Mouse
import androidx.compose.material.icons.filled.TouchApp
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.pointer.PointerEventType
import androidx.compose.ui.input.pointer.PointerType
import androidx.compose.ui.input.pointer.isPrimaryPressed
import androidx.compose.ui.input.pointer.isSecondaryPressed
import androidx.compose.ui.input.pointer.isTertiaryPressed
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.remotecontrol.app.data.H264Decoder
import com.remotecontrol.app.data.KeyMap
import com.remotecontrol.app.data.StreamInfo
import com.remotecontrol.app.data.StreamSession
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.delay
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.abs
import kotlin.math.roundToInt

private enum class Quality(val label: String, val maxWidth: Int, val fps: Int, val kbps: Int) {
    FAST("Rápida", 960, 20, 1500),
    NORMAL("Normal", 1280, 24, 3500),
    SHARP("Nítida", 1920, 24, 7000),
}

/** Touchpad: o dedo move o cursor, como no notebook. Toque: o clique cai onde você toca. */
private enum class TouchMode { TOUCHPAD, DIRECT }

/** Liga o decodificador (que precisa da superfície da tela) ao streaming (que chega em outra thread). */
private class VideoSink {
    private val lock = Any()
    private var decoder: H264Decoder? = null
    @Volatile var session: StreamSession? = null
    private var width = 0
    private var height = 0
    val frames = AtomicInteger()
    val bytes = AtomicLong()

    fun attach(surface: Surface) = synchronized(lock) {
        decoder?.release()
        decoder = H264Decoder(surface) { session?.requestKeyframe() }.also { it.setSize(width, height) }
        session?.requestKeyframe()
    }

    fun detach() = synchronized(lock) {
        decoder?.release()
        decoder = null
    }

    fun setSize(w: Int, h: Int) = synchronized(lock) {
        width = w
        height = h
        decoder?.setSize(w, h)
    }

    fun feed(data: ByteArray, key: Boolean, ptsUs: Long) {
        frames.incrementAndGet()
        bytes.addAndGet(data.size.toLong())
        synchronized(lock) { decoder?.feed(data, key, ptsUs) }
    }
}

/**
 * Tela do PC ao vivo (H.264) com controle remoto.
 * - Mouse ligado no celular: mexe o cursor do PC, clica e rola.
 * - Teclado ligado no celular: digita no PC (inclusive atalhos como Ctrl+C).
 * - Dedo: touchpad (padrão) ou toque direto.
 */
@Composable
fun RemoteScreen(state: UiState, vm: MainViewModel, onLogin: () -> Unit, onClose: () -> Unit) {
    var quality by rememberSaveable { mutableStateOf(Quality.NORMAL) }
    var mode by rememberSaveable { mutableStateOf(TouchMode.TOUCHPAD) }
    var info by remember { mutableStateOf<StreamInfo?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    var connecting by remember { mutableStateOf(true) }
    var reconnect by remember { mutableIntStateOf(0) }
    var stats by remember { mutableStateOf("") }
    var lastMessage by remember { mutableStateOf<String?>(null) }
    val sink = remember { VideoSink() }
    val rootFocus = remember { FocusRequester() }
    val imeFocus = remember { FocusRequester() }
    var imeText by remember { mutableStateOf(TextFieldValue("")) }
    val keyboard = LocalSoftwareKeyboardController.current

    LaunchedEffect(Unit) { vm.messages.collect { lastMessage = it } }

    // Abre (e reabre) a conexão quando muda a qualidade ou se pede para reconectar.
    LaunchedEffect(quality, reconnect) {
        error = null
        info = null
        connecting = true
        val listener = object : StreamSession.Listener {
            override fun onInfo(i: StreamInfo) {
                sink.setSize(i.width, i.height)
                info = i
                connecting = false
            }

            override fun onFrame(data: ByteArray, key: Boolean, ptsUs: Long) = sink.feed(data, key, ptsUs)

            override fun onError(message: String) {
                error = message
                connecting = false
            }

            override fun onClosed() {
                connecting = false
            }
        }
        val s = try {
            vm.openStream(quality.maxWidth, quality.fps, quality.kbps, listener)
        } catch (e: Exception) {
            error = e.message ?: "Não consegui conectar."
            connecting = false
            return@LaunchedEffect
        }
        sink.session = s
        s.start()
        try {
            awaitCancellation()
        } finally {
            s.close()
            sink.session = null
        }
    }

    // Quadros e dados por segundo, para saber se a rede está dando conta.
    LaunchedEffect(Unit) {
        while (true) {
            delay(1000)
            val f = sink.frames.getAndSet(0)
            val kb = sink.bytes.getAndSet(0) * 8 / 1000
            val via = if (sink.session?.viaRelay == true) " · nuvem" else " · rede local"
            stats = if (f > 0) "$f qps · ${if (kb >= 1000) "%.1f Mb/s".format(kb / 1000.0) else "$kb kb/s"}$via" else ""
        }
    }

    LaunchedEffect(Unit) { runCatching { rootFocus.requestFocus() } }

    Dialog(
        onDismissRequest = onClose,
        properties = DialogProperties(usePlatformDefaultWidth = false, decorFitsSystemWindows = false),
    ) {
        Box(
            Modifier
                .fillMaxSize()
                .background(Color.Black)
                .focusRequester(rootFocus)
                .focusable()
                .onPreviewKeyEvent { ev ->
                    val ne = ev.nativeKeyEvent
                    // Botão direito de um mouse pode chegar como "voltar": não deixa fechar a tela.
                    if (ne.keyCode == android.view.KeyEvent.KEYCODE_BACK) {
                        return@onPreviewKeyEvent ne.isFromSource(InputDevice.SOURCE_MOUSE)
                    }
                    val s = sink.session ?: return@onPreviewKeyEvent false
                    if (ne.action == android.view.KeyEvent.ACTION_MULTIPLE) return@onPreviewKeyEvent false
                    val k = KeyMap.map(ne.keyCode, ne.scanCode) ?: return@onPreviewKeyEvent false
                    s.key(k.vk, k.scan, k.flags(ne.action == android.view.KeyEvent.ACTION_DOWN))
                    true
                },
        ) {
            // Campo invisível que recebe o texto do teclado na tela do celular.
            BasicTextField(
                value = imeText,
                onValueChange = { v ->
                    if (v.text.isNotEmpty()) sink.session?.text(v.text)
                    imeText = TextFieldValue("", TextRange(0))
                },
                keyboardOptions = KeyboardOptions(
                    autoCorrectEnabled = false,
                    keyboardType = KeyboardType.Password,
                    imeAction = ImeAction.None,
                ),
                modifier = Modifier.size(1.dp).alpha(0f).focusRequester(imeFocus),
            )

            Column(Modifier.fillMaxSize().safeDrawingPadding()) {
                Row(
                    Modifier.fillMaxWidth().padding(horizontal = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    IconButton(onClick = onClose) { Icon(Icons.Filled.Close, "Fechar", tint = Color.White) }
                    Column(Modifier.weight(1f)) {
                        Text(
                            when {
                                info?.onLockScreen == true -> "Tela de bloqueio"
                                info != null -> "Área de trabalho"
                                else -> "Tela do PC"
                            },
                            color = Color.White,
                            style = MaterialTheme.typography.titleSmall,
                        )
                        if (stats.isNotEmpty()) {
                            Text(stats, color = Color.Gray, style = MaterialTheme.typography.labelSmall)
                        }
                    }
                    TextButton(onClick = {
                        quality = Quality.entries[(quality.ordinal + 1) % Quality.entries.size]
                    }) { Text(quality.label, color = Color.White) }
                    IconButton(onClick = {
                        mode = if (mode == TouchMode.TOUCHPAD) TouchMode.DIRECT else TouchMode.TOUCHPAD
                    }) {
                        Icon(
                            if (mode == TouchMode.TOUCHPAD) Icons.Filled.Mouse else Icons.Filled.TouchApp,
                            if (mode == TouchMode.TOUCHPAD) "Modo touchpad" else "Modo toque",
                            tint = Color.White,
                        )
                    }
                    IconButton(onClick = {
                        runCatching { imeFocus.requestFocus() }
                        keyboard?.show()
                    }) { Icon(Icons.Filled.Keyboard, "Teclado", tint = Color.White) }
                }

                Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) {
                    val i = info
                    if (i != null && i.width > 0 && i.height > 0) {
                        Box(
                            Modifier
                                .aspectRatio(i.width.toFloat() / i.height)
                                .remoteInput({ sink.session }, mode, i),
                        ) {
                            AndroidView(
                                factory = { ctx ->
                                    TextureView(ctx).apply {
                                        surfaceTextureListener = object : TextureView.SurfaceTextureListener {
                                            private var surface: Surface? = null
                                            override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                                                surface = Surface(st).also { sink.attach(it) }
                                            }

                                            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) = Unit

                                            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                                                sink.detach()
                                                surface?.release()
                                                surface = null
                                                return true
                                            }

                                            override fun onSurfaceTextureUpdated(st: SurfaceTexture) = Unit
                                        }
                                    }
                                },
                                modifier = Modifier.fillMaxSize(),
                            )
                        }
                    }
                    when {
                        error != null -> Column(
                            Modifier.padding(24.dp),
                            horizontalAlignment = Alignment.CenterHorizontally,
                            verticalArrangement = Arrangement.spacedBy(12.dp),
                        ) {
                            Text(error!!, color = MaterialTheme.colorScheme.error)
                            FilledTonalButton(onClick = { reconnect++ }) { Text("Tentar de novo") }
                        }
                        connecting || info == null -> CircularProgressIndicator(color = Color.White)
                    }
                }

                val hint = when {
                    state.busy != null -> "${state.busy}…"
                    lastMessage != null -> lastMessage!!
                    mode == TouchMode.TOUCHPAD ->
                        "Touchpad: arraste para mover, toque para clicar, dois dedos para rolar ou clique direito. Segure e arraste para arrastar."
                    else -> "Toque: toque para clicar, segure para clique direito, arraste para arrastar, dois dedos para rolar."
                }
                Text(
                    hint,
                    color = Color.Gray,
                    style = MaterialTheme.typography.labelSmall,
                    modifier = Modifier.padding(horizontal = 12.dp),
                )
                Row(
                    Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState())
                        .padding(8.dp),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    val s = sink.session
                    KeyChip("Esc") { s?.tapVk(0x1B) }
                    KeyChip("Tab") { s?.tapVk(0x09) }
                    KeyChip("Win") { s?.tapVk(0x5B, extended = true) }
                    KeyChip("Enter") { s?.tapVk(0x0D) }
                    KeyChip("⌫") { s?.tapVk(0x08) }
                    KeyChip("Alt+Tab") {
                        s?.key(0x12, 0, 1)
                        s?.tapVk(0x09)
                        s?.key(0x12, 0, 0)
                    }
                    Spacer(Modifier.width(6.dp))
                    FilledTonalButton(
                        onClick = {
                            lastMessage = null
                            onLogin()
                        },
                        enabled = state.busy == null && state.online == true,
                    ) { Text("Fazer login") }
                }
            }
        }
    }
}

@Composable
private fun KeyChip(label: String, onClick: () -> Unit) {
    OutlinedButton(onClick = onClick, modifier = Modifier.height(36.dp)) {
        Text(label, color = Color.White, style = MaterialTheme.typography.labelMedium)
    }
}

/**
 * Converte toques e o mouse do celular em mouse do PC.
 * A área deste modificador tem exatamente a proporção do vídeo, então (0,0)-(largura,altura)
 * corresponde à tela inteira do PC.
 */
private fun Modifier.remoteInput(session: () -> StreamSession?, mode: TouchMode, info: StreamInfo): Modifier =
    pointerInput(mode, info) {
        val slop = viewConfiguration.touchSlop
        fun abs16(p: Offset): Pair<Int, Int> {
            val x = (p.x / size.width).coerceIn(0f, 1f)
            val y = (p.y / size.height).coerceIn(0f, 1f)
            return (x * 65535).roundToInt() to (y * 65535).roundToInt()
        }
        // Pixels do PC por pixel do celular, um pouco mais rápido para o touchpad não cansar.
        val speed = (info.screenWidth.toFloat() / size.width.coerceAtLeast(1)) * 1.3f

        var mouseButtons = 0
        var active = false
        var downTime = 0L
        var downPos = Offset.Zero
        var lastPos = Offset.Zero
        var moved = false
        var held = false        // segurou parado (arrastar no touchpad, clique direito no toque)
        var dragging = false
        var maxFingers = 0
        var twoMoved = false
        var lastTwoY: Float? = null
        var scrollAcc = 0f
        var remX = 0f
        var remY = 0f

        awaitPointerEventScope {
            while (true) {
                val waiting = active && !moved && !held && maxFingers == 1
                val ev = if (waiting) {
                    val left = 500 - (System.currentTimeMillis() - downTime)
                    if (left <= 0) null else withTimeoutOrNull(left) { awaitPointerEvent() }
                } else {
                    awaitPointerEvent()
                }
                val s = session()

                if (ev == null) {
                    // Segurou parado por meio segundo.
                    held = true
                    if (mode == TouchMode.TOUCHPAD) {
                        s?.button(0, true)
                        dragging = true
                    } else {
                        s?.button(1, true)
                        s?.button(1, false)
                    }
                    continue
                }

                val first = ev.changes.first()
                if (first.type == PointerType.Mouse) {
                    if (ev.type == PointerEventType.Scroll) {
                        val d = first.scrollDelta
                        if (d.y != 0f) s?.wheel((-d.y * 120).roundToInt())
                        if (d.x != 0f) s?.wheel((d.x * 120).roundToInt(), horizontal = true)
                    } else {
                        val (x, y) = abs16(first.position)
                        s?.mouseAbs(x, y)
                        val b = (if (ev.buttons.isPrimaryPressed) 1 else 0) or
                            (if (ev.buttons.isSecondaryPressed) 2 else 0) or
                            (if (ev.buttons.isTertiaryPressed) 4 else 0)
                        for (i in 0..2) {
                            val bit = 1 shl i
                            if ((b xor mouseButtons) and bit != 0) s?.button(i, b and bit != 0)
                        }
                        mouseButtons = b
                    }
                    ev.changes.forEach { it.consume() }
                    continue
                }

                // Dedos
                val pressed = ev.changes.filter { it.pressed }
                val now = System.currentTimeMillis()
                if (!active && pressed.isNotEmpty()) {
                    active = true
                    downTime = now
                    downPos = pressed[0].position
                    lastPos = downPos
                    moved = false
                    held = false
                    dragging = false
                    maxFingers = pressed.size
                    twoMoved = false
                    lastTwoY = null
                    scrollAcc = 0f
                    remX = 0f
                    remY = 0f
                    if (mode == TouchMode.DIRECT) {
                        val (x, y) = abs16(downPos)
                        s?.mouseAbs(x, y)
                    }
                }
                if (active) {
                    maxFingers = maxOf(maxFingers, pressed.size)
                    if (pressed.size >= 2) {
                        // Dois dedos: rolagem (dedos para baixo = sobe a página, como no celular).
                        val y = pressed.map { it.position.y }.average().toFloat()
                        lastTwoY?.let { prev ->
                            scrollAcc += y - prev
                            if (abs(scrollAcc) > slop) twoMoved = true
                            while (abs(scrollAcc) >= 40f) {
                                val step = if (scrollAcc > 0) 1 else -1
                                s?.wheel(120 * step)
                                scrollAcc -= 40f * step
                            }
                        }
                        lastTwoY = y
                    } else if (pressed.size == 1 && maxFingers == 1) {
                        val p = pressed[0].position
                        val d = p - lastPos
                        lastPos = p
                        if (!moved && (p - downPos).getDistance() > slop) {
                            moved = true
                            if (mode == TouchMode.DIRECT && !held) {
                                s?.button(0, true)
                                dragging = true
                            }
                        }
                        if (moved || held) {
                            if (mode == TouchMode.TOUCHPAD) {
                                remX += d.x * speed
                                remY += d.y * speed
                                val dx = remX.toInt()
                                val dy = remY.toInt()
                                if (dx != 0 || dy != 0) {
                                    s?.mouseRel(dx, dy)
                                    remX -= dx
                                    remY -= dy
                                }
                            } else {
                                val (x, y) = abs16(p)
                                s?.mouseAbs(x, y)
                            }
                        }
                    }
                    if (pressed.isEmpty()) {
                        active = false
                        when {
                            maxFingers >= 2 -> if (!twoMoved && now - downTime < 400) {
                                s?.button(1, true)
                                s?.button(1, false)
                            }
                            dragging -> s?.button(0, false)
                            !moved && !held -> {
                                s?.button(0, true)
                                s?.button(0, false)
                            }
                        }
                        dragging = false
                    }
                }
                ev.changes.forEach { it.consume() }
            }
        }
    }
