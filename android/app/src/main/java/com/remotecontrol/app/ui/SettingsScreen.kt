package com.remotecontrol.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.QrCodeScanner
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import com.google.mlkit.vision.barcode.common.Barcode
import com.google.mlkit.vision.codescanner.GmsBarcodeScannerOptions
import com.google.mlkit.vision.codescanner.GmsBarcodeScanning
import com.remotecontrol.app.data.Settings
import com.remotecontrol.app.data.parsePairUri
import kotlinx.coroutines.launch

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun SettingsScreen(
    settings: Settings,
    canGoBack: Boolean,
    snackbar: SnackbarHostState,
    onBack: () -> Unit,
    onSave: (host: String, port: Int, key: String, onDone: (Boolean) -> Unit) -> Unit,
    onPair: (hosts: List<String>, port: Int, key: String, onDone: (Boolean) -> Unit) -> Unit,
    appVersion: String,
    pcVersion: String?,
    checkingUpdates: Boolean,
    onCheckUpdates: () -> Unit,
    requireBiometric: Boolean,
    onRequireBiometric: (Boolean) -> Unit,
) {
    var host by rememberSaveable { mutableStateOf(settings.host) }
    var port by rememberSaveable { mutableStateOf(settings.port.toString()) }
    var key by rememberSaveable { mutableStateOf(settings.key) }
    var testing by rememberSaveable { mutableStateOf(false) }
    val context = LocalContext.current
    val scope = rememberCoroutineScope()

    fun scanQr() {
        val options = GmsBarcodeScannerOptions.Builder()
            .setBarcodeFormats(Barcode.FORMAT_QR_CODE)
            .build()
        GmsBarcodeScanning.getClient(context, options).startScan()
            .addOnSuccessListener { barcode ->
                val info = parsePairUri(barcode.rawValue.orEmpty())
                if (info == null) {
                    scope.launch { snackbar.showSnackbar("Este QR code não é do Remote Control.") }
                    return@addOnSuccessListener
                }
                host = info.hosts.first()
                port = info.port.toString()
                key = info.key
                testing = true
                onPair(info.hosts, info.port, info.key) { testing = false }
            }
            .addOnFailureListener { e ->
                scope.launch { snackbar.showSnackbar("Não consegui abrir o leitor de QR code: ${e.message}") }
            }
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text("Conectar ao PC") },
                navigationIcon = {
                    if (canGoBack) {
                        IconButton(onClick = onBack) { Icon(Icons.AutoMirrored.Filled.ArrowBack, "Voltar") }
                    }
                },
            )
        },
        snackbarHost = { SnackbarHost(snackbar) },
    ) { padding ->
        Column(
            Modifier
                .padding(padding)
                .fillMaxSize()
                .verticalScroll(rememberScrollState())
                .padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Text(
                "No PC, abra o Remote Control. Na aba \"Conexão\" aparece um QR code.",
                style = MaterialTheme.typography.bodyMedium,
            )
            Button(
                onClick = { scanQr() },
                enabled = !testing,
                modifier = Modifier.fillMaxWidth().height(56.dp),
            ) {
                Icon(Icons.Filled.QrCodeScanner, null)
                Spacer(Modifier.width(8.dp))
                Text(if (testing) "Conectando…" else "Ler QR code do PC")
            }

            Spacer(Modifier.height(8.dp))
            HorizontalDivider()
            Text("Ou digite os dados", style = MaterialTheme.typography.titleSmall)
            OutlinedTextField(
                value = host,
                onValueChange = { host = it },
                label = { Text("Endereço do PC (ex.: 192.168.0.10)") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri),
                modifier = Modifier.fillMaxWidth(),
            )
            OutlinedTextField(
                value = port,
                onValueChange = { v -> port = v.filter { it.isDigit() }.take(5) },
                label = { Text("Porta") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                modifier = Modifier.fillMaxWidth(),
            )
            OutlinedTextField(
                value = key,
                onValueChange = { key = it },
                label = { Text("Chave (ex.: ABCD-EFGH-...)") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters),
                modifier = Modifier.fillMaxWidth(),
            )
            OutlinedButton(
                onClick = {
                    testing = true
                    onSave(host, port.toIntOrNull() ?: 8765, key) { testing = false }
                },
                enabled = !testing && host.isNotBlank() && key.isNotBlank(),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text("Testar e salvar")
            }
            Text(
                "Fora de casa: instale o Tailscale no PC e no celular. O QR code já inclui o endereço do Tailscale.",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )

            Spacer(Modifier.height(8.dp))
            HorizontalDivider()
            Text("Segurança", style = MaterialTheme.typography.titleSmall)
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text("Pedir a digital para entrar no PC", style = MaterialTheme.typography.bodyMedium)
                    Text(
                        "Antes de fazer login, o celular confirma que é você (digital, rosto ou o bloqueio do celular).",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                androidx.compose.material3.Switch(checked = requireBiometric, onCheckedChange = onRequireBiometric)
            }

            Spacer(Modifier.height(8.dp))
            HorizontalDivider()
            Text("Versões", style = MaterialTheme.typography.titleSmall)
            Text("App: $appVersion", style = MaterialTheme.typography.bodyMedium)
            if (pcVersion != null) Text("PC: $pcVersion", style = MaterialTheme.typography.bodyMedium)
            OutlinedButton(
                onClick = onCheckUpdates,
                enabled = !checkingUpdates,
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text(if (checkingUpdates) "Buscando…" else "Buscar atualizações")
            }
        }
    }
}
