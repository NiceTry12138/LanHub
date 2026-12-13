import Foundation
import IOKit.ps
import Darwin

struct LocalDeviceMetrics {
    let batteryPct: Int32      // 0..100, or -1 if desktop / unavailable
    let isCharging: Bool
    let netRxBps: UInt64
    let netTxBps: UInt64
}

final class MacSystemMetricsCollector {
    private var lastRxBytes: UInt64 = 0
    private var lastTxBytes: UInt64 = 0
    private var lastSampleTime: Date?

    func sample() -> LocalDeviceMetrics {
        let (batteryPct, isCharging) = readBattery()
        let (rxBps, txBps) = readNetworkThroughput()
        return LocalDeviceMetrics(
            batteryPct: batteryPct,
            isCharging: isCharging,
            netRxBps: rxBps,
            netTxBps: txBps
        )
    }

    private func readBattery() -> (Int32, Bool) {
        guard let blob = IOPSCopyPowerSourcesInfo()?.takeRetainedValue(),
              let list = IOPSCopyPowerSourcesList(blob)?.takeRetainedValue() as? [CFTypeRef]
        else {
            return (-1, false)
        }

        for source in list {
            guard let desc = IOPSGetPowerSourceDescription(blob, source)?.takeUnretainedValue() as? [String: Any] else {
                continue
            }
            if let current = desc[kIOPSCurrentCapacityKey as String] as? Int,
               let maxCap = desc[kIOPSMaxCapacityKey as String] as? Int,
               maxCap > 0 {
                let pct = Int32(min(100, max(0, (current * 100) / maxCap)))
                let state = desc[kIOPSPowerSourceStateKey as String] as? String
                let isCharging = (desc[kIOPSIsChargingKey as String] as? Bool) ?? (state == kIOPSACPowerValue as String)
                return (pct, isCharging)
            }
        }
        return (-1, false)
    }

    private func readNetworkThroughput() -> (UInt64, UInt64) {
        var ifaddrPtr: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifaddrPtr) == 0, let firstAddr = ifaddrPtr else {
            return (0, 0)
        }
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
            // Focus on physical/Wi-Fi interfaces (en*) to avoid double-counting virtual bridge/tunnel interfaces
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

        guard let prevTime = lastSampleTime else {
            return (0, 0)
        }
        let dt = now.timeIntervalSince(prevTime)
        guard dt > 0.1 else { return (0, 0) }

        let dRx = totalRx >= lastRxBytes ? (totalRx - lastRxBytes) : 0
        let dTx = totalTx >= lastTxBytes ? (totalTx - lastTxBytes) : 0
        return (UInt64(Double(dRx) / dt), UInt64(Double(dTx) / dt))
    }
}

func formatBytesPerSecond(_ bps: UInt64) -> String {
    if bps >= 1024 * 1024 {
        return String(format: "%.1f MB/s", Double(bps) / (1024.0 * 1024.0))
    } else if bps >= 1024 {
        return String(format: "%.1f KB/s", Double(bps) / 1024.0)
    }
    return "\(bps) B/s"
}
