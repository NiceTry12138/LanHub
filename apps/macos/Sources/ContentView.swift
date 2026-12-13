import SwiftUI

enum SidebarTab: String, CaseIterable, Identifiable {
    case devices = "设备列表"
    case clipboard = "剪贴板"
    case images = "图片互传"
    case logs = "调试日志"

    var id: String { rawValue }

    var systemImage: String {
        switch self {
        case .devices: return "laptopcomputer.and.iphone"
        case .clipboard: return "doc.on.clipboard"
        case .images: return "photo.on.rectangle.angled"
        case .logs: return "terminal"
        }
    }
}

struct ContentView: View {
    @ObservedObject var vm: LanHubViewModel
    @State private var selectedTab: SidebarTab = .devices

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
                Divider()
                detailBody
            }
        }
        .frame(minWidth: 760, minHeight: 500)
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
        case .clipboard:
            clipboardView
        case .images:
            imagesPlaceholderView
        case .logs:
            logsView
        }
    }

    private var devicesView: some View {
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
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 260), spacing: 14)], spacing: 14) {
                        ForEach(vm.peers) { peer in
                            PeerCardView(peer: peer)
                        }
                    }
                    .padding(16)
                }
            }
        }
    }

    private var clipboardView: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("本机剪贴板预览（M3 接入跨端实时同步）")
                .font(.headline)
            Text(vm.localClipboardPreview)
                .font(.body)
                .monospaced()
                .padding(12)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.secondary.opacity(0.08))
                .clipShape(RoundedRectangle(cornerRadius: 8))
            Button("刷新本机剪贴板") {
                vm.refreshLocalClipboard()
            }
            Spacer()
        }
        .padding(16)
    }

    private var imagesPlaceholderView: some View {
        VStack(spacing: 10) {
            Image(systemName: "photo.stack")
                .font(.system(size: 38))
                .foregroundStyle(.secondary)
            Text("局域网原图互传")
                .font(.headline)
            Text("将在 M4 里程碑通过 mTLS HTTP 流式通道启用")
                .font(.subheadline)
                .foregroundStyle(.secondary)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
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

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Image(systemName: iconForOS(peer.os))
                    .font(.title2)
                    .foregroundStyle(.tint)
                VStack(alignment: .leading, spacing: 2) {
                    Text(peer.device_name)
                        .font(.headline)
                    Text("\(peer.os.uppercased()) · \(peer.ip):\(peer.port)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .monospaced()
                }
                Spacer()
                Text(peer.paired ? "已配对" : "未配对")
                    .font(.caption2)
                    .padding(.horizontal, 8)
                    .padding(.vertical, 3)
                    .background(peer.paired ? Color.green.opacity(0.18) : Color.orange.opacity(0.18))
                    .foregroundStyle(peer.paired ? .green : .orange)
                    .clipShape(Capsule())
            }

            Divider()

            HStack(spacing: 12) {
                Label(
                    peer.battery_pct >= 0 ? "\(peer.battery_pct)%" : "--",
                    systemImage: "battery.75"
                )
                Label(
                    "↓\(formatBytesPerSecond(peer.net_rx_bps))",
                    systemImage: "arrow.down.circle"
                )
                Label(
                    peer.unread_notifications >= 0 ? "\(peer.unread_notifications)" : "--",
                    systemImage: "bell"
                )
            }
            .font(.caption)
            .foregroundStyle(.secondary)

            HStack {
                Text("FP: \(peer.fp_short)")
                    .font(.caption2)
                    .monospaced()
                    .foregroundStyle(.tertiary)
                Spacer()
                Button("6位PIN配对 (M2)") {}
                    .disabled(true)
                    .controlSize(.small)
            }
        }
        .padding(14)
        .background(Color.secondary.opacity(0.08))
        .clipShape(RoundedRectangle(cornerRadius: 12))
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
