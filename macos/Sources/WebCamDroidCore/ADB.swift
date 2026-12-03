import Foundation

/// USB support through the Android platform tools (`adb`), as on Linux.
/// Apps opened from Finder don't get the shell's PATH, so common install
/// locations are checked too.
public enum ADB {
    public static func path() -> String? {
        let env = ProcessInfo.processInfo.environment
        var candidates = [String]()
        if let p = env["ADB"] { candidates.append(p) }
        if let sdk = env["ANDROID_HOME"] ?? env["ANDROID_SDK_ROOT"] { candidates.append(sdk + "/platform-tools/adb") }
        candidates += [
            "/opt/homebrew/bin/adb",
            "/usr/local/bin/adb",
            NSHomeDirectory() + "/Library/Android/sdk/platform-tools/adb",
        ]
        for dir in (env["PATH"] ?? "").split(separator: ":") { candidates.append(dir + "/adb") }
        return candidates.first { FileManager.default.isExecutableFile(atPath: $0) }
    }

    /// Runs adb with these arguments. Returns nil if adb is missing or fails to start.
    @discardableResult
    static func run(_ args: [String]) -> (status: Int32, output: String)? {
        guard let adb = path() else { return nil }
        let p = Process()
        p.executableURL = URL(fileURLWithPath: adb)
        p.arguments = args
        let out = Pipe()
        p.standardOutput = out
        p.standardError = FileHandle.nullDevice
        p.standardInput = FileHandle.nullDevice
        do { try p.run() } catch { return nil }
        let data = out.fileHandleForReading.readDataToEndOfFile()
        p.waitUntilExit()
        return (p.terminationStatus, String(decoding: data, as: UTF8.self))
    }

    /// True if a phone with USB debugging allowed is connected.
    public static func hasDevice() -> Bool {
        guard let r = run(["devices"]), r.status == 0 else { return false }
        return r.output.split(separator: "\n").contains { $0.hasSuffix("\tdevice") }
    }

    /// Forwards the local TCP port to the same port on the phone.
    static func forward(port: Int) -> Bool {
        run(["forward", "tcp:\(port)", "tcp:\(port)"])?.status == 0
    }

    /// Opens the WebCamDroid app on the phone.
    static func launchApp() {
        run(["shell", "am", "start", "-n", WireProtocol.appActivity])
    }
}
