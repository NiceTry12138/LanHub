import SwiftUI
import AppKit

@main
struct LanHubMacApp: App {
    @StateObject private var vm = LanHubViewModel()

    init() {
        NSApplication.shared.setActivationPolicy(.regular)
        NSApplication.shared.activate(ignoringOtherApps: true)
    }

    var body: some Scene {
        WindowGroup("LanHub") {
            ContentView(vm: vm)
                .onReceive(NotificationCenter.default.publisher(for: NSApplication.willTerminateNotification)) { _ in
                    vm.stopEngine()
                }
        }
        .windowStyle(.titleBar)
    }
}
