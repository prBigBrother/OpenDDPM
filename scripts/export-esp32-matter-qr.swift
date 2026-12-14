import Foundation
import AppKit
import CoreImage
import Vision

guard CommandLine.arguments.count == 3 else { fatalError("Usage: export-esp32-matter-qr <private-onboarding.json> <output.png>") }
let input = URL(fileURLWithPath: CommandLine.arguments[1])
let output = URL(fileURLWithPath: CommandLine.arguments[2])
let json = try JSONSerialization.jsonObject(with: Data(contentsOf: input)) as! [String: Any]
guard let payload = json["qrCode"] as? String, (payload.hasPrefix("MT:") || payload.hasPrefix("X-HM://")),
      let filter = CIFilter(name: "CIQRCodeGenerator") else { fatalError("Missing actual Apple Home QR payload") }
filter.setValue(Data(payload.utf8), forKey: "inputMessage")
filter.setValue("M", forKey: "inputCorrectionLevel")
let code = filter.outputImage!.transformed(by: CGAffineTransform(scaleX: 12, y: 12))
let bounds = code.extent.insetBy(dx: -48, dy: -48)
let white = CIImage(color: CIColor(red: 1, green: 1, blue: 1)).cropped(to: bounds)
guard let cg = CIContext(options: [.useSoftwareRenderer: true]).createCGImage(code.composited(over: white), from: bounds) else { fatalError("Could not render Apple Home QR with the CPU renderer") }
let png = NSBitmapImageRep(cgImage: cg).representation(using: .png, properties: [:])!
try png.write(to: output, options: .atomic)
try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: output.path)
let decode = VNDetectBarcodesRequest()
decode.symbologies = [.qr]
decode.usesCPUOnly = true
try VNImageRequestHandler(cgImage: cg).perform([decode])
guard decode.results?.contains(where: { $0.payloadStringValue == payload }) == true else { fatalError("Exported QR failed barcode validation") }
print("Apple Home QR exported and independently decoded successfully. Setup code not printed.")
