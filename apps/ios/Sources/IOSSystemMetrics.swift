import Foundation
import UIKit
import Darwin

struct IOSLocalMetrics {
    let batteryPct: Int32
    let isCharging: Bool
    let netRxBps: UInt64
    let netTxBps: UInt64
}

@MainActor
final class IOSSystemMetricsCollector {
    private var lastRxBytes: UInt64 = 0
    private var lastTxBytes: UInt64 = 0
    private var lastSampleTime: Date?

    init() {
        UIDevice.current.isBatteryMonitoringEnabled = true
    }

    func sample() -> IOSLocalMetrics {
        let level = UIDevice.current.batteryLevel
        let batteryPct: Int32 = level >= 0 ? Int32(round(level * 100)) : -1
        let state = UIDevice.current.batteryState
        let isCharging = (state == .charging || state == .full)
        let (rx, tx) = readNetworkThroughput()
        return IOSLocalMetrics(batteryPct: batteryPct, isCharging: isCharging, netRxBps: rx, netTxBps: tx)
    }

    private func readNetworkThroughput() -> (UInt64, UInt64) {
        var ifaddrPtr: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifaddrPtr) == 0, let firstAddr = ifaddrPtr else { return (0, 0) }
        defer { freeifaddrs(firstAddr) }

        var totalRx: UInt64 = 0
        var totalTx: UInt64 = 0
        var cursor: UnsafeMutablePointer<ifaddrs>? = firstAddr
        while let ifa = cursor {
            defer { cursor = ifa.pointee.ifa_next }
            let flags = Int32(ifa.pointee.ifa_flags)
            guard (flags & IFF_UP) != 0, (flags & IFF_LOOPBACK) == 0 else { continue }
            guard let addr = ifa.pointee.ifa_addr, addr.pointee.sa_family == UInt8(AF_LINK) else { continue }
            guard let dataPtr = ifa.pointee.ifa_data else { continue }
            let name = String(cString: ifa.pointee.ifa_name)
            guard name.hasPrefix("en") else { continue }
            let data = dataPtr.assumingMemoryBound(to: if_data.self).pointee
            totalRx &+= UInt64(data.ifi_ibytes)
            totalTx &+= UInt64(data.ifi_obytes)
        }

        let now = Date()
        defer {
            lastRxBytes = totalRx
            lastTxBytes = totalTx
            lastSampleTime = now
        }
        guard let prev = lastSampleTime else { return (0, 0) }
        let dt = now.timeIntervalSince(prev)
        guard dt > 0.1 else { return (0, 0) }
        let dRx = totalRx >= lastRxBytes ? (totalRx - lastRxBytes) : 0
        let dTx = totalTx >= lastTxBytes ? (totalTx - lastTxBytes) : 0
        return (UInt64(Double(dRx) / dt), UInt64(Double(dTx) / dt))
    }
}

func formatBytesPerSec(_ bps: UInt64) -> String {
    if bps >= 1024 * 1024 {
        return String(format: "%.1f MB/s", Double(bps) / (1024.0 * 1024.0))
    } else if bps >= 1024 {
        return String(format: "%.1f KB/s", Double(bps) / 1024.0)
    }
    return "\(bps) B/s"
}
