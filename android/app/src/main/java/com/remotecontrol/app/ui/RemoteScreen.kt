package com.remotecontrol.app.ui

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ActivityInfo
import android.graphics.SurfaceTexture
import android.os.Build
import android.view.InputDevice
import android.view.Surface
import android.view.TextureView
import android.view.ViewGroup
import android.view.WindowManager
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.isImeVisible
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.HelpOutline
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Dialpad
import androidx.compose.material.icons.filled.Fullscreen
import androidx.compose.material.icons.filled.FullscreenExit
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardHide
import androidx.compose.material.icons.filled.Mouse
import androidx.compose.material.icons.filled.ScreenRotation
import androidx.compose.material.icons.filled.TouchApp
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.pointer.PointerEventType
import androidx.compose.ui.input.pointer.PointerInputChange
import androidx.compose.ui.input.pointer.PointerType
import androidx.compose.ui.input.pointer.isPrimaryPressed
import androidx.compose.ui.input.pointer.isSecondaryPressed
import androidx.compose.ui.input.pointer.isTertiaryPressed
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import androidx.compose.ui.window.DialogWindowProvider
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.remotecontrol.app.data.H264Decoder
import com.remotecontrol.app.data.KeyMap
import com.remotecontrol.app.data.StreamInfo
import com.remotecontrol.app.data.StreamSession
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.delay
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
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

    // Onde está o cursor do PC (0..1), para a imagem acompanhar com zoom.
    @Volatile var cursorX = 0f
    @Volatile var cursorY = 0f
    val cursorSeq = AtomicInteger()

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

    fun cursor(x: Float, y: Float) {
        cursorX = x
        cursorY = y
        cursorSeq.incrementAndGet()
    }
}

/**
 * Zoom e posição do vídeo dentro da área da tela.
 * O vídeo cabe inteiro na área (escala 1) e fica em (bx, by) com tamanho (vw, vh).
 * Com zoom, um ponto (u, v) do vídeo aparece em (bx + tx + escala·u, by + ty + escala·v).
 */
private class Viewport {
    var scale by mutableFloatStateOf(1f)
        private set
    var tx by mutableFloatStateOf(0f)
        private set
    var ty by mutableFloatStateOf(0f)
        private set
    var cw = 0f
        private set
    var ch = 0f
        private set
    var vw = 0f
        private set
    var vh = 0f
        private set

    /** O último movimento veio de um mouse de verdade (aí a imagem não corre atrás do cursor). */
    var lastWasMouse = false

    val zoomed get() = scale > 1.01f
    private val bx get() = (cw - vw) / 2
    private val by get() = (ch - vh) / 2

    fun setLayout(cw: Float, ch: Float, vw: Float, vh: Float) {
        if (cw == this.cw && ch == this.ch && vw == this.vw && vh == this.vh) return
        this.cw = cw
        this.ch = ch
        this.vw = vw
        this.vh = vh
        clamp()
    }

    /** Ponto da área da tela -> ponto do vídeo (0..1). */
    fun toVideo(p: Offset): Offset {
        if (vw <= 0f || vh <= 0f) return Offset.Zero
        return Offset((p.x - bx - tx) / scale / vw, (p.y - by - ty) / scale / vh)
    }

    fun zoomBy(factor: Float, focus: Offset) {
        val ns = (scale * factor).coerceIn(1f, MAX_ZOOM)
        val f = ns / scale
        // Mantém parado o ponto entre os dedos.
        tx = focus.x - bx - f * (focus.x - bx - tx)
        ty = focus.y - by - f * (focus.y - by - ty)
        scale = ns
        clamp()
    }

    fun panBy(d: Offset) {
        tx += d.x
        ty += d.y
        clamp()
    }

    fun reset() {
        scale = 1f
        clamp()
    }

    /** Zoom para o vídeo ocupar a área toda (corta as sobras). */
    fun fill() {
        if (vw <= 0f || vh <= 0f) return
        zoomBy(max(cw / vw, ch / vh) / scale, Offset(cw / 2, ch / 2))
    }

    /** Com zoom, move a imagem para o cursor (x, y em 0..1) não sair de vista. */
    fun follow(x: Float, y: Float) {
        if (!zoomed) return
        val cx = bx + tx + scale * x * vw
        val cy = by + ty + scale * y * vh
        val mx = cw * 0.15f
        val my = ch * 0.15f
        if (cx < mx) tx += mx - cx else if (cx > cw - mx) tx -= cx - (cw - mx)
        if (cy < my) ty += my - cy else if (cy > ch - my) ty -= cy - (ch - my)
        clamp()
    }

    private fun clamp() {
        tx = clampAxis(tx, cw, vw, bx)
        ty = clampAxis(ty, ch, vh, by)
    }

    private fun clampAxis(t: Float, c: Float, v: Float, b: Float): Float {
        val s = v * scale
        return if (s <= c) (c - s) / 2 - b else t.coerceIn(c - s - b, -b)
    }

    companion object {
        const val MAX_ZOOM = 5f
    }
}

/**
 * Teclas especiais. Ctrl, Alt, Shift e Win ficam "armadas": valem para a próxima tecla ou clique.
 * Elas só são apertadas no PC junto com essa tecla, então nunca ficam presas.
 */
private class Keys(private val session: () -> StreamSession?) {
    val armed = mutableStateListOf<Int>()

    fun toggle(vk: Int) {
        if (vk in armed) armed.remove(vk) else armed.add(vk)
    }

    private fun flags(vk: Int, down: Boolean) = (if (down) 1 else 0) or (if (vk in EXTENDED) 2 else 0)

    fun pressMods() {
        val s = session() ?: return
        armed.forEach { s.key(it, 0, flags(it, true)) }
    }

    fun releaseMods() {
        val s = session()
        if (s != null) armed.asReversed().forEach { s.key(it, 0, flags(it, false)) }
        armed.clear()
    }

    fun tap(vk: Int) = combo(vk)

    /** Aperta as teclas em ordem e solta ao contrário (Ctrl+C = combo(Ctrl, C)). */
    fun combo(vararg vks: Int) {
        val s = session() ?: return
        pressMods()
        vks.forEach { s.key(it, 0, flags(it, true)) }
        vks.reversed().forEach { s.key(it, 0, flags(it, false)) }
        releaseMods()
    }

    fun click(button: Int) {
        val s = session() ?: return
        pressMods()
        s.button(button, true)
        s.button(button, false)
        releaseMods()
    }

    /** Texto do teclado do celular. Com Ctrl/Alt/Win armadas, letras e números viram teclas (Ctrl+C). */
    fun type(text: String) {
        val s = session() ?: return
        val buf = StringBuilder()
        fun flush() {
            if (buf.isNotEmpty()) {
                s.text(buf.toString())
                buf.clear()
            }
        }
        for (c in text) {
            val vk = when {
                c == '\n' -> 0x0D
                armed.isEmpty() -> 0
                c in 'a'..'z' -> c.uppercaseChar().code
                c in 'A'..'Z' || c in '0'..'9' || c == ' ' -> c.code
                else -> 0
            }
            if (vk != 0) {
                flush()
                tap(vk)
            } else {
                buf.append(c)
            }
        }
        flush()
        if (armed.isNotEmpty()) releaseMods()
    }

    companion object {
        const val CTRL = 0x11
        const val ALT = 0x12
        const val SHIFT = 0x10
        const val WIN = 0x5B
        private val EXTENDED = setOf(0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2D, 0x2E, 0x5B, 0x5C, 0x5D)
    }
}

/** O campo invisível do teclado do celular sempre tem este texto: assim dá para perceber o "apagar". */
private const val IME_SENTINEL = "        "

private fun Context.findActivity(): Activity? {
    var c: Context = this
    while (c is ContextWrapper) {
        if (c is Activity) return c
        c = c.baseContext
    }
    return null
}

/**
 * Tela do PC ao vivo (H.264) com controle remoto, em tela cheia.
 * - Pinça: zoom. Com zoom no modo touchpad, a imagem acompanha o cursor.
 * - Mouse ligado no celular: mexe o cursor do PC, clica e rola.
 * - Teclado ligado no celular ou o da tela: digita no PC (inclusive atalhos como Ctrl+C).
 * - Dedo: touchpad (padrão) ou toque direto.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun RemoteScreen(state: UiState, vm: MainViewModel, onLogin: () -> Unit, onClose: () -> Unit) {
    var quality by rememberSaveable { mutableStateOf(Quality.NORMAL) }
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("remote_screen", Context.MODE_PRIVATE) }
    // Padrão: toque direto (o clique cai onde o dedo toca). A escolha fica guardada.
    var mode by remember {
        mutableStateOf(
            runCatching { TouchMode.valueOf(prefs.getString("mode", null) ?: "DIRECT") }.getOrDefault(TouchMode.DIRECT),
        )
    }
    LaunchedEffect(mode) { prefs.edit().putString("mode", mode.name).apply() }
    var landscape by rememberSaveable { mutableStateOf(true) }
    var keysOpen by rememberSaveable { mutableStateOf(false) }
    var info by remember { mutableStateOf<StreamInfo?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    var connecting by remember { mutableStateOf(true) }
    var reconnect by remember { mutableIntStateOf(0) }
    var stats by remember { mutableStateOf("") }
    var lastMessage by remember { mutableStateOf<String?>(null) }
    var controls by remember { mutableStateOf(true) }
    var poke by remember { mutableIntStateOf(0) }
    var showHelp by remember { mutableStateOf(false) }
    val sink = remember { VideoSink() }
    val view = remember { Viewport() }
    val keys = remember { Keys { sink.session } }
    val rootFocus = remember { FocusRequester() }
    val imeFocus = remember { FocusRequester() }
    var imeText by remember { mutableStateOf(TextFieldValue(IME_SENTINEL, TextRange(IME_SENTINEL.length))) }
    val activity = context.findActivity()

    // A tela do PC é deitada: por padrão a tela gira para paisagem.
    DisposableEffect(activity, landscape) {
        val a = activity
        val old = a?.requestedOrientation
        a?.requestedOrientation =
            if (landscape) ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE else ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        onDispose { if (a != null && old != null) a.requestedOrientation = old }
    }

    LaunchedEffect(Unit) { vm.messages.collect { lastMessage = it } }
    LaunchedEffect(lastMessage) {
        if (lastMessage != null) {
            delay(5000)
            lastMessage = null
        }
    }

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

            override fun onCursor(x: Float, y: Float) = sink.cursor(x, y)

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
            keys.armed.clear()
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

    // Com zoom no modo touchpad, a imagem vai atrás do cursor do PC.
    LaunchedEffect(mode) {
        var seen = sink.cursorSeq.get()
        while (true) {
            delay(33)
            val n = sink.cursorSeq.get()
            if (n != seen) {
                seen = n
                if (mode == TouchMode.TOUCHPAD && !view.lastWasMouse) view.follow(sink.cursorX, sink.cursorY)
            }
        }
    }

    // Os controles somem sozinhos depois de alguns segundos.
    LaunchedEffect(controls, poke, info, showHelp) {
        if (controls && info != null && !showHelp) {
            delay(4000)
            controls = false
        }
    }

    Dialog(
        onDismissRequest = onClose,
        properties = DialogProperties(
            usePlatformDefaultWidth = false,
            decorFitsSystemWindows = false,
            dismissOnBackPress = false,
        ),
    ) {
        ImmersiveWindow()
        val keyboard = LocalSoftwareKeyboardController.current
        val imeVisible = WindowInsets.isImeVisible
        // Voltar: primeiro mostra os controles; com eles na tela, fecha.
        BackHandler {
            if (controls) onClose() else controls = true
        }
        LaunchedEffect(Unit) { runCatching { rootFocus.requestFocus() } }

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
                    val t = v.text
                    if (t != IME_SENTINEL) {
                        val common = t.commonPrefixWith(IME_SENTINEL).length
                        repeat(IME_SENTINEL.length - common) { keys.tap(0x08) }
                        val added = t.substring(common)
                        if (added.isNotEmpty()) keys.type(added)
                    }
                    imeText = TextFieldValue(IME_SENTINEL, TextRange(IME_SENTINEL.length))
                },
                keyboardOptions = KeyboardOptions(
                    autoCorrectEnabled = false,
                    keyboardType = KeyboardType.Password,
                    imeAction = ImeAction.None,
                ),
                modifier = Modifier.size(1.dp).alpha(0f).focusRequester(imeFocus),
            )

            Column(Modifier.fillMaxSize().imePadding()) {
                val i = info
                BoxWithConstraints(
                    Modifier
                        .weight(1f)
                        .fillMaxWidth()
                        .clipToBounds()
                        .then(
                            if (i != null) {
                                Modifier.remoteInput({ sink.session }, mode, i, view, keys) { controls = false }
                            } else {
                                Modifier
                            },
                        ),
                    contentAlignment = Alignment.Center,
                ) {
                    val cw = constraints.maxWidth.toFloat()
                    val ch = constraints.maxHeight.toFloat()
                    if (i != null && i.width > 0 && i.height > 0 && cw > 0f && ch > 0f) {
                        val fit = min(cw / i.width, ch / i.height)
                        val vw = (i.width * fit).roundToInt()
                        val vh = (i.height * fit).roundToInt()
                        SideEffect { view.setLayout(cw, ch, vw.toFloat(), vh.toFloat()) }
                        val density = LocalDensity.current
                        Box(
                            Modifier
                                .size(with(density) { vw.toDp() }, with(density) { vh.toDp() })
                                .graphicsLayer {
                                    transformOrigin = TransformOrigin(0f, 0f)
                                    scaleX = view.scale
                                    scaleY = view.scale
                                    translationX = view.tx
                                    translationY = view.ty
                                },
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
                    // Na tela de bloqueio, o login fica sempre à mão.
                    if (i?.onLockScreen == true && !keysOpen) {
                        FilledTonalButton(
                            onClick = {
                                lastMessage = null
                                onLogin()
                            },
                            enabled = state.busy == null && state.online == true,
                            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 16.dp),
                        ) { Text("Fazer login") }
                    }
                }
                if (keysOpen) {
                    KeysPanel(
                        keys = keys,
                        loginEnabled = state.busy == null && state.online == true,
                        onLogin = {
                            lastMessage = null
                            onLogin()
                        },
                    )
                }
            }

            // Barra de cima: aparece por cima do vídeo e some sozinha.
            if (controls || info == null) {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .background(Color.Black.copy(alpha = 0.7f))
                        .windowInsetsPadding(WindowInsets.safeDrawing.only(WindowInsetsSides.Top + WindowInsetsSides.Horizontal))
                        .padding(horizontal = 4.dp, vertical = 2.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    BarButton(Icons.Filled.Close, "Fechar", onClose)
                    Column(Modifier.weight(1f).padding(horizontal = 4.dp)) {
                        Text(
                            when {
                                info?.onLockScreen == true -> "Tela de bloqueio"
                                info != null -> "Área de trabalho"
                                else -> "Tela do PC"
                            },
                            color = Color.White,
                            style = MaterialTheme.typography.titleSmall,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        if (stats.isNotEmpty()) {
                            Text(
                                stats,
                                color = Color.Gray,
                                style = MaterialTheme.typography.labelSmall,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }
                    TextButton(
                        onClick = {
                            quality = Quality.entries[(quality.ordinal + 1) % Quality.entries.size]
                            poke++
                        },
                        contentPadding = PaddingValues(horizontal = 8.dp),
                    ) { Text(quality.label, color = Color.White) }
                    BarButton(
                        if (mode == TouchMode.TOUCHPAD) Icons.Filled.Mouse else Icons.Filled.TouchApp,
                        if (mode == TouchMode.TOUCHPAD) "Modo touchpad" else "Modo toque",
                    ) {
                        mode = if (mode == TouchMode.TOUCHPAD) TouchMode.DIRECT else TouchMode.TOUCHPAD
                        lastMessage = if (mode == TouchMode.TOUCHPAD) "Touchpad: o dedo move o cursor" else "Toque: o clique vai onde você toca"
                        poke++
                    }
                    BarButton(
                        if (view.zoomed) Icons.Filled.FullscreenExit else Icons.Filled.Fullscreen,
                        if (view.zoomed) "Ver a tela inteira" else "Preencher a tela",
                    ) {
                        if (view.zoomed) view.reset() else view.fill()
                        poke++
                    }
                    BarButton(Icons.Filled.ScreenRotation, "Girar") {
                        landscape = !landscape
                        poke++
                    }
                    BarButton(Icons.Filled.Dialpad, "Teclas especiais") {
                        keysOpen = !keysOpen
                        poke++
                    }
                    BarButton(
                        if (imeVisible) Icons.Filled.KeyboardHide else Icons.Filled.Keyboard,
                        "Teclado",
                    ) {
                        if (imeVisible) {
                            keyboard?.hide()
                            runCatching { rootFocus.requestFocus() }
                        } else {
                            keysOpen = true
                            runCatching { imeFocus.requestFocus() }
                            keyboard?.show()
                        }
                        poke++
                    }
                    BarButton(Icons.AutoMirrored.Filled.HelpOutline, "Ajuda") { showHelp = true }
                }
            } else {
                // Puxador pequeno para trazer a barra de volta.
                Box(
                    Modifier
                        .align(Alignment.TopCenter)
                        .windowInsetsPadding(WindowInsets.safeDrawing.only(WindowInsetsSides.Top))
                        .padding(top = 2.dp)
                        .size(width = 56.dp, height = 22.dp)
                        .clip(RoundedCornerShape(11.dp))
                        .background(Color.Black.copy(alpha = 0.45f))
                        .clickable {
                            controls = true
                            poke++
                        },
                    contentAlignment = Alignment.Center,
                ) {
                    Icon(Icons.Filled.KeyboardArrowDown, "Mostrar controles", tint = Color.White.copy(alpha = 0.8f))
                }
            }

            // Avisos curtos (login, troca de modo).
            val note = state.busy?.let { "$it…" } ?: lastMessage
            if (note != null) {
                Text(
                    note,
                    color = Color.White,
                    style = MaterialTheme.typography.labelMedium,
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .windowInsetsPadding(WindowInsets.safeDrawing.only(WindowInsetsSides.Top))
                        .padding(top = 56.dp, start = 24.dp, end = 24.dp)
                        .clip(RoundedCornerShape(8.dp))
                        .background(Color.Black.copy(alpha = 0.7f))
                        .padding(horizontal = 12.dp, vertical = 6.dp),
                )
            }

            if (showHelp) HelpDialog { showHelp = false }
        }
    }
}

/** Esconde as barras do sistema na janela do diálogo: o vídeo usa a tela toda (até o recorte da câmera). */
@Composable
private fun ImmersiveWindow() {
    val view = LocalView.current
    DisposableEffect(view) {
        val window = (view.parent as? DialogWindowProvider)?.window
        if (window != null) {
            window.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            window.setDimAmount(0f)
            WindowCompat.setDecorFitsSystemWindows(window, false)
            window.attributes = window.attributes.apply {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    // Sem isso a janela do diálogo fica fora da área das barras, mesmo com elas escondidas.
                    fitInsetsTypes = 0
                    fitInsetsSides = 0
                    layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                    layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
                }
            }
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
                window.addFlags(WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS)
            }
            WindowCompat.getInsetsController(window, window.decorView).apply {
                systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                hide(WindowInsetsCompat.Type.systemBars())
            }
        }
        onDispose { }
    }
}

@Composable
private fun BarButton(icon: ImageVector, description: String, onClick: () -> Unit) {
    IconButton(onClick = onClick, modifier = Modifier.size(40.dp)) {
        Icon(icon, description, tint = Color.White)
    }
}

@Composable
private fun KeysPanel(keys: Keys, loginEnabled: Boolean, onLogin: () -> Unit) {
    Column(
        Modifier
            .fillMaxWidth()
            .background(Color(0xFF121212))
            .windowInsetsPadding(WindowInsets.safeDrawing.only(WindowInsetsSides.Horizontal))
            .padding(vertical = 4.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        KeyRow {
            ModChip("Ctrl", Keys.CTRL, keys)
            ModChip("Alt", Keys.ALT, keys)
            ModChip("Shift", Keys.SHIFT, keys)
            ModChip("Win", Keys.WIN, keys)
            Gap()
            KeyChip("Esc") { keys.tap(0x1B) }
            KeyChip("Tab") { keys.tap(0x09) }
            KeyChip("Enter") { keys.tap(0x0D) }
            KeyChip("⌫") { keys.tap(0x08) }
            KeyChip("Del") { keys.tap(0x2E) }
            Gap()
            KeyChip("←") { keys.tap(0x25) }
            KeyChip("↑") { keys.tap(0x26) }
            KeyChip("↓") { keys.tap(0x28) }
            KeyChip("→") { keys.tap(0x27) }
            Gap()
            KeyChip("Home") { keys.tap(0x24) }
            KeyChip("End") { keys.tap(0x23) }
            KeyChip("PgUp") { keys.tap(0x21) }
            KeyChip("PgDn") { keys.tap(0x22) }
        }
        KeyRow {
            KeyChip("Clique") { keys.click(0) }
            KeyChip("Clique direito") { keys.click(1) }
            Gap()
            KeyChip("Iniciar") { keys.tap(Keys.WIN) }
            KeyChip("Alt+Tab") { keys.combo(Keys.ALT, 0x09) }
            KeyChip("Área de trabalho") { keys.combo(Keys.WIN, 'D'.code) }
            KeyChip("Copiar") { keys.combo(Keys.CTRL, 'C'.code) }
            KeyChip("Colar") { keys.combo(Keys.CTRL, 'V'.code) }
            KeyChip("Desfazer") { keys.combo(Keys.CTRL, 'Z'.code) }
            Gap()
            for (n in 1..12) KeyChip("F$n") { keys.tap(0x6F + n) }
            Gap()
            FilledTonalButton(onClick = onLogin, enabled = loginEnabled, modifier = Modifier.height(36.dp)) {
                Text("Fazer login")
            }
        }
    }
}

@Composable
private fun KeyRow(content: @Composable RowScope.() -> Unit) {
    Row(
        Modifier
            .fillMaxWidth()
            .horizontalScroll(rememberScrollState())
            .padding(horizontal = 8.dp),
        horizontalArrangement = Arrangement.spacedBy(6.dp),
        verticalAlignment = Alignment.CenterVertically,
        content = content,
    )
}

@Composable
private fun Gap() = Spacer(Modifier.width(6.dp))

@Composable
private fun KeyChip(label: String, onClick: () -> Unit) {
    OutlinedButton(
        onClick = onClick,
        modifier = Modifier.height(36.dp),
        contentPadding = PaddingValues(horizontal = 12.dp),
    ) {
        Text(label, color = Color.White, style = MaterialTheme.typography.labelMedium)
    }
}

/** Tecla modificadora: acesa = vale para a próxima tecla ou clique. */
@Composable
private fun ModChip(label: String, vk: Int, keys: Keys) {
    val on = vk in keys.armed
    OutlinedButton(
        onClick = { keys.toggle(vk) },
        modifier = Modifier.height(36.dp),
        contentPadding = PaddingValues(horizontal = 12.dp),
        colors = if (on) {
            ButtonDefaults.outlinedButtonColors(containerColor = MaterialTheme.colorScheme.primary)
        } else {
            ButtonDefaults.outlinedButtonColors()
        },
    ) {
        Text(
            label,
            color = if (on) MaterialTheme.colorScheme.onPrimary else Color.White,
            style = MaterialTheme.typography.labelMedium,
        )
    }
}

@Composable
private fun HelpDialog(onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        confirmButton = { TextButton(onClick = onDismiss) { Text("Entendi") } },
        title = { Text("Como usar") },
        text = {
            Column(
                Modifier.verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Text("Zoom: abra ou feche dois dedos (pinça). Para mover a imagem com zoom, faça a pinça e arraste, ou arraste com três dedos. No modo touchpad, a imagem acompanha o cursor.")
                Text("Touchpad (ícone de mouse): arraste para mover o cursor, toque para clicar, segure e arraste para arrastar.")
                Text("Toque (ícone de mão): o clique cai onde você toca. Segure para o clique direito.")
                Text("Nos dois modos: dois dedos para cima ou para baixo rolam a página. Toque com dois dedos = clique direito. Com três dedos = clique do meio.")
                Text("Teclado: abre o teclado do celular e a barra de teclas. Ctrl, Alt, Shift e Win acesos valem para a próxima tecla ou clique.")
                Text("Mouse e teclado ligados no celular (USB ou Bluetooth) funcionam direto.")
                Text("A barra de cima some sozinha. Toque no puxador no alto, ou em voltar, para ela aparecer.")
            }
        },
    )
}

private enum class Multi { NONE, UNDECIDED, SCROLL, ZOOM, PAN }

private fun centroid(ps: List<PointerInputChange>): Offset {
    var x = 0f
    var y = 0f
    ps.forEach {
        x += it.position.x
        y += it.position.y
    }
    return Offset(x / ps.size, y / ps.size)
}

private fun spread(ps: List<PointerInputChange>, c: Offset): Float =
    ps.map { (it.position - c).getDistance() }.average().toFloat()

/**
 * Converte toques e o mouse do celular em mouse do PC, e cuida do zoom.
 * Este modificador fica na área inteira do vídeo; o Viewport diz onde o vídeo está nela.
 */
private fun Modifier.remoteInput(
    session: () -> StreamSession?,
    mode: TouchMode,
    info: StreamInfo,
    view: Viewport,
    keys: Keys,
    onTouch: () -> Unit,
): Modifier = pointerInput(mode, info) {
    val slop = viewConfiguration.touchSlop
    fun abs16(p: Offset): Pair<Int, Int> {
        val v = view.toVideo(p)
        return (v.x.coerceIn(0f, 1f) * 65535).roundToInt() to (v.y.coerceIn(0f, 1f) * 65535).roundToInt()
    }
    // Pixels do PC por pixel do celular, um pouco mais rápido para o touchpad não cansar.
    // Com zoom, fica mais fino.
    fun speed() = info.screenWidth.toFloat() / (view.vw * view.scale).coerceAtLeast(1f) * 1.3f
    fun press(s: StreamSession?, b: Int) {
        keys.pressMods()
        s?.button(b, true)
    }
    fun release(s: StreamSession?, b: Int) {
        s?.button(b, false)
        keys.releaseMods()
    }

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
    var scrollAcc = 0f
    var remX = 0f
    var remY = 0f
    var multi = Multi.NONE
    var lastCount = 0
    var startSpread = 0f
    var startCentroid = Offset.Zero
    var lastSpread = 0f
    var lastCentroid = Offset.Zero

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
                    press(s, 0)
                    dragging = true
                } else {
                    keys.click(1)
                }
                continue
            }

            val first = ev.changes.first()
            if (first.type == PointerType.Mouse) {
                view.lastWasMouse = true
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
                        if ((b xor mouseButtons) and bit != 0) {
                            if (b and bit != 0) press(s, i) else release(s, i)
                        }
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
                view.lastWasMouse = false
                onTouch()
                active = true
                downTime = now
                downPos = pressed[0].position
                lastPos = downPos
                moved = false
                held = false
                dragging = false
                maxFingers = pressed.size
                twoMoved = false
                scrollAcc = 0f
                remX = 0f
                remY = 0f
                multi = Multi.NONE
                lastCount = 0
                if (mode == TouchMode.DIRECT) {
                    val (x, y) = abs16(downPos)
                    s?.mouseAbs(x, y)
                }
            }
            if (active) {
                maxFingers = maxOf(maxFingers, pressed.size)
                if (pressed.size >= 2) {
                    if (dragging) {
                        release(s, 0)
                        dragging = false
                    }
                    val c = centroid(pressed)
                    val sp = spread(pressed, c)
                    if (multi == Multi.NONE) {
                        multi = if (pressed.size >= 3) Multi.PAN else Multi.UNDECIDED
                        startSpread = sp
                        startCentroid = c
                        lastSpread = sp
                        lastCentroid = c
                        lastCount = pressed.size
                    } else if (pressed.size != lastCount) {
                        // Entrou ou saiu um dedo: recomeça a conta para a imagem não pular.
                        lastSpread = sp
                        lastCentroid = c
                        lastCount = pressed.size
                        if (pressed.size >= 3 && multi != Multi.ZOOM) multi = Multi.PAN
                    }
                    if (multi == Multi.UNDECIDED) {
                        // Os dedos se afastaram ou se aproximaram: zoom. Andaram juntos: rolagem.
                        if (abs(sp - startSpread) > slop) {
                            multi = Multi.ZOOM
                            twoMoved = true
                        } else if ((c - startCentroid).getDistance() > slop) {
                            multi = Multi.SCROLL
                            twoMoved = true
                        }
                    }
                    when (multi) {
                        Multi.ZOOM -> {
                            if (lastSpread > 1f) view.zoomBy(sp / lastSpread, c)
                            view.panBy(c - lastCentroid)
                        }
                        Multi.PAN -> {
                            if ((c - startCentroid).getDistance() > slop) twoMoved = true
                            view.panBy(c - lastCentroid)
                        }
                        Multi.SCROLL -> {
                            // Dedos para baixo = sobe a página, como no celular.
                            scrollAcc += c.y - lastCentroid.y
                            while (abs(scrollAcc) >= 40f) {
                                val step = if (scrollAcc > 0) 1 else -1
                                s?.wheel(120 * step)
                                scrollAcc -= 40f * step
                            }
                        }
                        else -> Unit
                    }
                    lastSpread = sp
                    lastCentroid = c
                } else if (pressed.size == 1 && maxFingers == 1) {
                    val p = pressed[0].position
                    val d = p - lastPos
                    lastPos = p
                    if (!moved && (p - downPos).getDistance() > slop) {
                        moved = true
                        if (mode == TouchMode.DIRECT && !held) {
                            press(s, 0)
                            dragging = true
                        }
                    }
                    if (moved || held) {
                        if (mode == TouchMode.TOUCHPAD) {
                            val k = speed()
                            remX += d.x * k
                            remY += d.y * k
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
                } else if (pressed.size == 1) {
                    lastCount = 1  // saiu um dedo do gesto de dois: se voltar, recomeça sem pulo
                }
                if (pressed.isEmpty()) {
                    active = false
                    when {
                        maxFingers >= 2 -> if (!twoMoved && now - downTime < 400) {
                            keys.click(if (maxFingers == 2) 1 else 2)
                        }
                        dragging -> release(s, 0)
                        !moved && !held -> keys.click(0)
                    }
                    dragging = false
                }
            }
            ev.changes.forEach { it.consume() }
        }
    }
}
