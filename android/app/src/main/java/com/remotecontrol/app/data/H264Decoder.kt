package com.remotecontrol.app.data

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.view.Surface
import java.nio.ByteBuffer
import kotlin.concurrent.thread

/**
 * Decodifica o vídeo H.264 do PC no chip do celular e desenha direto na [surface].
 * Começa no primeiro quadro-chave (que traz SPS e PPS). Se algo der errado, pede outro quadro-chave.
 * Uma thread própria tira as imagens prontas do decodificador e mostra na hora, sem esperar o próximo quadro.
 */
class H264Decoder(private val surface: Surface, private val onNeedKeyframe: () -> Unit) {
    @Volatile private var codec: MediaCodec? = null
    private var output: Thread? = null
    private var width = 0
    private var height = 0

    fun setSize(w: Int, h: Int) {
        if (w != width || h != height) {
            release()
            width = w
            height = h
        }
    }

    fun feed(data: ByteArray, key: Boolean, ptsUs: Long) {
        var c = codec
        if (c == null) {
            if (!key || width <= 0 || height <= 0) return
            c = create(data)
            if (c == null) {
                onNeedKeyframe()
                return
            }
            codec = c
            output = thread(name = "rc-decoder-out", isDaemon = true) { drainLoop(c) }
        }
        try {
            var idx = -1
            var tries = 0
            while (idx < 0 && tries < 25) {
                idx = c.dequeueInputBuffer(10_000)
                tries++
            }
            if (idx < 0) {
                // Decodificador travado: recomeça no próximo quadro-chave.
                release()
                onNeedKeyframe()
                return
            }
            val buf = c.getInputBuffer(idx) ?: return
            buf.clear()
            if (buf.capacity() < data.size) {
                c.queueInputBuffer(idx, 0, 0, ptsUs, 0)
                release()
                onNeedKeyframe()
                return
            }
            buf.put(data)
            c.queueInputBuffer(idx, 0, data.size, ptsUs, 0)
        } catch (e: Exception) {
            release()
            onNeedKeyframe()
        }
    }

    fun release() {
        val c = codec ?: return
        codec = null
        // A thread de saída percebe em até 20 ms e para; aí o decodificador pode ser desligado.
        output?.let { runCatching { it.join(300) } }
        output = null
        runCatching { c.stop() }
        runCatching { c.release() }
    }

    private fun create(first: ByteArray): MediaCodec? {
        val (sps, pps) = findSpsPps(first) ?: return null
        val c = try {
            MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        } catch (e: Exception) {
            return null
        }
        // Primeiro com as opções de baixa latência; se o aparelho recusar, sem elas.
        for (fast in listOf(true, false)) {
            try {
                c.configure(format(sps, pps, fast), surface, null, 0)
                c.start()
                return c
            } catch (e: Exception) {
                runCatching { c.reset() }
            }
        }
        runCatching { c.release() }
        return null
    }

    private fun format(sps: ByteArray, pps: ByteArray, fast: Boolean): MediaFormat {
        val fmt = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height)
        fmt.setByteBuffer("csd-0", ByteBuffer.wrap(sps))
        fmt.setByteBuffer("csd-1", ByteBuffer.wrap(pps))
        fmt.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, width * height * 2)
        if (fast) {
            // Sem isso, muitos decodificadores guardam vários quadros antes de mostrar o primeiro.
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) fmt.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            fmt.setInteger(MediaFormat.KEY_PRIORITY, 0)  // tempo real
            fmt.setInteger("vendor.qti-ext-dec-low-latency.enable", 1)      // Qualcomm
            fmt.setInteger("vendor.qti-ext-dec-picture-order.enable", 1)    // Qualcomm: sai na ordem que entrou
            fmt.setInteger("vendor.rtc-ext-dec-low-latency.enable", 1)      // Samsung Exynos
        }
        return fmt
    }

    /** Tira as imagens prontas e desenha na tela assim que saem. */
    private fun drainLoop(c: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        try {
            while (codec === c) {
                val o = c.dequeueOutputBuffer(info, 20_000)
                if (o >= 0) c.releaseOutputBuffer(o, true)
            }
        } catch (_: Exception) {
            // Decodificador desligado ou com erro: o próximo quadro-chave recria.
        }
    }

    companion object {
        /** SPS (tipo 7) e PPS (tipo 8) do Annex-B, cada um com o código de início 00 00 00 01. */
        fun findSpsPps(d: ByteArray): Pair<ByteArray, ByteArray>? {
            val starts = mutableListOf<Int>()  // posição do primeiro byte do NAL
            var i = 0
            while (i + 3 < d.size) {
                if (d[i].toInt() == 0 && d[i + 1].toInt() == 0) {
                    if (d[i + 2].toInt() == 1) {
                        starts.add(i + 3)
                        i += 3
                        continue
                    }
                    if (d[i + 2].toInt() == 0 && i + 3 < d.size && d[i + 3].toInt() == 1) {
                        starts.add(i + 4)
                        i += 4
                        continue
                    }
                }
                i++
            }
            var sps: ByteArray? = null
            var pps: ByteArray? = null
            for ((n, s) in starts.withIndex()) {
                var end = if (n + 1 < starts.size) starts[n + 1] - 3 else d.size
                // Tira os zeros do próximo código de início (00 00 00 01 ou 00 00 01).
                while (end > s && d[end - 1].toInt() == 0) end--
                if (end <= s) continue
                val nal = byteArrayOf(0, 0, 0, 1) + d.copyOfRange(s, end)
                when (d[s].toInt() and 0x1f) {
                    7 -> if (sps == null) sps = nal
                    8 -> if (pps == null) pps = nal
                }
            }
            return if (sps != null && pps != null) sps to pps else null
        }
    }
}
