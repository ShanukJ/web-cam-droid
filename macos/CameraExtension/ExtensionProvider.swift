import CoreGraphics
import CoreImage
import CoreMediaIO
import CoreText
import CoreVideo
import Foundation
import IOKit.audio
import os.log

/// IDs shared with the app (CameraSink.swift). Changing them makes a new device for every app.
enum VirtualCamera {
    static let name = "WebCamDroid"
    static let deviceID = UUID(uuidString: "6E1F4B0C-8A43-4C55-9B7E-2D0F3C5A9E11")!
    static let sourceStreamID = UUID(uuidString: "6E1F4B0C-8A43-4C55-9B7E-2D0F3C5A9E12")!
    static let sinkStreamID = UUID(uuidString: "6E1F4B0C-8A43-4C55-9B7E-2D0F3C5A9E13")!
    static let sizes = [(1280, 720), (1920, 1080)]
    static let frameRate: Int32 = 30
    /// A frame from the app older than this counts as "no signal".
    static let staleAfter: Double = 1.0
}

private let log = Logger(subsystem: "com.webcamdroid.WebCamDroid.CameraExtension", category: "camera")

private func hostTimeSeconds() -> Double {
    CMClockGetTime(CMClockGetHostTimeClock()).seconds
}

// MARK: - Provider

final class ExtensionProviderSource: NSObject, CMIOExtensionProviderSource {
    private(set) var provider: CMIOExtensionProvider!
    private var deviceSource: ExtensionDeviceSource!

    init(clientQueue: DispatchQueue?) {
        super.init()
        provider = CMIOExtensionProvider(source: self, clientQueue: clientQueue)
        deviceSource = ExtensionDeviceSource()
        do {
            try provider.addDevice(deviceSource.device)
        } catch {
            fatalError("Cannot add the WebCamDroid device: \(error)")
        }
    }

    func connect(to client: CMIOExtensionClient) throws {}

    func disconnect(from client: CMIOExtensionClient) {}

    var availableProperties: Set<CMIOExtensionProperty> {
        [.providerManufacturer]
    }

    func providerProperties(forProperties properties: Set<CMIOExtensionProperty>) throws -> CMIOExtensionProviderProperties {
        let p = CMIOExtensionProviderProperties(dictionary: [:])
        if properties.contains(.providerManufacturer) { p.manufacturer = "WebCamDroid" }
        return p
    }

    func setProviderProperties(_ providerProperties: CMIOExtensionProviderProperties) throws {}
}

// MARK: - Device

/// One virtual camera with two streams: the source that video apps read, and
/// the sink the WebCamDroid app writes phone frames into. A 30 fps timer sends
/// the newest phone frame, or a "waiting for the phone" picture when none is fresh.
final class ExtensionDeviceSource: NSObject, CMIOExtensionDeviceSource {
    private(set) var device: CMIOExtensionDevice!
    private var sourceStream: SourceStream!
    private var sinkStream: SinkStream!

    private let queue = DispatchQueue(label: "wcd-camera", qos: .userInteractive)
    private let formats: [CMIOExtensionStreamFormat]
    private var timer: DispatchSourceTimer?
    private var sourceClients = 0
    private var sinkClient: CMIOExtensionClient?

    // Queue only.
    private var latest: CVPixelBuffer?
    private var latestTime: Double = 0
    private var placeholders: [String: CVPixelBuffer] = [:]
    private var scaledPool: CVPixelBufferPool?
    private var scaledPoolSize = (0, 0)
    private let ciContext = CIContext(options: [.cacheIntermediates: false])

    override init() {
        let duration = CMTime(value: 1, timescale: VirtualCamera.frameRate)
        formats = VirtualCamera.sizes.map { w, h in
            var desc: CMFormatDescription?
            CMVideoFormatDescriptionCreate(allocator: kCFAllocatorDefault, codecType: kCVPixelFormatType_32BGRA,
                                           width: Int32(w), height: Int32(h), extensions: nil, formatDescriptionOut: &desc)
            return CMIOExtensionStreamFormat(formatDescription: desc!, maxFrameDuration: duration,
                                             minFrameDuration: duration, validFrameDurations: nil)
        }
        super.init()
        device = CMIOExtensionDevice(localizedName: VirtualCamera.name, deviceID: VirtualCamera.deviceID,
                                     legacyDeviceID: VirtualCamera.deviceID.uuidString, source: self)
        sourceStream = SourceStream(streamID: VirtualCamera.sourceStreamID, formats: formats, owner: self)
        sinkStream = SinkStream(streamID: VirtualCamera.sinkStreamID, formats: formats, owner: self)
        do {
            try device.addStream(sourceStream.stream)
            try device.addStream(sinkStream.stream)
        } catch {
            fatalError("Cannot add streams: \(error)")
        }
    }

    var availableProperties: Set<CMIOExtensionProperty> {
        [.deviceTransportType, .deviceModel]
    }

    func deviceProperties(forProperties properties: Set<CMIOExtensionProperty>) throws -> CMIOExtensionDeviceProperties {
        let p = CMIOExtensionDeviceProperties(dictionary: [:])
        if properties.contains(.deviceTransportType) { p.transportType = kIOAudioDeviceTransportTypeVirtual }
        if properties.contains(.deviceModel) { p.model = "WebCamDroid Virtual Camera" }
        return p
    }

    func setDeviceProperties(_ deviceProperties: CMIOExtensionDeviceProperties) throws {}

    // MARK: Source (video apps)

    func startSource() {
        queue.async { [self] in
            sourceClients += 1
            guard timer == nil else { return }
            let t = DispatchSource.makeTimerSource(flags: .strict, queue: queue)
            t.schedule(deadline: .now(), repeating: 1.0 / Double(VirtualCamera.frameRate), leeway: .milliseconds(2))
            t.setEventHandler { [weak self] in self?.sendFrame() }
            timer = t
            t.resume()
            log.info("source stream started")
        }
    }

    func stopSource() {
        queue.async { [self] in
            sourceClients = max(0, sourceClients - 1)
            guard sourceClients == 0 else { return }
            timer?.cancel()
            timer = nil
            log.info("source stream stopped")
        }
    }

    private func sendFrame() {
        let (w, h) = VirtualCamera.sizes[min(sourceStream.activeFormatIndex, VirtualCamera.sizes.count - 1)]
        let buffer: CVPixelBuffer?
        if let latest, hostTimeSeconds() - latestTime < VirtualCamera.staleAfter {
            buffer = fit(latest, width: w, height: h)
        } else {
            buffer = placeholder(width: w, height: h)
        }
        guard let buffer else { return }

        let now = CMClockGetTime(CMClockGetHostTimeClock())
        var timing = CMSampleTimingInfo(duration: CMTime(value: 1, timescale: VirtualCamera.frameRate),
                                        presentationTimeStamp: now, decodeTimeStamp: .invalid)
        var format: CMFormatDescription?
        CMVideoFormatDescriptionCreateForImageBuffer(allocator: kCFAllocatorDefault, imageBuffer: buffer, formatDescriptionOut: &format)
        var sample: CMSampleBuffer?
        guard let format,
              CMSampleBufferCreateReadyWithImageBuffer(allocator: kCFAllocatorDefault, imageBuffer: buffer,
                                                       formatDescription: format, sampleTiming: &timing,
                                                       sampleBufferOut: &sample) == noErr,
              let sample else { return }
        sourceStream.stream.send(sample, discontinuity: [], hostTimeInNanoseconds: UInt64(now.seconds * Double(NSEC_PER_SEC)))
    }

    /// The app's frame at the size the video app asked for (letterboxed if the aspect differs).
    private func fit(_ src: CVPixelBuffer, width: Int, height: Int) -> CVPixelBuffer? {
        let sw = CVPixelBufferGetWidth(src), sh = CVPixelBufferGetHeight(src)
        if sw == width && sh == height { return src }
        if scaledPool == nil || scaledPoolSize != (width, height) {
            scaledPool = makePool(width: width, height: height)
            scaledPoolSize = (width, height)
        }
        var out: CVPixelBuffer?
        guard let pool = scaledPool, CVPixelBufferPoolCreatePixelBuffer(nil, pool, &out) == kCVReturnSuccess, let out else { return nil }
        let scale = min(Double(width) / Double(sw), Double(height) / Double(sh))
        let tx = (Double(width) - Double(sw) * scale) / 2, ty = (Double(height) - Double(sh) * scale) / 2
        let image = CIImage(cvPixelBuffer: src)
            .transformed(by: CGAffineTransform(scaleX: scale, y: scale).concatenating(CGAffineTransform(translationX: tx, y: ty)))
            .composited(over: CIImage(color: .black).cropped(to: CGRect(x: 0, y: 0, width: width, height: height)))
        ciContext.render(image, to: out)
        return out
    }

    /// Dark frame with "WebCamDroid · Waiting for the phone", made once per size.
    private func placeholder(width: Int, height: Int) -> CVPixelBuffer? {
        let key = "\(width)x\(height)"
        if let p = placeholders[key] { return p }
        guard let pool = makePool(width: width, height: height) else { return nil }
        var pb: CVPixelBuffer?
        guard CVPixelBufferPoolCreatePixelBuffer(nil, pool, &pb) == kCVReturnSuccess, let pb else { return nil }
        CVPixelBufferLockBaseAddress(pb, [])
        defer { CVPixelBufferUnlockBaseAddress(pb, []) }
        guard let ctx = CGContext(data: CVPixelBufferGetBaseAddress(pb), width: width, height: height, bitsPerComponent: 8,
                                  bytesPerRow: CVPixelBufferGetBytesPerRow(pb), space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        else { return nil }
        ctx.setFillColor(CGColor(gray: 0.12, alpha: 1))
        ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
        let unit = CGFloat(height) / 720
        drawCentered(ctx, "WebCamDroid", size: 44 * unit, gray: 0.85, y: CGFloat(height) / 2 + 12 * unit, width: width)
        drawCentered(ctx, "Waiting for the phone…", size: 26 * unit, gray: 0.55, y: CGFloat(height) / 2 - 36 * unit, width: width)
        placeholders[key] = pb
        return pb
    }

    private func drawCentered(_ ctx: CGContext, _ text: String, size: CGFloat, gray: CGFloat, y: CGFloat, width: Int) {
        let font = CTFontCreateUIFontForLanguage(.system, size, nil)!
        let attrs: [NSAttributedString.Key: Any] = [
            NSAttributedString.Key(kCTFontAttributeName as String): font,
            NSAttributedString.Key(kCTForegroundColorAttributeName as String): CGColor(gray: gray, alpha: 1),
        ]
        let line = CTLineCreateWithAttributedString(NSAttributedString(string: text, attributes: attrs))
        let bounds = CTLineGetBoundsWithOptions(line, .useOpticalBounds)
        ctx.textPosition = CGPoint(x: (CGFloat(width) - bounds.width) / 2 - bounds.minX, y: y)
        CTLineDraw(line, ctx)
    }

    private func makePool(width: Int, height: Int) -> CVPixelBufferPool? {
        let attrs: [String: Any] = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
            kCVPixelBufferWidthKey as String: width,
            kCVPixelBufferHeightKey as String: height,
            kCVPixelBufferIOSurfacePropertiesKey as String: [:] as [String: Any],
        ]
        var pool: CVPixelBufferPool?
        CVPixelBufferPoolCreate(kCFAllocatorDefault, nil, attrs as CFDictionary, &pool)
        return pool
    }

    // MARK: Sink (the WebCamDroid app)

    func startSink(client: CMIOExtensionClient) {
        queue.async { [self] in
            sinkClient = client
            log.info("sink stream started by pid \(client.pid)")
            consume(from: client)
        }
    }

    func stopSink() {
        queue.async { [self] in
            sinkClient = nil
            latest = nil
            log.info("sink stream stopped")
        }
    }

    private func consume(from client: CMIOExtensionClient) {
        guard sinkClient === client else { return }
        sinkStream.stream.consumeSampleBuffer(from: client) { [weak self] sample, sequence, _, _, _ in
            guard let self else { return }
            self.queue.async {
                guard self.sinkClient === client else { return }
                if let sample, let image = CMSampleBufferGetImageBuffer(sample) {
                    self.latest = image
                    self.latestTime = hostTimeSeconds()
                    let output = CMIOExtensionScheduledOutput(sequenceNumber: sequence,
                                                              hostTimeInNanoseconds: UInt64(hostTimeSeconds() * Double(NSEC_PER_SEC)))
                    self.sinkStream.stream.notifyScheduledOutputChanged(output)
                    self.consume(from: client)
                } else {
                    // Nothing queued yet: look again shortly instead of spinning.
                    self.queue.asyncAfter(deadline: .now() + .milliseconds(5)) { self.consume(from: client) }
                }
            }
        }
    }
}

// MARK: - Streams

final class SourceStream: NSObject, CMIOExtensionStreamSource {
    private(set) var stream: CMIOExtensionStream!
    let formats: [CMIOExtensionStreamFormat]
    private unowned let owner: ExtensionDeviceSource
    private let lock = NSLock()
    private var _activeFormatIndex = 0

    var activeFormatIndex: Int {
        lock.withLock { _activeFormatIndex }
    }

    init(streamID: UUID, formats: [CMIOExtensionStreamFormat], owner: ExtensionDeviceSource) {
        self.formats = formats
        self.owner = owner
        super.init()
        stream = CMIOExtensionStream(localizedName: "WebCamDroid Video", streamID: streamID, direction: .source,
                                     clockType: .hostTime, source: self)
    }

    var availableProperties: Set<CMIOExtensionProperty> {
        [.streamActiveFormatIndex, .streamFrameDuration]
    }

    func streamProperties(forProperties properties: Set<CMIOExtensionProperty>) throws -> CMIOExtensionStreamProperties {
        let p = CMIOExtensionStreamProperties(dictionary: [:])
        if properties.contains(.streamActiveFormatIndex) { p.activeFormatIndex = activeFormatIndex }
        if properties.contains(.streamFrameDuration) { p.frameDuration = CMTime(value: 1, timescale: VirtualCamera.frameRate) }
        return p
    }

    func setStreamProperties(_ streamProperties: CMIOExtensionStreamProperties) throws {
        if let i = streamProperties.activeFormatIndex, formats.indices.contains(i) {
            lock.withLock { _activeFormatIndex = i }
        }
    }

    func authorizedToStartStream(for client: CMIOExtensionClient) -> Bool {
        true
    }

    func startStream() throws {
        owner.startSource()
    }

    func stopStream() throws {
        owner.stopSource()
    }
}

final class SinkStream: NSObject, CMIOExtensionStreamSource {
    private(set) var stream: CMIOExtensionStream!
    let formats: [CMIOExtensionStreamFormat]
    private unowned let owner: ExtensionDeviceSource
    private var client: CMIOExtensionClient?

    init(streamID: UUID, formats: [CMIOExtensionStreamFormat], owner: ExtensionDeviceSource) {
        self.formats = formats
        self.owner = owner
        super.init()
        stream = CMIOExtensionStream(localizedName: "WebCamDroid Input", streamID: streamID, direction: .sink,
                                     clockType: .hostTime, source: self)
    }

    var availableProperties: Set<CMIOExtensionProperty> {
        [.streamActiveFormatIndex, .streamFrameDuration, .streamSinkBufferQueueSize,
         .streamSinkBuffersRequiredForStartup, .streamSinkBufferUnderrunCount, .streamSinkEndOfData]
    }

    func streamProperties(forProperties properties: Set<CMIOExtensionProperty>) throws -> CMIOExtensionStreamProperties {
        let p = CMIOExtensionStreamProperties(dictionary: [:])
        if properties.contains(.streamActiveFormatIndex) { p.activeFormatIndex = 0 }
        if properties.contains(.streamFrameDuration) { p.frameDuration = CMTime(value: 1, timescale: VirtualCamera.frameRate) }
        if properties.contains(.streamSinkBufferQueueSize) { p.sinkBufferQueueSize = 2 }
        if properties.contains(.streamSinkBuffersRequiredForStartup) { p.sinkBuffersRequiredForStartup = 1 }
        return p
    }

    func setStreamProperties(_ streamProperties: CMIOExtensionStreamProperties) throws {}

    func authorizedToStartStream(for client: CMIOExtensionClient) -> Bool {
        self.client = client
        return true
    }

    func startStream() throws {
        guard let client else { throw NSError(domain: "WebCamDroid", code: 1, userInfo: [NSLocalizedDescriptionKey: "sink started without a client"]) }
        owner.startSink(client: client)
    }

    func stopStream() throws {
        owner.stopSink()
    }
}
