import SwiftUI
import AppKit

enum SidebarTab: String, CaseIterable, Identifiable {
    case devices = "设备列表"
    case notifications = "消息通知"
    case clipboard = "剪贴板"
    case images = "图片互传"
    case logs = "调试日志"

    var id: String { rawValue }

    var systemImage: String {
        switch self {
        case .devices: return "laptopcomputer.and.iphone"
        case .notifications: return "bell.badge"
        case .clipboard: return "doc.on.clipboard"
        case .images: return "photo.on.rectangle.angled"
        case .logs: return "terminal"
        }
    }
}

struct ContentView: View {
    @ObservedObject var vm: LanHubViewModel
    @State private var selectedTab: SidebarTab = .devices
    @State private var pinInputText: String = ""
    @State private var showRelaySheet: Bool = false
    @State private var relayHostDraft: String = ""
    @State private var relayPortDraft: String = "53320"
    @State private var relayTokenDraft: String = ""

    var body: some View {
        NavigationSplitView {
            List(SidebarTab.allCases, selection: $selectedTab) { tab in
                Label(tab.rawValue, systemImage: tab.systemImage)
                    .tag(tab)
            }
            .listStyle(.sidebar)
            .navigationSplitViewColumnWidth(min: 170, ideal: 190)
        } detail: {
            VStack(spacing: 0) {
                localStatusHeader
                if !vm.statusBanner.isEmpty {
                    HStack {
                        Image(systemName: "info.circle.fill")
                            .foregroundStyle(.blue)
                        Text(vm.statusBanner)
                            .font(.callout)
                        Spacer()
                    }
                    .padding(.horizontal, 16)
                    .padding(.vertical, 6)
                    .background(Color.blue.opacity(0.1))
                }
                Divider()
                detailBody
            }
        }
        .frame(minWidth: 820, minHeight: 540)
        .sheet(item: $vm.pinDisplayState) { state in
            VStack(spacing: 16) {
                Text("配对请求")
                    .font(.title2.bold())
                Text("设备「\(state.peer_name)」请求与本机配对，请在对端输入以下 6 位配对码：")
                    .multilineTextAlignment(.center)
                    .foregroundStyle(.secondary)
                Text(formatPin(state.pin))
                    .font(.system(size: 42, weight: .bold, design: .monospaced))
                    .padding(.vertical, 10)
                    .padding(.horizontal, 24)
                    .background(Color.accentColor.opacity(0.12))
                    .clipShape(RoundedRectangle(cornerRadius: 12))
                Text("有效期 60 秒 · 配对成功后将自动建立端到端加密通道")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Button("取消配对") {
                    vm.cancelPair(sessionId: state.session_id)
                }
            }
            .padding(28)
            .frame(width: 400)
        }
        .sheet(item: $vm.pinInputState) { state in
            VStack(spacing: 16) {
                Text("输入 6 位配对码")
                    .font(.title2.bold())
                Text("请输入「\(state.peer_name)」屏幕上显示的 6 位数字配对码：")
                    .multilineTextAlignment(.center)
                    .foregroundStyle(.secondary)
                TextField("6 位数字 PIN", text: $pinInputText)
                    .textFieldStyle(.roundedBorder)
                    .font(.system(size: 24, weight: .semibold, design: .monospaced))
                    .multilineTextAlignment(.center)
                    .frame(width: 200)
                    .onSubmit {
                        submitCurrentPin(sessionId: state.session_id)
                    }
                if !vm.pairErrorMessage.isEmpty {
                    Text(vm.pairErrorMessage)
                        .font(.caption)
                        .foregroundStyle(.red)
                }
                HStack(spacing: 12) {
                    Button("取消") {
                        pinInputText = ""
                        vm.cancelPair(sessionId: state.session_id)
                    }
                    Button("确认配对") {
                        submitCurrentPin(sessionId: state.session_id)
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(pinInputText.filter(\.isNumber).count != 6)
                }
            }
            .padding(28)
            .frame(width: 400)
            .onAppear { pinInputText = "" }
        }
        .sheet(item: $vm.remoteControlTarget) { target in
            MacRemoteViewerSheet(vm: vm, target: target)
                .onDisappear {
                    vm.stopControlling()
                }
        }
        .sheet(isPresented: $showRelaySheet) {
            VStack(alignment: .leading, spacing: 14) {
                Text("远程中继服务器设置")
                    .font(.title3.bold())
                Text("默认仅使用局域网直连。配置公网中继服务器 IP 与端口后，将额外并行接入不同局域网的设备（同局域网依然优先直连，所有数据均端到端加密）。")
                    .font(.caption)
                    .foregroundStyle(.secondary)

                Text("当前状态：\(vm.relayStatus)")
                    .font(.caption.bold())
                    .foregroundStyle(vm.relayConnected ? .green : (vm.relayEnabled ? .orange : .secondary))

                VStack(alignment: .leading, spacing: 6) {
                    Text("服务器 IP 或域名").font(.caption)
                    TextField("例如：1.2.3.4", text: $relayHostDraft)
                        .textFieldStyle(.roundedBorder)
                }
                VStack(alignment: .leading, spacing: 6) {
                    Text("端口").font(.caption)
                    TextField("默认 53320", text: $relayPortDraft)
                        .textFieldStyle(.roundedBorder)
                }
                VStack(alignment: .leading, spacing: 6) {
                    Text("接入密钥 / Token（可选，与服务端 --token 一致）").font(.caption)
                    TextField("留空则使用默认房间", text: $relayTokenDraft)
                        .textFieldStyle(.roundedBorder)
                }

                HStack {
                    if vm.relayEnabled {
                        Button("清除（仅局域网）", role: .destructive) {
                            vm.clearRelayConfig()
                            showRelaySheet = false
                        }
                    }
                    Spacer()
                    Button("取消") { showRelaySheet = false }
                    Button("保存并连接") {
                        let port = UInt16(relayPortDraft.trimmingCharacters(in: .whitespaces)) ?? 53320
                        vm.saveRelayConfig(host: relayHostDraft, port: port, token: relayTokenDraft)
                        showRelaySheet = false
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(relayHostDraft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }
            }
            .padding(22)
            .frame(width: 430)
            .onAppear {
                relayHostDraft = vm.relayHost
                relayPortDraft = vm.relayPort > 0 ? String(vm.relayPort) : "53320"
                relayTokenDraft = vm.relayToken
            }
        }
    }

    private func submitCurrentPin(sessionId: String) {
        let cleaned = pinInputText.filter(\.isNumber)
        guard cleaned.count == 6 else { return }
        vm.submitPin(sessionId: sessionId, pin: cleaned)
    }

    private func formatPin(_ pin: String) -> String {
        guard pin.count == 6 else { return pin }
        return "\(pin.prefix(3)) \(pin.suffix(3))"
    }

    private var localStatusHeader: some View {
        HStack(spacing: 16) {
            HStack(spacing: 8) {
                Circle()
                    .fill(vm.isRunning ? Color.green : Color.gray)
                    .frame(width: 9, height: 9)
                VStack(alignment: .leading, spacing: 2) {
                    Text(vm.deviceName)
                        .font(.headline)
                    Text("ID: \(vm.deviceId.prefix(8)) · FP: \(vm.fingerprintShort)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .monospaced()
                }
            }

            Spacer()

            HStack(spacing: 14) {
                if vm.localMetrics.batteryPct >= 0 {
                    Label(
                        "\(vm.localMetrics.batteryPct)%\(vm.localMetrics.isCharging ? " ⚡" : "")",
                        systemImage: vm.localMetrics.isCharging ? "battery.100.bolt" : "battery.75"
                    )
                    .font(.caption)
                }
                Text("↓ \(formatBytesPerSecond(vm.localMetrics.netRxBps))  ↑ \(formatBytesPerSecond(vm.localMetrics.netTxBps))")
                    .font(.caption)
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
            }

            Button {
                showRelaySheet = true
            } label: {
                HStack(spacing: 5) {
                    Circle()
                        .fill(vm.relayConnected ? Color.green : (vm.relayEnabled ? Color.orange : Color.secondary.opacity(0.5)))
                        .frame(width: 7, height: 7)
                    Text(vm.relayConnected ? "中继已连" : (vm.relayEnabled ? "中继中..." : "中继服务器"))
                }
            }

            Button {
                vm.triggerScan()
            } label: {
                Label("扫描", systemImage: "arrow.clockwise")
            }
            .disabled(!vm.isRunning)

            Button {
                vm.isRunning ? vm.stopEngine() : vm.startEngine()
            } label: {
                Text(vm.isRunning ? "停止" : "启动")
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(.bar)
    }

    @ViewBuilder
    private var detailBody: some View {
        switch selectedTab {
        case .devices:
            devicesView
        case .notifications:
            notificationsView
        case .clipboard:
            clipboardView
        case .images:
            imagesView
        case .logs:
            logsView
        }
    }

    private var devicesView: some View {
        VStack(spacing: 0) {
            // Remote control host status & permissions strip
            HStack(spacing: 12) {
                Toggle("允许已配对设备免确认远控", isOn: $vm.allowUnattendedRemote)
                    .toggleStyle(.checkbox)
                    .font(.caption)

                if let controller = vm.controlledByPeerName {
                    Text("🔴 正在被 \(controller) 远程控制")
                        .font(.caption.bold())
                        .foregroundStyle(.red)
                    Button("断开") { vm.stopHostingScreen() }
                        .controlSize(.mini)
                }

                Spacer()

                if !vm.hasScreenPermission {
                    Button("授权录屏权限") { vm.requestScreenPermission() }
                        .controlSize(.mini)
                }
                if !vm.hasAccessibilityPermission {
                    Button("授权控制权限(辅助功能)") { vm.requestAccessibilityPermission() }
                        .controlSize(.mini)
                }
                Button("刷新权限") { vm.refreshRemotePermissions() }
                    .controlSize(.mini)
            }
            .padding(.horizontal, 16)
            .padding(.vertical, 8)
            .background(Color.secondary.opacity(0.06))
            Divider()

            Group {
                if vm.peers.isEmpty {
                    VStack(spacing: 12) {
                        Image(systemName: "wifi")
                            .font(.system(size: 40))
                            .foregroundStyle(.secondary)
                        Text("正在扫描局域网内的 LanHub 设备...")
                            .font(.headline)
                        Text("请确保 Android 或其他设备已打开 LanHub 且位于同一局域网（UDP 53318）")
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                        Button("重新发送发现广播") {
                            vm.triggerScan()
                        }
                        .buttonStyle(.borderedProminent)
                    }
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                } else {
                    ScrollView {
                        LazyVGrid(columns: [GridItem(.adaptive(minimum: 320), spacing: 14)], spacing: 14) {
                            ForEach(vm.peers) { peer in
                                PeerCardView(
                                    peer: peer,
                                    onPair: { vm.startPair(peerId: peer.device_id) },
                                    onUnpair: { vm.unpair(peerId: peer.device_id) },
                                    onSendImage: { vm.pickAndSendImages(toPeerId: peer.device_id) },
                                    onRemoteControl: { vm.startControlling(peer: peer) }
                                )
                            }
                        }
                        .padding(16)
                    }
                }
            }
        }
    }

    private var notificationsView: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("已配对设备的实时消息通知")
                    .font(.headline)
                Spacer()
                Text("需在 Android 端开启「通知数读取」权限")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .padding([.horizontal, .top], 16)

            if vm.remoteNotifications.isEmpty || vm.remoteNotifications.values.allSatisfy(\.isEmpty) {
                VStack(spacing: 10) {
                    Image(systemName: "bell.slash")
                        .font(.system(size: 36))
                        .foregroundStyle(.secondary)
                    Text("暂无来自其他设备的活跃通知")
                        .font(.headline)
                    Text("配对成功且 Android 端授予通知权限后，手机上的通知摘要会实时同步到这里")
                        .font(.subheadline)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                List {
                    ForEach(Array(vm.remoteNotifications.keys.sorted()), id: \.self) { peerName in
                        let items = vm.remoteNotifications[peerName] ?? []
                        if !items.isEmpty {
                            Section(header: Text("\(peerName) (\(items.count))")) {
                                ForEach(items) { item in
                                    VStack(alignment: .leading, spacing: 4) {
                                        HStack {
                                            Text(item.app)
                                                .font(.caption.bold())
                                                .foregroundStyle(.tint)
                                            Spacer()
                                            Text(item.time)
                                                .font(.caption2)
                                                .foregroundStyle(.secondary)
                                        }
                                        if !item.title.isEmpty {
                                            Text(item.title)
                                                .font(.subheadline.bold())
                                        }
                                        if !item.text.isEmpty {
                                            Text(item.text)
                                                .font(.caption)
                                                .foregroundStyle(.secondary)
                                                .lineLimit(3)
                                        }
                                    }
                                    .padding(.vertical, 4)
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    private var clipboardView: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 16) {
                Toggle("自动推送本机剪贴板变化", isOn: $vm.autoSyncClipboard)
                Toggle("收到后自动写入本机", isOn: $vm.autoApplyIncomingClipboard)
                Spacer()
                Button {
                    vm.pushCurrentClipboardNow()
                } label: {
                    Label("立即同步本机剪贴板", systemImage: "arrow.up.doc")
                }
                .buttonStyle(.borderedProminent)
                .disabled(vm.connectedPairedPeers.isEmpty)
            }
            .padding([.horizontal, .top], 16)

            Divider()

            if vm.clipboardHistory.isEmpty {
                VStack(spacing: 10) {
                    Image(systemName: "doc.on.clipboard")
                        .font(.system(size: 36))
                        .foregroundStyle(.secondary)
                    Text("剪贴板同步记录为空")
                        .font(.headline)
                    Text("与设备配对后，复制文字或截图会自动通过加密通道同步到对端")
                        .font(.subheadline)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    LazyVStack(spacing: 10) {
                        ForEach(vm.clipboardHistory) { item in
                            HStack(alignment: .top, spacing: 12) {
                                VStack(alignment: .leading, spacing: 6) {
                                    HStack {
                                        Text(item.sourceName)
                                            .font(.caption.bold())
                                            .foregroundStyle(.tint)
                                        Text(item.timestamp)
                                            .font(.caption2)
                                            .foregroundStyle(.secondary)
                                        Text(item.kind == "image" ? "图片" : "文本")
                                            .font(.caption2)
                                            .padding(.horizontal, 6)
                                            .padding(.vertical, 2)
                                            .background(Color.secondary.opacity(0.15))
                                            .clipShape(Capsule())
                                    }
                                    if item.kind == "text" {
                                        Text(item.text)
                                            .font(.body)
                                            .textSelection(.enabled)
                                            .lineLimit(5)
                                    } else if let nsImg = NSImage(contentsOfFile: item.filePath) {
                                        Image(nsImage: nsImg)
                                            .resizable()
                                            .scaledToFit()
                                            .frame(maxHeight: 160)
                                            .clipShape(RoundedRectangle(cornerRadius: 8))
                                    }
                                }
                                Spacer()
                                Button("写入剪贴板") {
                                    vm.applyClipboardItemToLocal(item)
                                }
                                .controlSize(.small)
                            }
                            .padding(12)
                            .background(Color.secondary.opacity(0.08))
                            .clipShape(RoundedRectangle(cornerRadius: 10))
                        }
                    }
                    .padding(16)
                }
            }
        }
    }

    private var imagesView: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("局域网加密原图互传")
                    .font(.headline)
                Spacer()
                Button {
                    vm.pickAndSendImages()
                } label: {
                    Label("选择图片发送给所有已配对设备", systemImage: "paperplane.fill")
                }
                .buttonStyle(.borderedProminent)
                .disabled(vm.connectedPairedPeers.isEmpty)
            }
            .padding([.horizontal, .top], 16)

            Divider()

            if vm.transfers.isEmpty {
                VStack(spacing: 10) {
                    Image(systemName: "photo.stack")
                        .font(.system(size: 38))
                        .foregroundStyle(.secondary)
                    Text("暂无图片传输记录")
                        .font(.headline)
                    Text("点击右上角选择图片，或在 Android 端选择原图发送，将通过局域网加密流直传")
                        .font(.subheadline)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    LazyVStack(spacing: 12) {
                        ForEach(vm.transfers) { tr in
                            HStack(spacing: 14) {
                                if tr.done && tr.ok, let img = NSImage(contentsOfFile: tr.savedPath) {
                                    Image(nsImage: img)
                                        .resizable()
                                        .scaledToFill()
                                        .frame(width: 68, height: 68)
                                        .clipShape(RoundedRectangle(cornerRadius: 8))
                                } else {
                                    RoundedRectangle(cornerRadius: 8)
                                        .fill(Color.secondary.opacity(0.15))
                                        .frame(width: 68, height: 68)
                                        .overlay(
                                            Image(systemName: tr.direction == "send" ? "arrow.up.circle" : "arrow.down.circle")
                                                .font(.title2)
                                        )
                                }

                                VStack(alignment: .leading, spacing: 5) {
                                    HStack {
                                        Text(tr.fileName)
                                            .font(.headline)
                                            .lineLimit(1)
                                        Text(tr.direction == "send" ? "→ \(tr.peerName)" : "← \(tr.peerName)")
                                            .font(.caption)
                                            .foregroundStyle(.secondary)
                                        Spacer()
                                        Text(tr.timestamp)
                                            .font(.caption2)
                                            .foregroundStyle(.secondary)
                                    }

                                    if !tr.done {
                                        ProgressView(value: Double(tr.progress), total: 100.0)
                                    } else if !tr.ok {
                                        Text("失败：\(tr.error)")
                                            .font(.caption)
                                            .foregroundStyle(.red)
                                    } else {
                                        Text("已完成 · \(tr.totalBytes / 1024) KB · SHA-256 校验通过")
                                            .font(.caption)
                                            .foregroundStyle(.green)
                                    }

                                    if tr.done && tr.ok && !tr.savedPath.isEmpty {
                                        HStack(spacing: 8) {
                                            Button("在 Finder 中显示") {
                                                vm.revealInFinder(path: tr.savedPath)
                                            }
                                            .controlSize(.small)
                                            Button("复制图片") {
                                                vm.copyImageFileToPasteboard(path: tr.savedPath)
                                            }
                                            .controlSize(.small)
                                        }
                                    }
                                }
                            }
                            .padding(12)
                            .background(Color.secondary.opacity(0.08))
                            .clipShape(RoundedRectangle(cornerRadius: 10))
                        }
                    }
                    .padding(16)
                }
            }
        }
    }

    private var logsView: some View {
        VStack(spacing: 0) {
            HStack {
                Text("C++ Core 与本机运行日志 (\(vm.logs.count))")
                    .font(.headline)
                Spacer()
                Button("复制全部日志") {
                    vm.copyAllLogs()
                }
            }
            .padding(12)
            Divider()
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 4) {
                    ForEach(vm.logs) { entry in
                        Text("[\(entry.timestamp)] [\(entry.level.uppercased())] \(entry.message)")
                            .font(.system(.caption, design: .monospaced))
                            .foregroundStyle(entry.level == "error" ? .red : .primary)
                            .textSelection(.enabled)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                }
                .padding(12)
            }
        }
    }
}

private struct PeerCardView: View {
    let peer: PeerDevice
    let onPair: () -> Void
    let onUnpair: () -> Void
    let onSendImage: () -> Void
    let onRemoteControl: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Image(systemName: iconForOS(peer.os))
                    .font(.title2)
                    .foregroundStyle(.tint)
                VStack(alignment: .leading, spacing: 2) {
                    Text(peer.device_name)
                        .font(.headline)
                    let endpointStr = (peer.via_relay ?? false) ? "服务器中继" : "\(peer.ip):\(peer.port)"
                    Text("\(peer.os.uppercased()) · \(endpointStr)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .monospaced()
                }
                Spacer()
                Text(statusBadgeText)
                    .font(.caption2)
                    .padding(.horizontal, 8)
                    .padding(.vertical, 3)
                    .background(statusBadgeColor.opacity(0.18))
                    .foregroundStyle(statusBadgeColor)
                    .clipShape(Capsule())
            }

            Divider()

            HStack(spacing: 14) {
                Label(
                    peer.battery_pct >= 0 ? "\(peer.battery_pct)%\(peer.is_charging ? " ⚡" : "")" : "--",
                    systemImage: peer.is_charging ? "battery.100.bolt" : "battery.75"
                )
                Label(
                    "↓\(formatBytesPerSecond(peer.net_rx_bps)) ↑\(formatBytesPerSecond(peer.net_tx_bps))",
                    systemImage: "arrow.up.arrow.down.circle"
                )
                Label(
                    peer.unread_notifications >= 0 ? "\(peer.unread_notifications)" : "--",
                    systemImage: "bell"
                )
            }
            .font(.caption)
            .monospacedDigit()
            .foregroundStyle(peer.paired && peer.connected ? .primary : .secondary)

            HStack {
                Text("FP: \(peer.fp_short)")
                    .font(.caption2)
                    .monospaced()
                    .foregroundStyle(.tertiary)
                Spacer()
                if peer.paired {
                    Button("远程控制") { onRemoteControl() }
                        .buttonStyle(.borderedProminent)
                        .controlSize(.small)
                        .disabled(!peer.connected)
                    Button("发图") { onSendImage() }
                        .controlSize(.small)
                        .disabled(!peer.connected)
                    Button("取消配对", role: .destructive) { onUnpair() }
                        .controlSize(.small)
                } else {
                    Button("6位PIN配对") { onPair() }
                        .buttonStyle(.borderedProminent)
                        .controlSize(.small)
                }
            }
        }
        .padding(14)
        .background(Color.secondary.opacity(0.08))
        .clipShape(RoundedRectangle(cornerRadius: 12))
    }

    private var statusBadgeText: String {
        if peer.paired && peer.connected { return "已加密连接" }
        if peer.paired { return "已配对 · 重连中" }
        return "未配对"
    }

    private var statusBadgeColor: Color {
        if peer.paired && peer.connected { return .green }
        if peer.paired { return .blue }
        return .orange
    }

    private func iconForOS(_ os: String) -> String {
        switch os.lowercased() {
        case "macos": return "laptopcomputer"
        case "android": return "smartphone"
        case "ios": return "iphone"
        case "windows": return "desktopcomputer"
        default: return "cpu"
        }
    }
}
