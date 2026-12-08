package com.remotecontrol.app.data

import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream

/** Lê uma resposta HTTP/1.1 simples (o servidor do PC): status, cabeçalhos e corpo. */
object HttpResponse {
    fun read(input: InputStream): Pair<Int, ByteArray> {
        val buf = input.buffered(16 * 1024)
        val statusLine = readLine(buf) ?: throw EOFException("o PC fechou a conexão")
        val code = statusLine.split(' ').getOrNull(1)?.toIntOrNull() ?: throw IOException("resposta inválida do PC")
        var length = -1
        var chunked = false
        while (true) {
            val line = readLine(buf) ?: throw EOFException("resposta incompleta do PC")
            if (line.isEmpty()) break
            val i = line.indexOf(':')
            if (i <= 0) continue
            val name = line.substring(0, i).trim().lowercase()
            val value = line.substring(i + 1).trim()
            if (name == "content-length") length = value.toIntOrNull() ?: -1
            if (name == "transfer-encoding" && value.lowercase().contains("chunked")) chunked = true
        }
        val body = when {
            chunked -> readChunked(buf)
            length >= 0 -> readExactly(buf, length)
            else -> buf.readBytes()
        }
        return code to body
    }

    private fun readLine(input: InputStream): String? {
        val sb = StringBuilder()
        while (true) {
            val c = input.read()
            if (c < 0) return if (sb.isEmpty()) null else sb.toString()
            if (c == '\n'.code) return sb.toString().trimEnd('\r')
            sb.append(c.toChar())
            if (sb.length > 16 * 1024) throw IOException("cabeçalho grande demais")
        }
    }

    private fun readExactly(input: InputStream, n: Int): ByteArray {
        val out = ByteArray(n)
        var pos = 0
        while (pos < n) {
            val r = input.read(out, pos, n - pos)
            if (r < 0) throw EOFException("resposta incompleta do PC")
            pos += r
        }
        return out
    }

    private fun readChunked(input: InputStream): ByteArray {
        val out = ByteArrayOutputStream()
        while (true) {
            val sizeLine = readLine(input) ?: throw EOFException("resposta incompleta do PC")
            val size = sizeLine.substringBefore(';').trim().toInt(16)
            if (size == 0) {
                while (!readLine(input).isNullOrEmpty()) Unit
                return out.toByteArray()
            }
            out.write(readExactly(input, size))
            readLine(input)
        }
    }
}
