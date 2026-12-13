package com.lanhub.app

import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.net.TrafficStats
import android.os.BatteryManager
import android.os.SystemClock

data class LocalMetrics(
    val batteryPct: Int = -1,
    val isCharging: Boolean = false,
    val netRxBps: Long = 0L,
    val netTxBps: Long = 0L,
    val unreadNotifications: Int = -1
)

class DeviceMetricsCollector(private val context: Context) {
    private var lastRxBytes: Long = -1L
    private var lastTxBytes: Long = -1L
    private var lastElapsedMs: Long = -1L

    fun sample(): LocalMetrics {
        val (batteryPct, isCharging) = readBattery()
        val (rxBps, txBps) = readNetworkThroughput()
        val notifications = LanHubNotificationListener.currentCount()
        return LocalMetrics(
            batteryPct = batteryPct,
            isCharging = isCharging,
            netRxBps = rxBps,
            netTxBps = txBps,
            unreadNotifications = notifications
        )
    }

    private fun readBattery(): Pair<Int, Boolean> {
        val intent = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            ?: return Pair(-1, false)
        val level = intent.getIntExtra(BatteryManager.EXTRA_LEVEL, -1)
        val scale = intent.getIntExtra(BatteryManager.EXTRA_SCALE, -1)
        val pct = if (level >= 0 && scale > 0) (level * 100) / scale else -1
        val status = intent.getIntExtra(BatteryManager.EXTRA_STATUS, -1)
        val isCharging = status == BatteryManager.BATTERY_STATUS_CHARGING ||
            status == BatteryManager.BATTERY_STATUS_FULL
        return Pair(pct, isCharging)
    }

    private fun readNetworkThroughput(): Pair<Long, Long> {
        val rx = TrafficStats.getTotalRxBytes()
        val tx = TrafficStats.getTotalTxBytes()
        val nowMs = SystemClock.elapsedRealtime()

        if (rx == TrafficStats.UNSUPPORTED.toLong() || tx == TrafficStats.UNSUPPORTED.toLong()) {
            return Pair(0L, 0L)
        }

        val prevRx = lastRxBytes
        val prevTx = lastTxBytes
        val prevMs = lastElapsedMs

        lastRxBytes = rx
        lastTxBytes = tx
        lastElapsedMs = nowMs

        if (prevMs < 0L || nowMs <= prevMs) {
            return Pair(0L, 0L)
        }
        val dtSec = (nowMs - prevMs) / 1000.0
        if (dtSec <= 0.1) return Pair(0L, 0L)

        val dRx = (rx - prevRx).coerceAtLeast(0L)
        val dTx = (tx - prevTx).coerceAtLeast(0L)
        return Pair((dRx / dtSec).toLong(), (dTx / dtSec).toLong())
    }
}

fun formatBytesPerSec(bps: Long): String {
    return when {
        bps >= 1024L * 1024L -> String.format("%.1f MB/s", bps / (1024.0 * 1024.0))
        bps >= 1024L -> String.format("%.1f KB/s", bps / 1024.0)
        else -> "$bps B/s"
    }
}
