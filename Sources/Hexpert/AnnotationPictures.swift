import AVFoundation
import HexpertCore

/// Takes each note's moment out of the video and marks what was pointed at. The recording never contains Hexpert's own ink.
nonisolated struct AnnotationPictures {
    let video: URL
    let area: CGRect

    @concurrent func draw(_ notes: inout [AnnotationNote], path: [AnnotationNote.Point], in folder: URL) async {
        let asset = AVURLAsset(url: video)
        guard let duration = try? await asset.load(.duration) else { return }
        let generator = AVAssetImageGenerator(asset: asset)
        generator.maximumSize = CGSize(width: 2_560, height: 2_560)
        generator.requestedTimeToleranceBefore = CMTime(value: 1, timescale: 5)
        generator.requestedTimeToleranceAfter = CMTime(value: 1, timescale: 5)
        for index in notes.indices {
            let time = min(CMTime(value: CMTimeValue(notes[index].frameMs), timescale: 1_000), duration)
            let name = "pictures/\(index + 1).jpg"
            guard let frame = try? await generator.image(at: time).image,
                let marked = mark(frame, for: notes[index], path: path)?.cropping(to: pixels(of: notes[index], in: frame)),
                let file = CGImageDestinationCreateWithURL(folder.appending(path: name) as CFURL, "public.jpeg" as CFString, 1, nil)
            else { continue }
            CGImageDestinationAddImage(file, marked, [kCGImageDestinationLossyCompressionQuality: 0.8] as CFDictionary)
            if CGImageDestinationFinalize(file) { notes[index].picture = name }
        }
    }

    private func pixels(of note: AnnotationNote, in image: CGImage) -> CGRect {
        let scale = CGFloat(image.width) / area.width
        return note.view(in: area).offsetBy(dx: -area.minX, dy: -area.minY).applying(CGAffineTransform(scaleX: scale, y: scale))
    }

    private func mark(_ image: CGImage, for note: AnnotationNote, path: [AnnotationNote.Point]) -> CGImage? {
        let size = CGSize(width: image.width, height: image.height)
        guard let context = CGContext(
            data: nil, width: image.width, height: image.height, bitsPerComponent: 8, bytesPerRow: 0,
            space: CGColorSpace(name: CGColorSpace.sRGB) ?? CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)
        else { return nil }
        context.draw(image, in: CGRect(origin: .zero, size: size))
        context.translateBy(x: 0, y: size.height)
        context.scaleBy(x: size.width / area.width, y: -size.height / area.height)
        context.translateBy(x: -area.minX, y: -area.minY)
        context.setStrokeColor(InkPanel.color)
        context.setFillColor(InkPanel.color)
        context.setLineJoin(.round)
        context.setLineCap(.round)
        func line(_ points: [CGPoint], width: CGFloat, alpha: CGFloat = 1) {
            guard points.count > 1 else { return }
            context.setAlpha(alpha)
            context.setLineWidth(width)
            context.addLines(between: points)
            context.strokePath()
            context.setAlpha(1)
        }
        guard note.strokes.isEmpty else {
            for stroke in note.strokes { line(stroke.points.map(\.position), width: 4) }
            return context.makeImage()
        }
        context.setLineWidth(3)
        for frame in ([note.target] + note.others).compactMap({ $0?.frame }) {
            context.addPath(CGPath(roundedRect: frame.insetBy(dx: -4, dy: -4), cornerWidth: 6, cornerHeight: 6, transform: nil))
            context.strokePath()
        }
        line(path.filter { (note.startMs - AnnotationNote.lead...note.endMs).contains($0.atMs) }.map(\.position), width: 2, alpha: 0.6)
        if let point = path.last(where: { $0.atMs <= note.frameMs })?.position {
            context.fillEllipse(in: CGRect(x: point.x - 6, y: point.y - 6, width: 12, height: 12))
        }
        return context.makeImage()
    }
}
