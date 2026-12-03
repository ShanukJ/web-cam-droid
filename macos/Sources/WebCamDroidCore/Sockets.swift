import Darwin
import Foundation

public enum ConnectionError: Error, CustomStringConvertible {
    case closed
    case timeout
    case stopped
    case badResponse
    case system(Int32)

    public var description: String {
        switch self {
        case .closed: return "connection closed"
        case .timeout: return "timed out"
        case .stopped: return "stopped"
        case .badResponse: return "unexpected response"
        case .system(let e): return String(cString: strerror(e))
        }
    }
}

func monotonicSeconds() -> Double {
    ProcessInfo.processInfo.systemUptime
}

/// A non-blocking TCP client socket read with poll(), so the caller can do
/// other work (stop checks, commands) while waiting for data.
final class TCPConnection {
    private var fd: Int32

    private init(fd: Int32) {
        self.fd = fd
    }

    deinit {
        close()
    }

    /// Connects to an IPv4 address, giving up after timeoutMs.
    static func connect(host: String, port: Int, timeoutMs: Int32) -> TCPConnection? {
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(truncatingIfNeeded: port).bigEndian)
        guard inet_pton(AF_INET, host, &addr.sin_addr) == 1 else { return nil }

        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { return nil }
        setOption(fd, SOL_SOCKET, SO_NOSIGPIPE, 1)
        _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)

        let r = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if r < 0 && errno != EINPROGRESS {
            Darwin.close(fd)
            return nil
        }
        var pfd = pollfd(fd: fd, events: Int16(POLLOUT), revents: 0)
        var err: Int32 = 0
        var len = socklen_t(MemoryLayout<Int32>.size)
        if poll(&pfd, 1, timeoutMs) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0 {
            Darwin.close(fd)
            return nil
        }
        setOption(fd, IPPROTO_TCP, TCP_NODELAY, 1)
        setOption(fd, SOL_SOCKET, SO_RCVBUF, 2 * 1024 * 1024)
        return TCPConnection(fd: fd)
    }

    func close() {
        if fd >= 0 {
            Darwin.close(fd)
            fd = -1
        }
    }

    /// Sends a short ASCII line. Errors are ignored: a dead socket shows up on the next read.
    func send(_ text: String) {
        let bytes = Array(text.utf8)
        var off = 0
        while off < bytes.count {
            let n = bytes.withUnsafeBytes { Darwin.send(fd, $0.baseAddress! + off, $0.count - off, 0) }
            if n > 0 {
                off += n
            } else if n < 0 && (errno == EINTR || errno == EAGAIN) {
                var pfd = pollfd(fd: fd, events: Int16(POLLOUT), revents: 0)
                if poll(&pfd, 1, 200) != 1 { return }
            } else {
                return
            }
        }
    }

    /// Reads exactly `count` bytes. `tick` runs about ten times a second while
    /// waiting (and between reads); returning false from it aborts with `.stopped`.
    /// Fails with `.timeout` when no data arrives for `timeout` seconds.
    func readFull(into buffer: UnsafeMutableRawPointer, count: Int, timeout: Double, tick: () -> Bool) throws {
        var got = 0
        var lastData = monotonicSeconds()
        while got < count {
            guard tick() else { throw ConnectionError.stopped }
            var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            let r = poll(&pfd, 1, 100)
            if r < 0 {
                if errno == EINTR { continue }
                throw ConnectionError.system(errno)
            }
            if r == 0 {
                if monotonicSeconds() - lastData > timeout { throw ConnectionError.timeout }
                continue
            }
            let n = recv(fd, buffer + got, count - got, 0)
            if n == 0 { throw ConnectionError.closed }
            if n < 0 {
                if errno == EINTR || errno == EAGAIN { continue }
                throw ConnectionError.system(errno)
            }
            got += n
            lastData = monotonicSeconds()
        }
    }

    /// Reads one line (without the newline), at most 256 bytes.
    func readLine(timeout: Double, tick: () -> Bool) throws -> String {
        var line = [UInt8]()
        var c: UInt8 = 0
        while line.count < 256 {
            try withUnsafeMutableBytes(of: &c) { try readFull(into: $0.baseAddress!, count: 1, timeout: timeout, tick: tick) }
            if c == UInt8(ascii: "\n") { break }
            line.append(c)
        }
        return String(decoding: line, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
    }
}

/// Listens for the phone's UDP discovery broadcast (port 8766).
final class BeaconListener {
    private var fd: Int32

    init?(port: Int = WireProtocol.beaconPort) {
        let fd = socket(AF_INET, SOCK_DGRAM, 0)
        guard fd >= 0 else { return nil }
        setOption(fd, SOL_SOCKET, SO_REUSEADDR, 1)
        setOption(fd, SOL_SOCKET, SO_REUSEPORT, 1)
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(truncatingIfNeeded: port).bigEndian)
        addr.sin_addr.s_addr = INADDR_ANY
        let r = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if r < 0 {
            Darwin.close(fd)
            return nil
        }
        self.fd = fd
    }

    deinit {
        if fd >= 0 { Darwin.close(fd) }
    }

    /// Drops beacons that queued up while streaming, so only fresh ones count.
    func drain() {
        var buf = [UInt8](repeating: 0, count: 256)
        while recv(fd, &buf, buf.count, MSG_DONTWAIT) > 0 {}
    }

    /// Waits up to timeoutMs for a valid beacon. Returns the phone's IP and its beacon.
    func wait(timeoutMs: Int) -> (ip: String, beacon: WireProtocol.Beacon)? {
        let deadline = monotonicSeconds() + Double(timeoutMs) / 1000
        var buf = [UInt8](repeating: 0, count: 256)
        while true {
            let left = Int32((deadline - monotonicSeconds()) * 1000)
            if left <= 0 { return nil }
            var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            if poll(&pfd, 1, left) != 1 { return nil }
            var from = sockaddr_in()
            var fromLen = socklen_t(MemoryLayout<sockaddr_in>.size)
            let n = withUnsafeMutablePointer(to: &from) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    recvfrom(fd, &buf, buf.count, 0, $0, &fromLen)
                }
            }
            if n <= 0 { continue }
            guard let beacon = WireProtocol.parseBeacon(String(decoding: buf[0..<n], as: UTF8.self)) else { continue }
            var ipBuf = [CChar](repeating: 0, count: Int(INET_ADDRSTRLEN))
            inet_ntop(AF_INET, &from.sin_addr, &ipBuf, socklen_t(INET_ADDRSTRLEN))
            return (String(cString: ipBuf), beacon)
        }
    }
}

private func setOption(_ fd: Int32, _ level: Int32, _ name: Int32, _ value: Int32) {
    var v = value
    setsockopt(fd, level, name, &v, socklen_t(MemoryLayout<Int32>.size))
}
