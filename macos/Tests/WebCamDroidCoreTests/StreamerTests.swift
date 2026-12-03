import Darwin
import Foundation
import Testing
@testable import WebCamDroidCore

/// A stand-in for the phone app: accepts one client on localhost, answers the
/// hello, sends a few frames, records commands, then sends the stop marker.
private final class FakePhone: @unchecked Sendable {
    let port: Int
    private let fd: Int32
    private let lock = NSLock()
    private var _hello = ""
    private var _commands = [String]()
    var hello: String { lock.withLock { _hello } }
    var commands: [String] { lock.withLock { _commands } }

    init() throws {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        addr.sin_port = 0
        let size = socklen_t(MemoryLayout<sockaddr_in>.size)
        guard withUnsafePointer(to: &addr, { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(fd, $0, size) } }) == 0,
              listen(fd, 1) == 0 else { throw ConnectionError.system(errno) }
        var bound = sockaddr_in()
        var len = size
        _ = withUnsafeMutablePointer(to: &bound) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &len) } }
        self.fd = fd
        port = Int(UInt16(bigEndian: bound.sin_port))
    }

    /// Serves one client: `frames` frames of `payload`, waiting for a SWITCH after the first one.
    func serve(frames: Int, payload: [UInt8]) {
        Thread.detachNewThread { [self] in
            let c = accept(fd, nil, nil)
            guard c >= 0 else { return }
            defer { close(c); close(fd) }
            let hello = readLine(c)
            lock.withLock { _hello = hello }
            sendAll(c, Array("OK 1 640 480\n".utf8))
            for i in 0..<frames {
                sendAll(c, header(length: payload.count, ts: UInt64(i) * 33_000) + payload)
                if i == 0 {
                    let cmd = readLine(c)
                    lock.withLock { _commands.append(cmd) }
                }
            }
            sendAll(c, header(length: 0, ts: 0)) // stopped on the phone
            usleep(300_000)
        }
    }

    private func header(length: Int, ts: UInt64) -> [UInt8] {
        (0..<4).map { UInt8(truncatingIfNeeded: length >> (24 - 8 * $0)) }
            + (0..<8).map { UInt8(truncatingIfNeeded: ts >> (56 - 8 * UInt64($0))) }
    }

    private func sendAll(_ c: Int32, _ bytes: [UInt8]) {
        var off = 0
        while off < bytes.count {
            let n = bytes.withUnsafeBytes { send(c, $0.baseAddress! + off, $0.count - off, 0) }
            if n <= 0 { return }
            off += n
        }
    }

    private func readLine(_ c: Int32) -> String {
        var line = [UInt8]()
        var b: UInt8 = 0
        while recv(c, &b, 1, 0) == 1 && b != UInt8(ascii: "\n") { line.append(b) }
        return String(decoding: line, as: UTF8.self)
    }
}

private final class Recorder: @unchecked Sendable {
    private let lock = NSLock()
    private var _states = [StreamState]()
    private var _frames = [Data]()
    var states: [StreamState] { lock.withLock { _states } }
    var frames: [Data] { lock.withLock { _frames } }
    func add(_ s: StreamState) { lock.withLock { _states.append(s) } }
    func add(_ d: Data) { lock.withLock { _frames.append(d) } }
}

@Suite struct StreamerTests {
    @Test func streamsFramesSwitchesAndSeesStopMarker() async throws {
        let phone = try FakePhone()
        let payload: [UInt8] = [0xFF, 0xD8, 1, 2, 3, 0xFF, 0xD9]
        phone.serve(frames: 3, payload: payload)

        let rec = Recorder()
        let streamer = Streamer(settings: StreamSettings(mode: .wifi, host: "127.0.0.1", port: phone.port,
                                                         width: 640, height: 480, fps: 24))
        streamer.onState = { rec.add($0) }
        streamer.onFrame = { data, _ in
            rec.add(data)
            if rec.frames.count == 1 { streamer.switchCamera() }
        }
        streamer.start()
        defer { streamer.stop() }

        for _ in 0..<50 where !rec.states.contains(.phoneStopped) {
            try await Task.sleep(nanoseconds: 100_000_000)
        }
        #expect(phone.hello == "WCD 1 640 480 24")
        #expect(rec.frames.count == 3)
        #expect(rec.frames.allSatisfy { Array($0) == payload })
        #expect(phone.commands == ["SWITCH"])
        #expect(rec.states.contains(.connected("Wi‑Fi 127.0.0.1")))
        #expect(rec.states.contains(.phoneStopped))
    }
}
