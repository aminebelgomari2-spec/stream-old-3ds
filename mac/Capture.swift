import CoreMedia
import Foundation
import ScreenCaptureKit

// Image BGRA en memoire, taille multiple libre
struct Picture {
    var width: Int
    var height: Int
    var pixels: [UInt8]
    init(width: Int, height: Int) {
        self.width = width
        self.height = height
        pixels = [UInt8](repeating: 0, count: width * height * 4)
    }
}

final class ScreenCapture: NSObject, SCStreamOutput, SCStreamDelegate {
    private var stream: SCStream?
    private let queue: DispatchQueue
    private let onFrame: (Picture) -> Void

    init(queue: DispatchQueue, onFrame: @escaping (Picture) -> Void) {
        self.queue = queue
        self.onFrame = onFrame
    }

    private func configuration(_ width: Int, _ height: Int) -> SCStreamConfiguration {
        let c = SCStreamConfiguration()
        c.width = width
        c.height = height
        c.minimumFrameInterval = CMTime(value: 1, timescale: 60)
        c.queueDepth = 3                    // file la plus courte possible
        c.pixelFormat = kCVPixelFormatType_32BGRA
        c.colorSpaceName = CGColorSpace.sRGB
        c.showsCursor = true
        return c
    }

    static func displayAspect() -> Double {
        let b = CGDisplayBounds(CGMainDisplayID())
        return b.height > 0 ? Double(b.width / b.height) : 1.6
    }

    func start(width: Int, height: Int) async throws {
        let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
        guard let display = content.displays.first(where: { $0.displayID == CGMainDisplayID() })
                ?? content.displays.first else {
            throw NSError(domain: "Stream3DS", code: 1, userInfo: [NSLocalizedDescriptionKey: "aucun ecran"])
        }
        let filter = SCContentFilter(display: display, excludingWindows: [])
        let s = SCStream(filter: filter, configuration: configuration(width, height), delegate: self)
        try s.addStreamOutput(self, type: .screen, sampleHandlerQueue: queue)
        try await s.startCapture()
        stream = s
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen,
              let info = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false)
                as? [[SCStreamFrameInfo: Any]],
              let raw = info.first?[.status] as? Int,
              SCFrameStatus(rawValue: raw) == .complete,
              let buffer = sample.imageBuffer else { return }
        CVPixelBufferLockBaseAddress(buffer, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(buffer, .readOnly) }
        guard let base = CVPixelBufferGetBaseAddress(buffer) else { return }
        let w = CVPixelBufferGetWidth(buffer), h = CVPixelBufferGetHeight(buffer)
        let stride = CVPixelBufferGetBytesPerRow(buffer)
        var p = Picture(width: w, height: h)
        p.pixels.withUnsafeMutableBytes { out in
            for y in 0..<h { memcpy(out.baseAddress! + y * w * 4, base + y * stride, w * 4) }
        }
        onFrame(p)
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        print("La capture s'est arretee : \(error.localizedDescription). Relance le serveur.")
        exit(1)
    }
}
