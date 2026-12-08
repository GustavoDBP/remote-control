package com.remotecontrol.app

import android.os.Bundle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import androidx.fragment.app.FragmentActivity
import com.remotecontrol.app.ui.App
import com.remotecontrol.app.ui.MainViewModel
import com.remotecontrol.app.ui.RemoteControlTheme

// FragmentActivity: a janela da digital (BiometricPrompt) precisa dela.
class MainActivity : FragmentActivity() {
    private val vm: MainViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            RemoteControlTheme { App(vm) }
        }
    }

    // Só consulta o PC enquanto o app está na tela.
    override fun onStart() {
        super.onStart()
        vm.setForeground(true)
    }

    override fun onStop() {
        vm.setForeground(false)
        super.onStop()
    }
}
