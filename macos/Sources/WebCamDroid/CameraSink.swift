import CoreMedia
import CoreMediaIO
import CoreVideo
import Foundation

/// Sends frames to the WebCamDroid Camera Extension through its sink stream,
/// using the CoreMediaIO C API. Thread-safe; connects lazily and reconnects
/// after the extension is (re)installed.
final class CameraSink: @unchecked Sendable {
    /// Same as VirtualCamera.deviceID in the extension.
    static let deviceUID = "6E1F4B0C-8A43-4C55-9B7E-2D0F3C5A9E11"

    private let lock = NSLock()
    private var deviceID: CMIODeviceID = 0
    private var streamID: CMIOStreamID = 0
    private var queue: CMSimpleQueue?
    private var lastAttempt: Double = -.infinity

    var isConnected: Bool { lock.withLock { queue != nil } }

    /// Sends one frame. Dropped if the extension isn't there or hasn't taken the previous ones.
    func send(_ pixelBuffer: CVPixelBuffer) {
        lock.lock()
        defer { lock.unlock() }
        if queue == nil {
            let now = ProcessInfo.processInfo.systemUptime
            guard now - lastAttempt > 2 else { return } // the device lookup isn't free; retry every 2 s
            lastAttempt = now
            connectLocked()
        }
        guard let queue else { return }
        guard CMSimpleQueueGetCount(queue) < CMSimpleQueueGetCapacity(queue) else { return }

        var timing = CMSampleTimingInfo(duration: CMTime(value: 1, timescale: 30),
                                        presentationTimeStamp: CMClockGetTime(CMClockGetHostTimeClock()),
                                        decodeTimeStamp: .invalid)
        var format: CMFormatDescription?
        CMVideoFormatDescriptionCreateForImageBuffer(allocator: kCFAllocatorDefault, imageBuffer: pixelBuffer, formatDescriptionOut: &format)
        var sample: CMSampleBuffer?
        guard let format,
              CMSampleBufferCreateReadyWithImageBuffer(allocator: kCFAllocatorDefault, imageBuffer: pixelBuffer,
                                                       formatDescription: format, sampleTiming: &timing,
                                                       sampleBufferOut: &sample) == noErr,
              let sample else { return }
        let element = Unmanaged.passRetained(sample).toOpaque()
        if CMSimpleQueueEnqueue(queue, element: element) != noErr {
            Unmanaged<CMSampleBuffer>.fromOpaque(element).release()
            disconnectLocked() // the extension went away; find it again next time
        }
    }

    func disconnect() {
        lock.withLock { disconnectLocked() }
    }

    private func disconnectLocked() {
        if queue != nil { CMIODeviceStopStream(deviceID, streamID) }
        queue = nil
        deviceID = 0
        streamID = 0
    }

    private func connectLocked() {
        guard let device = findDevice(), let stream = sinkStream(of: device) else { return }
        var q: Unmanaged<CMSimpleQueue>?
        let refCon = Unmanaged.passUnretained(self).toOpaque()
        guard CMIOStreamCopyBufferQueue(stream, { _, _, _ in }, refCon, &q) == noErr, let q else { return }
        guard CMIODeviceStartStream(device, stream) == noErr else { return }
        deviceID = device
        streamID = stream
        queue = q.takeRetainedValue()
    }

    private func findDevice() -> CMIODeviceID? {
        let ids: [CMIOObjectID] = propertyArray(CMIOObjectID(kCMIOObjectSystemObject),
                                                selector: CMIOObjectPropertySelector(kCMIOHardwarePropertyDevices))
        return ids.first { stringProperty($0, selector: CMIOObjectPropertySelector(kCMIODevicePropertyDeviceUID)) == Self.deviceUID }
    }

    /// The extension's sink stream: the one whose direction is 0 (output from the client's side).
    private func sinkStream(of device: CMIODeviceID) -> CMIOStreamID? {
        let streams: [CMIOStreamID] = propertyArray(device, selector: CMIOObjectPropertySelector(kCMIODevicePropertyStreams))
        for s in streams {
            var addr = CMIOObjectPropertyAddress(mSelector: CMIOObjectPropertySelector(kCMIOStreamPropertyDirection),
                                                 mScope: CMIOObjectPropertyScope(kCMIOObjectPropertyScopeGlobal),
                                                 mElement: CMIOObjectPropertyElement(kCMIOObjectPropertyElementMain))
            var direction: UInt32 = 1
            var used: UInt32 = 0
            if CMIOObjectGetPropertyData(s, &addr, 0, nil, UInt32(MemoryLayout<UInt32>.size), &used, &direction) == noErr,
               direction == 0 {
                return s
            }
        }
        return streams.count == 2 ? streams[1] : nil
    }

    private func propertyArray<T: FixedWidthInteger>(_ object: CMIOObjectID, selector: CMIOObjectPropertySelector) -> [T] {
        var addr = CMIOObjectPropertyAddress(mSelector: selector,
                                             mScope: CMIOObjectPropertyScope(kCMIOObjectPropertyScopeGlobal),
                                             mElement: CMIOObjectPropertyElement(kCMIOObjectPropertyElementMain))
        var size: UInt32 = 0
        guard CMIOObjectGetPropertyDataSize(object, &addr, 0, nil, &size) == noErr, size > 0 else { return [] }
        var items = [T](repeating: 0, count: Int(size) / MemoryLayout<T>.size)
        var used: UInt32 = 0
        guard CMIOObjectGetPropertyData(object, &addr, 0, nil, size, &used, &items) == noErr else { return [] }
        return Array(items.prefix(Int(used) / MemoryLayout<T>.size))
    }

    private func stringProperty(_ object: CMIOObjectID, selector: CMIOObjectPropertySelector) -> String? {
        var addr = CMIOObjectPropertyAddress(mSelector: selector,
                                             mScope: CMIOObjectPropertyScope(kCMIOObjectPropertyScopeGlobal),
                                             mElement: CMIOObjectPropertyElement(kCMIOObjectPropertyElementMain))
        var value: Unmanaged<CFString>?
        var used: UInt32 = 0
        guard CMIOObjectGetPropertyData(object, &addr, 0, nil, UInt32(MemoryLayout<CFString?>.size), &used, &value) == noErr,
              let value else { return nil }
        return value.takeRetainedValue() as String
    }
}
