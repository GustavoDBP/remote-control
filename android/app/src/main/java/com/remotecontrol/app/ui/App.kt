package com.remotecontrol.app.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.History
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Memory
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.ExperimentalMaterial3Api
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
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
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
            settings = state.settings,
            canGoBack = state.settings.configured,
            snackbar = snackbar,
            onBack = { vm.openSettings(false) },
            onSave = vm::saveSettings,
            onPair = { info, done ->
                vm.pair(info.hosts, info.port, info.key, info.relayEnabled, info.relayUrl, info.relayToken, done)
            },
            appVersion = com.remotecontrol.app.data.Updater.currentVersion,
            pcVersion = state.status?.version,
            checkingUpdates = state.checkingUpdates,
            onCheckUpdates = vm::checkUpdates,
        )
        return
    }

    Scaffold(
        topBar = {
            TopAppBar(
                title = { Text(state.status?.hostname ?: "Remote Control") },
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
