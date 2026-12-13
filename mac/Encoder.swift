import CoreGraphics
import Foundation
import ImageIO

// Retire les segments inutiles (EXIF, profil ICC...) pour gagner des octets
private func stripped(_ d: [UInt8]) -> [UInt8] {
    guard d.count > 4, d[0] == 0xFF, d[1] == 0xD8 else { return d }
    var out: [UInt8] = [0xFF, 0xD8]
    var i = 2
    while i + 4 <= d.count, d[i] == 0xFF {
        let marker = d[i + 1]
        if marker == 0xDA { break }
        let len = Int(d[i + 2]) << 8 | Int(d[i + 3])
        if i + 2 + len > d.count { return d }
        if !(0xE0...0xEF).contains(marker) && marker != 0xFE { out += d[i..<(i + 2 + len)] }
        i += 2 + len
    }
    out += d[i...]
    return out
}

func encodeJPEG(_ pixels: [UInt8], width: Int, height: Int, quality: Int) -> [UInt8]? {
    guard let provider = CGDataProvider(data: Data(pixels) as CFData),
          let image = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4,
            space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue
                                               | CGBitmapInfo.byteOrder32Little.rawValue),
            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)
    else { return nil }
    let data = NSMutableData()
    guard let dest = CGImageDestinationCreateWithData(data, "public.jpeg" as CFString, 1, nil) else { return nil }
    CGImageDestinationAddImage(dest, image,
        [kCGImageDestinationLossyCompressionQuality: Double(quality) / 100] as CFDictionary)
    guard CGImageDestinationFinalize(dest) else { return nil }
    return stripped([UInt8](data as Data))
}
