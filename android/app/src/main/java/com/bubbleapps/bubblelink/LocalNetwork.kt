package com.bubbleapps.bubblelink

import android.content.Context
import android.net.ConnectivityManager
import android.net.LinkAddress
import android.net.Network
import android.net.NetworkCapabilities
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.util.Log
import java.net.Inet4Address
import java.net.InetAddress
import java.util.ArrayDeque
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** The phone's Wi-Fi (or Ethernet) network, used to enforce "same network only". */
class Lan(val network: Network, private val addresses: List<LinkAddress>) {
    /** True if [ip] is a private IPv4 address inside one of this network's subnets. */
    fun contains(ip: InetAddress): Boolean {
        if (ip !is Inet4Address || !isPrivate(ip)) return false
        return addresses.any { sameSubnet(ip, it.address, it.prefixLength) }
    }

    override fun toString() = addresses.joinToString { "${it.address.hostAddress}/${it.prefixLength}" }

    companion object {
        /** The current Wi-Fi/Ethernet network with an IPv4 address, or null (e.g. mobile data only). */
        @Suppress("DEPRECATION")  // allNetworks: simplest way to find the Wi-Fi network even when it isn't default
        fun current(context: Context): Lan? {
            val cm = context.getSystemService(ConnectivityManager::class.java)
            for (network in cm.allNetworks) {
                val caps = cm.getNetworkCapabilities(network) ?: continue
                if (!caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) &&
                    !caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)) continue
                val v4 = cm.getLinkProperties(network)?.linkAddresses?.filter { it.address is Inet4Address }
                if (!v4.isNullOrEmpty()) return Lan(network, v4)
            }
            return null
        }

        fun isPrivate(ip: Inet4Address): Boolean {
            val b = ip.address.map { it.toInt() and 0xFF }
            return b[0] == 10 || (b[0] == 172 && b[1] in 16..31) || (b[0] == 192 && b[1] == 168) ||
                (b[0] == 169 && b[1] == 254)
        }

        private fun sameSubnet(a: InetAddress, b: InetAddress, prefix: Int): Boolean {
            val x = a.address
            val y = b.address
            if (x.size != y.size) return false
            var bits = prefix
            for (i in x.indices) {
                if (bits <= 0) return true
                val mask = if (bits >= 8) 0xFF else (0xFF shl (8 - bits)) and 0xFF
                if ((x[i].toInt() and mask) != (y[i].toInt() and mask)) return false
                bits -= 8
            }
            return true
        }
    }
}

/** Finds the paired PC on the local network via mDNS/DNS-SD (`_bubblelink._tcp`, TXT `id`). */
class PcDiscovery(context: Context) {
    private val nsd = context.getSystemService(NsdManager::class.java)

    /** Blocks up to [timeoutMs]; returns the PC's address and port, or null if not found. */
    @Suppress("DEPRECATION")  // resolveService: replacement needs API 34
    fun find(serverId: String, timeoutMs: Long): Pair<InetAddress, Int>? {
        val done = CountDownLatch(1)
        var result: Pair<InetAddress, Int>? = null
        val pending = ArrayDeque<NsdServiceInfo>()
        var resolving = false
        val lock = Any()

        fun resolveNext() {
            val next = synchronized(lock) {
                if (resolving || pending.isEmpty() || done.count == 0L) return
                resolving = true
                pending.removeFirst()
            }
            nsd.resolveService(next, object : NsdManager.ResolveListener {
                override fun onServiceResolved(info: NsdServiceInfo) {
                    val id = info.attributes["id"]?.let { String(it, Charsets.UTF_8) }
                    Log.i(TAG, "found ${info.serviceName} at ${info.host}:${info.port} id=$id")
                    if (id == serverId && info.host != null) {
                        result = info.host to info.port
                        done.countDown()
                    }
                    synchronized(lock) { resolving = false }
                    resolveNext()
                }

                override fun onResolveFailed(info: NsdServiceInfo, errorCode: Int) {
                    Log.w(TAG, "resolve ${info.serviceName} failed: $errorCode")
                    synchronized(lock) { resolving = false }
                    resolveNext()
                }
            })
        }

        val listener = object : NsdManager.DiscoveryListener {
            override fun onServiceFound(info: NsdServiceInfo) {
                synchronized(lock) { pending.addLast(info) }
                resolveNext()
            }
            override fun onServiceLost(info: NsdServiceInfo) = Unit
            override fun onDiscoveryStarted(serviceType: String) = Unit
            override fun onDiscoveryStopped(serviceType: String) = Unit
            override fun onStartDiscoveryFailed(serviceType: String, errorCode: Int) { done.countDown() }
            override fun onStopDiscoveryFailed(serviceType: String, errorCode: Int) = Unit
        }
        nsd.discoverServices(SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, listener)
        done.await(timeoutMs, TimeUnit.MILLISECONDS)
        try { nsd.stopServiceDiscovery(listener) } catch (_: IllegalArgumentException) {}
        return result
    }

    companion object {
        private const val TAG = "BubbleLink"
        const val SERVICE_TYPE = "_bubblelink._tcp"
    }
}
