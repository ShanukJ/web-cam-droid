import CoreGraphics
import CoreVideo
import Foundation
import ImageIO

/// Turns phone JPEGs into what the virtual camera and the preview show: decode,
/// scale to the output size, mirror/flip, then send to the Camera Extension.
/// Runs on its own queue; if it falls behind, frames are dropped rather than queued.
final class FramePipeline: @unchecked Sendable {
    struct Options: Equatable {
        var width = 1280
        var height = 720
        var mirror = false
        var rotate180 = false
    }

    let sink = CameraSink()
    private let queue = DispatchQueue(label: "wcd-frames", qos: .userInteractive)
    private let lock = NSLock()
    private var busy = false
    private var _options = Options()

    // Queue only.
    private var pool: CVPixelBufferPool?
    private var poolSize = (0, 0)
    private let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!

    var options: Options {
        get { lock.withLock { _options } }
        set { lock.withLock { _options = newValue } }
    }

    /// Decodes and sends one frame. `preview` gets the decoded image (unmirrored; the UI applies the options).
    func process(_ jpeg: Data, preview: @escaping @Sendable (CGImage) -> Void) {
        let skip = lock.withLock {
            if busy { return true }
            busy = true
            return false
        }
        if skip { return }
        let opts = options
        queue.async { [self] in
            defer { lock.withLock { busy = false } }
            guard let src = CGImageSourceCreateWithData(jpeg as CFData, nil),
                  let image = CGImageSourceCreateImageAtIndex(src, 0, [kCGImageSourceShouldCacheImmediately: true] as CFDictionary)
            else { return }
            preview(image)
            if let pb = render(image, opts) { sink.send(pb) }
        }
    }

    /// Draws the image into a BGRA IOSurface buffer of the output size, letterboxed, mirrored/flipped as set.
    private func render(_ image: CGImage, _ o: Options) -> CVPixelBuffer? {
        if pool == nil || poolSize != (o.width, o.height) {
            let attrs: [String: Any] = [
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
                kCVPixelBufferWidthKey as String: o.width,
                kCVPixelBufferHeightKey as String: o.height,
                kCVPixelBufferIOSurfacePropertiesKey as String: [:] as [String: Any],
            ]
            pool = nil
            CVPixelBufferPoolCreate(kCFAllocatorDefault, nil, attrs as CFDictionary, &pool)
            poolSize = (o.width, o.height)
        }
        var out: CVPixelBuffer?
        guard let pool, CVPixelBufferPoolCreatePixelBuffer(nil, pool, &out) == kCVReturnSuccess, let pb = out else { return nil }
        CVPixelBufferLockBaseAddress(pb, [])
        defer { CVPixelBufferUnlockBaseAddress(pb, []) }
        guard let ctx = CGContext(data: CVPixelBufferGetBaseAddress(pb), width: o.width, height: o.height,
                                  bitsPerComponent: 8, bytesPerRow: CVPixelBufferGetBytesPerRow(pb), space: colorSpace,
                                  bitmapInfo: CGImageAlphaInfo.noneSkipFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        else { return nil }
        let w = CGFloat(o.width), h = CGFloat(o.height)
        let scale = min(w / CGFloat(image.width), h / CGFloat(image.height))
        let dw = CGFloat(image.width) * scale, dh = CGFloat(image.height) * scale
        if dw < w || dh < h {
            ctx.setFillColor(CGColor(gray: 0, alpha: 1))
            ctx.fill(CGRect(x: 0, y: 0, width: w, height: h))
        }
        ctx.interpolationQuality = .medium
        // Mirror: flip x. Upside down: rotate 180° (flip both).
        let flipX = o.mirror != o.rotate180, flipY = o.rotate180
        ctx.translateBy(x: flipX ? w : 0, y: flipY ? h : 0)
        ctx.scaleBy(x: flipX ? -1 : 1, y: flipY ? -1 : 1)
        ctx.draw(image, in: CGRect(x: (w - dw) / 2, y: (h - dh) / 2, width: dw, height: dh))
        return pb
    }
}
