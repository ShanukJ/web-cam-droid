import Foundation

public enum ConnectionMode: String, CaseIterable, Sendable {
    case auto, usb, wifi
}

public struct StreamSettings: Equatable, Sendable {
    public var mode: ConnectionMode
    /// Wi-Fi only: the phone's IP, or empty to discover it.
    public var host: String
    public var port: Int
    public var width: Int
    public var height: Int
    public var fps: Int

    public init(mode: ConnectionMode = .auto, host: String = "", port: Int = WireProtocol.tcpPort,
                width: Int = 1280, height: Int = 720, fps: Int = 30) {
        self.mode = mode
        self.host = host
        self.port = port
        self.width = width
        self.height = height
        self.fps = fps
    }
}

public enum StreamState: Equatable, Sendable {
    case stopped
    case searching              // Wi-Fi: listening for the phone's beacon
    case waitingForUSB          // adb forward failed (USB debugging not allowed yet?)
    case waitingForHost(String) // Wi-Fi with a fixed IP that doesn't answer
    case connected(String)      // streaming; the text says how ("USB", "Wi-Fi 192.168.1.5 (Pixel)")
    case phoneStopped           // the user pressed Stop on the phone
    case error(String)
}

public struct StreamStats: Equatable, Sendable {
    public var fps: Double
    public var megabitsPerSecond: Double
}

/// Connects to the phone (USB via adb, Wi-Fi by discovery or fixed IP), keeps
/// reconnecting, and hands every JPEG frame to `onFrame`. Runs on its own thread;
/// callbacks are called on that thread and must be set before `start()`.
public final class Streamer: @unchecked Sendable {
    public var onState: ((StreamState) -> Void)?
    public var onFrame: ((Data, UInt64) -> Void)?
    public var onStats: ((StreamStats) -> Void)?
    public var onLog: ((String) -> Void)?

    public let settings: StreamSettings

    private let lock = NSLock()
    private var stopRequested = false
    private var switchRequested = false
    private var thread: Thread?

    // Streamer thread only.
    private var lastState: StreamState?
    private var phoneStopped = false

    public init(settings: StreamSettings) {
        self.settings = settings
    }

    public func start() {
        guard thread == nil else { return }
        let t = Thread { [self] in run() }
        t.name = "wcd-streamer"
        t.qualityOfService = .userInteractive
        thread = t
        t.start()
    }

    /// Asks the thread to finish; it does within about 100 ms (longer while adb runs).
    public func stop() {
        lock.withLock { stopRequested = true }
    }

    /// Toggles the phone between its front and back camera.
    public func switchCamera() {
        lock.withLock { switchRequested = true }
    }

    private var shouldStop: Bool {
        lock.withLock { stopRequested }
    }

    private func takeSwitchRequest() -> Bool {
        lock.withLock {
            defer { switchRequested = false }
            return switchRequested
        }
    }

    private func setState(_ s: StreamState) {
        guard s != lastState else { return }
        lastState = s
        onState?(s)
    }

    /// While the phone app is stopped on purpose, keep saying so instead of "searching".
    private func setWaiting(_ s: StreamState) {
        setState(phoneStopped ? .phoneStopped : s)
    }

    private func log(_ text: String) {
        onLog?(text)
    }

    /// Sleeps in short steps so stop() stays responsive.
    private func pause(_ seconds: Double) {
        let end = monotonicSeconds() + seconds
        while !shouldStop && monotonicSeconds() < end { usleep(100_000) }
    }

    // ---- connection loop

    private func run() {
        var beacon: BeaconListener?
        var lastLaunch = -Double.infinity

        while !shouldStop {
            let useUSB = settings.mode == .usb || (settings.mode == .auto && ADB.hasDevice())
            var conn: TCPConnection?
            var via = ""

            if useUSB {
                if ADB.path() == nil {
                    setState(.error("adb not found. Install it with: brew install android-platform-tools"))
                } else if !ADB.forward(port: settings.port) {
                    setWaiting(.waitingForUSB)
                } else {
                    conn = TCPConnection.connect(host: "127.0.0.1", port: settings.port, timeoutMs: 1000)
                    via = "USB"
                }
            } else if !settings.host.isEmpty {
                conn = TCPConnection.connect(host: settings.host, port: settings.port, timeoutMs: 1000)
                via = "Wi‑Fi \(settings.host)"
                if conn == nil { setWaiting(.waitingForHost(settings.host)) }
            } else {
                if beacon == nil { beacon = BeaconListener() }
                if let beacon {
                    setWaiting(.searching)
                    beacon.drain()
                    for _ in 0..<5 where conn == nil && !shouldStop {
                        if let (ip, b) = beacon.wait(timeoutMs: 200) {
                            conn = TCPConnection.connect(host: ip, port: b.port, timeoutMs: 1000)
                            via = b.deviceName.isEmpty ? "Wi‑Fi \(ip)" : "Wi‑Fi \(ip) (\(b.deviceName))"
                        }
                    }
                } else {
                    setState(.error("Cannot listen for the phone on UDP port \(WireProtocol.beaconPort)"))
                }
            }

            if let conn {
                let gotFrames = stream(conn, via: via)
                conn.close()
                if !gotFrames && useUSB && !phoneStopped && monotonicSeconds() - lastLaunch > 10 && !shouldStop {
                    // The forward is up but the app isn't answering: open it on the phone.
                    log("Starting the WebCamDroid app on the phone…")
                    ADB.launchApp()
                    lastLaunch = monotonicSeconds()
                }
            }
            pause(1)
        }
        setState(.stopped)
    }

    /// Streams until the connection fails. Returns true if at least one frame arrived.
    private func stream(_ conn: TCPConnection, via: String) -> Bool {
        let tick: () -> Bool = { [self] in
            if shouldStop { return false }
            if takeSwitchRequest() { conn.send("SWITCH\n") }
            return true
        }
        conn.send(WireProtocol.hello(width: settings.width, height: settings.height, fps: settings.fps))
        guard let line = try? conn.readLine(timeout: 5, tick: { !self.shouldStop }),
              let size = WireProtocol.parseOK(line) else { return false }
        log("Connected via \(via); the phone sends \(size.width)×\(size.height)")
        _ = takeSwitchRequest() // drop a switch asked for before this connection
        setState(.connected(via))

        var header = [UInt8](repeating: 0, count: WireProtocol.frameHeaderLength)
        var total = 0, frames = 0, bytes = 0
        var window = monotonicSeconds()
        do {
            while true {
                try header.withUnsafeMutableBytes {
                    try conn.readFull(into: $0.baseAddress!, count: $0.count, timeout: 5, tick: tick)
                }
                guard let h = WireProtocol.parseFrameHeader(header) else { break }
                if h.isStopMarker {
                    log("WebCamDroid was stopped on the phone; waiting until it is opened again")
                    phoneStopped = true
                    setState(.phoneStopped)
                    break
                }
                guard h.length <= WireProtocol.maxFrameLength else {
                    log("Bad frame length \(h.length)")
                    break
                }
                var jpeg = Data(count: h.length)
                try jpeg.withUnsafeMutableBytes {
                    try conn.readFull(into: $0.baseAddress!, count: $0.count, timeout: 5, tick: tick)
                }
                total += 1
                if phoneStopped {
                    phoneStopped = false // the app is running again
                    setState(.connected(via))
                }
                onFrame?(jpeg, h.timestampUs)

                frames += 1
                bytes += h.length
                let now = monotonicSeconds()
                if now - window >= 1 {
                    onStats?(StreamStats(fps: Double(frames) / (now - window),
                                         megabitsPerSecond: Double(bytes) * 8 / (now - window) / 1e6))
                    frames = 0
                    bytes = 0
                    window = now
                }
            }
        } catch ConnectionError.stopped {
        } catch {
            log("Connection lost (\(error))")
        }
        return total > 0
    }
}
