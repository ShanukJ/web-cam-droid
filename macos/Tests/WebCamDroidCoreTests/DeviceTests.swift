import CoreGraphics
import Foundation
import ImageIO
import Testing
@testable import WebCamDroidCore

/// Runs against a real phone on USB. Opt in with:  WCD_DEVICE_TEST=1 ./test.sh --filter DeviceTests
/// Set WCD_DEVICE_SNAPSHOT=/path/frame.jpg to save the last frame.
@Suite(.enabled(if: ProcessInfo.processInfo.environment["WCD_DEVICE_TEST"] == "1"))
struct DeviceTests {
    @Test func streamsFromPhoneOverUSB() async throws {
        let width = Int(ProcessInfo.processInfo.environment["WCD_DEVICE_WIDTH"] ?? "") ?? 1280
        let height = width == 1920 ? 1080 : width == 640 ? 480 : 720
        let rec = DeviceRecorder()
        let streamer = Streamer(settings: StreamSettings(mode: .usb, width: width, height: height, fps: 30))
        streamer.onState = { rec.state($0) }
        streamer.onLog = { print("log:", $0) }
        streamer.onStats = { rec.stats($0) }
        streamer.onFrame = { data, _ in rec.frame(data) }
        streamer.start()
        defer { streamer.stop() }

        // Up to 20 s to connect (the app may need to be launched over adb).
        for _ in 0..<200 where rec.frameCount == 0 { try await Task.sleep(nanoseconds: 100_000_000) }
        try #require(rec.frameCount > 0, "no frames; states: \(rec.states)")
        let connectedAt = Date()

        // Stream 5 s, switch camera, stream 5 s more.
        try await Task.sleep(nanoseconds: 5_000_000_000)
        let beforeSwitch = rec.lastSize
        streamer.switchCamera()
        try await Task.sleep(nanoseconds: 5_000_000_000)

        let seconds = Date().timeIntervalSince(connectedAt)
        print(String(format: "frames=%d in %.1fs (%.1f fps avg), last stats=%@, size before switch=%@, after=%@",
                     rec.frameCount, seconds, Double(rec.frameCount) / seconds,
                     String(describing: rec.lastStats), String(describing: beforeSwitch), String(describing: rec.lastSize)))
        print("states:", rec.states)
        #expect(rec.decodeFailures == 0)
        #expect(Double(rec.frameCount) / seconds > 15, "frame rate too low (dark room?)")
        if let path = ProcessInfo.processInfo.environment["WCD_DEVICE_SNAPSHOT"], let jpeg = rec.lastJPEG {
            try jpeg.write(to: URL(fileURLWithPath: path))
            print("saved", path)
        }
    }
}

private final class DeviceRecorder: @unchecked Sendable {
    private let lock = NSLock()
    private var _states = [StreamState]()
    private var _count = 0, _failures = 0
    private var _size: (Int, Int)?
    private var _stats: StreamStats?
    private var _jpeg: Data?

    var states: [StreamState] { lock.withLock { _states } }
    var frameCount: Int { lock.withLock { _count } }
    var decodeFailures: Int { lock.withLock { _failures } }
    var lastSize: (Int, Int)? { lock.withLock { _size } }
    var lastStats: StreamStats? { lock.withLock { _stats } }
    var lastJPEG: Data? { lock.withLock { _jpeg } }

    func state(_ s: StreamState) { lock.withLock { _states.append(s) } }
    func stats(_ s: StreamStats) { lock.withLock { _stats = s } }

    func frame(_ jpeg: Data) {
        // Decode every 10th frame to check they are valid JPEGs without slowing the stream.
        var decoded: (Int, Int)?
        let n = lock.withLock { _count += 1; return _count }
        if n % 10 == 1 {
            if let src = CGImageSourceCreateWithData(jpeg as CFData, nil),
               let img = CGImageSourceCreateImageAtIndex(src, 0, nil) {
                decoded = (img.width, img.height)
            } else {
                lock.withLock { _failures += 1 }
            }
        }
        lock.withLock {
            if let decoded { _size = decoded }
            _jpeg = jpeg
        }
    }
}
