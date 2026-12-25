// Prints what macOS reads in each picture, one line each.
import CoreImage
import Foundation

let detector = CIDetector(
    ofType: CIDetectorTypeQRCode, context: nil,
    options: [CIDetectorAccuracy: CIDetectorAccuracyHigh])!
for path in CommandLine.arguments.dropFirst() {
    let image = CIImage(contentsOf: URL(fileURLWithPath: path))!
    let codes = detector.features(in: image) as! [CIQRCodeFeature]
    print(codes.map { $0.messageString ?? "" }.joined(separator: " | "))
}
