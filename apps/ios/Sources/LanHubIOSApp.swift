import SwiftUI
import PhotosUI

@main
struct LanHubIOSApp: App {
    @StateObject private var vm = LanHubIOSViewModel()
    @Environment(\.scenePhase) private var scenePhase

    var body: some Scene {
        WindowGroup {
            IOSRootView(vm: vm)
                .onChange(of: scenePhase) { phase in
                    if phase == .active {
                        vm.onForeground()
                    } else if phase == .background {
                        vm.onBackground()
                    }
                }
                .onAppear {
                    vm.onForeground()
                }
        }
    }
}

struct IOSRootView: View {
    @ObservedObject var vm: LanHubIOSViewModel
    @State private var pinInputText = ""
    @State private var selectedPhotos: [PhotosPickerItem] = []
    @State private var showRelaySheet = false
    @State private var relayHostDraft = ""
    @State private var relayPortDraft = "53320"
    @State private var relayTokenDraft = ""

    var body: some View {
        VStack(spacing: 0) {
            if !vm.banner.isEmpty {
                Text(vm.banner)
                    .font(.footnote)
                    .padding(.vertical, 6)
                    .frame(maxWidth: .infinity)
                    .background(Color.accentColor.opacity(0.15))
            }

            TabView {
                devicesTab
                    .tabItem { Label("设备", systemImage: "laptopcomputer.and.iphone") }
                notificationsTab
                    .tabItem { Label("通知", systemImage: "bell.badge") }
                clipboardTab
                    .tabItem { Label("剪贴板", systemImage: "doc.on.clipboard") }
                imagesTab
                    .tabItem { Label("传图", systemImage: "photo.on.rectangle.angled") }
                logsTab
                    .tabItem { Label("日志", systemImage: "terminal") }
            }
        }
        .fullScreenCover(item: $vm.remoteTarget) { target in
            IOSRemoteViewerSheet(vm: vm, target: target)
        }
        .sheet(isPresented: $showRelaySheet) {
            NavigationStack {
                Form {
                    Section("说明") {
                        Text("默认使用局域网直连。配置中继服务器后将额外接入不同局域网设备（同局域网仍优先直连）。")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                        Text("状态：\(vm.relayStatus)")
                            .font(.footnote.bold())
                            .foregroundStyle(vm.relayConnected ? .green : .orange)
                    }
                    Section("服务器配置") {
                        TextField("服务器 IP 或域名", text: $relayHostDraft)
                            .autocorrectionDisabled()
                            .textInputAutocapitalization(.never)
                        TextField("端口（默认 53320）", text: $relayPortDraft)
                            .keyboardType(.numberPad)
                        TextField("接入密钥 Token（可选）", text: $relayTokenDraft)
                            .autocorrectionDisabled()
                            .textInputAutocapitalization(.never)
                    }
                    Section {
                        Button("保存并连接") {
                            let port = UInt16(relayPortDraft.trimmingCharacters(in: .whitespaces)) ?? 53320
                            vm.saveRelayConfig(host: relayHostDraft, port: port, token: relayTokenDraft)
                            showRelaySheet = false
                        }
                        .disabled(relayHostDraft.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                        if vm.relayEnabled {
                            Button("清除（仅局域网）", role: .destructive) {
                                vm.saveRelayConfig(host: "", port: 0, token: "")
                                showRelaySheet = false
                            }
                        }
                    }
                }
                .navigationTitle("中继服务器")
                .toolbar {
                    ToolbarItem(placement: .cancellationAction) {
                        Button("关闭") { showRelaySheet = false }
                    }
                }
                .onAppear {
                    relayHostDraft = vm.relayHost
                    relayPortDraft = vm.relayPort > 0 ? String(vm.relayPort) : "53320"
                    relayTokenDraft = vm.relayToken
                }
            }
        }
        .sheet(item: $vm.pinDisplay) { state in
            VStack(spacing: 16) {
                Text("配对请求").font(.title2.bold())
                Text("「\(state.peer_name)」请求配对，请在对端输入以下 6 位配对码：")
                    .multilineTextAlignment(.center)
                Text(state.pin.count == 6 ? "\(state.pin.prefix(3)) \(state.pin.suffix(3))" : state.pin)
                    .font(.system(size: 40, weight: .bold, design: .monospaced))
                    .foregroundStyle(.tint)
                Button("取消配对", role: .cancel) { vm.cancelPair(sessionId: state.session_id) }
            }
            .padding(24)
        }
        .sheet(item: $vm.pinInput) { state in
            VStack(spacing: 16) {
                Text("输入 6 位配对码").font(.title2.bold())
                Text("请输入「\(state.peer_name)」屏幕上显示的 6 位数字：")
                TextField("6 位数字 PIN", text: $pinInputText)
                    .keyboardType(.numberPad)
                    .textFieldStyle(.roundedBorder)
                    .font(.system(size: 24, design: .monospaced))
                    .multilineTextAlignment(.center)
                if !vm.pairError.isEmpty {
                    Text(vm.pairError).foregroundStyle(.red).font(.footnote)
                }
                HStack(spacing: 16) {
                    Button("取消") { pinInputText = ""; vm.cancelPair(sessionId: state.session_id) }
                    Button("确认配对") {
                        let clean = pinInputText.filter(\.isNumber)
                        if clean.count == 6 { vm.submitPin(sessionId: state.session_id, pin: clean) }
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(pinInputText.filter(\.isNumber).count != 6)
                }
            }
            .padding(24)
            .onAppear { pinInputText = "" }
        }
    }

    private var devicesTab: some View {
        NavigationStack {
            List {
                Section("本机状态") {
                    Text("\(vm.deviceName) · FP \(vm.fpShort)")
                        .font(.footnote.monospaced())
                    let bat = vm.localMetrics.batteryPct >= 0 ? "\(vm.localMetrics.batteryPct)%\(vm.localMetrics.isCharging ? " ⚡" : "")" : "--"
                    Text("电量: \(bat)  |  ↓\(formatBytesPerSec(vm.localMetrics.netRxBps)) ↑\(formatBytesPerSec(vm.localMetrics.netTxBps))")
                        .font(.footnote)
                }
                Section("局域网设备 (\(vm.peers.count))") {
                    if vm.peers.isEmpty {
                        Text("正在扫描局域网设备...").foregroundStyle(.secondary)
                    } else {
                        ForEach(vm.peers) { peer in
                            VStack(alignment: .leading, spacing: 6) {
                                HStack {
                                    Text(peer.device_name).font(.headline)
                                    Spacer()
                                    Text(peer.paired && peer.connected ? "已加密连接" : (peer.paired ? "重连中" : "未配对"))
                                        .font(.caption)
                                        .foregroundStyle(peer.paired && peer.connected ? .green : .orange)
                                }
                                let epStr = (peer.via_relay ?? false) ? "服务器中继" : "\(peer.ip):\(peer.port)"
                                Text("\(peer.os.uppercased()) · \(epStr) · FP \(peer.fp_short)")
                                    .font(.caption.monospaced())
                                    .foregroundStyle(.secondary)
                                let bat = peer.battery_pct >= 0 ? "\(peer.battery_pct)%\(peer.is_charging ? " ⚡" : "")" : "--"
                                let notif = peer.unread_notifications >= 0 ? "\(peer.unread_notifications)" : "--"
                                Text("电量: \(bat) | ↓\(formatBytesPerSec(peer.net_rx_bps)) ↑\(formatBytesPerSec(peer.net_tx_bps)) | 消息: \(notif)")
                                    .font(.caption)
                                HStack(spacing: 8) {
                                    Spacer()
                                    if peer.paired {
                                        Button("远程控制") { vm.startControlling(peer: peer) }
                                            .buttonStyle(.borderedProminent)
                                            .controlSize(.small)
                                            .disabled(!peer.connected)
                                        Button("取消配对", role: .destructive) { vm.unpair(peerId: peer.device_id) }
                                            .buttonStyle(.bordered)
                                            .controlSize(.small)
                                    } else {
                                        Button("6位PIN配对") { vm.startPair(peerId: peer.device_id) }
                                            .buttonStyle(.borderedProminent)
                                            .controlSize(.small)
                                    }
                                }
                            }
                            .padding(.vertical, 4)
                        }
                    }
                }
            }
            .navigationTitle("LanHub")
            .toolbar {
                ToolbarItemGroup(placement: .topBarTrailing) {
                    Button(vm.relayConnected ? "中继已连" : (vm.relayEnabled ? "中继中" : "中继")) {
                        showRelaySheet = true
                    }
                    Button { vm.triggerScan() } label: { Image(systemName: "arrow.clockwise") }
                }
            }
        }
    }

    private var notificationsTab: some View {
        NavigationStack {
            List {
                if vm.remoteNotifications.isEmpty {
                    Text("暂无来自其他设备的通知摘要").foregroundStyle(.secondary)
                } else {
                    ForEach(Array(vm.remoteNotifications.keys.sorted()), id: \.self) { peerName in
                        Section(peerName) {
                            ForEach(vm.remoteNotifications[peerName] ?? []) { item in
                                VStack(alignment: .leading, spacing: 3) {
                                    HStack {
                                        Text(item.app).font(.caption.bold()).foregroundStyle(.tint)
                                        Spacer()
                                        Text(item.time).font(.caption2).foregroundStyle(.secondary)
                                    }
                                    if !item.title.isEmpty { Text(item.title).font(.subheadline.bold()) }
                                    if !item.text.isEmpty { Text(item.text).font(.caption).foregroundStyle(.secondary) }
                                }
                            }
                        }
                    }
                }
            }
            .navigationTitle("消息通知")
        }
    }

    private var clipboardTab: some View {
        NavigationStack {
            List {
                Section {
                    Toggle("收到自动写入剪贴板", isOn: $vm.autoApplyClipboard)
                    Button("推送本机剪贴板到已配对设备") { vm.pushClipboardNow() }
                        .disabled(!vm.hasConnectedPeer)
                }
                Section("同步历史") {
                    ForEach(vm.clipHistory) { item in
                        VStack(alignment: .leading, spacing: 6) {
                            Text("\(item.sourceName) · \(item.timestamp) · \(item.kind == "image" ? "图片" : "文本")")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                            if item.kind == "text" {
                                Text(item.text)
                            } else if let img = UIImage(contentsOfFile: item.filePath) {
                                Image(uiImage: img).resizable().scaledToFit().frame(maxHeight: 160)
                            }
                            Button("写入本机剪贴板") { vm.applyClipItem(item) }
                                .buttonStyle(.bordered)
                                .controlSize(.small)
                        }
                    }
                }
            }
            .navigationTitle("剪贴板")
        }
    }

    private var imagesTab: some View {
        NavigationStack {
            List {
                Section {
                    PhotosPicker(selection: $selectedPhotos, maxSelectionCount: 9, matching: .images) {
                        Label("从相册选择原图发送", systemImage: "paperplane.fill")
                    }
                    .disabled(!vm.hasConnectedPeer)
                    .onChange(of: selectedPhotos) { items in
                        for item in items {
                            Task {
                                if let data = try? await item.loadTransferable(type: Data.self) {
                                    vm.sendImageData(data, fileName: "ios_photo_\(Int(Date().timeIntervalSince1970)).jpg")
                                }
                            }
                        }
                        selectedPhotos = []
                    }
                }
                Section("传输记录") {
                    ForEach(vm.transfers) { tr in
                        VStack(alignment: .leading, spacing: 6) {
                            Text("\(tr.fileName) (\(tr.direction == "send" ? "→" : "←") \(tr.peerName))")
                                .font(.subheadline.bold())
                            if !tr.done {
                                ProgressView(value: Double(tr.progress), total: 100.0)
                            } else if tr.ok {
                                if let img = UIImage(contentsOfFile: tr.savedPath) {
                                    Image(uiImage: img).resizable().scaledToFit().frame(maxHeight: 140)
                                }
                                if tr.direction == "recv" {
                                    Button("保存到相册") { vm.saveImageToPhotos(path: tr.savedPath) }
                                        .buttonStyle(.bordered)
                                        .controlSize(.small)
                                }
                            } else {
                                Text("失败：\(tr.error)").foregroundStyle(.red).font(.caption)
                            }
                        }
                    }
                }
            }
            .navigationTitle("图片互传")
        }
    }

    private var logsTab: some View {
        NavigationStack {
            List(vm.logs) { entry in
                Text("[\(entry.time)] [\(entry.level.uppercased())] \(entry.message)")
                    .font(.caption2.monospaced())
            }
            .navigationTitle("调试日志")
            .toolbar {
                Button("复制") { vm.copyLogs() }
            }
        }
    }
}
