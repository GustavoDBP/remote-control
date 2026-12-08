package com.remotecontrol.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.ArrowDropDown
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.Computer
import androidx.compose.material.icons.filled.History
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Memory
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.style.TextOverflow
import androidx.lifecycle.compose.collectAsStateWithLifecycle

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun App(vm: MainViewModel) {
    val state by vm.state.collectAsStateWithLifecycle()
    val snackbar = remember { SnackbarHostState() }
    LaunchedEffect(Unit) {
        vm.messages.collect { snackbar.showSnackbar(it) }
    }

    if (state.showSettings) {
        SettingsScreen(
            settings = if (state.adding) com.remotecontrol.app.data.Settings() else state.settings,
            adding = state.adding,
            canGoBack = state.settings.configured,
            onRemove = if (!state.adding && state.pcs.any { it.id == state.settings.id }) {
                { vm.removePc(state.settings.id) }
            } else null,
            snackbar = snackbar,
            onBack = { vm.openSettings(false) },
            onSave = vm::saveSettings,
            onPair = { info, done ->
                vm.pair(info.hosts, info.port, info.key, info.relayEnabled, info.relayUrl, info.relayToken, done)
            },
            appVersion = com.remotecontrol.app.data.Updater.currentVersion,
            pcVersion = if (state.adding) null else state.status?.version,
            checkingUpdates = state.checkingUpdates,
            onCheckUpdates = vm::checkUpdates,
        )
        return
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { PcSwitcher(state, onSelect = vm::selectPc, onAdd = vm::addPc) },
                actions = {
                    IconButton(onClick = vm::refresh) { Icon(Icons.Filled.Refresh, "Atualizar") }
                    IconButton(onClick = { vm.openSettings(true) }) { Icon(Icons.Filled.Settings, "Configurações") }
                },
            )
        },
        bottomBar = {
            NavigationBar {
                NavigationBarItem(
                    selected = state.tab == Tab.HOME,
                    onClick = { vm.selectTab(Tab.HOME) },
                    icon = { Icon(Icons.Filled.Home, null) },
                    label = { Text("Início") },
                )
                NavigationBarItem(
                    selected = state.tab == Tab.PROCESSES,
                    onClick = { vm.selectTab(Tab.PROCESSES) },
                    icon = { Icon(Icons.Filled.Memory, null) },
                    label = { Text("Processos") },
                )
                NavigationBarItem(
                    selected = state.tab == Tab.EVENTS,
                    onClick = { vm.selectTab(Tab.EVENTS) },
                    icon = { Icon(Icons.Filled.History, null) },
                    label = { Text("Eventos") },
                )
            }
        },
        snackbarHost = { SnackbarHost(snackbar) },
    ) { padding ->
        Column(Modifier.padding(padding).fillMaxSize()) {
            if (state.busy != null) {
                LinearProgressIndicator(Modifier.fillMaxWidth())
            }
            Box(Modifier.fillMaxSize()) {
                when (state.tab) {
                    Tab.HOME -> HomeScreen(state, vm)
                    Tab.PROCESSES -> ProcessesScreen(state, vm)
                    Tab.EVENTS -> EventsScreen(state)
                }
            }
        }
    }
}

/** Nome do PC no topo. Tocando, mostra os outros PCs e a opção de adicionar mais um. */
@Composable
private fun PcSwitcher(state: UiState, onSelect: (String) -> Unit, onAdd: () -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            modifier = Modifier.clickable { open = true },
        ) {
            Text(
                state.status?.hostname ?: state.settings.displayName,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                modifier = Modifier.weight(1f, fill = false),
            )
            Icon(Icons.Filled.ArrowDropDown, "Trocar de PC")
        }
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            for (pc in state.pcs) {
                DropdownMenuItem(
                    text = { Text(pc.displayName) },
                    leadingIcon = {
                        if (pc.id == state.settings.id) Icon(Icons.Filled.Check, null)
                        else Icon(Icons.Filled.Computer, null)
                    },
                    onClick = {
                        open = false
                        onSelect(pc.id)
                    },
                )
            }
            HorizontalDivider()
            DropdownMenuItem(
                text = { Text("Adicionar PC") },
                leadingIcon = { Icon(Icons.Filled.Add, null) },
                onClick = {
                    open = false
                    onAdd()
                },
            )
        }
    }
}

