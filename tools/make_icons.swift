// make_icons.swift -- draws the KernAmp icon and writes the files each platform needs (macOS only: CoreGraphics + iconutil):
//   vst/KernAmp/resources/KernAmp.icns   macOS app
//   vst/KernAmp/resources/KernAmp.ico    Windows
//   vst/KernAmp/linux/kernamp.png        Linux launcher, 256 px
// Usage, from the repository root:  swift tools/make_icons.swift [preview.png]
//
// The motif is the panel's own knob: silver cap, eleven LEDs around it, on the panel's green (hue 156, RackPanel.cpp kGreenHue).
// Small sizes are drawn simpler, not scaled down: below 64 px fewer and larger LEDs, no scallops, a thicker pointer.
// Until 2026-12-28 all three were iPlug2's placeholder.
import AppKit

func hsl(_ h: Double, _ s: Double, _ l: Double, _ a: Double = 1) -> CGColor {
  let c = (1 - abs(2 * l - 1)) * s, x = c * (1 - abs((h / 60).truncatingRemainder(dividingBy: 2) - 1)), m = l - c / 2
  let (r, g, b) = h < 60 ? (c, x, 0) : h < 120 ? (x, c, 0) : h < 180 ? (0, c, x) : h < 240 ? (0, x, c) : h < 300 ? (x, 0, c) : (c, 0, x)
  return CGColor(srgbRed: r + m, green: g + m, blue: b + m, alpha: a)
}
let space = CGColorSpace(name: CGColorSpace.sRGB)!
func gradient(_ stops: [(Double, CGColor)]) -> CGGradient {
  CGGradient(colorsSpace: space, colors: stops.map { $0.1 } as CFArray, locations: stops.map { CGFloat($0.0) })!
}

// margin: the empty border as a part of the size (macOS icons keep about 10 %, the others fill the square)
func draw(_ px: Int, margin: Double) -> CGImage {
  let g = CGContext(data: nil, width: px, height: px, bitsPerComponent: 8, bytesPerRow: 0, space: space, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
  let n = Double(px), w = n * (1 - 2 * margin), o = n * margin, c = CGPoint(x: n / 2, y: n / 2)
  let small = px < 64, tiny = px < 28
  func circle(_ at: CGPoint, _ r: Double) -> CGRect { CGRect(x: at.x - r, y: at.y - r, width: 2 * r, height: 2 * r) }

  // plate
  let body = CGRect(x: o, y: o, width: w, height: w)
  let plate = CGPath(roundedRect: body, cornerWidth: w * 0.225, cornerHeight: w * 0.225, transform: nil)
  g.saveGState()
  g.addPath(plate); g.clip()
  g.drawLinearGradient(gradient([(0, hsl(156, 0.46, 0.27)), (0.55, hsl(156, 0.50, 0.17)), (1, hsl(156, 0.55, 0.10))]),
                       start: CGPoint(x: 0, y: o + w), end: CGPoint(x: 0, y: o), options: [])
  if !small {   // a thin lit edge
    g.addPath(plate); g.setStrokeColor(CGColor(gray: 1, alpha: 0.16)); g.setLineWidth(w * 0.012); g.strokePath()
  }
  g.restoreGState()

  // dish the knob sits in
  let dish = w * (tiny ? 0.44 : 0.415)
  g.setFillColor(hsl(156, 0.35, 0.045)); g.fillEllipse(in: circle(c, dish))

  // LEDs, -135 ... +135 degrees like the panel's knobs; the pointer stands at the last lit one
  let count = tiny ? 7 : small ? 9 : 11, lit = tiny ? 5 : small ? 6 : 8
  let ring = w * (tiny ? 0.36 : 0.345), led = w * (tiny ? 0.062 : small ? 0.044 : 0.030)
  func angle(_ i: Int) -> Double { (225 - 270 * Double(i) / Double(count - 1)) * .pi / 180 }
  for i in 0..<count {
    let p = CGPoint(x: c.x + ring * cos(angle(i)), y: c.y + ring * sin(angle(i)))
    if i < lit {
      if !tiny {
        g.drawRadialGradient(gradient([(0, hsl(152, 0.95, 0.55, 0.60)), (1, hsl(152, 0.95, 0.55, 0))]), startCenter: p, startRadius: 0,
                             endCenter: p, endRadius: led * 2.6, options: [])
      }
      g.setFillColor(hsl(152, 0.88, tiny ? 0.60 : 0.66)); g.fillEllipse(in: circle(p, led))
    } else {
      g.setFillColor(hsl(156, 0.12, 0.30)); g.fillEllipse(in: circle(p, led * 0.85))
    }
  }

  // cap
  let r = w * (tiny ? 0.24 : small ? 0.255 : 0.262)
  let cap = CGMutablePath()
  if small { cap.addEllipse(in: circle(c, r)) } else {
    let steps = 720   // scalloped edge: 14 shallow waves
    for i in 0...steps {
      let a = 2 * Double.pi * Double(i) / Double(steps), q = r * (1 - 0.022 * (1 - cos(14 * a)) / 2 * 1.6)
      let p = CGPoint(x: c.x + q * cos(a), y: c.y + q * sin(a)); i == 0 ? cap.move(to: p) : cap.addLine(to: p)
    }
    cap.closeSubpath()
  }
  g.saveGState()
  if !small { g.setShadow(offset: CGSize(width: 0, height: -w * 0.014), blur: w * 0.035, color: CGColor(gray: 0, alpha: 0.8)) }
  g.addPath(cap); g.setFillColor(CGColor(gray: 0.7, alpha: 1)); g.fillPath()
  g.restoreGState()
  g.saveGState(); g.addPath(cap); g.clip()
  g.drawLinearGradient(gradient([(0, CGColor(gray: 0.98, alpha: 1)), (1, CGColor(gray: 0.56, alpha: 1))]),
                       start: CGPoint(x: c.x - r * 0.4, y: c.y + r), end: CGPoint(x: c.x + r * 0.4, y: c.y - r), options: [])
  g.restoreGState()
  if !small {   // the flat top, lit the other way round: a shallow dish
    let f = r * 0.80
    g.saveGState(); g.addEllipse(in: circle(c, f)); g.clip()
    g.drawLinearGradient(gradient([(0, CGColor(gray: 0.74, alpha: 1)), (1, CGColor(gray: 0.91, alpha: 1))]),
                         start: CGPoint(x: c.x - f * 0.4, y: c.y + f), end: CGPoint(x: c.x + f * 0.4, y: c.y - f), options: [])
    g.restoreGState()
  }
  // pointer
  let a = angle(lit - 1), from = r * (tiny ? 0.05 : 0.28), to = r * (small ? 0.92 : 0.90)
  g.setStrokeColor(hsl(156, 0.50, 0.12)); g.setLineCap(.round); g.setLineWidth(w * (tiny ? 0.085 : small ? 0.060 : 0.044))
  g.move(to: CGPoint(x: c.x + from * cos(a), y: c.y + from * sin(a))); g.addLine(to: CGPoint(x: c.x + to * cos(a), y: c.y + to * sin(a))); g.strokePath()
  return g.makeImage()!
}

func png(_ i: CGImage) -> Data { NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:])! }
func write(_ d: Data, _ path: String) { try! d.write(to: URL(fileURLWithPath: path)); print("\(path)  \(d.count) bytes") }

let res = "vst/KernAmp/resources/"
guard FileManager.default.fileExists(atPath: res + "main.rc") else { print("run it from the repository root"); exit(1) }

// macOS
let set = NSTemporaryDirectory() + "KernAmp-\(getpid()).iconset"
try! FileManager.default.createDirectory(atPath: set, withIntermediateDirectories: true)
for s in [16, 32, 128, 256, 512] {
  try! png(draw(s, margin: s < 64 ? 0.03 : 0.09)).write(to: URL(fileURLWithPath: "\(set)/icon_\(s)x\(s).png"))
  try! png(draw(2 * s, margin: 2 * s < 64 ? 0.03 : 0.09)).write(to: URL(fileURLWithPath: "\(set)/icon_\(s)x\(s)@2x.png"))
}
let tool = Process(); tool.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil"); tool.arguments = ["-c", "icns", set, "-o", res + "KernAmp.icns"]
try! tool.run(); tool.waitUntilExit(); try! FileManager.default.removeItem(atPath: set)
guard tool.terminationStatus == 0 else { print("iconutil failed"); exit(1) }
print(res + "KernAmp.icns")

// Windows: an ICO of PNG images (Vista and newer)
let sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256], images = sizes.map { png(draw($0, margin: 0.02)) }
var ico = Data(); func le(_ v: Int, _ bytes: Int) { for b in 0..<bytes { ico.append(UInt8((v >> (8 * b)) & 255)) } }
le(0, 2); le(1, 2); le(sizes.count, 2); var at = 6 + 16 * sizes.count
for (s, d) in zip(sizes, images) { le(s & 255, 1); le(s & 255, 1); le(0, 2); le(1, 2); le(32, 2); le(d.count, 4); le(at, 4); at += d.count }
images.forEach { ico.append($0) }
write(ico, res + "KernAmp.ico")

write(png(draw(256, margin: 0.02)), "vst/KernAmp/linux/kernamp.png")

if CommandLine.arguments.count > 1 {   // all sizes on a light and a dark ground
  let g = CGContext(data: nil, width: 1240, height: 1100, bitsPerComponent: 8, bytesPerRow: 0, space: space, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
  for (k, gray) in [0.93, 0.13].enumerated() {
    let y = CGFloat(550 * (1 - k)); g.setFillColor(CGColor(gray: gray, alpha: 1)); g.fill(CGRect(x: 0, y: y, width: 1240, height: 550))
    g.draw(draw(512, margin: 0.09), in: CGRect(x: 20, y: y + 20, width: 512, height: 512))
    var x = CGFloat(560); for s in [256, 128, 64] { g.draw(draw(s, margin: 0.02), in: CGRect(x: x, y: y + 260, width: CGFloat(s), height: CGFloat(s))); x += CGFloat(s) + 24 }
    x = 560; g.interpolationQuality = .none; for s in [48, 32, 24, 16] { g.draw(draw(s, margin: 0.02), in: CGRect(x: x, y: y + 40, width: CGFloat(s) * 3, height: CGFloat(s) * 3)); x += CGFloat(s) * 3 + 24 }
    x = 960; for s in [48, 32, 24, 16] { g.draw(draw(s, margin: 0.02), in: CGRect(x: x, y: y + 200, width: CGFloat(s), height: CGFloat(s))); x += CGFloat(s) + 20 }
  }
  write(png(g.makeImage()!), CommandLine.arguments[1])
}
