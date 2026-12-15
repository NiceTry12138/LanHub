import Foundation
import SwiftUI
import UIKit
import CoreMedia
import CoreVideo
import VideoToolbox

struct IOSRemoteTarget: Identifiable, Equatable {
    let peerId: String
    let peerName: String
    let peerOs: String
    var id: String { peerId }
}

final class IOSRemoteDecoder {
    private var formatDesc: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var spsData: Data?
    private var ppsData: Data?
    private let decodeQueue = DispatchQueue(label: "com.lanhub.ios.decode", qos: .userInteractive)
    var onDecodedImage: ((UIImage) -> Void)?

    func decode(codec: UInt8, data: Data) {
        if codec == 2 {
            decodeQueue.async { [weak self] in
                if let img = UIImage(data: data) {
                    DispatchQueue.main.async { self?.onDecodedImage?(img) }
                }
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
                let dec = Unmanaged<IOSRemoteDecoder>.fromOpaque(refCon).takeUnretainedValue()
                var cgImg: CGImage?
                if VTCreateCGImageFromCVPixelBuffer(pb, options: nil, imageOut: &cgImg) == noErr, let cgImg {
                    let uiImg = UIImage(cgImage: cgImg)
                    DispatchQueue.main.async {
                        dec.onDecodedImage?(uiImg)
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

struct IOSRemoteViewerSheet: View {
    @ObservedObject var vm: LanHubIOSViewModel
    let target: IOSRemoteTarget

    @State private var rightClickMode = false
    @State private var showKeyboardBar = false
    @State private var textInput = ""

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 8) {
                Text("远控: \(target.peerName)")
                    .font(.subheadline.bold())
                    .foregroundStyle(.white)
                    .lineLimit(1)
                Spacer()
                Button(rightClickMode ? "右键:开" : "左键") {
                    rightClickMode.toggle()
                }
                .font(.caption.bold())
                .foregroundStyle(rightClickMode ? .yellow : .white)

                Button("键盘") {
                    showKeyboardBar.toggle()
                }
                .font(.caption.bold())
                .foregroundStyle(.white)

                Button("断开") {
                    vm.stopControlling()
                }
                .font(.caption.bold())
                .foregroundStyle(.red)
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 8)
            .background(Color(red: 0.07, green: 0.09, blue: 0.15))

            ZStack {
                Color.black
                if let img = vm.remoteFrameImage {
                    IOSRemoteTouchRepresentable(
                        image: img,
                        rightClickMode: rightClickMode,
                        onPointer: { action, nx, ny, dx, dy in
                            vm.sendRemotePointer(action: action, nx: nx, ny: ny, dx: dx, dy: dy)
                        }
                    )
                } else {
                    VStack(spacing: 10) {
                        ProgressView().tint(.white)
                        Text("正在等待 \(target.peerName) 推送画面...")
                            .font(.footnote)
                            .foregroundStyle(.white.opacity(0.8))
                    }
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)

            if showKeyboardBar {
                VStack(spacing: 8) {
                    HStack(spacing: 8) {
                        TextField("输入中文或英文发送...", text: $textInput)
                            .textFieldStyle(.roundedBorder)
                            .onSubmit { sendText() }
                        Button("发送") { sendText() }
                            .buttonStyle(.borderedProminent)
                            .disabled(textInput.isEmpty)
                    }
                    HStack(spacing: 10) {
                        Button("回车") { vm.sendRemoteKey("enter") }
                        Button("退格") { vm.sendRemoteKey("backspace") }
                        Button("Esc") { vm.sendRemoteKey("escape") }
                        Button("上滚") { vm.sendRemotePointer(action: "scroll", nx: 0.5, ny: 0.5, dx: 0, dy: 120) }
                        Button("下滚") { vm.sendRemotePointer(action: "scroll", nx: 0.5, ny: 0.5, dx: 0, dy: -120) }
                    }
                    .font(.caption)
                    .buttonStyle(.bordered)
                    .tint(.white)

                    if target.peerOs.lowercased() == "android" {
                        HStack(spacing: 12) {
                            Button("返回") { vm.sendRemoteSystem("back") }
                            Button("Home") { vm.sendRemoteSystem("home") }
                            Button("多任务") { vm.sendRemoteSystem("recents") }
                        }
                        .font(.caption)
                        .buttonStyle(.bordered)
                        .tint(.cyan)
                    }
                }
                .padding(10)
                .background(Color(red: 0.12, green: 0.16, blue: 0.22))
            }
        }
        .background(Color.black.ignoresSafeArea())
        .statusBarHidden(true)
    }

    private func sendText() {
        guard !textInput.isEmpty else { return }
        vm.sendRemoteText(textInput)
        textInput = ""
    }
}

private struct IOSRemoteTouchRepresentable: UIViewRepresentable {
    let image: UIImage
    let rightClickMode: Bool
    let onPointer: (_ action: String, _ nx: Double, _ ny: Double, _ dx: Double, _ dy: Double) -> Void

    func makeUIView(context: Context) -> IOSRemoteTouchView {
        let v = IOSRemoteTouchView()
        v.rightClickMode = rightClickMode
        v.onPointer = onPointer
        v.updateImage(image)
        return v
    }

    func updateUIView(_ uiView: IOSRemoteTouchView, context: Context) {
        uiView.rightClickMode = rightClickMode
        uiView.onPointer = onPointer
        uiView.updateImage(image)
    }
}

final class IOSRemoteTouchView: UIView {
    private let imageView = UIImageView()
    private var singleTouchActive = false
    private var twoFingerLastMid: CGPoint?

    var rightClickMode: Bool = false
    var onPointer: ((_ action: String, _ nx: Double, _ ny: Double, _ dx: Double, _ dy: Double) -> Void)?

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .black
        isMultipleTouchEnabled = true
        imageView.contentMode = .scaleAspectFit
        imageView.backgroundColor = .black
        addSubview(imageView)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        imageView.frame = bounds
    }

    func updateImage(_ img: UIImage) {
        imageView.image = img
    }

    private func fittedImageRect() -> CGRect {
        guard let img = imageView.image, img.size.width > 0, img.size.height > 0,
              bounds.width > 0, bounds.height > 0 else { return bounds }
        let scale = min(bounds.width / img.size.width, bounds.height / img.size.height)
        let w = img.size.width * scale
        let h = img.size.height * scale
        return CGRect(x: (bounds.width - w) / 2, y: (bounds.height - h) / 2, width: w, height: h)
    }

    private func normalized(_ pt: CGPoint, clamp: Bool) -> (Double, Double)? {
        let r = fittedImageRect()
        guard r.width > 1, r.height > 1 else { return nil }
        if !clamp && !r.contains(pt) { return nil }
        let nx = Double(max(0, min(1, (pt.x - r.minX) / r.width)))
        let ny = Double(max(0, min(1, (pt.y - r.minY) / r.height)))
        return (nx, ny)
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        let all = event?.allTouches ?? touches
        if all.count >= 2 {
            let pts = Array(all).prefix(2).map { $0.location(in: self) }
            twoFingerLastMid = CGPoint(x: (pts[0].x + pts[1].x) / 2, y: (pts[0].y + pts[1].y) / 2)
            singleTouchActive = false
            return
        }
        guard let t = touches.first, let (nx, ny) = normalized(t.location(in: self), clamp: false) else { return }
        if rightClickMode {
            onPointer?("right_click", nx, ny, 0, 0)
        } else {
            singleTouchActive = true
            onPointer?("down", nx, ny, 0, 0)
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        let all = event?.allTouches ?? touches
        if all.count >= 2 {
            let pts = Array(all).prefix(2).map { $0.location(in: self) }
            let mid = CGPoint(x: (pts[0].x + pts[1].x) / 2, y: (pts[0].y + pts[1].y) / 2)
            if let prev = twoFingerLastMid, let (nx, ny) = normalized(mid, clamp: true) {
                let dx = Double(mid.x - prev.x) * 1.6
                let dy = Double(mid.y - prev.y) * 1.6
                if abs(dx) >= 2 || abs(dy) >= 2 {
                    onPointer?("scroll", nx, ny, dx, dy)
                    twoFingerLastMid = mid
                }
            } else {
                twoFingerLastMid = mid
            }
            return
        }
        guard singleTouchActive, let t = touches.first, let (nx, ny) = normalized(t.location(in: self), clamp: true) else { return }
        onPointer?("move", nx, ny, 0, 0)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        twoFingerLastMid = nil
        guard singleTouchActive, let t = touches.first, let (nx, ny) = normalized(t.location(in: self), clamp: true) else {
            singleTouchActive = false
            return
        }
        singleTouchActive = false
        onPointer?("up", nx, ny, 0, 0)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        twoFingerLastMid = nil
        singleTouchActive = false
    }
}
