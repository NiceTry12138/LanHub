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
    let connected: Bool
    let via_relay: Bool?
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

struct PairPinDisplayState: Identifiable, Decodable {
    let peer_id: String
    let peer_name: String
    let session_id: String
    let pin: String
    let expires_in_sec: Int
    var id: String { session_id }
}

struct PairInputState: Identifiable, Decodable {
    let peer_id: String
    let peer_name: String
    let session_id: String
    var id: String { session_id }
}

private struct PairResultPayload: Decodable {
    let peer_id: String
    let peer_name: String
    let success: Bool
    let fatal: Bool?
    let error: String
}

struct ClipboardHistoryItem: Identifiable {
    let id: String
    let kind: String          // "text" or "image"
    let sourceName: String
    let timestamp: String
    let text: String
    let filePath: String
    let byteSize: Int64
}

private struct ClipboardReceivedPayload: Decodable {
    let kind: String
    let clip_id: String
    let source_device_id: String
    let source_device_name: String
    let sha256: String
    let text: String?
    let file_path: String?
    let byte_size: Int64?
}

struct TransferRecord: Identifiable {
    let id: String
    let direction: String     // "send" or "recv"
    let peerName: String
    let fileName: String
    var bytesTransferred: UInt64
    var totalBytes: UInt64
    var progress: Int
    var done: Bool
    var ok: Bool
    var savedPath: String
    var error: String
    let timestamp: String
}

private struct TransferProgressPayload: Decodable {
    let direction: String
    let transfer_id: String
    let peer_id: String
    let peer_name: String
    let file_name: String
    let bytes_transferred: UInt64
    let total_bytes: UInt64
    let progress: Int
    let done: Bool
    let ok: Bool
    let saved_path: String
    let error: String
}

struct RemoteNotificationItem: Identifiable, Decodable {
    let app: String
    let title: String
    let text: String
    let time: String

    var id: String { "\(app)|\(title)|\(text)|\(time)" }
}

private struct NotificationsEnvelope: Decodable {
    let peer_id: String
    let peer_name: String
    let items_json: String
}

private struct RemoteSessionPayload: Decodable {
    let action: String
    let peer_id: String
    let peer_name: String
    let max_fps: Int?
    let max_width: Int?
    let bitrate_kbps: Int?
    let prefer_codec: Int?
}

private struct RelayConfigPayload: Decodable {
    let enabled: Bool
    let connected: Bool
    let host: String
    let port: UInt16
    let token: String
    let status: String
}

struct RemoteControlTarget: Identifiable {
    let peerId: String
    let peerName: String
    let peerOs: String
    var id: String { peerId }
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

    // Pairing UI state
    @Published var pinDisplayState: PairPinDisplayState?
    @Published var pinInputState: PairInputState?
    @Published var pairErrorMessage: String = ""
    @Published var statusBanner: String = ""

    // Clipboard state
    @Published var autoSyncClipboard: Bool = true
    @Published var autoApplyIncomingClipboard: Bool = true
    @Published var localClipboardPreview: String = ""
    @Published var clipboardHistory: [ClipboardHistoryItem] = []

    // Transfers state
    @Published var transfers: [TransferRecord] = []

    // Remote notifications (keyed by peer_name)
    @Published var remoteNotifications: [String: [RemoteNotificationItem]] = [:]

    // Remote Control state (Host + Controller)
    @Published var allowUnattendedRemote: Bool = true
    @Published var controlledByPeerName: String? = nil
    @Published var remoteControlTarget: RemoteControlTarget? = nil
    @Published var remoteScreenImage: CGImage? = nil
    @Published var hasScreenPermission: Bool = MacRemotePermissions.hasScreenRecordingPermission()
    @Published var hasAccessibilityPermission: Bool = MacRemotePermissions.hasAccessibilityPermission()

    // Additive Relay Server state
    @Published var relayEnabled: Bool = false
    @Published var relayConnected: Bool = false
    @Published var relayHost: String = ""
    @Published var relayPort: UInt16 = 53320
    @Published var relayToken: String = ""
    @Published var relayStatus: String = "未配置（仅局域网）"

    private var handle: OpaquePointer?
    private let screenHost = MacScreenHost()
    private let inputInjector = MacInputInjector()
    private let remoteToast = MacRemoteToastWindow()
    nonisolated private let videoDecoder = MacH264Decoder()
    private var activeHostPeerId: String? = nil
    private let metricsCollector = MacSystemMetricsCollector()
    private var metricsTimer: Timer?
    private var clipboardTimer: Timer?
    private var lastPasteboardChangeCount: Int = NSPasteboard.general.changeCount
    private var ignoreNextPasteboardChange: Bool = false

    private let timeFormatter: DateFormatter = {
        let f = DateFormatter()
        f.dateFormat = "HH:mm:ss"
        return f
    }()

    var connectedPairedPeers: [PeerDevice] {
        peers.filter { $0.paired && $0.connected }
    }

    init() {
        setupCore()
        startEngine()
        startTimers()
    }

    deinit {
        metricsTimer?.invalidate()
        clipboardTimer?.invalidate()
        screenHost.stop()
        if let h = handle {
            lanhub_set_video_callback(h, nil, nil)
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

        videoDecoder.onDecodedImage = { [weak self] img in
            self?.remoteScreenImage = img
        }
        lanhub_set_video_callback(h, { peerIdPtr, _, _, codec, _, dataPtr, len, userData in
            guard let userData, let dataPtr, len > 0 else { return }
            let peerId = peerIdPtr.map { String(cString: $0) } ?? ""
            let data = Data(bytes: dataPtr, count: len)
            let vm = Unmanaged<LanHubViewModel>.fromOpaque(userData).takeUnretainedValue()
            vm.handleIncomingVideoFrame(peerId: peerId, codec: codec, data: data)
        }, unmanagedSelf)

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
        showBanner(host.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ? "已清除中继，恢复仅局域网模式" : "已保存中继服务器 \(host):\(port)（局域网保持启用）")
    }

    func clearRelayConfig() {
        saveRelayConfig(host: "", port: 0, token: "")
    }

    private func applyRelayConfigJson(_ json: String) {
        guard let data = json.data(using: .utf8),
              let cfg = try? JSONDecoder().decode(RelayConfigPayload.self, from: data) else { return }
        relayEnabled = cfg.enabled
        relayConnected = cfg.connected
        relayHost = cfg.host
        relayPort = cfg.port == 0 ? 53320 : cfg.port
        relayToken = cfg.token
        relayStatus = cfg.status
    }

    func startEngine() {
        guard let h = handle, !isRunning else { return }
        if lanhub_start(h) == 0 {
            isRunning = true
        } else {
            appendLog(level: "error", message: "Failed to start LanHub engine")
        }
    }

    func stopEngine() {
        stopHostingScreen()
        stopControlling()
        guard let h = handle, isRunning else { return }
        lanhub_stop(h)
        isRunning = false
    }

    func triggerScan() {
        guard let h = handle else { return }
        lanhub_trigger_scan(h)
    }

    // MARK: - Pairing Actions

    func startPair(peerId: String) {
        guard let h = handle else { return }
        pairErrorMessage = ""
        peerId.withCString { ptr in
            _ = lanhub_start_pair(h, ptr)
        }
    }

    func submitPin(sessionId: String, pin: String) {
        guard let h = handle else { return }
        pairErrorMessage = ""
        sessionId.withCString { sidPtr in
            pin.withCString { pinPtr in
                _ = lanhub_submit_pair_pin(h, sidPtr, pinPtr)
            }
        }
    }

    func cancelPair(sessionId: String) {
        guard let h = handle else { return }
        sessionId.withCString { sidPtr in
            _ = lanhub_cancel_pair(h, sidPtr)
        }
        pinDisplayState = nil
        pinInputState = nil
        pairErrorMessage = ""
    }

    func unpair(peerId: String) {
        guard let h = handle else { return }
        peerId.withCString { ptr in
            _ = lanhub_unpair(h, ptr)
        }
    }

    // MARK: - Clipboard Actions

    func pushCurrentClipboardNow() {
        guard let h = handle else { return }
        let pb = NSPasteboard.general

        if let str = pb.string(forType: .string), !str.isEmpty {
            localClipboardPreview = str
            str.withCString { ptr in
                if lanhub_send_clipboard_text(h, ptr) == 0 {
                    addClipboardHistory(
                        id: UUID().uuidString,
                        kind: "text",
                        sourceName: "本机 (\(deviceName))",
                        text: str,
                        filePath: "",
                        byteSize: Int64(str.utf8.count)
                    )
                }
            }
            return
        }

        if let pngData = readPasteboardPngData(pb) {
            localClipboardPreview = "[图片剪贴板 \(pngData.count / 1024) KB]"
            pngData.withUnsafeBytes { rawBuf in
                if let base = rawBuf.bindMemory(to: UInt8.self).baseAddress {
                    _ = lanhub_send_clipboard_image(h, base, pngData.count)
                }
            }
        }
    }

    func applyClipboardItemToLocal(_ item: ClipboardHistoryItem) {
        let pb = NSPasteboard.general
        pb.clearContents()
        if item.kind == "text" {
            pb.setString(item.text, forType: .string)
            localClipboardPreview = item.text
        } else if item.kind == "image", let img = NSImage(contentsOfFile: item.filePath) {
            pb.writeObjects([img])
            localClipboardPreview = "[图片剪贴板 \(item.byteSize / 1024) KB]"
        }
        lastPasteboardChangeCount = pb.changeCount
        showBanner("已写入本机剪贴板")
    }

    // MARK: - Image Transfer Actions

    func pickAndSendImages(toPeerId: String = "") {
        guard let h = handle else { return }
        guard !connectedPairedPeers.isEmpty else {
            showBanner("请先与至少一台设备完成 6 位 PIN 配对并保持在线")
            return
        }

        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = true
        panel.allowedContentTypes = [.image]
        panel.prompt = "发送原图"

        if panel.runModal() == .OK {
            for url in panel.urls {
                let path = url.path
                let name = url.lastPathComponent
                toPeerId.withCString { peerPtr in
                    path.withCString { pathPtr in
                        name.withCString { namePtr in
                            _ = lanhub_send_image_file(h, toPeerId.isEmpty ? nil : peerPtr, pathPtr, namePtr)
                        }
                    }
                }
            }
        }
    }

    func revealInFinder(path: String) {
        guard !path.isEmpty else { return }
        NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
    }

    func copyImageFileToPasteboard(path: String) {
        guard let img = NSImage(contentsOfFile: path) else { return }
        ignoreNextPasteboardChange = true
        let pb = NSPasteboard.general
        pb.clearContents()
        pb.writeObjects([img])
        lastPasteboardChangeCount = pb.changeCount
        showBanner("已复制图片到本机剪贴板")
    }

    func copyAllLogs() {
        let text = logs.map { "[\($0.timestamp)] [\($0.level.uppercased())] \($0.message)" }.joined(separator: "\n")
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
        lastPasteboardChangeCount = NSPasteboard.general.changeCount
        showBanner("已复制全部日志")
    }

    // MARK: - Remote Control Actions

    func refreshRemotePermissions() {
        hasScreenPermission = MacRemotePermissions.hasScreenRecordingPermission()
        hasAccessibilityPermission = MacRemotePermissions.hasAccessibilityPermission()
    }

    func requestScreenPermission() {
        MacRemotePermissions.requestScreenRecordingPermission()
        refreshRemotePermissions()
    }

    func requestAccessibilityPermission() {
        MacRemotePermissions.requestAccessibilityPermission()
        refreshRemotePermissions()
    }

    func startControlling(peer: PeerDevice) {
        guard let h = handle else { return }
        videoDecoder.reset()
        remoteScreenImage = nil
        remoteControlTarget = RemoteControlTarget(peerId: peer.device_id, peerName: peer.device_name, peerOs: peer.os)
        let isRelay = peer.via_relay ?? false
        let fps: Int32 = isRelay ? 15 : 25
        let width: Int32 = isRelay ? 960 : 1280
        let bitrate: Int32 = isRelay ? 1500 : 3000
        peer.device_id.withCString { ptr in
            _ = lanhub_remote_request_start(h, ptr, fps, width, bitrate)
        }
    }

    func stopControlling() {
        guard let h = handle, let target = remoteControlTarget else { return }
        target.peerId.withCString { ptr in
            _ = lanhub_remote_request_stop(h, ptr)
        }
        remoteControlTarget = nil
        remoteScreenImage = nil
        videoDecoder.reset()
    }

    func sendRemotePointer(action: String, nx: Double, ny: Double, dx: Double = 0, dy: Double = 0) {
        guard let target = remoteControlTarget else { return }
        let dict: [String: Any] = [
            "kind": "pointer",
            "action": action,
            "nx": nx,
            "ny": ny,
            "dx": dx,
            "dy": dy
        ]
        sendRemoteInputDict(peerId: target.peerId, dict: dict)
    }

    func sendRemoteKey(_ keyName: String) {
        guard let target = remoteControlTarget else { return }
        sendRemoteInputDict(peerId: target.peerId, dict: ["kind": "key", "action": "press", "key": keyName])
    }

    func sendRemoteText(_ text: String) {
        guard !text.isEmpty, let target = remoteControlTarget else { return }
        sendRemoteInputDict(peerId: target.peerId, dict: ["kind": "key", "action": "text", "text": text])
    }

    func sendRemoteSystemAction(_ action: String) {
        guard let target = remoteControlTarget else { return }
        sendRemoteInputDict(peerId: target.peerId, dict: ["kind": "system", "action": action])
    }

    private func sendRemoteInputDict(peerId: String, dict: [String: Any]) {
        guard let h = handle,
              let data = try? JSONSerialization.data(withJSONObject: dict),
              let json = String(data: data, encoding: .utf8) else { return }
        peerId.withCString { pidPtr in
            json.withCString { jsonPtr in
                _ = lanhub_remote_send_input(h, pidPtr, jsonPtr)
            }
        }
    }

    nonisolated private func handleIncomingVideoFrame(peerId: String, codec: UInt8, data: Data) {
        videoDecoder.decode(codec: codec, data: data)
    }

    private func startHostingScreen(for peerId: String, peerName: String, maxFps: Int, maxWidth: Int, bitrateKbps: Int, preferCodec: Int) {
        guard allowUnattendedRemote else {
            appendLog(level: "warn", message: "Remote control request ignored (disabled by local toggle)")
            return
        }
        activeHostPeerId = peerId
        controlledByPeerName = peerName
        remoteToast.show(message: "正在被 \(peerName) 远程控制")
        showBanner("正在被 \(peerName) 远程控制")

        let coreHandle = self.handle
        screenHost.start(
            maxFps: maxFps,
            maxWidth: maxWidth,
            bitrateKbps: bitrateKbps,
            preferCodec: preferCodec,
            onFrame: { w, h, codec, isKey, payload in
                guard let ch = coreHandle else { return }
                peerId.withCString { pidPtr in
                    payload.withUnsafeBytes { raw in
                        if let base = raw.bindMemory(to: UInt8.self).baseAddress {
                            _ = lanhub_remote_send_video_frame(
                                ch, pidPtr, w, h,
                                codec,
                                isKey ? 1 : 0,
                                base, payload.count
                            )
                        }
                    }
                }
            },
            onError: { [weak self] err in
                DispatchQueue.main.async {
                    self?.appendLog(level: "error", message: err)
                    self?.showBanner(err)
                }
            }
        )
    }

    func stopHostingScreen() {
        screenHost.stop()
        activeHostPeerId = nil
        controlledByPeerName = nil
        remoteToast.hide()
    }

    // MARK: - Timers

    private func startTimers() {
        sampleMetrics()
        metricsTimer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            Task { @MainActor in
                self?.sampleMetrics()
            }
        }
        clipboardTimer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] _ in
            Task { @MainActor in
                self?.pollLocalPasteboard()
            }
        }
    }

    private func sampleMetrics() {
        refreshRemotePermissions()
        let m = metricsCollector.sample()
        localMetrics = m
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

    private func pollLocalPasteboard() {
        let pb = NSPasteboard.general
        if pb.changeCount == lastPasteboardChangeCount { return }
        lastPasteboardChangeCount = pb.changeCount

        if ignoreNextPasteboardChange {
            ignoreNextPasteboardChange = false
            return
        }

        if let str = pb.string(forType: .string), !str.isEmpty {
            localClipboardPreview = str
        } else if readPasteboardPngData(pb) != nil {
            localClipboardPreview = "[图片剪贴板]"
        }

        if autoSyncClipboard && !connectedPairedPeers.isEmpty {
            pushCurrentClipboardNow()
        }
    }

    private func readPasteboardPngData(_ pb: NSPasteboard) -> Data? {
        if let png = pb.data(forType: .png), !png.isEmpty {
            return png
        }
        if let tiff = pb.data(forType: .tiff),
           let rep = NSBitmapImageRep(data: tiff),
           let png = rep.representation(using: .png, properties: [:]) {
            return png
        }
        return nil
    }

    // MARK: - Event Handling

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
        case LANHUB_EVENT_PAIR_PIN_DISPLAY:
            if let decoded = try? JSONDecoder().decode(PairPinDisplayState.self, from: data) {
                pinDisplayState = decoded
                pairErrorMessage = ""
            }
        case LANHUB_EVENT_PAIR_INPUT_REQUIRED:
            if let decoded = try? JSONDecoder().decode(PairInputState.self, from: data) {
                pinInputState = decoded
                pairErrorMessage = ""
            }
        case LANHUB_EVENT_PAIR_RESULT:
            if let decoded = try? JSONDecoder().decode(PairResultPayload.self, from: data) {
                if decoded.success {
                    pinDisplayState = nil
                    pinInputState = nil
                    pairErrorMessage = ""
                    showBanner("已与 \(decoded.peer_name) 配对成功！")
                } else {
                    pairErrorMessage = decoded.error
                    if decoded.fatal ?? true {
                        pinDisplayState = nil
                        pinInputState = nil
                        showBanner("配对失败：\(decoded.error)")
                    }
                }
            }
        case LANHUB_EVENT_CLIPBOARD_RECEIVED:
            if let decoded = try? JSONDecoder().decode(ClipboardReceivedPayload.self, from: data) {
                let item = ClipboardHistoryItem(
                    id: decoded.clip_id,
                    kind: decoded.kind,
                    sourceName: decoded.source_device_name,
                    timestamp: timeFormatter.string(from: Date()),
                    text: decoded.text ?? "",
                    filePath: decoded.file_path ?? "",
                    byteSize: decoded.byte_size ?? Int64((decoded.text ?? "").utf8.count)
                )
                clipboardHistory.insert(item, at: 0)
                if clipboardHistory.count > 30 { clipboardHistory.removeLast() }
                if autoApplyIncomingClipboard {
                    applyClipboardItemToLocal(item)
                } else {
                    showBanner("收到来自 \(decoded.source_device_name) 的剪贴板内容")
                }
            }
        case LANHUB_EVENT_TRANSFER_PROGRESS:
            if let decoded = try? JSONDecoder().decode(TransferProgressPayload.self, from: data) {
                if let idx = transfers.firstIndex(where: { $0.id == decoded.transfer_id }) {
                    transfers[idx].bytesTransferred = decoded.bytes_transferred
                    transfers[idx].totalBytes = decoded.total_bytes
                    transfers[idx].progress = decoded.progress
                    transfers[idx].done = decoded.done
                    transfers[idx].ok = decoded.ok
                    transfers[idx].savedPath = decoded.saved_path
                    transfers[idx].error = decoded.error
                } else {
                    transfers.insert(
                        TransferRecord(
                            id: decoded.transfer_id,
                            direction: decoded.direction,
                            peerName: decoded.peer_name,
                            fileName: decoded.file_name,
                            bytesTransferred: decoded.bytes_transferred,
                            totalBytes: decoded.total_bytes,
                            progress: decoded.progress,
                            done: decoded.done,
                            ok: decoded.ok,
                            savedPath: decoded.saved_path,
                            error: decoded.error,
                            timestamp: timeFormatter.string(from: Date())
                        ),
                        at: 0
                    )
                }
                if decoded.done && decoded.ok && decoded.direction == "recv" {
                    showBanner("已收到来自 \(decoded.peer_name) 的图片：\(decoded.file_name)")
                }
            }
        case LANHUB_EVENT_NOTIFICATIONS_RECEIVED:
            if let env = try? JSONDecoder().decode(NotificationsEnvelope.self, from: data),
               let itemsData = env.items_json.data(using: .utf8),
               let items = try? JSONDecoder().decode([RemoteNotificationItem].self, from: itemsData) {
                remoteNotifications[env.peer_name] = items
            }
        case LANHUB_EVENT_REMOTE_SESSION:
            if let req = try? JSONDecoder().decode(RemoteSessionPayload.self, from: data) {
                if req.action == "start" {
                    startHostingScreen(
                        for: req.peer_id,
                        peerName: req.peer_name,
                        maxFps: req.max_fps ?? 25,
                        maxWidth: req.max_width ?? 1280,
                        bitrateKbps: req.bitrate_kbps ?? 3000,
                        preferCodec: req.prefer_codec ?? 1
                    )
                } else if req.action == "stop" {
                    if activeHostPeerId == req.peer_id {
                        stopHostingScreen()
                    }
                    if remoteControlTarget?.peerId == req.peer_id {
                        remoteControlTarget = nil
                        remoteScreenImage = nil
                        videoDecoder.reset()
                    }
                } else if req.action == "keyframe" {
                    screenHost.requestKeyframe()
                }
            }
        case LANHUB_EVENT_REMOTE_INPUT:
            if allowUnattendedRemote && activeHostPeerId != nil {
                if !inputInjector.handleInputJson(json) {
                    refreshRemotePermissions()
                    let warn = "收到远控操作，但辅助功能权限未生效：请在 系统设置→隐私与安全性→辅助功能 中重新开关 LanHub"
                    if statusBanner != warn {
                        showBanner(warn)
                        appendLog(level: "warn", message: warn)
                    }
                }
            }
        case LANHUB_EVENT_RELAY_STATUS:
            applyRelayConfigJson(json)
        default:
            break
        }
    }

    private func addClipboardHistory(
        id: String,
        kind: String,
        sourceName: String,
        text: String,
        filePath: String,
        byteSize: Int64
    ) {
        clipboardHistory.insert(
            ClipboardHistoryItem(
                id: id,
                kind: kind,
                sourceName: sourceName,
                timestamp: timeFormatter.string(from: Date()),
                text: text,
                filePath: filePath,
                byteSize: byteSize
            ),
            at: 0
        )
        if clipboardHistory.count > 30 { clipboardHistory.removeLast() }
    }

    private func showBanner(_ msg: String) {
        statusBanner = msg
        DispatchQueue.main.asyncAfter(deadline: .now() + 4.0) { [weak self] in
            if self?.statusBanner == msg {
                self?.statusBanner = ""
            }
        }
    }

    private func appendLog(level: String, message: String) {
        logs.append(LogEntry(timestamp: timeFormatter.string(from: Date()), level: level, message: message))
        if logs.count > 300 {
            logs.removeFirst(logs.count - 300)
        }
    }
}
