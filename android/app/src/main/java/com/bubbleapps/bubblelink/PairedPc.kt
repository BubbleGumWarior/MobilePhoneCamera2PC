package com.bubbleapps.bubblelink

import android.content.Context
import android.net.Uri

/** The PC this phone is paired with (from the QR code), stored in SharedPreferences. */
data class PairedPc(
    val name: String,
    val serverId: String,
    val fingerprint: String,
    val hosts: List<String>,
    val port: Int,
    val lastHost: String?,
    /** Codecs the PC said it can decode (Protocol.MASK_*); H.264 until it has told us. */
    val codecs: Int = Protocol.MASK_H264,
) {
    /** Addresses to try, best first. */
    fun candidateHosts(): List<String> = (listOfNotNull(lastHost) + hosts).distinct()

    fun save(context: Context) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
            .putString("name", name).putString("id", serverId).putString("fp", fingerprint)
            .putString("hosts", hosts.joinToString(",")).putInt("port", port).putString("lastHost", lastHost)
            .putInt("codecs", codecs)
            .apply()
    }

    companion object {
        private const val PREFS = "paired_pc"

        fun load(context: Context): PairedPc? {
            val p = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            val fp = p.getString("fp", null) ?: return null
            return PairedPc(
                name = p.getString("name", "PC") ?: "PC",
                serverId = p.getString("id", "") ?: "",
                fingerprint = fp,
                hosts = p.getString("hosts", "")?.split(',')?.filter { it.isNotBlank() } ?: emptyList(),
                port = p.getInt("port", Protocol.DEFAULT_PORT),
                lastHost = p.getString("lastHost", null),
                codecs = p.getInt("codecs", Protocol.MASK_H264),
            )
        }

        fun clear(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().clear().apply()
    }
}

/** Parsed `bubblelink://pair?...` QR code: the PC plus a one-time pairing code. */
data class PairingInfo(val pc: PairedPc, val code: String) {
    companion object {
        private val HEX64 = Regex("^[0-9a-f]{64}$")

        fun parse(text: String): PairingInfo? {
            val uri = runCatching { Uri.parse(text) }.getOrNull() ?: return null
            if (uri.scheme != "bubblelink" || uri.host != "pair") return null
            if ((uri.getQueryParameter("v")?.toIntOrNull() ?: 0) < Protocol.VERSION) return null
            val fp = uri.getQueryParameter("fp")?.lowercase() ?: return null
            if (!HEX64.matches(fp)) return null
            val code = uri.getQueryParameter("t") ?: return null
            val hosts = uri.getQueryParameter("h")?.split(',')?.map { it.trim() }?.filter { it.isNotEmpty() } ?: emptyList()
            val pc = PairedPc(
                name = uri.getQueryParameter("n") ?: "PC",
                serverId = uri.getQueryParameter("id") ?: fp.take(16),
                fingerprint = fp,
                hosts = hosts,
                port = uri.getQueryParameter("p")?.toIntOrNull() ?: Protocol.DEFAULT_PORT,
                lastHost = null,
            )
            return PairingInfo(pc, code)
        }
    }
}
