package com.remotecontrol.app.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress

/** Liga o PC pela rede ("pacote mágico"). Precisa estar ativado na BIOS e na placa de rede. */
object WakeOnLan {
    suspend fun send(mac: String, broadcasts: List<String>) = withContext(Dispatchers.IO) {
        val macBytes = mac.split(':', '-').map { it.toInt(16).toByte() }
        require(macBytes.size == 6) { "MAC inválido: $mac" }
        val packet = ByteArray(6 + 16 * 6)
        for (i in 0 until 6) packet[i] = 0xFF.toByte()
        for (i in 0 until 16) macBytes.toByteArray().copyInto(packet, 6 + i * 6)

        val targets = (broadcasts + "255.255.255.255").distinct()
        DatagramSocket().use { socket ->
            socket.broadcast = true
            for (target in targets) {
                val addr = InetAddress.getByName(target)
                for (port in listOf(9, 7)) {
                    socket.send(DatagramPacket(packet, packet.size, addr, port))
                }
            }
        }
    }
}
