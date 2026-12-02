import Foundation
import AVFoundation
import Accelerate

enum Video {
    static let width = 640, height = 480
    static let size = width * height * 3 / 2
    static let idle = Data(repeating: 128, count: size)
    static let bars: Data = {
        var frame = idle
        frame.withUnsafeMutableBytes { (ptr: UnsafeMutableRawBufferPointer) in
            guard let p = ptr.baseAddress else { return }
            for y in 0..<height {
                let row = p.advanced(by: y * width)
                memset(row, 44, width / 3)
                memset(row.advanced(by: width / 3), 128, width / 3)
                memset(row.advanced(by: 2 * (width / 3)), 210, width - 2 * (width / 3))
            }
        }
        return frame
    }()
    static func pattern(_ sequence: Int) -> Data {
        var frame = bars
        let left = (sequence * 12) % width
        frame.withUnsafeMutableBytes { (ptr: UnsafeMutableRawBufferPointer) in
            guard let p = ptr.baseAddress else { return }
            for y in (height / 2)..<height {
                let count = min(48, width - left)
                memset(p.advanced(by: y * width + left), 232, count)
                if count < 48 { memset(p.advanced(by: y * width), 232, 48 - count) }
            }
        }
        return frame
    }
}

final class Webcam: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate {
    private let control = DispatchQueue(label: "tart.camera.capture")
    private let delivery = DispatchQueue(label: "tart.camera.samples")
    private let lock = NSLock()
    private var latest: Data?
    private var lastUpdate: TimeInterval = 0
    private var session: AVCaptureSession?
    var report: (String) -> Void = { _ in }

    func frame() -> Data {
        lock.lock(); defer { lock.unlock() }
        guard ProcessInfo.processInfo.systemUptime - lastUpdate < 1, let latest else { return Video.idle }
        return latest
    }

    func start() {
        control.async { [self] in
            guard session == nil else { return }
            let devices = AVCaptureDevice.DiscoverySession(deviceTypes: [.external], mediaType: .video, position: .unspecified).devices
            guard let camera = devices.first(where: {
                $0.modelID.contains("VendorID_10522 ProductID_13161") || $0.localizedName == "Anker PowerConf C200"
            }) else { report("Connect the Anker PowerConf C200 to your Mac."); return }
            do {
                let capture = AVCaptureSession()
                let input = try AVCaptureDeviceInput(device: camera)
                guard capture.canAddInput(input) else { report("macOS could not open the Anker webcam."); return }
                capture.addInput(input)
                if capture.canSetSessionPreset(.vga640x480) { capture.sessionPreset = .vga640x480 }
                let output = AVCaptureVideoDataOutput()
                guard capture.canAddOutput(output) else { report("macOS could not start video output."); return }
                capture.addOutput(output)
                let formats = output.availableVideoPixelFormatTypes
                let nv12 = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
                let pixelFormat = formats.contains(nv12) ? nv12 : kCVPixelFormatType_32BGRA
                guard formats.contains(pixelFormat) else { report("The camera could not supply a supported video format."); return }
                output.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: pixelFormat]
                output.alwaysDiscardsLateVideoFrames = true
                output.setSampleBufferDelegate(self, queue: delivery)
                session = capture
                capture.startRunning()
                if !capture.isRunning { report("The webcam did not start."); stop() }
            } catch { report("Could not open the Anker webcam. " + error.localizedDescription) }
        }
    }

    func stop() {
        control.async { [self] in
            session?.stopRunning()
            session = nil
            delivery.sync {
                lock.lock(); latest = nil; lastUpdate = 0; lock.unlock()
            }
        }
    }

    func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer, from connection: AVCaptureConnection) {
        guard let px = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        guard CVPixelBufferLockBaseAddress(px, .readOnly) == kCVReturnSuccess else { return }
        defer { CVPixelBufferUnlockBaseAddress(px, .readOnly) }
        let w = CVPixelBufferGetWidth(px), h = CVPixelBufferGetHeight(px)
        let cropW = min(w, h * 4 / 3) & ~1, cropH = min(h, w * 3 / 4) & ~1
        guard cropW >= 2, cropH >= 2 else { return }
        let x0 = ((w - cropW) / 2) & ~1, y0 = ((h - cropH) / 2) & ~1
        var bytes = Data(count: Video.size)
        let valid = bytes.withUnsafeMutableBytes { (buf: UnsafeMutableRawBufferPointer) -> Bool in
            guard let dest = buf.baseAddress else { return false }
            let chroma = dest.advanced(by: Video.width * Video.height)
            if CVPixelBufferGetPixelFormatType(px) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange {
                guard let y = CVPixelBufferGetBaseAddressOfPlane(px, 0), let uv = CVPixelBufferGetBaseAddressOfPlane(px, 1) else { return false }
                let sy = CVPixelBufferGetBytesPerRowOfPlane(px, 0), suv = CVPixelBufferGetBytesPerRowOfPlane(px, 1)
                var sourceY = vImage_Buffer(data: y.advanced(by: y0 * sy + x0), height: UInt(cropH), width: UInt(cropW), rowBytes: sy)
                var sourceUV = vImage_Buffer(data: uv.advanced(by: y0 / 2 * suv + x0), height: UInt(cropH/2), width: UInt(cropW/2), rowBytes: suv)
                var outY = vImage_Buffer(data: dest, height: UInt(Video.height), width: UInt(Video.width), rowBytes: Video.width)
                var outUV = vImage_Buffer(data: chroma, height: UInt(Video.height/2), width: UInt(Video.width/2), rowBytes: Video.width)
                return vImageScale_Planar8(&sourceY, &outY, nil, 0) == kvImageNoError &&
                    vImageScale_CbCr8(&sourceUV, &outUV, nil, 0) == kvImageNoError
            }
            guard CVPixelBufferGetPixelFormatType(px) == kCVPixelFormatType_32BGRA, let p = CVPixelBufferGetBaseAddress(px) else { return false }
            let source = p.assumingMemoryBound(to: UInt8.self), row = CVPixelBufferGetBytesPerRow(px)
            let out = dest.assumingMemoryBound(to: UInt8.self), uv = chroma.assumingMemoryBound(to: UInt8.self)
            for j in 0..<Video.height {
                let base = (y0 + j * cropH / Video.height) * row
                for i in 0..<Video.width {
                    let offset = base + (x0 + i * cropW / Video.width) * 4
                    let b = Int(source[offset]), g = Int(source[offset+1]), r = Int(source[offset+2])
                    out[j * Video.width+i] = UInt8(clamping: 16 + ((66*r + 129*g + 25*b + 128) >> 8))
                    if j % 2 == 0 && i % 2 == 0 {
                        let index = j / 2 * Video.width+i
                        uv[index] = UInt8(clamping: 128 + ((-38*r - 74*g + 112*b + 128) >> 8))
                        uv[index+1] = UInt8(clamping: 128 + ((112*r - 94*g - 18*b + 128) >> 8))
                    }
                }
            }
            return true
        }
        if valid {
            lock.lock(); let first = latest == nil; latest = bytes; lastUpdate = ProcessInfo.processInfo.systemUptime; lock.unlock()
            if first { report("Sending live Anker video to Windows.") }
        }
    }
}
