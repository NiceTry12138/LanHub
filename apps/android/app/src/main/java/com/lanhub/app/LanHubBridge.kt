package com.lanhub.app

import org.json.JSONObject

data class PeerDevice(
    val deviceId: String,
    val deviceName: String,
    val os: String,
    val ip: String,
    val port: Int,
    val fpShort: String,
    val paired: Boolean,
    val batteryPct: Int,
    val isCharging: Boolean,
    val netRxBps: Long,
    val netTxBps: Long,
    val unreadNotifications: Int
)

class LanHubBridge(
    private val onPeersChanged: (List<PeerDevice>) -> Unit,
    private val onLog: (level: String, message: String) -> Unit
) {
    private var nativePtr: Long = 0L

    companion object {
        private const val EVENT_PEERS_CHANGED = 1
        private const val EVENT_LOG = 2

        init {
            System.loadLibrary("lanhub_jni")
        }
    }

    fun init(deviceName: String, dataDir: String, servicePort: Int = 53317, discoveryPort: Int = 53318): Boolean {
        if (nativePtr != 0L) return true
        nativePtr = nativeCreate(deviceName, dataDir, servicePort, discoveryPort)
        return nativePtr != 0L
    }

    fun start(): Boolean {
        if (nativePtr == 0L) return false
        return nativeStart(nativePtr)
    }

    fun stop() {
        if (nativePtr != 0L) {
            nativeStop(nativePtr)
        }
    }

    fun destroy() {
        if (nativePtr != 0L) {
            nativeDestroy(nativePtr)
            nativePtr = 0L
        }
    }

    fun triggerScan() {
        if (nativePtr != 0L) {
            nativeTriggerScan(nativePtr)
        }
    }

    fun updateLocalStatus(
        batteryPct: Int,
        isCharging: Boolean,
        netRxBps: Long,
        netTxBps: Long,
        unreadNotifications: Int
    ) {
        if (nativePtr != 0L) {
            nativeUpdateLocalStatus(nativePtr, batteryPct, isCharging, netRxBps, netTxBps, unreadNotifications)
        }
    }

    fun getDeviceId(): String = if (nativePtr != 0L) nativeGetDeviceId(nativePtr) else ""

    fun getFingerprintShort(): String = if (nativePtr != 0L) nativeGetFingerprintShort(nativePtr) else ""

    @Suppress("unused")
    fun onNativeEvent(eventType: Int, jsonPayload: String) {
        when (eventType) {
            EVENT_PEERS_CHANGED -> {
                val peers = parsePeers(jsonPayload)
                onPeersChanged(peers)
            }
            EVENT_LOG -> {
                try {
                    val obj = JSONObject(jsonPayload)
                    onLog(obj.optString("level", "info"), obj.optString("message", ""))
                } catch (_: Exception) {
                    onLog("info", jsonPayload)
                }
            }
            else -> onLog("info", "Event $eventType: $jsonPayload")
        }
    }

    private fun parsePeers(json: String): List<PeerDevice> {
        val out = mutableListOf<PeerDevice>()
        try {
            val root = JSONObject(json)
            val arr = root.optJSONArray("peers") ?: return out
            for (i in 0 until arr.length()) {
                val p = arr.getJSONObject(i)
                out.add(
                    PeerDevice(
                        deviceId = p.optString("device_id"),
                        deviceName = p.optString("device_name", "Unknown"),
                        os = p.optString("os", "unknown"),
                        ip = p.optString("ip", ""),
                        port = p.optInt("port", 53317),
                        fpShort = p.optString("fp_short", ""),
                        paired = p.optBoolean("paired", false),
                        batteryPct = p.optInt("battery_pct", -1),
                        isCharging = p.optBoolean("is_charging", false),
                        netRxBps = p.optLong("net_rx_bps", 0L),
                        netTxBps = p.optLong("net_tx_bps", 0L),
                        unreadNotifications = p.optInt("unread_notifications", -1)
                    )
                )
            }
        } catch (e: Exception) {
            onLog("error", "Failed to parse peers JSON: ${e.message}")
        }
        return out
    }

    private external fun nativeCreate(deviceName: String, dataDir: String, servicePort: Int, discoveryPort: Int): Long
    private external fun nativeStart(ptr: Long): Boolean
    private external fun nativeStop(ptr: Long)
    private external fun nativeDestroy(ptr: Long)
    private external fun nativeTriggerScan(ptr: Long)
    private external fun nativeUpdateLocalStatus(
        ptr: Long,
        batteryPct: Int,
        isCharging: Boolean,
        netRxBps: Long,
        netTxBps: Long,
        unreadNotifications: Int
    )
    private external fun nativeGetDeviceId(ptr: Long): String
    private external fun nativeGetFingerprintShort(ptr: Long): String
}
