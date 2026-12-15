package com.lanhub.app

import android.app.Activity
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.provider.Settings
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.Devices
import androidx.compose.material.icons.filled.Image
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Terminal
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID

data class UiLogEntry(
    val time: String,
    val level: String,
    val message: String
)

class MainActivity : ComponentActivity() {
    private lateinit var multicastLock: MulticastLockHelper
    private lateinit var metricsCollector: DeviceMetricsCollector
    private lateinit var bridge: LanHubBridge
    private lateinit var screenHost: AndroidScreenEncoderHost
    private val videoDecoder = AndroidH264SurfaceDecoder()

    private val timeFormat = SimpleDateFormat("HH:mm:ss", Locale.getDefault())

    private var isRunning by mutableStateOf(false)
    private var deviceId by mutableStateOf("")
    private var fingerprintShort by mutableStateOf("")
    private var localMetrics by mutableStateOf(LocalMetrics())
    private var selectedTab by mutableIntStateOf(0)

    // Remote Control Host + Viewer State
    private var isStandbyReady by mutableStateOf(LanHubScreenCaptureService.isStandbyActive)
    private var isAccessibilityReady by mutableStateOf(LanHubAccessibilityService.isEnabled())
    private var activeHostPeerId: String? = null
    private var controlledByPeerName by mutableStateOf<String?>(null)
    private var remoteViewingPeer by mutableStateOf<PeerDevice?>(null)
    private var remoteVideoWidth by mutableIntStateOf(0)
    private var remoteVideoHeight by mutableIntStateOf(0)
    private var remoteLandscape by mutableStateOf(false)

    // Additive Relay Server State
    private var relayState by mutableStateOf(RelayStatusState())
    private var showRelayDialog by mutableStateOf(false)

    // Pairing dialogs
    private var pinDisplayEvent by mutableStateOf<PairPinDisplayEvent?>(null)
    private var pinInputEvent by mutableStateOf<PairInputRequiredEvent?>(null)
    private var pairErrorMsg by mutableStateOf("")

    // Clipboard state
    private var autoApplyClipboard by mutableStateOf(true)
    private var lastSyncedLocalClipText: String = ""
    private var ignoreNextLocalClip: Boolean = false
    private val clipboardHistory = mutableStateListOf<ClipboardItem>()

    // Image transfer state
    private var pendingImageTargetPeerId: String = ""
    private val transfers = mutableStateListOf<TransferItem>()

    private val peers = mutableStateListOf<PeerDevice>()
    private val logs = mutableStateListOf<UiLogEntry>()

    private var metricsJob: Job? = null

    private val pickImagesLauncher = registerForActivityResult(
        ActivityResultContracts.GetMultipleContents()
    ) { uris: List<Uri> ->
        if (uris.isNotEmpty()) {
            sendPickedImageUris(pendingImageTargetPeerId, uris)
        }
    }

    private val mediaProjectionLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode == Activity.RESULT_OK && result.data != null) {
            val svcIntent = Intent(this, LanHubScreenCaptureService::class.java).apply {
                putExtra(LanHubScreenCaptureService.EXTRA_RESULT_CODE, result.resultCode)
                putExtra(LanHubScreenCaptureService.EXTRA_RESULT_DATA, result.data)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                startForegroundService(svcIntent)
            } else {
                startService(svcIntent)
            }
            appendLog("info", "Remote screen standby enabled (unattended ready)")
            Toast.makeText(this, "远控待机已开启：已配对设备可直接免确认连接", Toast.LENGTH_SHORT).show()
        } else {
            appendLog("warn", "User cancelled MediaProjection permission")
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        multicastLock = MulticastLockHelper(this)
        metricsCollector = DeviceMetricsCollector(this)
        screenHost = AndroidScreenEncoderHost(this)

        LanHubScreenCaptureService.onStandbyStateChanged = { active ->
            runOnUiThread {
                isStandbyReady = active
                if (!active) {
                    stopHostingScreen()
                }
            }
        }

        bridge = LanHubBridge(
            onPeersChanged = { updated ->
                runOnUiThread {
                    peers.clear()
                    peers.addAll(updated)
                }
            },
            onLog = { level, message ->
                runOnUiThread { appendLog(level, message) }
            },
            onPairPinDisplay = { ev ->
                runOnUiThread {
                    pinDisplayEvent = ev
                    pairErrorMsg = ""
                }
            },
            onPairInputRequired = { ev ->
                runOnUiThread {
                    pinInputEvent = ev
                    pairErrorMsg = ""
                }
            },
            onPairResult = { res ->
                runOnUiThread {
                    if (res.success) {
                        pinDisplayEvent = null
                        pinInputEvent = null
                        pairErrorMsg = ""
                        Toast.makeText(this, "已与 ${res.peerName} 配对成功！", Toast.LENGTH_SHORT).show()
                    } else {
                        pairErrorMsg = res.error
                        if (res.fatal) {
                            pinDisplayEvent = null
                            pinInputEvent = null
                            Toast.makeText(this, "配对失败：${res.error}", Toast.LENGTH_LONG).show()
                        }
                    }
                }
            },
            onClipboardReceived = { item ->
                runOnUiThread {
                    val stamped = item.copy(time = timeFormat.format(Date()))
                    clipboardHistory.add(0, stamped)
                    if (clipboardHistory.size > 30) clipboardHistory.removeAt(clipboardHistory.lastIndex)
                    if (autoApplyClipboard && stamped.kind == "text" && stamped.text.isNotEmpty()) {
                        writeTextToLocalClipboard(stamped.text, showToast = false)
                        Toast.makeText(this, "已同步来自 ${stamped.sourceName} 的剪贴板", Toast.LENGTH_SHORT).show()
                    } else if (stamped.kind == "image") {
                        Toast.makeText(this, "收到来自 ${stamped.sourceName} 的剪贴板图片", Toast.LENGTH_SHORT).show()
                    }
                }
            },
            onTransferProgress = { item ->
                runOnUiThread {
                    val idx = transfers.indexOfFirst { it.transferId == item.transferId }
                    if (idx >= 0) {
                        transfers[idx] = item.copy(time = transfers[idx].time)
                    } else {
                        transfers.add(0, item.copy(time = timeFormat.format(Date())))
                    }
                    if (item.done && item.ok && item.direction == "recv") {
                        Toast.makeText(this, "已收到图片：${item.fileName}", Toast.LENGTH_SHORT).show()
                    }
                }
            },
            onRemoteSession = { ev ->
                runOnUiThread { handleRemoteSessionEvent(ev) }
            },
            onRemoteInput = { inputJson ->
                if (activeHostPeerId != null) {
                    LanHubAccessibilityService.instance?.handleRemoteInput(inputJson)
                }
            },
            onVideoFrame = { peerId, width, height, codec, isKeyframe, data ->
                if ((codec == LanHubBridge.CODEC_H264_ANNEXB || codec == LanHubBridge.CODEC_JPEG) &&
                    remoteViewingPeer?.deviceId == peerId
                ) {
                    if (remoteVideoWidth != width || remoteVideoHeight != height) {
                        runOnUiThread {
                            remoteVideoWidth = width
                            remoteVideoHeight = height
                        }
                    }
                    videoDecoder.feedFrame(width, height, codec, isKeyframe, data)
                }
            },
            onRelayStatus = { st ->
                runOnUiThread { relayState = st }
            }
        )

        val deviceName = "${Build.MANUFACTURER} ${Build.MODEL}".trim()
        val dataDir = filesDir.absolutePath
        if (bridge.init(deviceName, dataDir)) {
            deviceId = bridge.getDeviceId()
            fingerprintShort = bridge.getFingerprintShort()
            relayState = bridge.getRelayConfig()
            appendLog("info", "JNI core initialized: $deviceName ($fingerprintShort)")
        } else {
            appendLog("error", "Failed to initialize native LanHub core")
        }

        setContent {
            MaterialTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    val viewing = remoteViewingPeer
                    if (viewing != null) {
                        RemoteViewerOverlay(
                            peer = viewing,
                            videoWidth = remoteVideoWidth,
                            videoHeight = remoteVideoHeight,
                            isLandscape = remoteLandscape,
                            decoder = videoDecoder,
                            onToggleLandscape = { setRemoteLandscapeMode(!remoteLandscape) },
                            onRequestKeyframe = { bridge.remoteRequestKeyframe(viewing.deviceId) },
                            onPointer = { action, nx, ny, dx, dy ->
                                sendRemotePointer(viewing.deviceId, action, nx, ny, dx, dy)
                            },
                            onSendKey = { key -> sendRemoteKey(viewing.deviceId, key) },
                            onSendText = { text -> sendRemoteText(viewing.deviceId, text) },
                            onSendSystem = { act -> sendRemoteSystem(viewing.deviceId, act) },
                            onClose = { stopControllingRemote() }
                        )
                    } else {
                        LanHubScreen(
                            isRunning = isRunning,
                            deviceId = deviceId,
                            fpShort = fingerprintShort,
                            localMetrics = localMetrics,
                            isStandbyReady = isStandbyReady,
                            isAccessibilityReady = isAccessibilityReady,
                            controlledByPeerName = controlledByPeerName,
                            relayState = relayState,
                            peers = peers,
                            clipboardHistory = clipboardHistory,
                            autoApplyClipboard = autoApplyClipboard,
                            onToggleAutoApplyClipboard = { autoApplyClipboard = it },
                            transfers = transfers,
                            logs = logs,
                            selectedTab = selectedTab,
                            onSelectTab = { selectedTab = it },
                            onScan = { bridge.triggerScan() },
                            onOpenRelaySettings = { showRelayDialog = true },
                            onToggleStandby = { toggleRemoteStandby() },
                            onOpenAccessibility = { openAccessibilitySettings() },
                            onPairPeer = { peerId -> bridge.startPair(peerId) },
                            onUnpairPeer = { peerId -> bridge.unpair(peerId) },
                            onRemoteControlPeer = { peer -> startControllingRemote(peer) },
                            onPickImages = { peerId ->
                                pendingImageTargetPeerId = peerId
                                pickImagesLauncher.launch("image/*")
                            },
                            onPushClipboardNow = { pushLocalClipboardToPeers() },
                            onCopyText = { text -> writeTextToLocalClipboard(text, showToast = true) },
                            onSaveImageToGallery = { path, name -> saveFileToGallery(path, name) },
                            onOpenNotifSettings = { openNotificationAccessSettings() },
                            onCopyLogs = { copyLogsToClipboard() }
                        )
                    }

                    pinDisplayEvent?.let { ev ->
                        PairPinDisplayDialog(
                            event = ev,
                            onCancel = {
                                bridge.cancelPair(ev.sessionId)
                                pinDisplayEvent = null
                            }
                        )
                    }

                    pinInputEvent?.let { ev ->
                        PairPinInputDialog(
                            event = ev,
                            errorMsg = pairErrorMsg,
                            onSubmit = { pin -> bridge.submitPairPin(ev.sessionId, pin) },
                            onCancel = {
                                bridge.cancelPair(ev.sessionId)
                                pinInputEvent = null
                                pairErrorMsg = ""
                            }
                        )
                    }

                    if (showRelayDialog) {
                        RelaySettingsDialog(
                            current = relayState,
                            onSave = { host, port, token ->
                                bridge.setRelayConfig(host, port, token)
                                relayState = bridge.getRelayConfig()
                                showRelayDialog = false
                                Toast.makeText(
                                    this@MainActivity,
                                    if (host.isBlank()) "已清除中继（仅局域网）" else "已保存中继 $host:$port（局域网保持启用）",
                                    Toast.LENGTH_SHORT
                                ).show()
                            },
                            onDismiss = { showRelayDialog = false }
                        )
                    }
                }
            }
        }
    }

    override fun onStart() {
        super.onStart()
        isAccessibilityReady = LanHubAccessibilityService.isEnabled()
        isStandbyReady = LanHubScreenCaptureService.isStandbyActive
        if (!isRunning) {
            val lockOk = multicastLock.acquire()
            appendLog("info", "MulticastLock acquired: $lockOk")
            isRunning = bridge.start()
        }
        startMetricsLoop()
    }

    override fun onStop() {
        // Keep engine alive in background ONLY when user explicitly enabled Remote Standby
        // so remote peers can navigate away from LanHub (e.g. Home / other apps) without dropping control.
        if (!LanHubScreenCaptureService.isStandbyActive) {
            metricsJob?.cancel()
            metricsJob = null
            stopControllingRemote()
            stopHostingScreen()
            bridge.stop()
            isRunning = false
            multicastLock.release()
        }
        super.onStop()
    }

    override fun onDestroy() {
        metricsJob?.cancel()
        stopControllingRemote()
        stopHostingScreen()
        LanHubScreenCaptureService.stopStandby(this)
        LanHubScreenCaptureService.onStandbyStateChanged = null
        bridge.destroy()
        multicastLock.release()
        super.onDestroy()
    }

    // MARK: - Remote Control Logic

    private fun toggleRemoteStandby() {
        if (LanHubScreenCaptureService.isStandbyActive) {
            stopHostingScreen()
            LanHubScreenCaptureService.stopStandby(this)
            isStandbyReady = false
            Toast.makeText(this, "已关闭远控待机", Toast.LENGTH_SHORT).show()
        } else {
            val mgr = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
            mediaProjectionLauncher.launch(mgr.createScreenCaptureIntent())
        }
    }

    private fun handleRemoteSessionEvent(ev: RemoteSessionEvent) {
        when (ev.action) {
            "start" -> {
                val proj = LanHubScreenCaptureService.mediaProjection
                if (proj == null) {
                    Toast.makeText(this, "${ev.peerName} 尝试远程控制，请先开启「远控待机」", Toast.LENGTH_LONG).show()
                    appendLog("warn", "Remote start from ${ev.peerName} ignored: standby MediaProjection not enabled")
                    return
                }
                activeHostPeerId = ev.peerId
                controlledByPeerName = ev.peerName
                // Non-blocking toast as requested — zero confirmation prompt
                Toast.makeText(this, "正在被 ${ev.peerName} 远程控制", Toast.LENGTH_LONG).show()
                appendLog("info", "Unattended remote control active by ${ev.peerName}")

                screenHost.start(
                    projection = proj,
                    maxFps = ev.maxFps.coerceIn(10, 25),
                    maxWidth = ev.maxWidth.coerceIn(480, 720),
                    bitrateKbps = ev.bitrateKbps.coerceIn(1000, 3000),
                    preferCodec = ev.preferCodec,
                    onFrame = { w, h, codec, isKey, payload ->
                        bridge.remoteSendVideoFrame(ev.peerId, w, h, codec, isKey, payload)
                    },
                    onError = { err ->
                        runOnUiThread {
                            appendLog("error", err)
                            Toast.makeText(this, err, Toast.LENGTH_SHORT).show()
                        }
                    }
                )
            }
            "stop" -> {
                if (activeHostPeerId == ev.peerId) {
                    stopHostingScreen()
                    Toast.makeText(this, "${ev.peerName} 已断开远程控制", Toast.LENGTH_SHORT).show()
                }
                if (remoteViewingPeer?.deviceId == ev.peerId) {
                    stopControllingRemote()
                }
            }
            "keyframe" -> {
                screenHost.requestKeyframe()
            }
        }
    }

    private fun stopHostingScreen() {
        screenHost.stop()
        activeHostPeerId = null
        controlledByPeerName = null
    }

    private fun startControllingRemote(peer: PeerDevice) {
        remoteVideoWidth = 0
        remoteVideoHeight = 0
        remoteViewingPeer = peer
        val preferLandscape = peer.os.equals("macos", ignoreCase = true) ||
            peer.os.equals("windows", ignoreCase = true) ||
            peer.os.equals("linux", ignoreCase = true)
        setRemoteLandscapeMode(preferLandscape)
        if (peer.viaRelay) {
            bridge.remoteRequestStart(peer.deviceId, maxFps = 15, maxWidth = 960, bitrateKbps = 1500)
        } else {
            bridge.remoteRequestStart(peer.deviceId, maxFps = 25, maxWidth = 1280, bitrateKbps = 3000)
        }
    }

    private fun stopControllingRemote() {
        val peer = remoteViewingPeer ?: return
        bridge.remoteRequestStop(peer.deviceId)
        videoDecoder.detachSurface()
        remoteViewingPeer = null
        remoteVideoWidth = 0
        remoteVideoHeight = 0
        restoreDefaultOrientation()
    }

    private fun setRemoteLandscapeMode(landscape: Boolean) {
        remoteLandscape = landscape
        requestedOrientation = if (landscape) {
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        } else {
            ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        }
        val controller = WindowCompat.getInsetsController(window, window.decorView)
        controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        if (landscape) {
            controller.hide(WindowInsetsCompat.Type.systemBars())
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    private fun restoreDefaultOrientation() {
        remoteLandscape = false
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        val controller = WindowCompat.getInsetsController(window, window.decorView)
        controller.show(WindowInsetsCompat.Type.systemBars())
    }

    private fun sendRemotePointer(peerId: String, action: String, nx: Double, ny: Double, dx: Double, dy: Double) {
        val obj = JSONObject().apply {
            put("kind", "pointer")
            put("action", action)
            put("nx", nx)
            put("ny", ny)
            put("dx", dx)
            put("dy", dy)
        }
        bridge.remoteSendInput(peerId, obj.toString())
    }

    private fun sendRemoteKey(peerId: String, key: String) {
        val obj = JSONObject().apply {
            put("kind", "key")
            put("action", "press")
            put("key", key)
        }
        bridge.remoteSendInput(peerId, obj.toString())
    }

    private fun sendRemoteText(peerId: String, text: String) {
        val obj = JSONObject().apply {
            put("kind", "key")
            put("action", "text")
            put("text", text)
        }
        bridge.remoteSendInput(peerId, obj.toString())
    }

    private fun sendRemoteSystem(peerId: String, action: String) {
        val obj = JSONObject().apply {
            put("kind", "system")
            put("action", action)
        }
        bridge.remoteSendInput(peerId, obj.toString())
    }

    private fun openAccessibilitySettings() {
        try {
            startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))
        } catch (e: Exception) {
            appendLog("error", "Cannot open accessibility settings: ${e.message}")
        }
    }

    // MARK: - Metrics, Clipboard, Images, Logs

    private fun startMetricsLoop() {
        metricsJob?.cancel()
        metricsJob = lifecycleScope.launch {
            while (isActive) {
                isAccessibilityReady = LanHubAccessibilityService.isEnabled()
                val m = metricsCollector.sample()
                localMetrics = m
                bridge.updateLocalStatus(
                    batteryPct = m.batteryPct,
                    isCharging = m.isCharging,
                    netRxBps = m.netRxBps,
                    netTxBps = m.netTxBps,
                    unreadNotifications = m.unreadNotifications
                )
                bridge.updateLocalNotifications(LanHubNotificationListener.currentNotificationsJson())
                pollForegroundClipboard()
                delay(2000L)
            }
        }
    }

    private fun pollForegroundClipboard() {
        if (peers.none { it.paired && it.connected }) return
        val text = readLocalClipboardText() ?: return
        if (ignoreNextLocalClip) {
            ignoreNextLocalClip = false
            lastSyncedLocalClipText = text
            return
        }
        if (text.isNotEmpty() && text != lastSyncedLocalClipText) {
            lastSyncedLocalClipText = text
            if (bridge.sendClipboardText(text)) {
                clipboardHistory.add(
                    0,
                    ClipboardItem(
                        clipId = UUID.randomUUID().toString(),
                        kind = "text",
                        sourceName = "本机",
                        text = text,
                        filePath = "",
                        byteSize = text.toByteArray().size.toLong(),
                        time = timeFormat.format(Date())
                    )
                )
            }
        }
    }

    private fun pushLocalClipboardToPeers() {
        val text = readLocalClipboardText()
        if (text.isNullOrEmpty()) {
            Toast.makeText(this, "当前剪贴板无文本", Toast.LENGTH_SHORT).show()
            return
        }
        lastSyncedLocalClipText = text
        if (bridge.sendClipboardText(text)) {
            clipboardHistory.add(
                0,
                ClipboardItem(
                    clipId = UUID.randomUUID().toString(),
                    kind = "text",
                    sourceName = "本机",
                    text = text,
                    filePath = "",
                    byteSize = text.toByteArray().size.toLong(),
                    time = timeFormat.format(Date())
                )
            )
            Toast.makeText(this, "已推送剪贴板到已配对设备", Toast.LENGTH_SHORT).show()
        } else {
            Toast.makeText(this, "请先与目标设备完成配对并保持连接", Toast.LENGTH_SHORT).show()
        }
    }

    private fun readLocalClipboardText(): String? {
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager ?: return null
        val clip = cm.primaryClip ?: return null
        if (clip.itemCount <= 0) return null
        return clip.getItemAt(0).coerceToText(this)?.toString()
    }

    private fun writeTextToLocalClipboard(text: String, showToast: Boolean) {
        ignoreNextLocalClip = true
        lastSyncedLocalClipText = text
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
        cm?.setPrimaryClip(ClipData.newPlainText("LanHub", text))
        if (showToast) {
            Toast.makeText(this, "已复制到剪贴板", Toast.LENGTH_SHORT).show()
        }
    }

    private fun sendPickedImageUris(targetPeerId: String, uris: List<Uri>) {
        lifecycleScope.launch(Dispatchers.IO) {
            val outDir = File(cacheDir, "outgoing_images").apply { mkdirs() }
            for (uri in uris) {
                try {
                    val displayName = queryDisplayName(uri) ?: "photo_${System.currentTimeMillis()}.jpg"
                    val tempFile = File(outDir, "${System.currentTimeMillis()}_$displayName")
                    contentResolver.openInputStream(uri)?.use { input ->
                        FileOutputStream(tempFile).use { output -> input.copyTo(output) }
                    }
                    bridge.sendImageFile(targetPeerId, tempFile.absolutePath, displayName)
                } catch (e: Exception) {
                    withContext(Dispatchers.Main) { appendLog("error", "Failed to read picked image: ${e.message}") }
                }
            }
        }
    }

    private fun queryDisplayName(uri: Uri): String? {
        return try {
            contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                if (c.moveToFirst()) c.getString(0) else null
            }
        } catch (_: Exception) {
            null
        }
    }

    private fun saveFileToGallery(path: String, fileName: String) {
        lifecycleScope.launch(Dispatchers.IO) {
            val ok = try {
                val src = File(path)
                if (!src.exists()) false else {
                    val mime = when {
                        fileName.endsWith(".png", ignoreCase = true) -> "image/png"
                        fileName.endsWith(".webp", ignoreCase = true) -> "image/webp"
                        else -> "image/jpeg"
                    }
                    val values = ContentValues().apply {
                        put(MediaStore.Images.Media.DISPLAY_NAME, fileName)
                        put(MediaStore.Images.Media.MIME_TYPE, mime)
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                            put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/LanHub")
                        }
                    }
                    val uri = contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)
                    if (uri != null) {
                        contentResolver.openOutputStream(uri)?.use { out ->
                            FileInputStream(src).use { inp -> inp.copyTo(out) }
                        }
                        true
                    } else false
                }
            } catch (e: Exception) {
                withContext(Dispatchers.Main) { appendLog("error", "Save gallery failed: ${e.message}") }
                false
            }
            withContext(Dispatchers.Main) {
                Toast.makeText(
                    this@MainActivity,
                    if (ok) "已保存到相册 Pictures/LanHub" else "保存失败",
                    Toast.LENGTH_SHORT
                ).show()
            }
        }
    }

    private fun openNotificationAccessSettings() {
        try {
            startActivity(Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS))
        } catch (e: Exception) {
            appendLog("error", "Cannot open notification listener settings: ${e.message}")
        }
    }

    private fun copyLogsToClipboard() {
        val text = logs.joinToString("\n") { "[${it.time}] [${it.level.uppercase()}] ${it.message}" }
        writeTextToLocalClipboard(text, showToast = false)
        appendLog("info", "Copied ${logs.size} log lines to clipboard")
        Toast.makeText(this, "已复制全部日志", Toast.LENGTH_SHORT).show()
    }

    private fun appendLog(level: String, message: String) {
        logs.add(UiLogEntry(timeFormat.format(Date()), level, message))
        if (logs.size > 300) logs.removeAt(0)
    }
}

@Composable
private fun PairPinDisplayDialog(event: PairPinDisplayEvent, onCancel: () -> Unit) {
    val formatted = if (event.pin.length == 6) "${event.pin.substring(0, 3)} ${event.pin.substring(3)}" else event.pin
    AlertDialog(
        onDismissRequest = onCancel,
        title = { Text("收到配对请求") },
        text = {
            Column(
                modifier = Modifier.fillMaxWidth(),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Text("「${event.peerName}」请求与本机配对，请在对端输入以下 6 位配对码：")
                Text(
                    text = formatted,
                    fontSize = 36.sp,
                    fontWeight = FontWeight.Bold,
                    fontFamily = FontFamily.Monospace,
                    color = MaterialTheme.colorScheme.primary
                )
                Text("有效期 ${event.expiresInSec} 秒", style = MaterialTheme.typography.bodySmall)
            }
        },
        confirmButton = { TextButton(onClick = onCancel) { Text("取消") } }
    )
}

@Composable
private fun PairPinInputDialog(
    event: PairInputRequiredEvent,
    errorMsg: String,
    onSubmit: (String) -> Unit,
    onCancel: () -> Unit
) {
    var pin by remember(event.sessionId) { mutableStateOf("") }
    AlertDialog(
        onDismissRequest = onCancel,
        title = { Text("输入 6 位配对码") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text("请输入「${event.peerName}」屏幕上显示的 6 位配对码：")
                OutlinedTextField(
                    value = pin,
                    onValueChange = { input -> pin = input.filter { it.isDigit() }.take(6) },
                    singleLine = true,
                    label = { Text("6 位数字 PIN") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    modifier = Modifier.fillMaxWidth()
                )
                if (errorMsg.isNotEmpty()) {
                    Text(text = errorMsg, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                }
            }
        },
        confirmButton = { Button(onClick = { onSubmit(pin) }, enabled = pin.length == 6) { Text("确认配对") } },
        dismissButton = { TextButton(onClick = onCancel) { Text("取消") } }
    )
}

@Composable
private fun RelaySettingsDialog(
    current: RelayStatusState,
    onSave: (host: String, port: Int, token: String) -> Unit,
    onDismiss: () -> Unit
) {
    var host by remember(current.host) { mutableStateOf(current.host) }
    var portStr by remember(current.port) { mutableStateOf(if (current.port > 0) current.port.toString() else "53320") }
    var token by remember(current.token) { mutableStateOf(current.token) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("远程中继服务器") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    "默认使用局域网直连。填写公网中继服务器后将额外接入跨网设备（同局域网仍优先直连）。",
                    style = MaterialTheme.typography.bodySmall
                )
                Text(
                    "状态：${current.status}",
                    style = MaterialTheme.typography.labelMedium,
                    color = if (current.connected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.secondary
                )
                OutlinedTextField(
                    value = host,
                    onValueChange = { host = it },
                    singleLine = true,
                    label = { Text("服务器 IP 或域名") },
                    modifier = Modifier.fillMaxWidth()
                )
                OutlinedTextField(
                    value = portStr,
                    onValueChange = { s -> portStr = s.filter { it.isDigit() }.take(5) },
                    singleLine = true,
                    label = { Text("端口（默认 53320）") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    modifier = Modifier.fillMaxWidth()
                )
                OutlinedTextField(
                    value = token,
                    onValueChange = { token = it },
                    singleLine = true,
                    label = { Text("接入密钥 Token（可选）") },
                    modifier = Modifier.fillMaxWidth()
                )
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    val p = portStr.toIntOrNull()?.coerceIn(1, 65535) ?: 53320
                    onSave(host.trim(), p, token.trim())
                },
                enabled = host.isNotBlank()
            ) { Text("保存并连接") }
        },
        dismissButton = {
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                if (current.enabled) {
                    TextButton(onClick = { onSave("", 0, "") }) { Text("仅局域网") }
                }
                TextButton(onClick = onDismiss) { Text("取消") }
            }
        }
    )
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun LanHubScreen(
    isRunning: Boolean,
    deviceId: String,
    fpShort: String,
    localMetrics: LocalMetrics,
    isStandbyReady: Boolean,
    isAccessibilityReady: Boolean,
    controlledByPeerName: String?,
    relayState: RelayStatusState,
    peers: List<PeerDevice>,
    clipboardHistory: List<ClipboardItem>,
    autoApplyClipboard: Boolean,
    onToggleAutoApplyClipboard: (Boolean) -> Unit,
    transfers: List<TransferItem>,
    logs: List<UiLogEntry>,
    selectedTab: Int,
    onSelectTab: (Int) -> Unit,
    onScan: () -> Unit,
    onOpenRelaySettings: () -> Unit,
    onToggleStandby: () -> Unit,
    onOpenAccessibility: () -> Unit,
    onPairPeer: (String) -> Unit,
    onUnpairPeer: (String) -> Unit,
    onRemoteControlPeer: (PeerDevice) -> Unit,
    onPickImages: (String) -> Unit,
    onPushClipboardNow: () -> Unit,
    onCopyText: (String) -> Unit,
    onSaveImageToGallery: (String, String) -> Unit,
    onOpenNotifSettings: () -> Unit,
    onCopyLogs: () -> Unit
) {
    val hasConnectedPeer = peers.any { it.paired && it.connected }

    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Column {
                        Text("LanHub")
                        Text(
                            text = if (isRunning) "在线 · FP $fpShort" else "已停止",
                            style = MaterialTheme.typography.labelSmall
                        )
                    }
                },
                actions = {
                    TextButton(onClick = onOpenRelaySettings) {
                        Text(
                            text = when {
                                relayState.connected -> "中继:已连"
                                relayState.enabled -> "中继:重连中"
                                else -> "中继服务器"
                            },
                            style = MaterialTheme.typography.labelMedium
                        )
                    }
                    IconButton(onClick = onScan, enabled = isRunning) {
                        Icon(Icons.Default.Refresh, contentDescription = "扫描")
                    }
                }
            )
        },
        bottomBar = {
            NavigationBar {
                NavigationBarItem(
                    selected = selectedTab == 0,
                    onClick = { onSelectTab(0) },
                    icon = { Icon(Icons.Default.Devices, contentDescription = null) },
                    label = { Text("设备") }
                )
                NavigationBarItem(
                    selected = selectedTab == 1,
                    onClick = { onSelectTab(1) },
                    icon = { Icon(Icons.Default.ContentCopy, contentDescription = null) },
                    label = { Text("剪贴板") }
                )
                NavigationBarItem(
                    selected = selectedTab == 2,
                    onClick = { onSelectTab(2) },
                    icon = { Icon(Icons.Default.Image, contentDescription = null) },
                    label = { Text("传图") }
                )
                NavigationBarItem(
                    selected = selectedTab == 3,
                    onClick = { onSelectTab(3) },
                    icon = { Icon(Icons.Default.Terminal, contentDescription = null) },
                    label = { Text("日志") }
                )
            }
        }
    ) { padding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding)
        ) {
            LocalStatusBanner(
                deviceId = deviceId,
                metrics = localMetrics,
                isStandbyReady = isStandbyReady,
                isAccessibilityReady = isAccessibilityReady,
                controlledByPeerName = controlledByPeerName,
                onToggleStandby = onToggleStandby,
                onOpenAccessibility = onOpenAccessibility,
                onOpenNotifSettings = onOpenNotifSettings
            )
            HorizontalDivider()

            when (selectedTab) {
                0 -> DevicesTab(
                    peers = peers,
                    onScan = onScan,
                    onPairPeer = onPairPeer,
                    onUnpairPeer = onUnpairPeer,
                    onRemoteControlPeer = onRemoteControlPeer,
                    onSendImageToPeer = onPickImages
                )
                1 -> ClipboardTab(
                    history = clipboardHistory,
                    hasConnectedPeer = hasConnectedPeer,
                    autoApply = autoApplyClipboard,
                    onToggleAutoApply = onToggleAutoApplyClipboard,
                    onPushNow = onPushClipboardNow,
                    onCopyText = onCopyText,
                    onSaveImage = onSaveImageToGallery
                )
                2 -> ImagesTab(
                    transfers = transfers,
                    hasConnectedPeer = hasConnectedPeer,
                    onPickImages = { onPickImages("") },
                    onSaveToGallery = onSaveImageToGallery
                )
                else -> LogsTab(logs = logs, onCopyLogs = onCopyLogs)
            }
        }
    }
}

@Composable
private fun LocalStatusBanner(
    deviceId: String,
    metrics: LocalMetrics,
    isStandbyReady: Boolean,
    isAccessibilityReady: Boolean,
    controlledByPeerName: String?,
    onToggleStandby: () -> Unit,
    onOpenAccessibility: () -> Unit,
    onOpenNotifSettings: () -> Unit
) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 8.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        if (controlledByPeerName != null) {
            Text(
                text = "🔴 正在被 $controlledByPeerName 远程控制",
                color = MaterialTheme.colorScheme.error,
                style = MaterialTheme.typography.labelMedium
            )
        }
        val batteryText = if (metrics.batteryPct >= 0) "${metrics.batteryPct}%${if (metrics.isCharging) " ⚡" else ""}" else "--"
        val notifText = if (metrics.unreadNotifications >= 0) "${metrics.unreadNotifications} 条" else "未授权"
        Text(
            text = "电量: $batteryText  |  ↓${formatBytesPerSec(metrics.netRxBps)} ↑${formatBytesPerSec(metrics.netTxBps)}  |  消息: $notifText",
            style = MaterialTheme.typography.bodySmall
        )
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            OutlinedButton(
                onClick = onToggleStandby,
                contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
            ) {
                Text(
                    if (isStandbyReady) "远控待机:开" else "开启远控待机",
                    style = MaterialTheme.typography.labelSmall
                )
            }
            if (!isAccessibilityReady) {
                OutlinedButton(
                    onClick = onOpenAccessibility,
                    contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                ) {
                    Text("开启点击权限", style = MaterialTheme.typography.labelSmall)
                }
            }
            if (metrics.unreadNotifications < 0) {
                OutlinedButton(
                    onClick = onOpenNotifSettings,
                    contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                ) {
                    Text("通知权限", style = MaterialTheme.typography.labelSmall)
                }
            }
            Spacer(modifier = Modifier.weight(1f))
            Text(
                text = deviceId.take(6),
                style = MaterialTheme.typography.labelSmall,
                fontFamily = FontFamily.Monospace
            )
        }
    }
}

@Composable
private fun DevicesTab(
    peers: List<PeerDevice>,
    onScan: () -> Unit,
    onPairPeer: (String) -> Unit,
    onUnpairPeer: (String) -> Unit,
    onRemoteControlPeer: (PeerDevice) -> Unit,
    onSendImageToPeer: (String) -> Unit
) {
    if (peers.isEmpty()) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(24.dp),
            verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            Text("正在扫描局域网设备...", style = MaterialTheme.typography.titleMedium)
            Spacer(modifier = Modifier.height(8.dp))
            Text("请确保其他设备也已打开 LanHub 并连在同一 Wi-Fi（UDP 53318）", style = MaterialTheme.typography.bodySmall)
            Spacer(modifier = Modifier.height(16.dp))
            Button(onClick = onScan) { Text("重新扫描") }
        }
    } else {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            contentPadding = PaddingValues(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            items(peers, key = { it.deviceId }) { peer ->
                Card(modifier = Modifier.fillMaxWidth()) {
                    Column(
                        modifier = Modifier.padding(14.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Text(peer.deviceName, style = MaterialTheme.typography.titleMedium)
                            val badge = when {
                                peer.paired && peer.connected -> "已加密连接"
                                peer.paired -> "已配对 · 重连中"
                                else -> "未配对"
                            }
                            Text(
                                text = badge,
                                style = MaterialTheme.typography.labelMedium,
                                color = if (peer.paired && peer.connected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.secondary
                            )
                        }
                        val endpointStr = if (peer.viaRelay) "服务器中继" else "${peer.ip}:${peer.port}"
                        Text(
                            text = "${peer.os.uppercase()} · $endpointStr · FP ${peer.fpShort}",
                            style = MaterialTheme.typography.bodySmall,
                            fontFamily = FontFamily.Monospace
                        )
                        val bat = if (peer.batteryPct >= 0) "${peer.batteryPct}%${if (peer.isCharging) " ⚡" else ""}" else "--"
                        val notif = if (peer.unreadNotifications >= 0) "${peer.unreadNotifications}" else "--"
                        Text(
                            text = "电量: $bat  |  ↓${formatBytesPerSec(peer.netRxBps)} ↑${formatBytesPerSec(peer.netTxBps)}  |  消息: $notif",
                            style = MaterialTheme.typography.bodySmall
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.End,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            if (peer.paired) {
                                Button(
                                    onClick = { onRemoteControlPeer(peer) },
                                    enabled = peer.connected,
                                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 4.dp)
                                ) {
                                    Text("远程控制")
                                }
                                Spacer(modifier = Modifier.width(6.dp))
                                OutlinedButton(
                                    onClick = { onSendImageToPeer(peer.deviceId) },
                                    enabled = peer.connected,
                                    contentPadding = PaddingValues(horizontal = 10.dp, vertical = 4.dp)
                                ) {
                                    Text("发图")
                                }
                                Spacer(modifier = Modifier.width(4.dp))
                                TextButton(onClick = { onUnpairPeer(peer.deviceId) }) {
                                    Text("解绑")
                                }
                            } else {
                                Button(onClick = { onPairPeer(peer.deviceId) }) {
                                    Text("6位PIN配对")
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ClipboardTab(
    history: List<ClipboardItem>,
    hasConnectedPeer: Boolean,
    autoApply: Boolean,
    onToggleAutoApply: (Boolean) -> Unit,
    onPushNow: () -> Unit,
    onCopyText: (String) -> Unit,
    onSaveImage: (String, String) -> Unit
) {
    Column(modifier = Modifier.fillMaxSize()) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 10.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("收到自动写入剪贴板", style = MaterialTheme.typography.bodyMedium)
                Spacer(modifier = Modifier.width(8.dp))
                Switch(checked = autoApply, onCheckedChange = onToggleAutoApply)
            }
            Button(onClick = onPushNow, enabled = hasConnectedPeer) { Text("推送剪贴板") }
        }
        HorizontalDivider()
        if (history.isEmpty()) {
            Column(
                modifier = Modifier.fillMaxSize().padding(24.dp),
                verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                Text("暂无剪贴板同步记录", style = MaterialTheme.typography.titleMedium)
                Spacer(modifier = Modifier.height(6.dp))
                Text("配对后，复制文字或截图会自动通过加密通道互传", style = MaterialTheme.typography.bodySmall)
            }
        } else {
            LazyColumn(
                modifier = Modifier.fillMaxSize(),
                contentPadding = PaddingValues(16.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                items(history, key = { it.clipId + it.time }) { item ->
                    Card(modifier = Modifier.fillMaxWidth()) {
                        Column(modifier = Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                                Text("${item.sourceName} · ${if (item.kind == "image") "图片" else "文本"}", style = MaterialTheme.typography.labelMedium)
                                Text(item.time, style = MaterialTheme.typography.labelSmall)
                            }
                            if (item.kind == "text") {
                                Text(item.text, style = MaterialTheme.typography.bodyMedium)
                                OutlinedButton(onClick = { onCopyText(item.text) }) { Text("复制到本机剪贴板") }
                            } else {
                                LocalThumbnail(path = item.filePath, modifier = Modifier.fillMaxWidth().height(160.dp))
                                OutlinedButton(onClick = { onSaveImage(item.filePath, "clipboard_${item.clipId.take(8)}.png") }) {
                                    Text("保存到相册")
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ImagesTab(
    transfers: List<TransferItem>,
    hasConnectedPeer: Boolean,
    onPickImages: () -> Unit,
    onSaveToGallery: (String, String) -> Unit
) {
    Column(modifier = Modifier.fillMaxSize()) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 10.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text("加密原图互传", style = MaterialTheme.typography.titleMedium)
            Button(onClick = onPickImages, enabled = hasConnectedPeer) { Text("选择原图发送") }
        }
        HorizontalDivider()
        if (transfers.isEmpty()) {
            Column(
                modifier = Modifier.fillMaxSize().padding(24.dp),
                verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                Text("暂无图片传输记录", style = MaterialTheme.typography.titleMedium)
                Spacer(modifier = Modifier.height(6.dp))
                Text("配对后点击右上角选择图片，或从其他设备发送图片到这里", style = MaterialTheme.typography.bodySmall)
            }
        } else {
            LazyColumn(
                modifier = Modifier.fillMaxSize(),
                contentPadding = PaddingValues(16.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                items(transfers, key = { it.transferId }) { tr ->
                    Card(modifier = Modifier.fillMaxWidth()) {
                        Column(modifier = Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                                Text(tr.fileName, style = MaterialTheme.typography.titleSmall)
                                Text(if (tr.direction == "send") "→ ${tr.peerName}" else "← ${tr.peerName}", style = MaterialTheme.typography.labelSmall)
                            }
                            if (!tr.done) {
                                LinearProgressIndicator(progress = { tr.progress / 100f }, modifier = Modifier.fillMaxWidth())
                                Text("${tr.progress}%", style = MaterialTheme.typography.labelSmall)
                            } else if (!tr.ok) {
                                Text("失败：${tr.error}", color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                            } else {
                                Text("已完成 · ${tr.totalBytes / 1024} KB", style = MaterialTheme.typography.bodySmall)
                                if (tr.savedPath.isNotEmpty()) {
                                    LocalThumbnail(path = tr.savedPath, modifier = Modifier.size(140.dp))
                                    if (tr.direction == "recv") {
                                        OutlinedButton(onClick = { onSaveToGallery(tr.savedPath, tr.fileName) }) { Text("保存到相册") }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun LocalThumbnail(path: String, modifier: Modifier = Modifier) {
    val bmp: Bitmap? = remember(path) {
        try {
            val opts = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(path, opts)
            var sample = 1
            while (opts.outWidth / sample > 640 || opts.outHeight / sample > 640) sample *= 2
            val decOpts = BitmapFactory.Options().apply { inSampleSize = sample }
            BitmapFactory.decodeFile(path, decOpts)
        } catch (_: Exception) {
            null
        }
    }
    if (bmp != null) {
        Image(
            bitmap = bmp.asImageBitmap(),
            contentDescription = null,
            contentScale = ContentScale.Crop,
            modifier = modifier.clip(RoundedCornerShape(8.dp))
        )
    }
}

@Composable
private fun LogsTab(logs: List<UiLogEntry>, onCopyLogs: () -> Unit) {
    Column(modifier = Modifier.fillMaxSize()) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text("内置调试日志 (${logs.size})", style = MaterialTheme.typography.titleSmall)
            OutlinedButton(onClick = onCopyLogs) { Text("复制日志") }
        }
        HorizontalDivider()
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            contentPadding = PaddingValues(12.dp),
            verticalArrangement = Arrangement.spacedBy(4.dp)
        ) {
            items(logs) { entry ->
                Text(
                    text = "[${entry.time}] [${entry.level.uppercase()}] ${entry.message}",
                    fontFamily = FontFamily.Monospace,
                    style = MaterialTheme.typography.labelSmall
                )
            }
        }
    }
}
