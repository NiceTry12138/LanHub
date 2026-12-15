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
    val connected: Boolean,
    val viaRelay: Boolean = false,
    val batteryPct: Int,
    val isCharging: Boolean,
    val netRxBps: Long,
    val netTxBps: Long,
    val unreadNotifications: Int
)

data class PairPinDisplayEvent(
    val peerId: String,
    val peerName: String,
    val sessionId: String,
    val pin: String,
    val expiresInSec: Int
)

data class PairInputRequiredEvent(
    val peerId: String,
    val peerName: String,
    val sessionId: String
)

data class PairResultEvent(
    val peerId: String,
    val peerName: String,
    val success: Boolean,
    val fatal: Boolean,
    val error: String
)

data class ClipboardItem(
    val clipId: String,
    val kind: String,
    val sourceName: String,
    val text: String,
    val filePath: String,
    val byteSize: Long,
    val time: String
)

data class TransferItem(
    val transferId: String,
    val direction: String,
    val peerName: String,
    val fileName: String,
    val bytesTransferred: Long,
    val totalBytes: Long,
    val progress: Int,
    val done: Boolean,
    val ok: Boolean,
    val savedPath: String,
    val error: String,
    val time: String
)

data class RemoteSessionEvent(
    val action: String,
    val peerId: String,
    val peerName: String,
    val maxFps: Int,
    val maxWidth: Int,
    val bitrateKbps: Int,
    val preferCodec: Int = 1
)

data class RelayStatusState(
    val enabled: Boolean = false,
    val connected: Boolean = false,
    val host: String = "",
    val port: Int = 53320,
    val token: String = "",
    val status: String = "未配置（仅局域网）"
)

class LanHubBridge(
    private val onPeersChanged: (List<PeerDevice>) -> Unit,
    private val onLog: (level: String, message: String) -> Unit,
    private val onPairPinDisplay: (PairPinDisplayEvent) -> Unit,
    private val onPairInputRequired: (PairInputRequiredEvent) -> Unit,
    private val onPairResult: (PairResultEvent) -> Unit,
    private val onClipboardReceived: (ClipboardItem) -> Unit,
    private val onTransferProgress: (TransferItem) -> Unit,
    private val onRemoteSession: (RemoteSessionEvent) -> Unit,
    private val onRemoteInput: (String) -> Unit,
    private val onVideoFrame: (peerId: String, width: Int, height: Int, codec: Int, isKeyframe: Boolean, data: ByteArray) -> Unit,
    private val onRelayStatus: (RelayStatusState) -> Unit = {}
) {
    private var nativePtr: Long = 0L

    companion object {
        private const val EVENT_PEERS_CHANGED = 1
        private const val EVENT_LOG = 2
        private const val EVENT_PAIR_PIN_DISPLAY = 3
        private const val EVENT_PAIR_RESULT = 4
        private const val EVENT_CLIPBOARD_RECEIVED = 5
        private const val EVENT_TRANSFER_PROGRESS = 6
        private const val EVENT_PAIR_INPUT_REQUIRED = 7
        private const val EVENT_REMOTE_SESSION = 9
        private const val EVENT_REMOTE_INPUT = 10
        private const val EVENT_RELAY_STATUS = 11

        const val CODEC_H264_ANNEXB = 1
        const val CODEC_JPEG = 2

        init {
            System.loadLibrary("lanhub_jni")
        }
    }

    fun init(deviceName: String, dataDir: String, servicePort: Int = 53317, discoveryPort: Int = 53318): Boolean {
        if (nativePtr != 0L) return true
        nativePtr = nativeCreate(deviceName, dataDir, servicePort, discoveryPort)
        return nativePtr != 0L
    }

    fun start(): Boolean = nativePtr != 0L && nativeStart(nativePtr)

    fun stop() {
        if (nativePtr != 0L) nativeStop(nativePtr)
    }

    fun destroy() {
        if (nativePtr != 0L) {
            nativeDestroy(nativePtr)
            nativePtr = 0L
        }
    }

    fun triggerScan() {
        if (nativePtr != 0L) nativeTriggerScan(nativePtr)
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

    fun updateLocalNotifications(notificationsJson: String) {
        if (nativePtr != 0L) nativeUpdateLocalNotifications(nativePtr, notificationsJson)
    }

    fun startPair(peerId: String): Boolean = nativePtr != 0L && nativeStartPair(nativePtr, peerId)

    fun submitPairPin(sessionId: String, pin: String): Boolean =
        nativePtr != 0L && nativeSubmitPairPin(nativePtr, sessionId, pin)

    fun cancelPair(sessionId: String) {
        if (nativePtr != 0L) nativeCancelPair(nativePtr, sessionId)
    }

    fun unpair(peerId: String) {
        if (nativePtr != 0L) nativeUnpair(nativePtr, peerId)
    }

    fun sendClipboardText(text: String): Boolean = nativePtr != 0L && nativeSendClipboardText(nativePtr, text)

    fun sendClipboardImage(pngBytes: ByteArray): Boolean =
        nativePtr != 0L && nativeSendClipboardImage(nativePtr, pngBytes)

    fun sendImageFile(peerId: String, filePath: String, displayName: String): Boolean =
        nativePtr != 0L && nativeSendImageFile(nativePtr, peerId, filePath, displayName)

    fun remoteRequestStart(peerId: String, maxFps: Int = 25, maxWidth: Int = 1280, bitrateKbps: Int = 3000): Boolean =
        nativePtr != 0L && nativeRemoteRequestStart(nativePtr, peerId, maxFps, maxWidth, bitrateKbps)

    fun remoteRequestStop(peerId: String) {
        if (nativePtr != 0L) nativeRemoteRequestStop(nativePtr, peerId)
    }

    fun remoteRequestKeyframe(peerId: String) {
        if (nativePtr != 0L) nativeRemoteRequestKeyframe(nativePtr, peerId)
    }

    fun remoteSendVideoFrame(peerId: String, width: Int, height: Int, codec: Int, isKeyframe: Boolean, data: ByteArray): Boolean =
        nativePtr != 0L && nativeRemoteSendVideoFrame(nativePtr, peerId, width, height, codec, isKeyframe, data)

    fun remoteSendInput(peerId: String, inputJson: String): Boolean =
        nativePtr != 0L && nativeRemoteSendInput(nativePtr, peerId, inputJson)

    fun setRelayConfig(host: String, port: Int, token: String): Boolean =
        nativePtr != 0L && nativeSetRelayConfig(nativePtr, host, port, token)

    fun getRelayConfig(): RelayStatusState {
        if (nativePtr == 0L) return RelayStatusState()
        return parseRelayStatus(nativeGetRelayConfigJson(nativePtr))
    }

    private fun parseRelayStatus(json: String): RelayStatusState {
        return try {
            val obj = JSONObject(json)
            val p = obj.optInt("port", 53320)
            RelayStatusState(
                enabled = obj.optBoolean("enabled", false),
                connected = obj.optBoolean("connected", false),
                host = obj.optString("host", ""),
                port = if (p > 0) p else 53320,
                token = obj.optString("token", ""),
                status = obj.optString("status", "未配置（仅局域网）")
            )
        } catch (_: Exception) {
            RelayStatusState()
        }
    }

    fun getDeviceId(): String = if (nativePtr != 0L) nativeGetDeviceId(nativePtr) else ""

    fun getFingerprintShort(): String = if (nativePtr != 0L) nativeGetFingerprintShort(nativePtr) else ""

    @Suppress("unused")
    fun onNativeVideoFrame(peerId: String, width: Int, height: Int, codec: Int, isKeyframe: Boolean, data: ByteArray) {
        onVideoFrame(peerId, width, height, codec, isKeyframe, data)
    }

    @Suppress("unused")
    fun onNativeEvent(eventType: Int, jsonPayload: String) {
        try {
            when (eventType) {
                EVENT_PEERS_CHANGED -> onPeersChanged(parsePeers(jsonPayload))
                EVENT_LOG -> {
                    val obj = JSONObject(jsonPayload)
                    onLog(obj.optString("level", "info"), obj.optString("message", ""))
                }
                EVENT_PAIR_PIN_DISPLAY -> {
                    val obj = JSONObject(jsonPayload)
                    onPairPinDisplay(
                        PairPinDisplayEvent(
                            peerId = obj.optString("peer_id"),
                            peerName = obj.optString("peer_name", "设备"),
                            sessionId = obj.optString("session_id"),
                            pin = obj.optString("pin"),
                            expiresInSec = obj.optInt("expires_in_sec", 60)
                        )
                    )
                }
                EVENT_PAIR_INPUT_REQUIRED -> {
                    val obj = JSONObject(jsonPayload)
                    onPairInputRequired(
                        PairInputRequiredEvent(
                            peerId = obj.optString("peer_id"),
                            peerName = obj.optString("peer_name", "设备"),
                            sessionId = obj.optString("session_id")
                        )
                    )
                }
                EVENT_PAIR_RESULT -> {
                    val obj = JSONObject(jsonPayload)
                    onPairResult(
                        PairResultEvent(
                            peerId = obj.optString("peer_id"),
                            peerName = obj.optString("peer_name"),
                            success = obj.optBoolean("success", false),
                            fatal = obj.optBoolean("fatal", true),
                            error = obj.optString("error")
                        )
                    )
                }
                EVENT_CLIPBOARD_RECEIVED -> {
                    val obj = JSONObject(jsonPayload)
                    onClipboardReceived(
                        ClipboardItem(
                            clipId = obj.optString("clip_id"),
                            kind = obj.optString("kind", "text"),
                            sourceName = obj.optString("source_device_name", "对端"),
                            text = obj.optString("text"),
                            filePath = obj.optString("file_path"),
                            byteSize = obj.optLong("byte_size", 0L),
                            time = ""
                        )
                    )
                }
                EVENT_TRANSFER_PROGRESS -> {
                    val obj = JSONObject(jsonPayload)
                    onTransferProgress(
                        TransferItem(
                            transferId = obj.optString("transfer_id"),
                            direction = obj.optString("direction", "recv"),
                            peerName = obj.optString("peer_name", "对端"),
                            fileName = obj.optString("file_name", "image.png"),
                            bytesTransferred = obj.optLong("bytes_transferred", 0L),
                            totalBytes = obj.optLong("total_bytes", 0L),
                            progress = obj.optInt("progress", 0),
                            done = obj.optBoolean("done", false),
                            ok = obj.optBoolean("ok", true),
                            savedPath = obj.optString("saved_path"),
                            error = obj.optString("error"),
                            time = ""
                        )
                    )
                }
                EVENT_REMOTE_SESSION -> {
                    val obj = JSONObject(jsonPayload)
                    onRemoteSession(
                        RemoteSessionEvent(
                            action = obj.optString("action"),
                            peerId = obj.optString("peer_id"),
                            peerName = obj.optString("peer_name", "对端"),
                            maxFps = obj.optInt("max_fps", 25),
                            maxWidth = obj.optInt("max_width", 720),
                            bitrateKbps = obj.optInt("bitrate_kbps", 2500),
                            preferCodec = obj.optInt("prefer_codec", 1)
                        )
                    )
                }
                EVENT_REMOTE_INPUT -> onRemoteInput(jsonPayload)
                EVENT_RELAY_STATUS -> onRelayStatus(parseRelayStatus(jsonPayload))
            }
        } catch (e: Exception) {
            onLog("error", "Event $eventType parse error: ${e.message}")
        }
    }

    private fun parsePeers(json: String): List<PeerDevice> {
        val out = mutableListOf<PeerDevice>()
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
                    connected = p.optBoolean("connected", false),
                    viaRelay = p.optBoolean("via_relay", false),
                    batteryPct = p.optInt("battery_pct", -1),
                    isCharging = p.optBoolean("is_charging", false),
                    netRxBps = p.optLong("net_rx_bps", 0L),
                    netTxBps = p.optLong("net_tx_bps", 0L),
                    unreadNotifications = p.optInt("unread_notifications", -1)
                )
            )
        }
        return out
    }

    private external fun nativeCreate(deviceName: String, dataDir: String, servicePort: Int, discoveryPort: Int): Long
    private external fun nativeStart(ptr: Long): Boolean
    private external fun nativeStop(ptr: Long)
    private external fun nativeDestroy(ptr: Long)
    private external fun nativeTriggerScan(ptr: Long)
    private external fun nativeUpdateLocalStatus(ptr: Long, batteryPct: Int, isCharging: Boolean, netRxBps: Long, netTxBps: Long, unreadNotifications: Int)
    private external fun nativeUpdateLocalNotifications(ptr: Long, notificationsJson: String)
    private external fun nativeStartPair(ptr: Long, peerId: String): Boolean
    private external fun nativeSubmitPairPin(ptr: Long, sessionId: String, pin: String): Boolean
    private external fun nativeCancelPair(ptr: Long, sessionId: String)
    private external fun nativeUnpair(ptr: Long, peerId: String)
    private external fun nativeSendClipboardText(ptr: Long, text: String): Boolean
    private external fun nativeSendClipboardImage(ptr: Long, pngBytes: ByteArray): Boolean
    private external fun nativeSendImageFile(ptr: Long, peerId: String, filePath: String, displayName: String): Boolean
    private external fun nativeRemoteRequestStart(ptr: Long, peerId: String, maxFps: Int, maxWidth: Int, bitrateKbps: Int): Boolean
    private external fun nativeRemoteRequestStop(ptr: Long, peerId: String)
    private external fun nativeRemoteRequestKeyframe(ptr: Long, peerId: String)
    private external fun nativeRemoteSendVideoFrame(ptr: Long, peerId: String, width: Int, height: Int, codec: Int, isKeyframe: Boolean, data: ByteArray): Boolean
    private external fun nativeRemoteSendInput(ptr: Long, peerId: String, inputJson: String): Boolean
    private external fun nativeSetRelayConfig(ptr: Long, host: String, port: Int, token: String): Boolean
    private external fun nativeGetRelayConfigJson(ptr: Long): String
    private external fun nativeGetDeviceId(ptr: Long): String
    private external fun nativeGetFingerprintShort(ptr: Long): String
}
