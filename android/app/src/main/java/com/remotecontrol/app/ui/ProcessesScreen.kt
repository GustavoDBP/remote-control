package com.remotecontrol.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Search
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp

@Composable
fun ProcessesScreen(state: UiState, vm: MainViewModel) {
    var query by rememberSaveable { mutableStateOf("") }
    var byCpu by rememberSaveable { mutableStateOf(false) }
    var confirm by remember { mutableStateOf<Confirmation?>(null) }
    val consoleSession = state.status?.console?.sessionId

    val list = state.processes
        .filter { query.isBlank() || it.exe.contains(query.trim(), ignoreCase = true) || it.pid.toString() == query.trim() }
        .sortedByDescending { if (byCpu) it.cpuPercent ?: 0.0 else it.memoryMb }

    Column(Modifier.fillMaxSize()) {
        OutlinedTextField(
            value = query,
            onValueChange = { query = it },
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
            leadingIcon = { Icon(Icons.Filled.Search, null) },
            placeholder = { Text("Buscar processo") },
            singleLine = true,
        )
        Row(Modifier.padding(horizontal = 16.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(selected = !byCpu, onClick = { byCpu = false }, label = { Text("Memória") })
            FilterChip(selected = byCpu, onClick = { byCpu = true }, label = { Text("CPU") })
            Text(
                "${list.size} processos",
                Modifier.align(Alignment.CenterVertically),
                style = MaterialTheme.typography.bodySmall,
            )
        }
        if (state.processes.isEmpty()) {
            Text("Carregando…", Modifier.padding(16.dp))
        }
        LazyColumn(contentPadding = PaddingValues(bottom = 16.dp)) {
            items(list, key = { it.pid }) { p ->
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clickable {
                            confirm = Confirmation(
                                "Encerrar ${p.exe}?",
                                "PID ${p.pid}. O programa será fechado à força.",
                                "Encerrar",
                            ) { vm.runAction("kill_process", "Encerrando ${p.exe}", p.pid.toString()) }
                        }
                        .padding(horizontal = 16.dp, vertical = 10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Column(Modifier.weight(1f)) {
                        Text(
                            p.exe,
                            fontWeight = if (p.session == consoleSession) FontWeight.SemiBold else FontWeight.Normal,
                        )
                        Text(
                            "PID ${p.pid} • sessão ${p.session}",
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    Column(horizontalAlignment = Alignment.End) {
                        Text(formatMb(p.memoryMb), style = MaterialTheme.typography.bodyMedium)
                        Text("CPU ${formatPercent(p.cpuPercent)}", style = MaterialTheme.typography.bodySmall)
                    }
                }
                HorizontalDivider()
            }
        }
    }
    confirm?.let { ConfirmDialog(it) { confirm = null } }
}
