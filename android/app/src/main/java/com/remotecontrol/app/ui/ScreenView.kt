package com.remotecontrol.app.ui

import android.graphics.BitmapFactory
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.rememberTransformableState
import androidx.compose.foundation.gestures.transformable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.LockOpen
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext

/**
 * Mostra a tela do PC (inclusive a de bloqueio). No modo ao vivo pede uma foto nova a cada segundo.
 * Dois dedos dão zoom; dois toques voltam ao normal.
 */
@Composable
fun ScreenView(state: UiState, vm: MainViewModel, onLogin: () -> Unit, onClose: () -> Unit) {
    var image by remember { mutableStateOf<ImageBitmap?>(null) }
    var error by remember { mutableStateOf<String?>(null) }
    var loading by remember { mutableStateOf(false) }
    var live by remember { mutableStateOf(true) }
    var refresh by remember { mutableIntStateOf(0) }
    var lastAt by remember { mutableLongStateOf(0L) }
    var lastMessage by remember { mutableStateOf<String?>(null) }
    var scale by remember { mutableStateOf(1f) }
    var offset by remember { mutableStateOf(Offset.Zero) }
    val zoom = rememberTransformableState { zoomChange, panChange, _ ->
        scale = (scale * zoomChange).coerceIn(1f, 6f)
        offset = if (scale == 1f) Offset.Zero else offset + panChange
    }

    // Resultado das ações (ex.: login) aparece aqui, já que o aviso normal fica atrás desta tela.
    LaunchedEffect(Unit) {
        vm.messages.collect { lastMessage = it }
    }

    LaunchedEffect(live, refresh) {
        while (true) {
            loading = true
            try {
                val bytes = vm.screenshot()
                val bmp = withContext(Dispatchers.Default) { BitmapFactory.decodeByteArray(bytes, 0, bytes.size) }
                if (bmp != null) {
                    image = bmp.asImageBitmap()
                    error = null
                    lastAt = System.currentTimeMillis()
                } else {
                    error = "A imagem veio estragada."
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                error = e.message ?: "Erro ao buscar a tela."
            }
            loading = false
            if (!live) break
            delay(if (error == null) 1000 else 3000)
        }
    }

    Dialog(onDismissRequest = onClose, properties = DialogProperties(usePlatformDefaultWidth = false)) {
        Column(
            Modifier
                .fillMaxSize()
                .background(Color.Black)
                .safeDrawingPadding(),
        ) {
            Row(
                Modifier.fillMaxWidth().padding(horizontal = 8.dp, vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                IconButton(onClick = onClose) { Icon(Icons.Filled.Close, "Fechar", tint = Color.White) }
                Text("Tela do PC", color = Color.White, style = MaterialTheme.typography.titleMedium)
                Spacer(Modifier.weight(1f))
                if (loading) CircularProgressIndicator(Modifier.size(18.dp), color = Color.White, strokeWidth = 2.dp)
                Spacer(Modifier.width(8.dp))
                Text("Ao vivo", color = Color.White, style = MaterialTheme.typography.bodyMedium)
                Spacer(Modifier.width(6.dp))
                Switch(checked = live, onCheckedChange = { live = it })
                IconButton(onClick = { refresh++ }, enabled = !live) {
                    Icon(Icons.Filled.Refresh, "Atualizar", tint = if (live) Color.Gray else Color.White)
                }
            }

            Box(
                Modifier
                    .weight(1f)
                    .fillMaxWidth()
                    .pointerInput(Unit) {
                        detectTapGestures(onDoubleTap = {
                            scale = 1f
                            offset = Offset.Zero
                        })
                    }
                    .transformable(zoom),
                contentAlignment = Alignment.Center,
            ) {
                val img = image
                if (img != null) {
                    Image(
                        bitmap = img,
                        contentDescription = "Tela do PC",
                        contentScale = ContentScale.Fit,
                        modifier = Modifier
                            .fillMaxSize()
                            .graphicsLayer(
                                scaleX = scale,
                                scaleY = scale,
                                translationX = offset.x,
                                translationY = offset.y,
                            ),
                    )
                } else if (error == null) {
                    CircularProgressIndicator(color = Color.White)
                }
            }

            Column(
                Modifier.fillMaxWidth().padding(12.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                val info = when {
                    error != null -> error!!
                    state.busy != null -> "${state.busy}…"
                    lastMessage != null -> lastMessage!!
                    lastAt > 0 -> "Atualizada às " + java.text.SimpleDateFormat("HH:mm:ss", java.util.Locale.getDefault())
                        .format(java.util.Date(lastAt)) + ". Dois dedos dão zoom."
                    else -> "Buscando a tela…"
                }
                Text(
                    info,
                    color = if (error != null) MaterialTheme.colorScheme.error else Color.White,
                    style = MaterialTheme.typography.bodySmall,
                )
                FilledTonalButton(
                    onClick = {
                        lastMessage = null
                        onLogin()
                    },
                    enabled = state.busy == null && state.online == true,
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Icon(Icons.Filled.LockOpen, null, Modifier.size(18.dp))
                    Spacer(Modifier.width(6.dp))
                    Text("Fazer login")
                }
            }
        }
    }
}
