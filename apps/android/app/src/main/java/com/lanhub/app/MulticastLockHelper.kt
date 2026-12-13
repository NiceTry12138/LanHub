package com.lanhub.app

import android.content.Context
import android.net.wifi.WifiManager

class MulticastLockHelper(context: Context) {
    private val wifiManager =
        context.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
    private var multicastLock: WifiManager.MulticastLock? = null

    fun acquire(): Boolean {
        if (multicastLock?.isHeld == true) return true
        return try {
            val lock = wifiManager?.createMulticastLock("LanHubDiscoveryLock") ?: return false
            lock.setReferenceCounted(false)
            lock.acquire()
            multicastLock = lock
            true
        } catch (_: Exception) {
            false
        }
    }

    fun release() {
        try {
            if (multicastLock?.isHeld == true) {
                multicastLock?.release()
            }
        } catch (_: Exception) {
            // Ignore release errors during shutdown
        } finally {
            multicastLock = null
        }
    }
}
