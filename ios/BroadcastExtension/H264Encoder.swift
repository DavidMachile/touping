import Foundation
import CoreMedia
import CoreVideo
import VideoToolbox

/// VideoToolbox 硬编 H.264。
///
/// ## 这个文件里有两个极易出错的地方
///
/// ### 1. VideoToolbox 输出的是 AVCC，协议要的是 Annex-B
///
/// VT 吐出来的 CMSampleBuffer 里，NALU 之间是 **4 字节大端长度前缀**（AVCC/MP4 风格）；
/// 而协议 5.1 节规定传输用 **起始码 0x00000001**（Annex-B 风格）。
/// 不做转换的话接收端能收到字节、能解出 NALU 边界错乱的一堆垃圾。
/// 转换在 `annexB(from:)`。长度前缀的字节数从 format description 里读，不硬编码。
///
/// ### 2. SPS/PPS 必须随每个 IDR 重发
///
/// VT 把参数集放在 **format description** 里（带外），不在码流里。
/// 协议要求参数集随每个 IDR 在带内发送，接收端才能中途接入、丢帧后自愈。
/// 见 `handle(status:flags:sampleBuffer:)` 里的 `if isKeyframe` 分支。
final class H264Encoder {

    private var session: VTCompressionSession?
    private var currentWidth = 0
    private var currentHeight = 0

    /// 缓存 SPS/PPS。编码器建好之后参数集就固定了，不必每帧去取。
    private var parameterSets: Data?

    /// NALU 长度前缀的宽度（AVCC）。实践中都是 4，但读一下不费事。
    private var nalLengthSize = 4

    /// 是否已经吐出过关键帧。没有的话持续请求强制关键帧。
    private var haveEmittedKeyframe = false

    private var firstPtsUs: Int64?

    private let fps: Int
    private let bitrate: Int
    private let onFrame: (Data, UInt64) -> Void
    private let onError: (String) -> Void

    init(fps: Int, bitrate: Int,
         onFrame: @escaping (Data, UInt64) -> Void,
         onError: @escaping (String) -> Void) {
        self.fps = fps
        self.bitrate = bitrate
        self.onFrame = onFrame
        self.onError = onError
    }

    // MARK: - 编码

    /// 送一帧进去。pixelBuffer 由 ReplayKit 提供（BGRA），VT 直接吃。
    ///
    /// 尺寸变化（横竖屏切换）会自动重建编码器 —— ReplayKit 在旋转后会
    /// 送来不同尺寸的 buffer，不重建的话 VT 会报错或者出花屏。
    func encode(pixelBuffer: CVPixelBuffer, presentationTime: CMTime) {
        let w = CVPixelBufferGetWidth(pixelBuffer)
        let h = CVPixelBufferGetHeight(pixelBuffer)

        if session == nil || w != currentWidth || h != currentHeight {
            rebuild(width: w, height: h)
        }
        guard let session = session else { return }

        var frameProperties: CFDictionary?
        if !haveEmittedKeyframe {
            // 第一帧强制关键帧。
            // 不强制的话 VT 可能过好几秒才吐第一个 IDR，而接收端在收到
            // 第一个带 SPS/PPS 的 IDR 之前只能黑屏。
            frameProperties = [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary
        }

        var flagsOut = VTEncodeInfoFlags()
        let status = VTCompressionSessionEncodeFrame(
            session,
            imageBuffer: pixelBuffer,
            presentationTimeStamp: presentationTime,
            duration: CMTime(value: 1, timescale: CMTimeScale(fps)),
            frameProperties: frameProperties,
            sourceFrameRefcon: nil,
            infoFlagsOut: &flagsOut
        )

        if status != noErr {
            onError("送帧失败，状态码 \(status)")
        }
    }

    func stop() {
        teardown()
    }

    private func teardown() {
        if let session = session {
            // 必须 CompleteFrames + Invalidate，否则会漏掉尾部帧并泄漏编码器资源
            VTCompressionSessionCompleteFrames(session, untilPresentationTimeStamp: .invalid)
            VTCompressionSessionInvalidate(session)
        }
        session = nil
        parameterSets = nil
        haveEmittedKeyframe = false
        currentWidth = 0
        currentHeight = 0
    }

    // MARK: - 会话建立

    private func rebuild(width: Int, height: Int) {
        teardown()

        // H.264 的 4:2:0 色度采样要求宽高都是偶数。ReplayKit 一般给偶数，
        // 但不保证 —— 奇数尺寸会让 VTCompressionSessionCreate 直接失败。
        let w = width & ~1
        let h = height & ~1
        guard w > 0, h > 0 else {
            onError("尺寸非法：\(width)x\(height)")
            return
        }

        var created: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            width: Int32(w),
            height: Int32(h),
            codecType: kCMVideoCodecType_H264,
            // 不指定 encoderSpecification：让系统自己挑（现代 iOS 设备上必然走硬编）
            encoderSpecification: nil,
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: h264OutputCallback,
            refcon: Unmanaged.passUnretained(self).toOpaque(),
            compressionSessionOut: &created
        )

        guard status == noErr, let session = created else {
            onError("创建编码器失败，状态码 \(status)")
            return
        }

        // 这两个是延迟的关键，设置失败就直接放弃 —— 没有它们实时性无从谈起
        let essential: [(CFString, Any)] = [
            // 实时编码：允许 VT 为了赶上时间戳而牺牲压缩率
            (kVTCompressionPropertyKey_RealTime, kCFBooleanTrue as Any),
            // 禁止帧重排 = 没有 B 帧。实时投屏里任何重排都是纯延迟
            (kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse as Any),
        ]
        for (key, value) in essential {
            let s = VTSessionSetProperty(session, key: key, value: value as CFTypeRef)
            if s != noErr {
                onError("设置必要编码参数 \(key) 失败，状态码 \(s)")
                VTCompressionSessionInvalidate(session)
                return
            }
        }

        // 这些是「有更好，没有也能跑」的。不同设备/系统版本支持的键不一样，
        // 设置失败不报错 —— 否则会在某些机型上直接编不了码。
        let optional: [(CFString, Any)] = [
            // 每秒一个关键帧。屏幕内容变化不大，1 秒的恢复窗口是延迟和码率的平衡点
            (kVTCompressionPropertyKey_MaxKeyFrameInterval, fps as Any),
            (kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, 1.0 as Any),
            // 关掉开放 GOP：不允许 P 帧跨越 IDR 边界做参考。
            // 开着的话接收端虽然拿到了 IDR，后续几帧仍会参考到它没见过的帧 ——
            // 画面要花到下一个 IDR 才干净，等于自愈能力减半。
            (kVTCompressionPropertyKey_AllowOpenGOP, kCFBooleanFalse as Any),
            (kVTCompressionPropertyKey_ExpectedFrameRate, fps as Any),
            (kVTCompressionPropertyKey_AverageBitRate, bitrate as Any),
            // 硬上限：每秒最多 bitrate/8 字节。防止场景突变时码率爆掉
            (kVTCompressionPropertyKey_DataRateLimits, [bitrate / 8, 1] as Any),
            (kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_Main_AutoLevel),
        ]
        for (key, value) in optional {
            VTSessionSetProperty(session, key: key, value: value as CFTypeRef)
        }

        VTCompressionSessionPrepareToEncodeFrames(session)

        self.session = session
        self.currentWidth = w
        self.currentHeight = h
    }

    // MARK: - 输出处理

    fileprivate func handle(status: OSStatus, flags: VTEncodeInfoFlags,
                            sampleBuffer: CMSampleBuffer?) {
        if status != noErr {
            onError("编码失败，状态码 \(status)")
            return
        }
        // VT 主动丢掉的帧里没有有效数据
        if flags.contains(.frameDropped) { return }
        guard let sampleBuffer = sampleBuffer,
              CMSampleBufferDataIsReady(sampleBuffer),
              let formatDescription = CMSampleBufferGetFormatDescription(sampleBuffer)
        else { return }

        if parameterSets == nil {
            parameterSets = extractParameterSets(from: formatDescription)
        }

        guard var payload = annexB(from: sampleBuffer) else { return }

        // isKeyframe 判断：同步帧的 attachments 里**没有** NotSync 这个键。
        // 反过来写（查 Sync 键）是不对的 —— 那个键不存在。
        let attachments = CMSampleBufferGetSampleAttachmentsArray(
            sampleBuffer, createIfNecessary: false) as? [[CFString: Any]]
        let notSync = attachments?.first?[kCMSampleAttachmentKey_NotSync] as? Bool ?? false
        let isKeyframe = !notSync

        if isKeyframe {
            haveEmittedKeyframe = true
            // 协议规定 SPS/PPS 随每个 IDR 在带内发送 —— 这是接收端
            // 能中途接入、丢帧后自愈的根本原因
            if let ps = parameterSets {
                payload = ps + payload
            }
        }

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        guard pts.isValid else { return }
        let ptsUs = Int64((CMTimeGetSeconds(pts) * 1_000_000).rounded())
        if firstPtsUs == nil { firstPtsUs = ptsUs }
        let relative = UInt64(max(0, ptsUs - (firstPtsUs ?? ptsUs)))

        onFrame(payload, relative)
    }

    /// AVCC → Annex-B。
    ///
    /// 输入是 `[长度][NALU][长度][NALU]...`，输出是 `[起始码][NALU][起始码][NALU]...`。
    private func annexB(from sampleBuffer: CMSampleBuffer) -> Data? {
        guard let dataBuffer = CMSampleBufferGetDataBuffer(sampleBuffer) else { return nil }

        var totalLength = 0
        var dataPointer: UnsafeMutablePointer<Int8>?
        let status = CMBlockBufferGetDataPointer(
            dataBuffer,
            atOffset: 0,
            lengthAtOffsetOut: nil,
            totalLengthOut: &totalLength,
            dataPointerOut: &dataPointer
        )
        guard status == kCMBlockBufferNoErr, let base = dataPointer, totalLength > 0 else {
            return nil
        }

        var out = Data()
        var offset = 0
        while offset + nalLengthSize <= totalLength {
            // 大端读长度前缀
            var naluLength = 0
            for i in 0..<nalLengthSize {
                naluLength = (naluLength << 8) | Int(UInt8(bitPattern: base[offset + i]))
            }
            offset += nalLengthSize

            // 长度非法说明这块内存布局和我们预期的不一样，停手，
            // 免得越界读出一堆垃圾发给接收端
            guard naluLength > 0, offset + naluLength <= totalLength else { break }

            out.append(contentsOf: Protocol.startCode)
            out.append(Data(bytes: base + offset, count: naluLength))
            offset += naluLength
        }

        return out.isEmpty ? nil : out
    }

    /// 从 format description 里取 SPS/PPS，加上起始码拼成 Annex-B 形式。
    private func extractParameterSets(from formatDescription: CMFormatDescription) -> Data? {
        var count = 0
        var headerLength: Int32 = 0

        guard CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            formatDescription,
            parameterSetIndex: 0,
            parameterSetPointerOut: nil,
            parameterSetSizeOut: nil,
            parameterSetCountOut: &count,
            nalUnitHeaderLengthOut: &headerLength
        ) == noErr, count > 0 else {
            return nil
        }

        nalLengthSize = Int(headerLength)

        var out = Data()
        for index in 0..<count {
            var pointer: UnsafePointer<UInt8>?
            var size = 0
            guard CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                formatDescription,
                parameterSetIndex: index,
                parameterSetPointerOut: &pointer,
                parameterSetSizeOut: &size,
                parameterSetCountOut: nil,
                nalUnitHeaderLengthOut: nil
            ) == noErr, let pointer = pointer, size > 0 else { continue }

            out.append(contentsOf: Protocol.startCode)
            out.append(Data(bytes: pointer, count: size))
        }

        return out.isEmpty ? nil : out
    }
}

/// VT 的输出回调。注意它在 **VideoToolbox 自己的线程**上被调用，
/// 不是主线程也不是我们创建的队列 —— 所以下游的 TopLinkClient 必须自己保证线程安全。
private let h264OutputCallback: VTCompressionOutputCallback = {
    refcon, _, status, flags, sampleBuffer in
    guard let refcon = refcon else { return }
    let encoder = Unmanaged<H264Encoder>.fromOpaque(refcon).takeUnretainedValue()
    encoder.handle(status: status, flags: flags, sampleBuffer: sampleBuffer)
}
