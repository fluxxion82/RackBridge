import AppKit
import SwiftUI

// Offscreen layout harness for the editor pages (M4, Task 14): renders each page at the plug-in's default (520 x 420)
// and minimum (420 x 320) sizes, and tall, to PNGs in the output directory, from the golden snapshot fixtures. Needs
// AppKit and a window server: run by hand (tests/layout/run_layout.sh), not by check.sh. Look at every PNG: clipped
// text, a row wider than the page, a control off the edge.
// Usage: layout <output dir> <fixtures dir>
@MainActor
func render<V: View>(_ view: V, _ path: String, size: CGSize) {
  let host = NSHostingView(rootView: view.frame(width: size.width, height: size.height))
  host.frame = NSRect(origin: .zero, size: size)
  let win = NSWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
  win.contentView = host
  win.appearance = NSAppearance(named: .darkAqua)
  host.layoutSubtreeIfNeeded()
  RunLoop.main.run(until: Date().addingTimeInterval(0.4))
  let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
  host.cacheDisplay(in: host.bounds, to: rep)
  try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path))
}

let out = CommandLine.arguments[1]
let fixtures = CommandLine.arguments[2]
_ = NSApplication.shared
NSApp.setActivationPolicy(.prohibited)

func load(_ name: String) -> Snapshot { try! Snapshot.decode(Data(contentsOf: URL(fileURLWithPath: "\(fixtures)/\(name).json"))) }

MainActor.assumeIsolated {
  var voice = load("snapshot-running")
  voice.instance.role = "voice"
  voice.instance.voice.voices = 2
  var cv = voice
  cv.instance.role = "cv"
  cv.instance.cv.routes += [RouteSettings(id: 11, source: "es8.in2", dest: "cvLevel", index: 1, mode: "calibrated",
                                          quantize: false, on: true, amount: -1.5, offset: -100, slewMs: 2500)]
  var mixer = voice
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputs = [2, 6, 7]
  mixer.instance.mixer.routes += [RouteSettings(id: 12, source: "es8.in3", dest: "mixer", index: 6, mode: "calibrated",
                                                quantize: false, on: true, amount: 2, offset: -10, slewMs: 10000)]
  mixer.portErrors["mix7"] = "ES-5 data"
  let denied = load("snapshot-routes")
  // M4 fixes (R21): the Calibrate page with no panel open shows "Calibrate a voice" (one row per active voice).
  var entries = voice
  entries.calibration.voice = nil
  let pages: [(String, Snapshot, Int)] = [("voice", voice, 0), ("cv", cv, 0), ("mixer", mixer, 0), ("device", voice, 1),
                                          ("device-denied", denied, 1), ("calibrate", voice, 2), ("calibrate-refused", denied, 2),
                                          ("calibrate-entries", entries, 2)]
  for (name, snap, kind) in pages {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    for (w, h, tag) in [(520.0, 420.0, "520"), (420.0, 320.0, "420"), (520.0, 2400.0, "tall520"), (420.0, 2400.0, "tall420")] {
      let size = CGSize(width: w, height: h)
      switch kind {
      case 1: render(SettingsView().environmentObject(st), "\(out)/\(name)-\(tag).png", size: size)
      case 2: render(CalibrateView().environmentObject(st), "\(out)/\(name)-\(tag).png", size: size)
      default:
        if tag.hasPrefix("tall") {
          let v: AnyView = snap.instance.role == "voice" ? AnyView(VoiceView(page: .constant(.role))) :
            snap.instance.role == "cv" ? AnyView(CvView()) : AnyView(MixerView())
          render(v.environmentObject(st), "\(out)/\(name)-\(tag).png", size: size)
        } else {
          render(RackBridgeRootView(state: st), "\(out)/\(name)-\(tag).png", size: size)
        }
      }
    }
  }
}
print("rendered")
