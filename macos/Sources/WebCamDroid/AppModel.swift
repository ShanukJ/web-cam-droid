import AppKit
import AVFoundation
import Combine
import CoreGraphics
import ImageIO
import WebCamDroidCore

/// App state shared by the window and the menu bar icon. Owns the Streamer
/// while the camera is on and turns its frames into preview images.
@MainActor
final class AppModel: ObservableObject {
    /// The sizes the Camera Extension offers (16:9).
    static let sizes = [(1280, 720), (1920, 1080)]
    static let rates = [15, 24, 30]

    // Settings, saved in UserDefaults.
    @Published var mode: ConnectionMode { didSet { save(); restartIfRunning() } }
    @Published var host: String { didSet { save() } }
    @Published var width: Int { didSet { save(); syncOptions(); restartIfRunning() } }
    @Published var height: Int { didSet { save(); syncOptions() } }
    @Published var fps: Int { didSet { save(); restartIfRunning() } }
    @Published var mirror: Bool { didSet { save(); syncOptions() } }
    @Published var rotate180: Bool { didSet { save(); syncOptions() } }
    @Published var startOnOpen: Bool { didSet { save() } }

    // Live state.
    @Published private(set) var state: StreamState = .stopped
    @Published private(set) var stats: StreamStats?
    @Published private(set) var preview: CGImage?
    @Published private(set) var lastLog: String?
    @Published private(set) var cameraAccessDenied = false

    let installer = ExtensionInstaller()

    private var streamer: Streamer?
    private let pipeline = FramePipeline()
    private let defaults = UserDefaults.standard

    init() {
        let d = defaults
        mode = ConnectionMode(rawValue: d.string(forKey: "mode") ?? "") ?? .auto
        host = d.string(forKey: "host") ?? ""
        let w = d.object(forKey: "width") as? Int ?? 1280
        let size = Self.sizes.first { $0.0 == w } ?? (1280, 720)
        width = size.0
        height = size.1
        fps = d.object(forKey: "fps") as? Int ?? 30
        mirror = d.bool(forKey: "mirror")
        rotate180 = d.bool(forKey: "rotate180")
        startOnOpen = d.bool(forKey: "startOnOpen")
        syncOptions()
        installer.activate()
        if startOnOpen { start() }
    }

    var isRunning: Bool { streamer != nil }

    var isLive: Bool {
        if case .connected = state { return true }
        return false
    }

    var sizeTag: String {
        get { "\(width)x\(height)" }
        set {
            let p = newValue.split(separator: "x").compactMap { Int($0) }
            guard p.count == 2 else { return }
            height = p[1] // set first: changing width restarts the stream
            width = p[0]
        }
    }

    func start() {
        guard streamer == nil else { return }
        let s = Streamer(settings: StreamSettings(
            mode: mode, host: host.trimmingCharacters(in: .whitespaces),
            width: width, height: height, fps: fps))
        let pipeline = self.pipeline
        s.onState = { [weak self] st in Task { @MainActor in self?.handle(st, from: s) } }
        s.onStats = { [weak self] st in Task { @MainActor in if self?.streamer === s { self?.stats = st } } }
        s.onLog = { [weak self] text in Task { @MainActor in self?.lastLog = text } }
        s.onFrame = { [weak self] jpeg, _ in
            pipeline.process(jpeg) { image in
                Task { @MainActor in
                    guard let self, self.streamer === s else { return }
                    self.preview = image
                }
            }
        }
        streamer = s
        state = .searching
        s.start()
        requestCameraAccess()
    }

    func stop() {
        streamer?.stop()
        pipeline.sink.disconnect()
        streamer = nil
        state = .stopped
        stats = nil
        preview = nil
    }

    func toggle() {
        isRunning ? stop() : start()
    }

    func switchCamera() {
        streamer?.switchCamera()
    }

    /// Applies a new Wi-Fi address (called when the user presses Return).
    func applyHost() {
        restartIfRunning()
    }

    private func handle(_ st: StreamState, from s: Streamer) {
        guard streamer === s else { return } // a stopped streamer finishing up
        state = st
        if case .connected = st {} else {
            stats = nil
            preview = nil
        }
    }

    private func syncOptions() {
        pipeline.options = .init(width: width, height: height, mirror: mirror, rotate180: rotate180)
    }

    /// Sending frames to the virtual camera counts as camera use, which macOS asks the user about once.
    private func requestCameraAccess() {
        switch AVCaptureDevice.authorizationStatus(for: .video) {
        case .notDetermined:
            AVCaptureDevice.requestAccess(for: .video) { granted in
                Task { @MainActor in self.cameraAccessDenied = !granted }
            }
        case .denied, .restricted:
            cameraAccessDenied = true
        default:
            cameraAccessDenied = false
        }
    }

    private func restartIfRunning() {
        guard isRunning else { return }
        stop()
        start()
    }

    private func save() {
        defaults.set(mode.rawValue, forKey: "mode")
        defaults.set(host, forKey: "host")
        defaults.set(width, forKey: "width")
        defaults.set(height, forKey: "height")
        defaults.set(fps, forKey: "fps")
        defaults.set(mirror, forKey: "mirror")
        defaults.set(rotate180, forKey: "rotate180")
        defaults.set(startOnOpen, forKey: "startOnOpen")
    }

    // ---- text for the UI

    var statusTitle: String {
        switch state {
        case .stopped: return "Camera off"
        case .searching: return "Looking for the phone on Wi‑Fi…"
        case .waitingForUSB: return "Waiting for the phone on USB…"
        case .waitingForHost(let h): return "Waiting for the phone at \(h)…"
        case .connected(let via): return "Live · \(via)"
        case .phoneStopped: return "Stopped on the phone"
        case .error: return "Problem"
        }
    }

    var statusDetail: String {
        switch state {
        case .stopped: return "Press Start, then open WebCamDroid on the phone."
        case .searching: return "Open WebCamDroid on the phone. It must be on the same network as this Mac."
        case .waitingForUSB: return "Enable USB debugging on the phone and accept the prompt."
        case .waitingForHost: return "Check the IP shown in the phone app."
        case .connected: return ""
        case .phoneStopped: return "Open WebCamDroid on the phone to continue."
        case .error(let message): return message
        }
    }
}
