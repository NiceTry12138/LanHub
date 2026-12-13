package com.lanhub.app

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.Devices
import androidx.compose.material.icons.filled.Image
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Terminal
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

data class UiLogEntry(
    val time: String,
    val level: String,
    val message: String
)

class MainActivity : ComponentActivity() {
    private lateinit var multicastLock: MulticastLockHelper
    private lateinit var metricsCollector: DeviceMetricsCollector
    private lateinit var bridge: LanHubBridge

    private val timeFormat = SimpleDateFormat("HH:mm:ss", Locale.getDefault())

    private var isRunning by mutableStateOf(false)
    private var deviceId by mutableStateOf("")
    private var fingerprintShort by mutableStateOf("")
    private var localMetrics by mutableStateOf(LocalMetrics())
    private var localClipboard by mutableStateOf("(点击刷新读取剪贴板)")
    private var selectedTab by mutableIntStateOf(0)

    private val peers = mutableStateListOf<PeerDevice>()
    private val logs = mutableStateListOf<UiLogEntry>()

    private var metricsJob: Job? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        multicastLock = MulticastLockHelper(this)
        metricsCollector = DeviceMetricsCollector(this)

        bridge = LanHubBridge(
            onPeersChanged = { updated ->
                runOnUiThread {
                    peers.clear()
                    peers.addAll(updated)
                }
            },
            onLog = { level, message ->
                runOnUiThread { appendLog(level, message) }
            }
        )

        val deviceName = "${Build.MANUFACTURER} ${Build.MODEL}".trim()
        val dataDir = filesDir.absolutePath
        if (bridge.init(deviceName, dataDir)) {
            deviceId = bridge.getDeviceId()
            fingerprintShort = bridge.getFingerprintShort()
            appendLog("info", "JNI core initialized: $deviceName ($fingerprintShort)")
        } else {
            appendLog("error", "Failed to initialize native LanHub core")
        }

        setContent {
            MaterialTheme {
                Surface(modifier = Modifier.fillMaxSize()) {
                    LanHubScreen(
                        isRunning = isRunning,
                        deviceId = deviceId,
                        fpShort = fingerprintShort,
                        localMetrics = localMetrics,
                        localClipboard = localClipboard,
                        peers = peers,
                        logs = logs,
                        selectedTab = selectedTab,
                        onSelectTab = { selectedTab = it },
                        onScan = { bridge.triggerScan() },
                        onRefreshClipboard = { refreshClipboard() },
                        onOpenNotifSettings = { openNotificationAccessSettings() },
                        onCopyLogs = { copyLogsToClipboard() }
                    )
                }
            }
        }
    }

    override fun onStart() {
        super.onStart()
        val lockOk = multicastLock.acquire()
        appendLog("info", "MulticastLock acquired: $lockOk")
        isRunning = bridge.start()
        startMetricsLoop()
    }

    override fun onStop() {
        metricsJob?.cancel()
        metricsJob = null
        bridge.stop()
        isRunning = false
        multicastLock.release()
        super.onStop()
    }

    override fun onDestroy() {
        bridge.destroy()
        super.onDestroy()
    }

    private fun startMetricsLoop() {
        metricsJob?.cancel()
        metricsJob = lifecycleScope.launch {
            while (isActive) {
                val m = metricsCollector.sample()
                localMetrics = m
                bridge.updateLocalStatus(
                    batteryPct = m.batteryPct,
                    isCharging = m.isCharging,
                    netRxBps = m.netRxBps,
                    netTxBps = m.netTxBps,
                    unreadNotifications = m.unreadNotifications
                )
                delay(2000L)
            }
        }
    }

    private fun refreshClipboard() {
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
        val text = cm?.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(this)?.toString()
        localClipboard = text?.ifEmpty { "(剪贴板为空)" } ?: "(剪贴板为空)"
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
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
        cm?.setPrimaryClip(ClipData.newPlainText("LanHub Logs", text))
        appendLog("info", "Copied ${logs.size} log lines to clipboard")
    }

    private fun appendLog(level: String, message: String) {
        logs.add(UiLogEntry(timeFormat.format(Date()), level, message))
        if (logs.size > 300) {
            logs.removeAt(0)
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun LanHubScreen(
    isRunning: Boolean,
    deviceId: String,
    fpShort: String,
    localMetrics: LocalMetrics,
    localClipboard: String,
    peers: List<PeerDevice>,
    logs: List<UiLogEntry>,
    selectedTab: Int,
    onSelectTab: (Int) -> Unit,
    onScan: () -> Unit,
    onRefreshClipboard: () -> Unit,
    onOpenNotifSettings: () -> Unit,
    onCopyLogs: () -> Unit
) {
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
                onOpenNotifSettings = onOpenNotifSettings
            )
            HorizontalDivider()

            when (selectedTab) {
                0 -> DevicesTab(peers = peers, onScan = onScan)
                1 -> ClipboardTab(clipboard = localClipboard, onRefresh = onRefreshClipboard)
                2 -> ImagesPlaceholderTab()
                else -> LogsTab(logs = logs, onCopyLogs = onCopyLogs)
            }
        }
    }
}

@Composable
private fun LocalStatusBanner(
    deviceId: String,
    metrics: LocalMetrics,
    onOpenNotifSettings: () -> Unit
) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 10.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        val batteryText = if (metrics.batteryPct >= 0) {
            "${metrics.batteryPct}%${if (metrics.isCharging) " ⚡" else ""}"
        } else {
            "--"
        }
        val notifText = if (metrics.unreadNotifications >= 0) {
            "${metrics.unreadNotifications} 条"
        } else {
            "未授权"
        }
        Text(
            text = "电量: $batteryText  |  ↓${formatBytesPerSec(metrics.netRxBps)} ↑${formatBytesPerSec(metrics.netTxBps)}  |  消息: $notifText",
            style = MaterialTheme.typography.bodySmall
        )
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(
                text = "本机 ID: ${deviceId.take(8)}",
                style = MaterialTheme.typography.labelSmall,
                fontFamily = FontFamily.Monospace
            )
            if (metrics.unreadNotifications < 0) {
                OutlinedButton(onClick = onOpenNotifSettings, contentPadding = PaddingValues(horizontal = 10.dp, vertical = 2.dp)) {
                    Text("开启通知数读取", style = MaterialTheme.typography.labelSmall)
                }
            }
        }
    }
}

@Composable
private fun DevicesTab(peers: List<PeerDevice>, onScan: () -> Unit) {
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
            Text(
                "请确保 macOS 端也已打开 LanHub 并连在同一 Wi-Fi（UDP 53318）",
                style = MaterialTheme.typography.bodySmall
            )
            Spacer(modifier = Modifier.height(16.dp))
            Button(onClick = onScan) {
                Text("重新扫描")
            }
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
                            horizontalArrangement = Arrangement.SpaceBetween
                        ) {
                            Text(peer.deviceName, style = MaterialTheme.typography.titleMedium)
                            Text(
                                text = if (peer.paired) "已配对" else "未配对",
                                style = MaterialTheme.typography.labelMedium
                            )
                        }
                        Text(
                            text = "${peer.os.uppercase()} · ${peer.ip}:${peer.port} · FP ${peer.fpShort}",
                            style = MaterialTheme.typography.bodySmall,
                            fontFamily = FontFamily.Monospace
                        )
                        val bat = if (peer.batteryPct >= 0) "${peer.batteryPct}%" else "--"
                        val notif = if (peer.unreadNotifications >= 0) "${peer.unreadNotifications}" else "--"
                        Text(
                            text = "电量: $bat  |  ↓${formatBytesPerSec(peer.netRxBps)}  |  消息: $notif",
                            style = MaterialTheme.typography.bodySmall
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun ClipboardTab(clipboard: String, onRefresh: () -> Unit) {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        Text("本机剪贴板预览（M3 接入实时跨端同步）", style = MaterialTheme.typography.titleMedium)
        Card(modifier = Modifier.fillMaxWidth()) {
            Text(
                text = clipboard,
                modifier = Modifier.padding(14.dp),
                fontFamily = FontFamily.Monospace,
                style = MaterialTheme.typography.bodySmall
            )
        }
        Button(onClick = onRefresh) {
            Text("刷新读取本机剪贴板")
        }
    }
}

@Composable
private fun ImagesPlaceholderTab() {
    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(24.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally
    ) {
        Text("局域网原图互传", style = MaterialTheme.typography.titleMedium)
        Spacer(modifier = Modifier.height(8.dp))
        Text("将在 M4 里程碑接入 mTLS 流式上传与相册保存", style = MaterialTheme.typography.bodySmall)
    }
}

@Composable
private fun LogsTab(logs: List<UiLogEntry>, onCopyLogs: () -> Unit) {
    Column(modifier = Modifier.fillMaxSize()) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 8.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text("内置调试日志 (${logs.size})", style = MaterialTheme.typography.titleSmall)
            OutlinedButton(onClick = onCopyLogs) {
                Text("复制日志")
            }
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
