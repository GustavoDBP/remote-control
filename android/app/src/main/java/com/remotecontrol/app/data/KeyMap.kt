package com.remotecontrol.app.data

import android.view.KeyEvent

/**
 * Converte uma tecla do Android numa tecla do Windows.
 *
 * Teclado físico (USB ou Bluetooth): usa o scancode, a posição da tecla. O PC aplica o layout dele
 * (ABNT2, por exemplo), como se o teclado estivesse ligado nele. Sem scancode (teclas do teclado na tela,
 * como apagar e Enter): usa o código virtual da tecla.
 */
object KeyMap {
    data class WinKey(val vk: Int, val scan: Int, val extended: Boolean, val useScan: Boolean) {
        fun flags(down: Boolean) = (if (down) 1 else 0) or (if (extended) 2 else 0) or (if (useScan) 4 else 0)
    }

    fun map(keyCode: Int, scanCode: Int): WinKey? {
        scanToSet1(scanCode)?.let { (scan, ext) -> return WinKey(vkFor(keyCode), scan, ext, true) }
        val vk = vkFor(keyCode)
        if (vk == 0) return null
        return WinKey(vk, 0, vk in EXTENDED_VKS, false)
    }

    /** Código de tecla do Linux (evdev) -> scancode do PC (conjunto 1) e se é estendida (E0). */
    private fun scanToSet1(code: Int): Pair<Int, Boolean>? = when (code) {
        in 1..88 -> if (code == 84) null else code to false  // iguais no PC
        89 -> 0x73 to false   // ABNT2: tecla "/?"
        121 -> 0x7E to false  // ABNT2: ponto do teclado numérico
        124 -> 0x7D to false
        96 -> 0x1C to true    // Enter do teclado numérico
        97 -> 0x1D to true    // Ctrl direito
        98 -> 0x35 to true    // "/" do teclado numérico
        99 -> 0x37 to true    // Print Screen
        100 -> 0x38 to true   // Alt Gr
        102 -> 0x47 to true   // Home
        103 -> 0x48 to true   // seta para cima
        104 -> 0x49 to true   // Page Up
        105 -> 0x4B to true   // seta para a esquerda
        106 -> 0x4D to true   // seta para a direita
        107 -> 0x4F to true   // End
        108 -> 0x50 to true   // seta para baixo
        109 -> 0x51 to true   // Page Down
        110 -> 0x52 to true   // Insert
        111 -> 0x53 to true   // Delete
        125 -> 0x5B to true   // Windows esquerdo
        126 -> 0x5C to true   // Windows direito
        127 -> 0x5D to true   // tecla de menu
        else -> null
    }

    private val EXTENDED_VKS = setOf(0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2D, 0x2E, 0x5B, 0x5C, 0x5D, 0xA3, 0xA5)

    /** Código virtual do Windows (VK_*) para a tecla do Android. 0 = sem equivalente. */
    fun vkFor(keyCode: Int): Int = when (keyCode) {
        in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 'A'.code + (keyCode - KeyEvent.KEYCODE_A)
        in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> '0'.code + (keyCode - KeyEvent.KEYCODE_0)
        in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> 0x70 + (keyCode - KeyEvent.KEYCODE_F1)
        in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9 -> 0x60 + (keyCode - KeyEvent.KEYCODE_NUMPAD_0)
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0D
        KeyEvent.KEYCODE_DEL -> 0x08              // apagar (backspace)
        KeyEvent.KEYCODE_FORWARD_DEL -> 0x2E      // Delete
        KeyEvent.KEYCODE_TAB -> 0x09
        KeyEvent.KEYCODE_SPACE -> 0x20
        KeyEvent.KEYCODE_ESCAPE -> 0x1B
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
        KeyEvent.KEYCODE_DPAD_UP -> 0x26
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
        KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
        KeyEvent.KEYCODE_MOVE_HOME -> 0x24
        KeyEvent.KEYCODE_MOVE_END -> 0x23
        KeyEvent.KEYCODE_PAGE_UP -> 0x21
        KeyEvent.KEYCODE_PAGE_DOWN -> 0x22
        KeyEvent.KEYCODE_INSERT -> 0x2D
        KeyEvent.KEYCODE_SHIFT_LEFT -> 0xA0
        KeyEvent.KEYCODE_SHIFT_RIGHT -> 0xA1
        KeyEvent.KEYCODE_CTRL_LEFT -> 0xA2
        KeyEvent.KEYCODE_CTRL_RIGHT -> 0xA3
        KeyEvent.KEYCODE_ALT_LEFT -> 0xA4
        KeyEvent.KEYCODE_ALT_RIGHT -> 0xA5
        KeyEvent.KEYCODE_META_LEFT -> 0x5B
        KeyEvent.KEYCODE_META_RIGHT -> 0x5C
        KeyEvent.KEYCODE_MENU -> 0x5D
        KeyEvent.KEYCODE_CAPS_LOCK -> 0x14
        KeyEvent.KEYCODE_NUM_LOCK -> 0x90
        KeyEvent.KEYCODE_SCROLL_LOCK -> 0x91
        KeyEvent.KEYCODE_SYSRQ -> 0x2C
        KeyEvent.KEYCODE_BREAK -> 0x13
        KeyEvent.KEYCODE_COMMA -> 0xBC
        KeyEvent.KEYCODE_PERIOD -> 0xBE
        KeyEvent.KEYCODE_MINUS -> 0xBD
        KeyEvent.KEYCODE_EQUALS -> 0xBB
        KeyEvent.KEYCODE_LEFT_BRACKET -> 0xDB
        KeyEvent.KEYCODE_RIGHT_BRACKET -> 0xDD
        KeyEvent.KEYCODE_BACKSLASH -> 0xDC
        KeyEvent.KEYCODE_SEMICOLON -> 0xBA
        KeyEvent.KEYCODE_APOSTROPHE -> 0xDE
        KeyEvent.KEYCODE_SLASH -> 0xBF
        KeyEvent.KEYCODE_GRAVE -> 0xC0
        KeyEvent.KEYCODE_NUMPAD_ADD -> 0x6B
        KeyEvent.KEYCODE_NUMPAD_SUBTRACT -> 0x6D
        KeyEvent.KEYCODE_NUMPAD_MULTIPLY -> 0x6A
        KeyEvent.KEYCODE_NUMPAD_DIVIDE -> 0x6F
        KeyEvent.KEYCODE_NUMPAD_DOT -> 0x6E
        KeyEvent.KEYCODE_VOLUME_MUTE -> 0xAD
        KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE -> 0xB3
        KeyEvent.KEYCODE_MEDIA_NEXT -> 0xB0
        KeyEvent.KEYCODE_MEDIA_PREVIOUS -> 0xB1
        else -> 0
    }
}
