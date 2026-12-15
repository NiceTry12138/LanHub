import SwiftUI
import AppKit

struct MacRemoteViewerSheet: View {
    @ObservedObject var vm: LanHubViewModel
    let target: RemoteControlTarget
    @State private var inputText: String = ""

    var body: some View {
        VStack(spacing: 0) {
            // Toolbar
            HStack(spacing: 10) {
                Circle()
                    .fill(vm.remoteScreenImage != nil ? Color.green : Color.orange)
                    .frame(width: 8, height: 8)
                Text("远程控制：\(target.peerName) (\(target.peerOs.uppercased()))")
                    .font(.headline)
                Spacer()

                if target.peerOs.lowercased() == "android" {
                    Button("↓下滑") { vm.sendRemoteSystemAction("swipe_up") }
                        .help("向上滑动屏幕（往下浏览内容）")
                    Button("↑上滑") { vm.sendRemoteSystemAction("swipe_down") }
                        .help("向下滑动屏幕（往上浏览内容）")
                    Button("返回") { vm.sendRemoteSystemAction("back") }
                    Button("Home") { vm.sendRemoteSystemAction("home") }
                    Button("多任务") { vm.sendRemoteSystemAction("recents") }
                } else {
                    Button("Esc") { vm.sendRemoteKey("escape") }
                    Button("复制") { vm.sendRemoteKey("copy") }
                    Button("粘贴") { vm.sendRemoteKey("paste") }
                }

                Button("断开控制", role: .destructive) {
                    vm.stopControlling()
                }
                .buttonStyle(.borderedProminent)
            }
            .padding(10)
            .background(.bar)

            Divider()

            // Live Remote Video Canvas
            ZStack {
                Color.black
                if let cgImg = vm.remoteScreenImage {
                    RemoteCanvasRepresentable(
                        image: cgImg,
                        isAndroidTarget: target.peerOs.lowercased() == "android",
                        onPointer: { action, nx, ny, dx, dy in
                            vm.sendRemotePointer(action: action, nx: nx, ny: ny, dx: dx, dy: dy)
                        },
                        onKey: { keyName in
                            vm.sendRemoteKey(keyName)
                        },
                        onSystem: { sysAction in
                            vm.sendRemoteSystemAction(sysAction)
                        },
                        onText: { txt in
                            vm.sendRemoteText(txt)
                        }
                    )
                } else {
                    VStack(spacing: 10) {
                        ProgressView()
                        Text("正在等待 \(target.peerName) 推送画面...")
                            .foregroundStyle(.white.opacity(0.85))
                        if target.peerOs.lowercased() == "android" {
                            Text("提示：请确认 Android 端已开启「远控待机」或已同意录屏权限")
                                .font(.caption)
                                .foregroundStyle(.white.opacity(0.6))
                        }
                    }
                }
            }
            .frame(minWidth: 760, minHeight: 460)

            Divider()

            // Bottom Chinese / UTF-8 Text & Special Key Bar
            HStack(spacing: 8) {
                TextField("输入文字（支持中文）后回车直接发送到远端...", text: $inputText)
                    .textFieldStyle(.roundedBorder)
                    .onSubmit {
                        sendTypedText()
                    }
                Button("发送文本") { sendTypedText() }
                    .disabled(inputText.isEmpty)
                Button("回车") { vm.sendRemoteKey("enter") }
                Button("退格") { vm.sendRemoteKey("backspace") }
                if target.peerOs.lowercased() == "android" {
                    Text("提示：左键拖拽 / 触控板双指滑 / 方向键均可滑动屏幕")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }
            .padding(10)
            .background(.bar)
        }
        .frame(minWidth: 860, minHeight: 600)
    }

    private func sendTypedText() {
        let t = inputText
        guard !t.isEmpty else { return }
        vm.sendRemoteText(t)
        inputText = ""
    }
}

private struct RemoteCanvasRepresentable: NSViewRepresentable {
    let image: CGImage
    let isAndroidTarget: Bool
    let onPointer: (_ action: String, _ nx: Double, _ ny: Double, _ dx: Double, _ dy: Double) -> Void
    let onKey: (_ keyName: String) -> Void
    let onSystem: (_ action: String) -> Void
    let onText: (_ text: String) -> Void

    func makeNSView(context: Context) -> RemoteCanvasNSView {
        let v = RemoteCanvasNSView()
        v.isAndroidTarget = isAndroidTarget
        v.onPointer = onPointer
        v.onKey = onKey
        v.onSystem = onSystem
        v.onText = onText
        v.updateImage(image)
        return v
    }

    func updateNSView(_ nsView: RemoteCanvasNSView, context: Context) {
        nsView.isAndroidTarget = isAndroidTarget
        nsView.onPointer = onPointer
        nsView.onKey = onKey
        nsView.onSystem = onSystem
        nsView.onText = onText
        nsView.updateImage(image)
    }
}

final class RemoteCanvasNSView: NSView {
    private var currentImage: CGImage?
    private var imageRect: CGRect = .zero
    private var isPointerDown = false
    private var pendingScrollX: Double = 0
    private var pendingScrollY: Double = 0
    private var lastScrollPt: (Double, Double) = (0.5, 0.5)
    private var lastScrollSentAt: TimeInterval = 0
    private var scrollFlushWork: DispatchWorkItem?

    var isAndroidTarget: Bool = false
    var onPointer: ((_ action: String, _ nx: Double, _ ny: Double, _ dx: Double, _ dy: Double) -> Void)?
    var onKey: ((_ keyName: String) -> Void)?
    var onSystem: ((_ action: String) -> Void)?
    var onText: ((_ text: String) -> Void)?

    override var acceptsFirstResponder: Bool { true }

    func updateImage(_ img: CGImage) {
        currentImage = img
        needsDisplay = true
    }

    override func draw(_ dirtyRect: NSRect) {
        NSColor.black.setFill()
        dirtyRect.fill()
        guard let img = currentImage, let ctx = NSGraphicsContext.current?.cgContext else { return }

        let imgW = CGFloat(img.width)
        let imgH = CGFloat(img.height)
        guard imgW > 0, imgH > 0, bounds.width > 0, bounds.height > 0 else { return }

        let scale = min(bounds.width / imgW, bounds.height / imgH)
        let drawW = imgW * scale
        let drawH = imgH * scale
        let rect = CGRect(
            x: (bounds.width - drawW) / 2.0,
            y: (bounds.height - drawH) / 2.0,
            width: drawW,
            height: drawH
        )
        imageRect = rect
        ctx.interpolationQuality = .high
        ctx.draw(img, in: rect)
    }

    private func normalizedPoint(for event: NSEvent, clampOutside: Bool = false) -> (Double, Double)? {
        guard imageRect.width > 0, imageRect.height > 0 else { return nil }
        let pt = convert(event.locationInWindow, from: nil)
        if !clampOutside && !imageRect.contains(pt) { return nil }
        let nx = Double((pt.x - imageRect.minX) / imageRect.width)
        // Flip Y: AppKit origin is bottom-left, screen coordinates origin is top-left
        let ny = Double(1.0 - (pt.y - imageRect.minY) / imageRect.height)
        return (max(0, min(1, nx)), max(0, min(1, ny)))
    }

    override func mouseDown(with event: NSEvent) {
        window?.makeFirstResponder(self)
        if let (nx, ny) = normalizedPoint(for: event, clampOutside: false) {
            isPointerDown = true
            onPointer?("down", nx, ny, 0, 0)
        }
    }

    override func mouseDragged(with event: NSEvent) {
        guard isPointerDown else { return }
        if let (nx, ny) = normalizedPoint(for: event, clampOutside: true) {
            onPointer?("move", nx, ny, 0, 0)
        }
    }

    override func mouseUp(with event: NSEvent) {
        guard isPointerDown else { return }
        isPointerDown = false
        if let (nx, ny) = normalizedPoint(for: event, clampOutside: true) {
            onPointer?("up", nx, ny, 0, 0)
        }
    }

    override func rightMouseDown(with event: NSEvent) {
        if let (nx, ny) = normalizedPoint(for: event, clampOutside: false) {
            onPointer?("right_click", nx, ny, 0, 0)
        }
    }

    override func scrollWheel(with event: NSEvent) {
        guard let (nx, ny) = normalizedPoint(for: event, clampOutside: false) else { return }
        if !isAndroidTarget {
            onPointer?("scroll", nx, ny, Double(event.scrollingDeltaX), Double(event.scrollingDeltaY))
            return
        }

        // Ignore post-gesture momentum tail so Android doesn't stutter after lifting fingers
        if event.momentumPhase != [] { return }

        let mult = event.hasPreciseScrollingDeltas ? 1.0 : 12.0
        pendingScrollX += Double(event.scrollingDeltaX) * mult
        pendingScrollY += Double(event.scrollingDeltaY) * mult
        lastScrollPt = (nx, ny)

        let now = ProcessInfo.processInfo.systemUptime
        if event.phase == .ended || event.phase == .cancelled || (now - lastScrollSentAt >= 0.22 && (abs(pendingScrollY) >= 18 || abs(pendingScrollX) >= 18)) {
            flushAndroidScroll()
        } else {
            scrollFlushWork?.cancel()
            let work = DispatchWorkItem { [weak self] in
                self?.flushAndroidScroll()
            }
            scrollFlushWork = work
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.14, execute: work)
        }
    }

    private func flushAndroidScroll() {
        scrollFlushWork?.cancel()
        scrollFlushWork = nil
        let dx = pendingScrollX
        let dy = pendingScrollY
        pendingScrollX = 0
        pendingScrollY = 0
        guard abs(dx) >= 6 || abs(dy) >= 6 else { return }
        lastScrollSentAt = ProcessInfo.processInfo.systemUptime
        onPointer?("scroll", lastScrollPt.0, lastScrollPt.1, dx, dy)
    }

    override func keyDown(with event: NSEvent) {
        if isAndroidTarget {
            switch event.keyCode {
            case 125: onSystem?("swipe_up"); return     // Down arrow -> scroll down (swipe finger up)
            case 126: onSystem?("swipe_down"); return   // Up arrow -> scroll up (swipe finger down)
            case 123: onSystem?("swipe_right"); return  // Left arrow -> swipe right (prev page)
            case 124: onSystem?("swipe_left"); return   // Right arrow -> swipe left (next page)
            default: break
            }
        }
        switch event.keyCode {
        case 36: onKey?("enter"); return
        case 51: onKey?("backspace"); return
        case 53: onKey?("escape"); return
        case 48: onKey?("tab"); return
        case 123: onKey?("left"); return
        case 124: onKey?("right"); return
        case 125: onKey?("down"); return
        case 126: onKey?("up"); return
        default: break
        }
        if event.modifierFlags.contains(.command) {
            if event.charactersIgnoringModifiers == "c" { onKey?("copy"); return }
            if event.charactersIgnoringModifiers == "v" { onKey?("paste"); return }
            if event.charactersIgnoringModifiers == "a" { onKey?("select_all"); return }
            if event.charactersIgnoringModifiers == "z" { onKey?("undo"); return }
        }
        if let chars = event.characters, !chars.isEmpty {
            onText?(chars)
        }
    }
}
