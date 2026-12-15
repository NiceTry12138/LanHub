import Foundation
import AppKit
import CoreGraphics
import CoreMedia
import CoreVideo
import VideoToolbox
import ScreenCaptureKit
import ApplicationServices
import ImageIO
import UniformTypeIdentifiers

// MARK: - macOS Permissions Helper

enum MacRemotePermissions {
    static func hasScreenRecordingPermission() -> Bool {
        CGPreflightScreenCaptureAccess()
    }

    static func requestScreenRecordingPermission() {
        CGRequestScreenCaptureAccess()
    }

    static func hasAccessibilityPermission() -> Bool {
        AXIsProcessTrusted()
    }

    static func requestAccessibilityPermission() {
        let key = kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String
        let options = [key: true] as CFDictionary
        _ = AXIsProcessTrustedWithOptions(options)
    }
}

// MARK: - Non-blocking Floating Toast HUD ("正在被 XX 远程控制")

@MainActor
final class MacRemoteToastWindow {
    private var panel: NSPanel?

    func show(message: String) {
        hide()
        guard let screen = NSScreen.main else { return }

        let width: CGFloat = 340
        let height: CGFloat = 44
        let x = screen.frame.midX - width / 2
        let y = screen.visibleFrame.maxY - height - 18

        let p = NSPanel(
            contentRect: NSRect(x: x, y: y, width: width, height: height),
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        p.level = .statusBar
        p.isOpaque = false
        p.backgroundColor = .clear
        p.ignoresMouseEvents = true
        p.collectionBehavior = [.canJoinAllSpaces, .stationary, .fullScreenAuxiliary]

        let bg = NSVisualEffectView(frame: NSRect(x: 0, y: 0, width: width, height: height))
        bg.material = .hudWindow
        bg.state = .active
        bg.wantsLayer = true
        bg.layer?.cornerRadius = 22
        bg.layer?.borderWidth = 1
        bg.layer?.borderColor = NSColor.systemRed.withAlphaComponent(0.6).cgColor

        let label = NSTextField(labelWithString: "🔴 \(message)")
        label.font = NSFont.systemFont(ofSize: 13, weight: .semibold)
        label.textColor = .labelColor
        label.alignment = .center
        label.frame = NSRect(x: 12, y: 12, width: width - 24, height: 20)
        bg.addSubview(label)

        p.contentView = bg
        p.orderFrontRegardless()
        self.panel = p
    }

    func hide() {
        panel?.orderOut(nil)
        panel = nil
    }
}

// MARK: - macOS Input Injector (Mouse / Scroll / Keyboard / UTF-8 Chinese Text)

final class MacInputInjector {
    private var isMouseDown = false
    private var downPoint: CGPoint = .zero
    private var didStartDrag = false
    private var lastClickTime: TimeInterval = 0
    private var lastClickPoint: CGPoint = .zero
    private var currentClickState: Int64 = 1

    @discardableResult
    func handleInputJson(_ json: String) -> Bool {
        guard MacRemotePermissions.hasAccessibilityPermission() else {
            return false
        }
        guard let data = json.data(using: .utf8),
              let dict = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let kind = dict["kind"] as? String else { return true }

        let bounds = CGDisplayBounds(CGMainDisplayID())

        if kind == "pointer" {
            let action = dict["action"] as? String ?? ""
            let nx = CGFloat((dict["nx"] as? Double) ?? 0.5)
            let ny = CGFloat((dict["ny"] as? Double) ?? 0.5)
            let pt = CGPoint(
                x: bounds.origin.x + max(0, min(1, nx)) * bounds.width,
                y: bounds.origin.y + max(0, min(1, ny)) * bounds.height
            )

            switch action {
            case "down":
                let now = ProcessInfo.processInfo.systemUptime
                let dist = hypot(pt.x - lastClickPoint.x, pt.y - lastClickPoint.y)
                if now - lastClickTime < 0.42 && dist < 28 {
                    currentClickState = min(3, currentClickState + 1)
                } else {
                    currentClickState = 1
                }
                lastClickTime = now
                lastClickPoint = pt
                isMouseDown = true
                didStartDrag = false
                downPoint = pt
                moveCursor(to: pt)
                postMouse(.leftMouseDown, at: pt, button: .left, clickState: currentClickState)
            case "move":
                if isMouseDown {
                    let dist = hypot(pt.x - downPoint.x, pt.y - downPoint.y)
                    if didStartDrag || dist >= 6.0 {
                        didStartDrag = true
                        postMouse(.leftMouseDragged, at: pt, button: .left, clickState: currentClickState)
                    }
                } else {
                    moveCursor(to: pt)
                }
            case "up":
                let releasePt = didStartDrag ? pt : downPoint
                isMouseDown = false
                didStartDrag = false
                postMouse(.leftMouseUp, at: releasePt, button: .left, clickState: currentClickState)
            case "click":
                moveCursor(to: pt)
                postMouse(.leftMouseDown, at: pt, button: .left, clickState: 1)
                usleep(12_000)
                postMouse(.leftMouseUp, at: pt, button: .left, clickState: 1)
            case "double_click":
                moveCursor(to: pt)
                postMouse(.leftMouseDown, at: pt, button: .left, clickState: 1)
                postMouse(.leftMouseUp, at: pt, button: .left, clickState: 1)
                usleep(20_000)
                postMouse(.leftMouseDown, at: pt, button: .left, clickState: 2)
                postMouse(.leftMouseUp, at: pt, button: .left, clickState: 2)
            case "right_click":
                moveCursor(to: pt)
                postMouse(.rightMouseDown, at: pt, button: .right, clickState: 1)
                usleep(12_000)
                postMouse(.rightMouseUp, at: pt, button: .right, clickState: 1)
            case "scroll":
                moveCursor(to: pt)
                let dx = Int32((dict["dx"] as? Double) ?? 0)
                let dy = Int32((dict["dy"] as? Double) ?? 0)
                let src = CGEventSource(stateID: .hidSystemState)
                if let ev = CGEvent(scrollWheelEvent2Source: src, units: .pixel, wheelCount: 2, wheel1: dy, wheel2: dx, wheel3: 0) {
                    ev.post(tap: .cghidEventTap)
                }
            default:
                break
            }
        } else if kind == "key" {
            let action = dict["action"] as? String ?? ""
            if action == "text", let text = dict["text"] as? String, !text.isEmpty {
                injectUnicodeText(text)
            } else if let keyName = dict["key"] as? String {
                injectNamedKey(keyName)
            }
        }
        return true
    }

    private func moveCursor(to pt: CGPoint) {
        let src = CGEventSource(stateID: .hidSystemState)
        if let move = CGEvent(mouseEventSource: src, mouseType: .mouseMoved, mouseCursorPosition: pt, mouseButton: .left) {
            move.post(tap: .cghidEventTap)
        }
    }

    private func postMouse(_ type: CGEventType, at pt: CGPoint, button: CGMouseButton, clickState: Int64) {
        let src = CGEventSource(stateID: .hidSystemState)
        if let ev = CGEvent(mouseEventSource: src, mouseType: type, mouseCursorPosition: pt, mouseButton: button) {
            ev.setIntegerValueField(.mouseEventClickState, value: clickState)
            ev.setIntegerValueField(.mouseEventButtonNumber, value: button == .right ? 1 : 0)
            ev.post(tap: .cghidEventTap)
        }
    }

    private func injectUnicodeText(_ text: String) {
        let chars = Array(text.utf16)
        // Post in small chunks (max 20 UTF-16 units per CGEvent)
        var idx = 0
        while idx < chars.count {
            let end = min(chars.count, idx + 16)
            var slice = Array(chars[idx..<end])
            if let down = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: true),
               let up = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: false) {
                down.keyboardSetUnicodeString(stringLength: slice.count, unicodeString: &slice)
                up.keyboardSetUnicodeString(stringLength: slice.count, unicodeString: &slice)
                down.post(tap: .cghidEventTap)
                up.post(tap: .cghidEventTap)
            }
            idx = end
        }
    }

    private func injectNamedKey(_ name: String) {
        let map: [String: (CGKeyCode, CGEventFlags)] = [
            "enter": (36, []),
            "backspace": (51, []),
            "escape": (53, []),
            "tab": (48, []),
            "space": (49, []),
            "left": (123, []),
            "right": (124, []),
            "down": (125, []),
            "up": (126, []),
            "copy": (8, .maskCommand),
            "paste": (9, .maskCommand),
            "select_all": (0, .maskCommand),
            "undo": (6, .maskCommand)
        ]
        guard let (code, flags) = map[name.lowercased()] else { return }
        if let down = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: true),
           let up = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: false) {
            down.flags = flags
            up.flags = flags
            down.post(tap: .cghidEventTap)
            up.post(tap: .cghidEventTap)
        }
    }
}

// MARK: - macOS Screen Host (ScreenCaptureKit + VideoToolbox H.264 Annex-B)

final class MacScreenHost: NSObject, SCStreamOutput, SCStreamDelegate {
    typealias FrameCallback = (_ width: UInt16, _ height: UInt16, _ codec: UInt8, _ isKeyframe: Bool, _ payload: Data) -> Void

    private var stream: SCStream?
    private var compressionSession: VTCompressionSession?
    private let captureQueue = DispatchQueue(label: "com.lanhub.mac.capture", qos: .userInteractive)
    private var onFrame: FrameCallback?
    private var targetWidth: Int = 1280
    private var targetHeight: Int = 720
    private var useJpegMode = false
    private var pendingForceKeyframe = false
    private var active = false

    func start(maxFps: Int, maxWidth: Int, bitrateKbps: Int, preferCodec: Int = 1, onFrame: @escaping FrameCallback, onError: @escaping (String) -> Void) {
        stop()
        self.onFrame = onFrame
        self.useJpegMode = (preferCodec == 2)
        self.active = true

        Task {
            do {
                let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
                let mainId = CGMainDisplayID()
                guard let display = content.displays.first(where: { $0.displayID == mainId }) ?? content.displays.first else {
                    onError("未找到可采集的显示器")
                    return
                }

                let aspect = Double(display.height) / Double(max(1, display.width))
                let w = min(display.width, max(640, maxWidth)) & ~1
                let h = max(360, Int(Double(w) * aspect)) & ~1
                self.targetWidth = w
                self.targetHeight = h

                let effectiveFps = self.useJpegMode ? min(15, max(8, maxFps)) : max(10, min(60, maxFps))
                if !self.useJpegMode {
                    guard self.setupEncoder(width: w, height: h, fps: effectiveFps, bitrateKbps: max(500, bitrateKbps)) else {
                        onError("VideoToolbox H.264 编码器初始化失败")
                        return
                    }
                }

                let filter = SCContentFilter(display: display, excludingWindows: [])
                let cfg = SCStreamConfiguration()
                cfg.width = w
                cfg.height = h
                cfg.pixelFormat = kCVPixelFormatType_32BGRA
                cfg.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(effectiveFps))
                cfg.queueDepth = 3
                cfg.showsCursor = true

                let scStream = SCStream(filter: filter, configuration: cfg, delegate: self)
                try scStream.addStreamOutput(self, type: .screen, sampleHandlerQueue: self.captureQueue)
                try await scStream.startCapture()
                self.stream = scStream
            } catch {
                onError("ScreenCaptureKit 启动失败（请确认已授予录屏权限）: \(error.localizedDescription)")
            }
        }
    }

    func requestKeyframe() {
        captureQueue.async { [weak self] in
            self?.pendingForceKeyframe = true
        }
    }

    func stop() {
        active = false
        if let s = stream {
            stream = nil
            Task { try? await s.stopCapture() }
        }
        if let vt = compressionSession {
            VTCompressionSessionInvalidate(vt)
            compressionSession = nil
        }
        onFrame = nil
    }

    private func setupEncoder(width: Int, height: Int, fps: Int, bitrateKbps: Int) -> Bool {
        var session: VTCompressionSession?
        let selfPtr = Unmanaged.passUnretained(self).toOpaque()
        let status = VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            width: Int32(width),
            height: Int32(height),
            codecType: kCMVideoCodecType_H264,
            encoderSpecification: nil,
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: { refCon, _, status, _, sampleBuffer in
                guard status == noErr, let refCon, let sb = sampleBuffer else { return }
                let host = Unmanaged<MacScreenHost>.fromOpaque(refCon).takeUnretainedValue()
                host.handleEncodedSample(sb)
            },
            refcon: selfPtr,
            compressionSessionOut: &session
        )
        guard status == noErr, let vt = session else { return false }

        VTSessionSetProperty(vt, key: kVTCompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(vt, key: kVTCompressionPropertyKey_AllowFrameReordering, value: kCFBooleanFalse)
        VTSessionSetProperty(vt, key: kVTCompressionPropertyKey_ProfileLevel, value: kVTProfileLevel_H264_Baseline_AutoLevel)
        VTSessionSetProperty(vt, key: kVTCompressionPropertyKey_MaxKeyFrameInterval, value: (fps * 2) as CFNumber)
        VTSessionSetProperty(vt, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: fps as CFNumber)
        VTSessionSetProperty(vt, key: kVTCompressionPropertyKey_AverageBitRate, value: (bitrateKbps * 1000) as CFNumber)
        VTCompressionSessionPrepareToEncodeFrames(vt)

        self.compressionSession = vt
        return true
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sampleBuffer: CMSampleBuffer, of type: SCStreamOutputType) {
        guard active, type == .screen,
              let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        if useJpegMode {
            var cgImg: CGImage?
            if VTCreateCGImageFromCVPixelBuffer(pixelBuffer, options: nil, imageOut: &cgImg) == noErr,
               let cgImg,
               let cb = onFrame {
                let data = NSMutableData()
                if let dest = CGImageDestinationCreateWithData(data, UTType.jpeg.identifier as CFString, 1, nil) {
                    let opts: [CFString: Any] = [kCGImageDestinationLossyCompressionQuality: 0.65]
                    CGImageDestinationAddImage(dest, cgImg, opts as CFDictionary)
                    if CGImageDestinationFinalize(dest), data.length > 0 {
                        cb(UInt16(targetWidth), UInt16(targetHeight), 2, true, data as Data)
                    }
                }
            }
            return
        }

        guard let vt = compressionSession else { return }
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        var props: CFDictionary?
        if pendingForceKeyframe {
            pendingForceKeyframe = false
            props = [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary
        }
        VTCompressionSessionEncodeFrame(vt, imageBuffer: pixelBuffer, presentationTimeStamp: pts, duration: .invalid, frameProperties: props, sourceFrameRefcon: nil, infoFlagsOut: nil)
    }

    private func handleEncodedSample(_ sampleBuffer: CMSampleBuffer) {
        guard active, let cb = onFrame else { return }
        guard let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[CFString: Any]] else { return }
        let notSync = (attachments.first?[kCMSampleAttachmentKey_NotSync] as? Bool) ?? false
        let isKeyframe = !notSync

        var annexB = Data()
        let startCode: [UInt8] = [0x00, 0x00, 0x00, 0x01]

        // Prepend SPS and PPS before every IDR keyframe for instant decoder sync
        if isKeyframe, let fmt = CMSampleBufferGetFormatDescription(sampleBuffer) {
            var spsPtr: UnsafePointer<UInt8>?
            var spsLen: Int = 0
            var ppsPtr: UnsafePointer<UInt8>?
            var ppsLen: Int = 0
            if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, parameterSetIndex: 0, parameterSetPointerOut: &spsPtr, parameterSetSizeOut: &spsLen, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil) == noErr,
               let spsPtr {
                annexB.append(contentsOf: startCode)
                annexB.append(spsPtr, count: spsLen)
            }
            if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, parameterSetIndex: 1, parameterSetPointerOut: &ppsPtr, parameterSetSizeOut: &ppsLen, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil) == noErr,
               let ppsPtr {
                annexB.append(contentsOf: startCode)
                annexB.append(ppsPtr, count: ppsLen)
            }
        }

        guard let dataBuffer = CMSampleBufferGetDataBuffer(sampleBuffer) else { return }
        var totalLen: Int = 0
        var dataPtr: UnsafeMutablePointer<Int8>?
        guard CMBlockBufferGetDataPointer(dataBuffer, atOffset: 0, lengthAtOffsetOut: nil, totalLengthOut: &totalLen, dataPointerOut: &dataPtr) == kCMBlockBufferNoErr,
              let ptr = dataPtr else { return }

        var offset = 0
        while offset + 4 <= totalLen {
            var nalLenBE: UInt32 = 0
            memcpy(&nalLenBE, ptr.advanced(by: offset), 4)
            let nalLen = Int(CFSwapInt32BigToHost(nalLenBE))
            offset += 4
            guard nalLen > 0, offset + nalLen <= totalLen else { break }
            annexB.append(contentsOf: startCode)
            ptr.advanced(by: offset).withMemoryRebound(to: UInt8.self, capacity: nalLen) { u8 in
                annexB.append(u8, count: nalLen)
            }
            offset += nalLen
        }

        if !annexB.isEmpty {
            cb(UInt16(targetWidth), UInt16(targetHeight), 1, isKeyframe, annexB)
        }
    }
}

// MARK: - macOS Hardware H.264 Annex-B Decoder (Controller side)

final class MacH264Decoder {
    private var formatDesc: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var spsData: Data?
    private var ppsData: Data?
    private let decodeQueue = DispatchQueue(label: "com.lanhub.mac.decode", qos: .userInteractive)
    var onDecodedImage: ((CGImage) -> Void)?

    func decode(codec: UInt8, data: Data) {
        if codec == 2 {
            // JPEG fallback
            if let src = CGImageSourceCreateWithData(data as CFData, nil),
               let img = CGImageSourceCreateImageAtIndex(src, 0, nil) {
                DispatchQueue.main.async { [weak self] in self?.onDecodedImage?(img) }
            }
            return
        }

        decodeQueue.async { [weak self] in
            self?.decodeAnnexB(data)
        }
    }

    func reset() {
        decodeQueue.async { [weak self] in
            if let s = self?.session {
                VTDecompressionSessionInvalidate(s)
            }
            self?.session = nil
            self?.formatDesc = nil
            self?.spsData = nil
            self?.ppsData = nil
        }
    }

    private func decodeAnnexB(_ data: Data) {
        let nals = splitAnnexBNals(data)
        var sliceNals: [Data] = []
        var paramsUpdated = false

        for nal in nals {
            guard !nal.isEmpty else { continue }
            let nalType = nal[0] & 0x1F
            if nalType == 7 {
                if spsData != nal { spsData = nal; paramsUpdated = true }
            } else if nalType == 8 {
                if ppsData != nal { ppsData = nal; paramsUpdated = true }
            } else if nalType == 1 || nalType == 5 {
                sliceNals.append(nal)
            }
        }

        if paramsUpdated || session == nil {
            rebuildSession()
        }

        guard let vt = session, let fmt = formatDesc, !sliceNals.isEmpty else { return }

        var avcc = Data()
        for nal in sliceNals {
            var lenBE = CFSwapInt32HostToBig(UInt32(nal.count))
            withUnsafeBytes(of: &lenBE) { avcc.append(contentsOf: $0) }
            avcc.append(nal)
        }

        var blockBuf: CMBlockBuffer?
        let count = avcc.count
        let status1 = avcc.withUnsafeBytes { raw -> OSStatus in
            guard let base = raw.baseAddress else { return -1 }
            let copy = UnsafeMutableRawPointer.allocate(byteCount: count, alignment: 1)
            copy.copyMemory(from: base, byteCount: count)
            return CMBlockBufferCreateWithMemoryBlock(
                allocator: kCFAllocatorDefault,
                memoryBlock: copy,
                blockLength: count,
                blockAllocator: kCFAllocatorDefault,
                customBlockSource: nil,
                offsetToData: 0,
                dataLength: count,
                flags: 0,
                blockBufferOut: &blockBuf
            )
        }
        guard status1 == kCMBlockBufferNoErr, let bb = blockBuf else { return }

        var sampleBuffer: CMSampleBuffer?
        var sampleSize = count
        guard CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: bb,
            formatDescription: fmt,
            sampleCount: 1,
            sampleTimingEntryCount: 0,
            sampleTimingArray: nil,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &sampleSize,
            sampleBufferOut: &sampleBuffer
        ) == noErr, let sb = sampleBuffer else { return }

        var flagsOut = VTDecodeInfoFlags()
        VTDecompressionSessionDecodeFrame(vt, sampleBuffer: sb, flags: [], frameRefcon: nil, infoFlagsOut: &flagsOut)
    }

    private func rebuildSession() {
        guard let sps = spsData, let pps = ppsData else { return }
        if let old = session {
            VTDecompressionSessionInvalidate(old)
            session = nil
        }

        var desc: CMVideoFormatDescription?
        let status: OSStatus = sps.withUnsafeBytes { spsRaw in
            pps.withUnsafeBytes { ppsRaw in
                guard let spsBase = spsRaw.bindMemory(to: UInt8.self).baseAddress,
                      let ppsBase = ppsRaw.bindMemory(to: UInt8.self).baseAddress else { return -1 }
                let ptrs: [UnsafePointer<UInt8>] = [spsBase, ppsBase]
                let sizes: [Int] = [sps.count, pps.count]
                return CMVideoFormatDescriptionCreateFromH264ParameterSets(
                    allocator: kCFAllocatorDefault,
                    parameterSetCount: 2,
                    parameterSetPointers: ptrs,
                    parameterSetSizes: sizes,
                    nalUnitHeaderLength: 4,
                    formatDescriptionOut: &desc
                )
            }
        }
        guard status == noErr, let fmt = desc else { return }
        self.formatDesc = fmt

        let destAttrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA
        ]
        var callback = VTDecompressionOutputCallbackRecord(
            decompressionOutputCallback: { refCon, _, status, _, imageBuffer, _, _ in
                guard status == noErr, let refCon, let pb = imageBuffer else { return }
                let dec = Unmanaged<MacH264Decoder>.fromOpaque(refCon).takeUnretainedValue()
                var cgImg: CGImage?
                if VTCreateCGImageFromCVPixelBuffer(pb, options: nil, imageOut: &cgImg) == noErr, let cgImg {
                    DispatchQueue.main.async {
                        dec.onDecodedImage?(cgImg)
                    }
                }
            },
            decompressionOutputRefCon: Unmanaged.passUnretained(self).toOpaque()
        )
        VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: fmt,
            decoderSpecification: nil,
            imageBufferAttributes: destAttrs as CFDictionary,
            outputCallback: &callback,
            decompressionSessionOut: &session
        )
    }

    private func splitAnnexBNals(_ data: Data) -> [Data] {
        var result: [Data] = []
        let bytes = [UInt8](data)
        let n = bytes.count
        var i = 0
        var nalStart = -1

        while i < n {
            let is4 = (i + 3 < n && bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 0 && bytes[i + 3] == 1)
            let is3 = (!is4 && i + 2 < n && bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1)
            if is4 || is3 {
                if nalStart >= 0 && i > nalStart {
                    result.append(Data(bytes[nalStart..<i]))
                }
                i += is4 ? 4 : 3
                nalStart = i
            } else {
                i += 1
            }
        }
        if nalStart >= 0 && nalStart < n {
            result.append(Data(bytes[nalStart..<n]))
        }
        return result
    }
}
