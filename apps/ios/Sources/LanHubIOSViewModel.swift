import Foundation
import UIKit

struct IOSPeerDevice: Identifiable, Decodable, Equatable {
    let device_id: String
    let device_name: String
    let os: String
    let ip: String
    let port: UInt16
    let fp_short: String
    let paired: Bool
    let connected: Bool
    let via_relay: Bool?
    let battery_pct: Int32
    let is_charging: Bool
    let net_rx_bps: UInt64
    let net_tx_bps: UInt64
    let unread_notifications: Int32
    var id: String { device_id }
}

private struct IOSPeersPayload: Decodable { let peers: [IOSPeerDevice] }
private struct IOSLogPayload: Decodable { let level: String; let message: String }

struct IOSPairPinDisplay: Identifiable, Decodable {
    let peer_id: String
    let peer_name: String
    let session_id: String
    let pin: String
    let expires_in_sec: Int
    var id: String { session_id }
}

struct IOSPairInput: Identifiable, Decodable {
    let peer_id: String
    let peer_name: String
    let session_id: String
    var id: String { session_id }
}

private struct IOSPairResult: Decodable {
    let peer_id: String
    let peer_name: String
    let success: Bool
    let fatal: Bool?
    let error: String
}

struct IOSClipItem: Identifiable {
    let id: String
    let kind: String
    let sourceName: String
    let timestamp: String
    let text: String
    let filePath: String
}

private struct IOSClipPayload: Decodable {
    let kind: String
    let clip_id: String
    let source_device_name: String
    let text: String?
    let file_path: String?
}

struct IOSTransferItem: Identifiable {
    let id: String
    let direction: String
    let peerName: String
    let fileName: String
    var progress: Int
    var totalBytes: UInt64
    var done: Bool
    var ok: Bool
    var savedPath: String
    var error: String
}

private struct IOSTransferPayload: Decodable {
    let direction: String
    let transfer_id: String
    let peer_name: String
    let file_name: String
    let total_bytes: UInt64
    let progress: Int
    let done: Bool
    let ok: Bool
    let saved_path: String
    let error: String
}

struct IOSRemoteNotification: Identifiable, Decodable {
    let app: String
    let title: String
    let text: String
    let time: String
    var id: String { "\(app)|\(title)|\(text)|\(time)" }
}

private struct IOSNotificationsEnv: Decodable {
    let peer_name: String
    let items_json: String
}

struct IOSLogEntry: Identifiable {
    let id = UUID()
    let time: String
    let level: String
    let message: String
}

private struct IOSRelayConfigPayload: Decodable {
    let enabled: Bool
    let connected: Bool
    let host: String
    let port: UInt16
    let token: String
    let status: String
}

@MainActor
final class LanHubIOSViewModel: ObservableObject {
    @Published var isRunning = false
    @Published var deviceName = UIDevice.current.name
    @Published var deviceId = ""
    @Published var fpShort = ""
    @Published var localMetrics = IOSLocalMetrics(batteryPct: -1, isCharging: false, netRxBps: 0, netTxBps: 0)
    @Published var peers: [IOSPeerDevice] = []
    @Published var pinDisplay: IOSPairPinDisplay?
    @Published var pinInput: IOSPairInput?
    @Published var pairError = ""
    @Published var banner = ""
    @Published var autoApplyClipboard = true
    @Published var clipHistory: [IOSClipItem] = []
    @Published var transfers: [IOSTransferItem] = []
    @Published var remoteNotifications: [String: [IOSRemoteNotification]] = [:]
    @Published var logs: [IOSLogEntry] = []
    @Published var remoteTarget: IOSRemoteTarget?
    @Published var remoteFrameImage: UIImage?
    @Published var relayEnabled = false
    @Published var relayConnected = false
    @Published var relayHost = ""
    @Published var relayPort: UInt16 = 53320
    @Published var relayToken = ""
    @Published var relayStatus = "未配置（仅局域网）"

    private var handle: OpaquePointer?
    private let metricsCollector = IOSSystemMetricsCollector()
    nonisolated private let videoDecoder = IOSRemoteDecoder()
    private var timer: Timer?
    private let timeFmt: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "HH:mm:ss"
        return f
    }()

    var hasConnectedPeer: Bool { peers.contains { $0.paired && $0.connected } }

    init() {
        setupCore()
    }

    deinit {
        timer?.invalidate()
        if let h = handle {
            lanhub_set_video_callback(h, nil, nil)
            lanhub_set_event_callback(h, nil, nil)
            lanhub_stop(h)
            lanhub_destroy(h)
        }
    }

    private func setupCore() {
        let docs = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
        let dataDir = docs?.appendingPathComponent("LanHub", isDirectory: true).path ?? ""

        deviceName.withCString { namePtr in
            dataDir.withCString { dirPtr in
                var cfg = LanhubConfig(
                    device_id: nil,
                    device_name: namePtr,
                    os_type: LANHUB_OS_IOS,
                    data_dir: dirPtr,
                    service_port: 53317,
                    discovery_port: 53318
                )
                self.handle = lanhub_create(&cfg)
            }
        }
        guard let h = handle else { return }
        if let idPtr = lanhub_get_device_id(h) { deviceId = String(cString: idPtr) }
        if let fpPtr = lanhub_get_fingerprint_short(h) { fpShort = String(cString: fpPtr) }

        let ud = Unmanaged.passUnretained(self).toOpaque()
        lanhub_set_event_callback(h, { eventType, payloadPtr, userData in
            guard let userData, let payloadPtr else { return }
            let json = String(cString: payloadPtr)
            let vm = Unmanaged<LanHubIOSViewModel>.fromOpaque(userData).takeUnretainedValue()
            DispatchQueue.main.async { vm.handleEvent(type: eventType, json: json) }
        }, ud)

        videoDecoder.onDecodedImage = { [weak self] img in
            self?.remoteFrameImage = img
        }
        lanhub_set_video_callback(h, { _, _, _, codec, _, dataPtr, len, userData in
            guard let userData, let dataPtr, len > 0 else { return }
            let data = Data(bytes: dataPtr, count: len)
            let vm = Unmanaged<LanHubIOSViewModel>.fromOpaque(userData).takeUnretainedValue()
            vm.handleIncomingVideoFrame(codec: codec, data: data)
        }, ud)

        if let cfgPtr = lanhub_get_relay_config_json(h) {
            applyRelayConfigJson(String(cString: cfgPtr))
        }
    }

    func saveRelayConfig(host: String, port: UInt16, token: String) {
        guard let h = handle else { return }
        host.withCString { hPtr in
            token.withCString { tPtr in
                _ = lanhub_set_relay_config(h, hPtr, port, tPtr)
            }
        }
        if let cfgPtr = lanhub_get_relay_config_json(h) {
            applyRelayConfigJson(String(cString: cfgPtr))
        }
        showBanner(host.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? "已清除中继（仅局域网）" : "已保存中继 \(host):\(port)")
    }

    private func applyRelayConfigJson(_ json: String) {
        guard let data = json.data(using: .utf8),
              let cfg = try? JSONDecoder().decode(IOSRelayConfigPayload.self, from: data) else { return }
        relayEnabled = cfg.enabled
        relayConnected = cfg.connected
        relayHost = cfg.host
        relayPort = cfg.port == 0 ? 53320 : cfg.port
        relayToken = cfg.token
        relayStatus = cfg.status
    }

    func onForeground() {
        guard let h = handle, !isRunning else { return }
        if lanhub_start(h) == 0 {
            isRunning = true
            startMetricsTimer()
        }
    }

    func onBackground() {
        stopControlling()
        timer?.invalidate()
        timer = nil
        guard let h = handle, isRunning else { return }
        lanhub_stop(h)
        isRunning = false
    }

    func triggerScan() {
        if let h = handle { lanhub_trigger_scan(h) }
    }

    func startPair(peerId: String) {
        guard let h = handle else { return }
        pairError = ""
        peerId.withCString { _ = lanhub_start_pair(h, $0) }
    }

    func submitPin(sessionId: String, pin: String) {
        guard let h = handle else { return }
        pairError = ""
        sessionId.withCString { sPtr in
            pin.withCString { pPtr in _ = lanhub_submit_pair_pin(h, sPtr, pPtr) }
        }
    }

    func cancelPair(sessionId: String) {
        if let h = handle {
            sessionId.withCString { _ = lanhub_cancel_pair(h, $0) }
        }
        pinDisplay = nil
        pinInput = nil
        pairError = ""
    }

    func unpair(peerId: String) {
        if let h = handle {
            peerId.withCString { _ = lanhub_unpair(h, $0) }
        }
    }

    func pushClipboardNow() {
        guard let h = handle else { return }
        let pb = UIPasteboard.general
        if let str = pb.string, !str.isEmpty {
            str.withCString { ptr in
                if lanhub_send_clipboard_text(h, ptr) == 0 {
                    clipHistory.insert(
                        IOSClipItem(id: UUID().uuidString, kind: "text", sourceName: "本机", timestamp: timeFmt.string(from: Date()), text: str, filePath: ""),
                        at: 0
                    )
                    showBanner("已推送文本剪贴板")
                }
            }
            return
        }
        if let img = pb.image, let png = img.pngData() {
            png.withUnsafeBytes { buf in
                if let base = buf.bindMemory(to: UInt8.self).baseAddress {
                    _ = lanhub_send_clipboard_image(h, base, png.count)
                    showBanner("已推送剪贴板图片")
                }
            }
        }
    }

    func applyClipItem(_ item: IOSClipItem) {
        if item.kind == "text" {
            UIPasteboard.general.string = item.text
            showBanner("已写入 iOS 剪贴板")
        } else if item.kind == "image", let img = UIImage(contentsOfFile: item.filePath) {
            UIPasteboard.general.image = img
            showBanner("已将图片写入 iOS 剪贴板")
        }
    }

    func sendImageData(_ data: Data, fileName: String, toPeerId: String = "") {
        guard let h = handle else { return }
        let tmpDir = FileManager.default.temporaryDirectory.appendingPathComponent("lanhub_out", isDirectory: true)
        try? FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
        let dst = tmpDir.appendingPathComponent("\(UUID().uuidString)_\(fileName)")
        do {
            try data.write(to: dst)
            toPeerId.withCString { pPtr in
                dst.path.withCString { pathPtr in
                    fileName.withCString { namePtr in
                        _ = lanhub_send_image_file(h, toPeerId.isEmpty ? nil : pPtr, pathPtr, namePtr)
                    }
                }
            }
        } catch {
            appendLog("error", "Failed writing temp image: \(error.localizedDescription)")
        }
    }

    func saveImageToPhotos(path: String) {
        guard let img = UIImage(contentsOfFile: path) else { return }
        UIImageWriteToSavedPhotosAlbum(img, nil, nil, nil)
        showBanner("已保存到系统相册")
    }

    func copyLogs() {
        UIPasteboard.general.string = logs.map { "[\($0.time)] [\($0.level.uppercased())] \($0.message)" }.joined(separator: "\n")
        showBanner("已复制全部日志")
    }

    // MARK: - Remote Control (Viewer)

    func startControlling(peer: IOSPeerDevice) {
        guard let h = handle else { return }
        videoDecoder.reset()
        remoteFrameImage = nil
        remoteTarget = IOSRemoteTarget(peerId: peer.device_id, peerName: peer.device_name, peerOs: peer.os)
        let isRelay = peer.via_relay ?? false
        peer.device_id.withCString { ptr in
            _ = lanhub_remote_request_start(h, ptr, isRelay ? 15 : 25, isRelay ? 960 : 1280, isRelay ? 1500 : 3000)
        }
    }

    func stopControlling() {
        guard let h = handle, let target = remoteTarget else { return }
        target.peerId.withCString { ptr in
            _ = lanhub_remote_request_stop(h, ptr)
        }
        remoteTarget = nil
        remoteFrameImage = nil
        videoDecoder.reset()
    }

    func sendRemotePointer(action: String, nx: Double, ny: Double, dx: Double = 0, dy: Double = 0) {
        sendRemoteInputDict(["kind": "pointer", "action": action, "nx": nx, "ny": ny, "dx": dx, "dy": dy])
    }

    func sendRemoteKey(_ key: String) {
        sendRemoteInputDict(["kind": "key", "action": "press", "key": key])
    }

    func sendRemoteText(_ text: String) {
        guard !text.isEmpty else { return }
        sendRemoteInputDict(["kind": "key", "action": "text", "text": text])
    }

    func sendRemoteSystem(_ action: String) {
        sendRemoteInputDict(["kind": "system", "action": action])
    }

    private func sendRemoteInputDict(_ dict: [String: Any]) {
        guard let h = handle, let target = remoteTarget,
              let data = try? JSONSerialization.data(withJSONObject: dict),
              let json = String(data: data, encoding: .utf8) else { return }
        target.peerId.withCString { pPtr in
            json.withCString { jPtr in
                _ = lanhub_remote_send_input(h, pPtr, jPtr)
            }
        }
    }

    nonisolated private func handleIncomingVideoFrame(codec: UInt8, data: Data) {
        videoDecoder.decode(codec: codec, data: data)
    }

    private func startMetricsTimer() {
        sampleMetrics()
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.sampleMetrics() }
        }
    }

    private func sampleMetrics() {
        let m = metricsCollector.sample()
        localMetrics = m
        guard let h = handle else { return }
        var st = LanhubLocalStatus(
            battery_pct: m.batteryPct,
            is_charging: m.isCharging ? 1 : 0,
            net_rx_bps: m.netRxBps,
            net_tx_bps: m.netTxBps,
            unread_notifications: -1
        )
        lanhub_update_local_status(h, &st)
    }

    private func handleEvent(type: LanhubEventType, json: String) {
        guard let data = json.data(using: .utf8) else { return }
        switch type {
        case LANHUB_EVENT_PEERS_CHANGED:
            if let dec = try? JSONDecoder().decode(IOSPeersPayload.self, from: data) { peers = dec.peers }
        case LANHUB_EVENT_LOG:
            if let dec = try? JSONDecoder().decode(IOSLogPayload.self, from: data) { appendLog(dec.level, dec.message) }
        case LANHUB_EVENT_PAIR_PIN_DISPLAY:
            if let dec = try? JSONDecoder().decode(IOSPairPinDisplay.self, from: data) { pinDisplay = dec; pairError = "" }
        case LANHUB_EVENT_PAIR_INPUT_REQUIRED:
            if let dec = try? JSONDecoder().decode(IOSPairInput.self, from: data) { pinInput = dec; pairError = "" }
        case LANHUB_EVENT_PAIR_RESULT:
            if let dec = try? JSONDecoder().decode(IOSPairResult.self, from: data) {
                if dec.success {
                    pinDisplay = nil; pinInput = nil; pairError = ""
                    showBanner("已与 \(dec.peer_name) 配对成功")
                } else {
                    pairError = dec.error
                    if dec.fatal ?? true { pinDisplay = nil; pinInput = nil; showBanner("配对失败：\(dec.error)") }
                }
            }
        case LANHUB_EVENT_CLIPBOARD_RECEIVED:
            if let dec = try? JSONDecoder().decode(IOSClipPayload.self, from: data) {
                let item = IOSClipItem(
                    id: dec.clip_id, kind: dec.kind, sourceName: dec.source_device_name,
                    timestamp: timeFmt.string(from: Date()), text: dec.text ?? "", filePath: dec.file_path ?? ""
                )
                clipHistory.insert(item, at: 0)
                if autoApplyClipboard { applyClipItem(item) }
            }
        case LANHUB_EVENT_TRANSFER_PROGRESS:
            if let dec = try? JSONDecoder().decode(IOSTransferPayload.self, from: data) {
                if let idx = transfers.firstIndex(where: { $0.id == dec.transfer_id }) {
                    transfers[idx].progress = dec.progress
                    transfers[idx].done = dec.done
                    transfers[idx].ok = dec.ok
                    transfers[idx].savedPath = dec.saved_path
                    transfers[idx].error = dec.error
                } else {
                    transfers.insert(
                        IOSTransferItem(
                            id: dec.transfer_id, direction: dec.direction, peerName: dec.peer_name,
                            fileName: dec.file_name, progress: dec.progress, totalBytes: dec.total_bytes,
                            done: dec.done, ok: dec.ok, savedPath: dec.saved_path, error: dec.error
                        ),
                        at: 0
                    )
                }
            }
        case LANHUB_EVENT_NOTIFICATIONS_RECEIVED:
            if let env = try? JSONDecoder().decode(IOSNotificationsEnv.self, from: data),
               let itemsData = env.items_json.data(using: .utf8),
               let items = try? JSONDecoder().decode([IOSRemoteNotification].self, from: itemsData) {
                remoteNotifications[env.peer_name] = items
            }
        case LANHUB_EVENT_REMOTE_SESSION:
            if let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
               let action = obj["action"] as? String, action == "stop",
               let pid = obj["peer_id"] as? String,
               remoteTarget?.peerId == pid {
                remoteTarget = nil
                remoteFrameImage = nil
                videoDecoder.reset()
            }
        case LANHUB_EVENT_RELAY_STATUS:
            applyRelayConfigJson(json)
        default:
            break
        }
    }

    private func showBanner(_ msg: String) {
        banner = msg
        DispatchQueue.main.asyncAfter(deadline: .now() + 3.5) { [weak self] in
            if self?.banner == msg { self?.banner = "" }
        }
    }

    private func appendLog(_ level: String, _ message: String) {
        logs.append(IOSLogEntry(time: timeFmt.string(from: Date()), level: level, message: message))
        if logs.count > 300 { logs.removeFirst(logs.count - 300) }
    }
}
