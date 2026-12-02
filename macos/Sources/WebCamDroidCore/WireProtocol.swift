import Foundation

/// The WebCamDroid wire protocol, version 1. See PROTOCOL.md in the repository root.
public enum WireProtocol {
    public static let version = 1
    public static let tcpPort = 8765
    public static let beaconPort = 8766
    /// Frames larger than this are treated as a broken stream.
    public static let maxFrameLength = 16 * 1024 * 1024
    /// Started over adb when the phone is on USB but the app isn't answering.
    public static let appActivity = "com.webcamdroid/.MainActivity"
    /// Length (4 bytes) + timestamp (8 bytes) before every JPEG.
    public static let frameHeaderLength = 12

    /// The client's hello line: "WCD 1 <width> <height> <fps>\n".
    public static func hello(width: Int, height: Int, fps: Int) -> String {
        "WCD \(version) \(width) \(height) \(fps)\n"
    }

    /// Parses the phone's answer "OK 1 <width> <height>". Returns the size the phone will send.
    public static func parseOK(_ line: String) -> (width: Int, height: Int)? {
        let p = line.split(separator: " ")
        guard p.count >= 4, p[0] == "OK", let w = Int(p[2]), let h = Int(p[3]), w > 0, h > 0 else { return nil }
        return (w, h)
    }

    public struct Beacon: Equatable, Sendable {
        public let port: Int
        public let deviceName: String
    }

    /// Parses a discovery broadcast: "WEBCAMDROID <protocol> <tcp-port> <device-name>".
    public static func parseBeacon(_ text: String) -> Beacon? {
        let p = text.trimmingCharacters(in: .whitespacesAndNewlines)
            .split(separator: " ", maxSplits: 3)
        guard p.count >= 3, p[0] == "WEBCAMDROID", Int(p[1]) == version,
              let port = Int(p[2]), (1...65535).contains(port) else { return nil }
        return Beacon(port: port, deviceName: p.count > 3 ? String(p[3]) : "")
    }

    public struct FrameHeader: Equatable, Sendable {
        /// JPEG length. Zero means the user stopped WebCamDroid on the phone.
        public let length: Int
        /// Capture time in microseconds on the phone's monotonic clock.
        public let timestampUs: UInt64

        public var isStopMarker: Bool { length == 0 }
    }

    /// Decodes the 12-byte big-endian frame header.
    public static func parseFrameHeader<C: Collection>(_ bytes: C) -> FrameHeader? where C.Element == UInt8 {
        guard bytes.count >= frameHeaderLength else { return nil }
        var length = 0
        var ts: UInt64 = 0
        for (i, b) in bytes.prefix(frameHeaderLength).enumerated() {
            if i < 4 { length = length << 8 | Int(b) } else { ts = ts << 8 | UInt64(b) }
        }
        return FrameHeader(length: length, timestampUs: ts)
    }
}
