import Foundation
import CLanHub
import AppKit

struct PeerDevice: Identifiable, Decodable, Equatable {
    let device_id: String
    let device_name: String
    let os: String
    let ip: String
    let port: UInt16
    let fp_short: String
    let paired: Bool
    let battery_pct: Int32
    let is_charging: Bool
    let net_rx_bps: UInt64
    let net_tx_bps: UInt64
    let unread_notifications: Int32

    var id: String { device_id }
}

private struct PeersPayload: Decodable {
    let peers: [PeerDevice]
}

private struct LogPayload: Decodable {
    let level: String
    let message: String
}

struct LogEntry: Identifiable {
    let id = UUID()
    let timestamp: String
    let level: String
    let message: String
}

@MainActor
final class LanHubViewModel: ObservableObject {
    @Published var isRunning: Bool = false
    @Published var deviceName: String = Host.current().localizedName ?? "My Mac"
    @Published var deviceId: String = ""
    @Published var fingerprintShort: String = ""
    @Published var peers: [PeerDevice] = []
    @Published var logs: [LogEntry] = []
    @Published var localMetrics = LocalDeviceMetrics(batteryPct: -1, isCharging: false, netRxBps: 0, netTxBps: 0)
    @Published var localClipboardPreview: String = ""

    private var handle: OpaquePointer?
    private let metricsCollector = MacSystemMetricsCollector()
    private var metricsTimer: Timer?
    private let timeFormatter: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "HH:mm:ss"
        return f
    }()

    init() {
        setupCore()
        startEngine()
        startMetricsTimer()
    }

    deinit {
        metricsTimer?.invalidate()
        if let h = handle {
            lanhub_set_event_callback(h, nil, nil)
            lanhub_stop(h)
            lanhub_destroy(h)
        }
    }

    private func setupCore() {
        let appSupport = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
        let dataDir = appSupport?.appendingPathComponent("LanHub", isDirectory: true).path ?? ""

        deviceName.withCString { namePtr in
            dataDir.withCString { dirPtr in
                var cfg = LanhubConfig(
                    device_id: nil,
                    device_name: namePtr,
                    os_type: LANHUB_OS_MACOS,
                    data_dir: dirPtr,
                    service_port: 53317,
                    discovery_port: 53318
                )
                self.handle = lanhub_create(&cfg)
            }
        }

        guard let h = handle else {
            appendLog(level: "error", message: "Failed to create C++ LanHubHandle")
            return
        }

        if let idPtr = lanhub_get_device_id(h) {
            deviceId = String(cString: idPtr)
        }
        if let fpPtr = lanhub_get_fingerprint_short(h) {
            fingerprintShort = String(cString: fpPtr)
        }

        let unmanagedSelf = Unmanaged.passUnretained(self).toOpaque()
        lanhub_set_event_callback(h, { eventType, payloadPtr, userData in
            guard let userData, let payloadPtr else { return }
            let json = String(cString: payloadPtr)
            let vm = Unmanaged<LanHubViewModel>.fromOpaque(userData).takeUnretainedValue()
            DispatchQueue.main.async {
                vm.handleCoreEvent(type: eventType, json: json)
            }
        }, unmanagedSelf)
    }

    func startEngine() {
        guard let h = handle, !isRunning else { return }
        if lanhub_start(h) == 0 {
            isRunning = true
        } else {
            appendLog(level: "error", message: "Failed to start discovery service")
        }
    }

    func stopEngine() {
        guard let h = handle, isRunning else { return }
        lanhub_stop(h)
        isRunning = false
    }

    func triggerScan() {
        guard let h = handle else { return }
        lanhub_trigger_scan(h)
    }

    func refreshLocalClipboard() {
        localClipboardPreview = NSPasteboard.general.string(forType: .string) ?? "(当前剪贴板无文本)"
    }

    func copyAllLogs() {
        let text = logs.map { "[\($0.timestamp)] [\($0.level.uppercased())] \($0.message)" }.joined(separator: "\n")
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
    }

    private func startMetricsTimer() {
        sampleMetrics()
        metricsTimer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            Task { @MainActor in
                self?.sampleMetrics()
            }
        }
    }

    private func sampleMetrics() {
        let m = metricsCollector.sample()
        localMetrics = m
        refreshLocalClipboard()
        guard let h = handle else { return }
        var status = LanhubLocalStatus(
            battery_pct: m.batteryPct,
            is_charging: m.isCharging ? 1 : 0,
            net_rx_bps: m.netRxBps,
            net_tx_bps: m.netTxBps,
            unread_notifications: -1
        )
        lanhub_update_local_status(h, &status)
    }

    private func handleCoreEvent(type: LanhubEventType, json: String) {
        guard let data = json.data(using: .utf8) else { return }
        switch type {
        case LANHUB_EVENT_PEERS_CHANGED:
            if let decoded = try? JSONDecoder().decode(PeersPayload.self, from: data) {
                peers = decoded.peers
            }
        case LANHUB_EVENT_LOG:
            if let decoded = try? JSONDecoder().decode(LogPayload.self, from: data) {
                appendLog(level: decoded.level, message: decoded.message)
            }
        default:
            appendLog(level: "info", message: "Event \(type.rawValue): \(json)")
        }
    }

    private func appendLog(level: String, message: String) {
        let entry = LogEntry(
            timestamp: timeFormatter.string(from: Date()),
            level: level,
            message: message
        )
        logs.append(entry)
        if logs.count > 300 {
            logs.removeFirst(logs.count - 300)
        }
    }
}
