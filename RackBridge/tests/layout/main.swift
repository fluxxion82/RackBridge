import AppKit
import Combine
import ObjectiveC
import SwiftUI

// Offscreen layout harness for the editor pages (M4, Task 14): renders each page at the plug-in's default (M6: 600 x 560)
// and minimum (420 x 320) sizes, and tall (2400 pt: the whole page; M6: 600 and 420 wide), to PNGs in the output directory, from the golden
// snapshot fixtures. M5: the dense Voice page (four modulator rows, eight routes; snapshot-modulators) and the CV and
// Mixer pages with every trigger's fields. M6 Phase C: the collapsed rows, and each kind of row open (`-lfo1`, `-env1`
// …: the page with that row expanded, as a click on its line does). Needs
// AppKit and a window server: run by hand (tests/layout/run_layout.sh), not by check.sh. Look at every PNG: clipped
// text, a row wider than the page, a control off the edge. M4 fixes, Task 3: after the pages, an interaction check of
// a jack's output trim (`trimInteraction`; phase C: on the jack's page); it prints `FAIL: <what>` and the harness exits
// non-zero.
// Usage: layout <output dir> <fixtures dir>
//
// Fix H round 2 (review M2, Codex gate H1): this harness runs on the owner's machine and must take no focus. Every window
// it makes is an `OffscreenPanel` / `OffscreenWindow`: never key, never main; `makeKey` and `makeKeyAndOrderFront` are
// counted (`keyRequests`), not performed. Key events go to a panel through `panel.sendEvent` (the first responder gets
// them in a window that is not key). After every section `sectionDone` checks that no window of this app is key, that
// the app is not active and not frontmost. Code that asks for the key window is checked through the count.

/// The editor code's requests for a key window, counted by the harness's windows instead of performed.
nonisolated(unsafe) var keyRequests = 0

/// A titled panel AppKit leaves where it is put (a titled window ordered in is otherwise moved onto a screen), which
/// never becomes key or main.
class OffscreenPanel: NSPanel {
  override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect { frameRect }
  override var canBecomeKey: Bool { false }
  override var canBecomeMain: Bool { false }
  override func makeKey() { keyRequests += 1 }
  override func makeKeyAndOrderFront(_ sender: Any?) {
    keyRequests += 1
    orderFrontRegardless()
  }
  override func makeMain() {}
}

/// A panel the editor code takes for the key window (it then skips `makeKey`), for the checks that need that path; it
/// is no more key than any other `OffscreenPanel`.
final class SeeminglyKeyPanel: OffscreenPanel {
  override var isKeyWindow: Bool { true }
}

/// The bitmap renders' window: never ordered in, never key or main.
final class OffscreenWindow: NSWindow {
  override var canBecomeKey: Bool { false }
  override var canBecomeMain: Bool { false }
  override func makeKey() { keyRequests += 1 }
  override func makeKeyAndOrderFront(_ sender: Any?) { keyRequests += 1 }
  override func makeMain() {}
}

/// H7, H8: the inert panels of the later sections are the same panels.
typealias InertPanel = OffscreenPanel
@MainActor
func render<V: View>(_ view: V, _ path: String, size: CGSize) {
  autoreleasepool { renderPage(view, path, size: size) }   // each page's views go now (AttributeGraph's table is finite)
}

@MainActor
private func renderPage<V: View>(_ view: V, _ path: String, size: CGSize) {
  let host = NSHostingView(rootView: view.frame(width: size.width, height: size.height))
  host.frame = NSRect(origin: .zero, size: size)
  let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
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
/// Hardware page 0.2.1: `--render-only` runs the PNG renders and the render-only checks (the Hardware page's widths,
/// the info text's Escape), then stops: no section that orders a panel in (off screen) or sends it events. For a
/// run while Ableton Live is open and in use.
let renderOnly = CommandLine.arguments.dropFirst(3).contains("--render-only")
_ = NSApplication.shared
NSApp.setActivationPolicy(.prohibited)

func load(_ name: String) -> Snapshot { try! Snapshot.decode(Data(contentsOf: URL(fileURLWithPath: "\(fixtures)/\(name).json"))) }

/// M7 Task 17b: topology A's pages by module and port (snapshot-studio-a: the ES-8 on USB with the ES-3 and the ES-5, a
/// MOTU on dev2): a Mixer with slots holding ES-3 and ES-8 outputs, a Voice whose table was measured at other volts than
/// its port's (the "recalibrate" line), a jack's page (ES-3 out 2, held by this instance), the MOTU's 8.5 V output as the
/// instance's interface, the overview by interface and module (phase C; kinds 2 and 3: `rackPage`).
func studioAPages() -> [(String, Snapshot, Int)] {
  let a = load("snapshot-studio-a")
  var mixer = a
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputPorts = ["es3.out3", nil, "es8.out4", nil, nil, nil, nil, nil]
  mixer.instance.mixer.routes = [RouteSettings(id: 21, source: "es8.in2", dest: "mixer", index: 1, on: true, amount: 1),
                                 RouteSettings(id: 22, source: "lfo1", dest: "mixer", index: 3, on: true, amount: 0.5)]
  var voice = a
  voice.instance.role = "voice"
  voice.instance.voice.voices = 1
  voice.instance.voice.slots[0] = VoiceSlot(pitchPort: "es3.out4", gatePort: "es5.gate2", table: "VCO-6", tableOutput: "es3.out4",
                                            tableVoltsFs: 8.5)
  var voiceElsewhere = voice   // the table made on ES-8 out 1, the voice now on ES-3 out 4: the table-output note
  voiceElsewhere.instance.voice.slots[0].tableOutput = "es8.out1"
  voiceElsewhere.instance.voice.slots[0].tableVoltsFs = 0
  var calibrate = voice
  calibrate.calibration.voice = nil
  var motu = calibrate
  motu.instanceDevice = "dev2"
  return [("mixer-slots-a", mixer, 0), ("voice-table-volts-a", voice, 0), ("voice-table-output-a", voiceElsewhere, 0), ("jack-a", calibrate, 2),
          ("jack-motu", motu, 2), ("overview-a", a, 3), ("overview-one-interface", load("snapshot-running"), 3)]
}

/// T17b-1, T17b-4, T18-8: topology A grown to a full chain with the longest labels: a generic interface on the instance's
/// device with 12 outputs and 12 inputs labelled with 24 code points ("MOTU UltraLite-mk5 Rack1", the label limit), six
/// ESX-8CV, and a 34-character CoreAudio name for the device (CoreAudio names have no limit).
func longChain() -> Snapshot {
  var s = load("snapshot-studio-a")
  let long = "MOTU UltraLite-mk5 Rack1"
  s.studio.devices[0].name = "Expert Sleepers ES-8 USB Audio Dev"
  for n in 1...12 {
    s.studio.ports.append(StudioPort(name: "generic-2.out\(n)", label: "\(long) out \(n)", kind: "level", module: "generic-2",
                                     device: s.instanceDevice, channel: 20 + n, voltsFs: 8.5))
  }
  for n in 1...12 {
    s.studio.ports.append(StudioPort(name: "generic-2.in\(n)", label: "\(long) in \(n)", kind: "input", module: "generic-2",
                                     device: s.instanceDevice, channel: 4 + n, voltsFs: 10))
    s.inputs.ports.append(InputPortStatus(name: "generic-2.in\(n)", label: "\(long) in \(n)", channel: 4 + n))
  }
  for m in 1...6 {
    let id = m == 1 ? "esx8cv" : "esx8cv-\(m)"
    for n in 1...8 {
      s.studio.ports.append(StudioPort(name: "\(id).out\(n)", label: "ESX-8CV out \(n)", kind: "cv12", module: id,
                                       device: s.instanceDevice, channel: 0))
    }
  }
  return s
}

/// The editor pages on `longChain()`: an Input envelope on the 24-code-point input (and a route from it), a Mixer whose
/// slots hold the generic's and an ESX-8CV's outputs, the generic's 24-code-point output and input on their jack pages,
/// the overview, a Voice pitch on the generic and a gate on an ESX-8CV (slow). (name, snapshot, kind as the render
/// list's, open row)
func longChainPages() -> [(String, Snapshot, Int, String?)] {
  let a = longChain()
  var cv = a
  cv.instance.role = "cv"
  cv.instance.cv.mod.env[0].trigger = "input"
  cv.instance.cv.mod.env[0].inputPort = "generic-2.in12"
  cv.instance.cv.routes = [RouteSettings(id: 11, source: "generic-2.in12", dest: "cvLevel", index: 1, on: true, amount: 1)]
  var mixer = a
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputPorts = ["generic-2.out12", "esx8cv-6.out8", nil, nil, nil, nil, nil, nil]
  mixer.instance.mixer.routes = [RouteSettings(id: 21, source: "generic-2.in12", dest: "mixer", index: 1, on: true, amount: 1)]
  var cal = a
  cal.instance.role = "voice"
  cal.calibration.voice = nil
  cal.inputs.on = true
  cal.inputs.enabled = true
  var voice = a
  voice.instance.role = "voice"
  voice.instance.voice.voices = 1
  voice.instance.voice.slots[0].pitchPort = "generic-2.out12"
  voice.instance.voice.slots[0].gatePort = "esx8cv-6.out8"
  return [("cv-long-env1", cv, 0, "env1"), ("mixer-long", mixer, 0, nil), ("jack-long", cal, 2, nil),
          ("jack-long-in", cal, 2, nil), ("overview-long", a, 3, nil), ("voice-long", voice, 0, nil)]
}

/// Phase C: topology A with a 16-output interface on the ES-8's device (two rows of eight on the overview).
func sixteenOutputs() -> Snapshot {
  var s = load("snapshot-studio-a")
  for n in 1...16 {
    s.studio.ports.append(StudioPort(name: "generic-2.out\(n)", label: "Interface 2 out \(n)", kind: "level", module: "generic-2",
                                     device: s.instanceDevice, channel: 16 + n, voltsFs: 10))
  }
  return s
}

/// Phase C: snapshot-running as a Voice with an input trim measuring ES-8 in 1 against ES-8 out 2 (held as the
/// reference by this instance, 7 "Clock A"), no test level.
func trimRunning() -> Snapshot {
  var s = load("snapshot-running")
  s.instance.role = "voice"
  s.test = nil
  s.trim = TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .measuring, step: 3, of: 7, volts: 2)
  s.studio.ports[1].owner = PortOwner(instanceId: 7, label: "Clock A", role: "calibrate", signal: "reference")
  return s
}

/// Phase C: topology A with the inputs switched off (the Device page switch off).
func inputsSwitchedOff() -> Snapshot {
  var s = load("snapshot-studio-a")
  s.inputs.allowed = false
  return s
}

/// Phase C: the port each jack page of the render lists shows (kind 2), by page name.
let jackPagePorts: [String: String] = [
  "jack": "es8.out3", "jack-refused": "es8.out3", "jack-a": "es3.out2", "jack-motu": "generic.out1",
  "jack-long": "generic-2.out12", "jack-long-in": "generic-2.in12",
]

/// The render lists' kind 2 (a jack's page, `jackPagePorts`) and kind 3 (the rack overview), alone.
@MainActor func rackPage(_ kind: Int, _ name: String) -> AnyView {
  kind == 2 ? AnyView(JackDetailView(port: jackPagePorts[name] ?? "")) : AnyView(RackOverviewView())
}

/// T16-1: the Live lines in every state (phase D: on Audio and timing and on Diagnostics, kind 1): foreign and held after
/// a dropout (the fixture: a residual, a notice, the counters); foreign after the tap failed (Live's error, two residuals,
/// the long buffer notice, a long CoreAudio name for Live's device); on Live's own device with the buffer notice; a
/// refused studio (stopped).
func devicePages() -> [(String, Snapshot)] {
  let foreign = load("snapshot-foreign")
  var failed = foreign
  failed.bridge.liveDevice = "Focusrite Clarett+ 8Pre Thunderbolt Aggregate"
  failed.bridge.liveRate = 0
  failed.bridge.liveError = "Live's device 'Focusrite Clarett+ 8Pre Thunderbolt Aggregate': device lost; timing stopped"
  failed.bridge.residuals = ["ES-3: +0.4 ms against ES-8", "MOTU UltraLite-mk5 Rack1: -12.3 ms against ES-8"]
  failed.bridge.deviceNotices = ["deviceBufferFrames.dev1 is not applied: 'Focusrite Clarett+ 8Pre Thunderbolt Aggregate' is Live's device, whose buffer Live sets"]
  failed.timeline.reason = "no record"
  failed.timeline.lossesBy = TimelineStatus.LossesBy(noRecord: 1234, newTimeline: 5, rewind: 6, stale: 78901, dropout: 2, mismatch: 3)
  failed.timeline.lastLoss = "mismatch"
  failed.timeline.losses = 80151
  failed.bridge.cuts = 12345
  failed.bridge.cutFenced = 678901
  var same = load("snapshot-running")
  same.bridge.deviceNotices = ["deviceBufferFrames.dev1 is not applied: 'Clarett 8Pre' is Live's device, whose buffer Live sets"]
  return [("audio-foreign", foreign), ("audio-foreign-tap-failed", failed), ("audio-same-notice", same),
          ("audio-refused", load("snapshot-studio-refused"))]
}

/// M7 Task 18: the Hardware page's states (name, snapshot, what the editor did): topology A with the MOTU offline and an
/// edit whose check came back refused; the ES-8's fields open with the ES-3's removal awaiting its confirmation; an NTX-8CV
/// and a generic interface (the unverified lines, the notes, the cabling warning) with the generic form open; the ES-8
/// chosen over USB while it is not connected (v9.12); M6's map on a plain ES-8 with the repair offer (v9.12, Step 2b); a
/// refused config.json with the recovery offer; one the typed draft cannot take, shown as written (gate F #7).
@MainActor func hardwarePages() -> [(String, Snapshot, (RackBridgeState) -> Void)] {
  let a = load("snapshot-studio-a")
  var checked = a
  checked.studio.check = StudioCheck(serial: 1, error: "ES-3 2 out 1 is mapped to device output 17, but the device has 16 outputs")
  let addEs3: (RackBridgeState) -> Void = { st in st.setHardwareView { p in p.edit { $0.addBase("es3", device: "dev1") }; _ = p.nextCheck() } }
  let editEs8: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.editing = "es8"; $0.removing = "es3" } }
  var ntx = a
  var n = HardwareDraft()
  n.devices = [DraftDevice(id: "dev1", uid: "NTX-UID", name: "NTX-8CV"), DraftDevice(id: "dev2", uid: "MOTU-UID", name: "UltraLite-mk5")]
  n.liveDevice = DraftLiveDevice(uid: "CL-UID", name: "Clarett 8Pre", channel: 1)
  n.addBase("ntx8cv", device: "dev1")
  _ = n.addGeneric(device: "dev2", outs: 2, ins: 1, outVolts: 8.5, inVolts: 10)
  n.modules[1].label = "MOTU UltraLite"
  ntx.studio.json = n.json()
  ntx.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "NTX-UID", name: "NTX-8CV", status: "running"),
                        StudioDeviceStatus(id: "dev2", uid: "MOTU-UID", name: "UltraLite-mk5", status: "offline")]
  ntx.devices = [DetectedDeviceStatus(uid: "NTX-UID", name: "NTX-8CV", outputs: 8, inputs: 0, rate: 48000),
                 DetectedDeviceStatus(uid: "CL-UID", name: "Clarett 8Pre", outputs: 26, inputs: 20, rate: 48000)]
  let genericForm: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.openGeneric(device: "dev2", module: "generic"); $0.editing = "ntx8cv" } }
  var usb = a
  var u = HardwareDraft()
  u.devices = [DraftDevice(id: "dev1", uid: "", name: "ES-8")]
  u.liveDevice = DraftLiveDevice(uid: "CL-UID", name: "Clarett 8Pre", channel: 1)
  u.addBase("es8", device: "dev1")
  u.addExpander("es5", host: "es8")
  u.addBase("es3", device: "dev1")
  usb.studio.json = u.json()
  usb.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "", name: "ES-8", status: "offline")]
  usb.devices = [DetectedDeviceStatus(uid: "CL-UID", name: "Clarett 8Pre", outputs: 26, inputs: 20, rate: 48000)]
  usb.bridge.error = "device 'ES-8' not found"
  var m6 = a
  var m = HardwareDraft()
  m.devices = [DraftDevice(id: "dev1", uid: "", name: "ES-8")]
  m.liveDevice = DraftLiveDevice(uid: "", name: "ES-8", channel: 1)
  m.modules = [DraftModule(id: "es8", type: "es8", label: "ES-8", device: "dev1", link: "usb", outs: Array(11...18), ins: Array(13...16)),
               DraftModule(id: "es5", type: "es5", label: "ES-5", host: "es8", pair: 4)]
  m6.studio.json = m.json()
  m6.devices = [DetectedDeviceStatus(uid: "ES8-UID", name: "ES-8", outputs: 16, inputs: 12, rate: 48000),
                DetectedDeviceStatus(uid: "CL-UID", name: "Clarett 8Pre", outputs: 26, inputs: 20, rate: 48000)]
  let m6Error = "config: ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's ADAT ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels"
  m6.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "", name: "ES-8", status: "error", error: m6Error)]
  m6.bridge.error = m6Error
  var refused = a
  refused.studio.refused = "modules[3]: unknown type 'esx8md'"
  // Gate F #7: a refused studio the typed draft cannot take (a wrong-typed channel): shown as written, one long line.
  var unreadable = refused
  unreadable.studio.refused = "modules[0].outs[1]: not a channel"
  unreadable.studio.json = #"{"devices":[{"id":"dev1","uid":"AppleUSBAudioEngine:Expert Sleepers Ltd.:ES-8:14200000:1,2","name":"ES-8"}],"liveDevice":{"name":"Clarett 8Pre","channel":1},"modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,"two",3,4,5,6,7,8],"ins":[1,2,3,4]},{"id":"es5","type":"es5","label":"ES-5","host":"es8","pair":4}]}"#
  // T18-8: the full chain (ES-8 + ES-3, an ES-5 on each, six expanders on depth-2 rows, an NTX-8CV on a second device)
  // with 24-code-point labels and a 34-character device name, an expander's fields open.
  var chain = a
  var c = HardwareDraft()
  c.devices = [DraftDevice(id: "dev1", uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev"),
               DraftDevice(id: "dev2", uid: "NTX-UID", name: "NTX-8CV")]
  c.liveDevice = DraftLiveDevice(uid: "CL-UID", name: "Clarett 8Pre", channel: 1)
  c.addBase("es8", device: "dev1")
  c.addBase("es3", device: "dev1")
  c.addExpander("es5", host: "es8")
  c.addExpander("es5", host: "es3")
  for t in ["esx8cv", "esx8gt", "esx8cv", "esx8gt", "esx8cv"] { c.addExpander(t, host: "es5") }
  c.addExpander("esx8cv", host: "es5-2")
  c.addBase("ntx8cv", device: "dev2")
  for (i, m) in c.modules.enumerated() {   // 24 code points each, unique
    c.modules[i].label = String((m.label + " Eurorack Case Row " + String(repeating: "X", count: 24)).prefix(24))
  }
  chain.studio.json = c.json()
  chain.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev", status: "running"),
                          StudioDeviceStatus(id: "dev2", uid: "NTX-UID", name: "NTX-8CV", status: "offline")]
  chain.devices = [DetectedDeviceStatus(uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev", outputs: 16, inputs: 12, rate: 48000),
                   DetectedDeviceStatus(uid: "CL-UID", name: "Clarett 8Pre", outputs: 26, inputs: 20, rate: 48000)]
  let editEsx: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.editing = "esx8cv-3"; $0.removing = "es5-2" } }
  // T18-1: a started draft whose studio another instance changed meanwhile (the warning and Continue with my changes).
  let moved: (RackBridgeState) -> Void = { st in
    st.setHardwareView { $0.edit { $0.liveDevice = DraftLiveDevice() } }
    var other = a
    var d = HardwareDraft.decode(a.studio.json)
    d.remove("es3")
    other.studio.json = d.json()
    st.applySnapshot(try! JSONEncoder().encode(other))
  }
  // T18-3, T18-4: the buffer notice under its device, and the device replaced (the "start afresh" line).
  var notice = a
  notice.bridge.deviceNotices = ["deviceBufferFrames.dev1 is not applied: 'Expert Sleepers ES-8 USB Audio Dev' is Live's device, whose buffer Live sets"]
  let replaced: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.edit { $0.replaceDevice("dev1", uid: "CL-UID", name: "Clarett 8Pre") } } }
  // Hardware page 0.2.1 (step 6): no interface record (the connected interfaces with Add, the suggestions, "add an
  // interface here"), and the same with the generic form open on a new interface.
  var empty = a
  empty.studio.json = HardwareDraft().json()
  empty.studio.devices = []
  empty.config.deviceTrimMs = [:]
  empty.config.deviceBufferFrames = [:]
  empty.devices = [DetectedDeviceStatus(uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev", outputs: 16, inputs: 12, rate: 48000),
                   DetectedDeviceStatus(uid: "CL-UID", name: "Clarett 8Pre", outputs: 26, inputs: 20, rate: 48000),
                   DetectedDeviceStatus(uid: "NTX-UID", name: "NTX-8CV", outputs: 8, inputs: 0, rate: 48000),
                   DetectedDeviceStatus(uid: "MB-UID", name: "MacBook Pro Speakers", outputs: 2, inputs: 0, rate: 48000)]
  let emptyGeneric: (RackBridgeState) -> Void = { st in
    st.setHardwareView { $0.openGeneric(device: "dev1", newDevice: DraftDevice(id: "dev1", uid: "CL-UID", name: "Clarett 8Pre")) }
  }
  // Two interface records (a file a later version plays): a row and a module group each, the "one at a time" line,
  // Advanced open with a block per interface (its name, trim, buffer, Remove interface).
  var two = a
  var t = HardwareDraft()
  t.devices = [DraftDevice(id: "dev1", uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev"),
               DraftDevice(id: "dev2", uid: "CL-UID", name: "Clarett 8Pre")]
  t.liveDevice = DraftLiveDevice(uid: "CL-UID", name: "Clarett 8Pre", channel: 3)
  t.addBase("es8", device: "dev1")
  t.addBase("es3", device: "dev1")
  t.addExpander("es5", host: "es8")
  _ = t.addGeneric(device: "dev2", outs: 2, ins: 2, outVolts: 10, inVolts: 10, inDc: true)
  two.studio.json = t.json()
  two.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev", status: "running"),
                        StudioDeviceStatus(id: "dev2", uid: "CL-UID", name: "Clarett 8Pre", status: "offline")]
  two.config.deviceTrimMs = ["dev1": -0.45, "dev2": 12.5]
  two.config.deviceBufferFrames = ["dev1": 128]
  two.devices = [DetectedDeviceStatus(uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev", outputs: 16, inputs: 12, rate: 48000)]
  let twoOpen: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.advancedOpen = true; $0.removing = "device:dev2" } }
  // Advanced closed by the user on a studio with custom fields (topology A: trim -1.25 ms, buffer 128), and open with
  // Live on "The same interface" (the trim greyed with its line) and an interface's removal awaiting its confirmation.
  let advancedClosed: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.advancedOpen = false } }
  let advancedSame: (RackBridgeState) -> Void = { st in
    st.setHardwareView { $0.edit { $0.liveDevice = DraftLiveDevice() }; $0.advancedOpen = true; $0.removing = "device:dev1" }
  }
  // A custom-channel studio (the ES-3 off the ES-8's ADAT out, the ES-5 on outs 3/4, its ES-8 with 24-code-point labels),
  // no trim or buffer: Advanced opens by itself when the page appears.
  var custom = a
  var cu = HardwareDraft()
  cu.devices = [DraftDevice(id: "dev1", uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev")]
  cu.liveDevice = DraftLiveDevice(uid: "CL-UID", name: "Clarett 8Pre", channel: 1)
  cu.addBase("es8", device: "dev1")
  cu.addBase("es3", device: "dev1")
  cu.addExpander("es5", host: "es8")
  cu.addExpander("esx8cv", host: "es5", header: 4)
  cu.setFirstChannel("es3", inputs: false, first: 17)
  cu.setPair("es5", 2)
  cu.setLabel("es8", "ES-8 Eurorack Case Row X")
  cu.setLabel("es3", "ES-3 Eurorack Case Row X")
  custom.studio.json = cu.json()
  custom.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "ES8-UID", name: "Expert Sleepers ES-8 USB Audio Dev", status: "running")]
  custom.config.deviceTrimMs = [:]
  custom.config.deviceBufferFrames = [:]
  custom.devices = chain.devices
  // Review in Live: every info text open inline (the sections' and Advanced's), two interfaces, Advanced open.
  let helpOpen: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.advancedOpen = true
      for k in [HardwareTitle.audioInterface, HardwareTitle.livePlaysOn, HardwareTitle.advanced,
                "Modules · Expert Sleepers ES-8 USB Audio Dev", "Modules · Clarett 8Pre"] { p.helpOpen.insert(k) }
      for d in ["dev1", "dev2"] {
        p.helpOpen.insert(HardwarePage.helpKey("Timing trim", device: d))
        p.helpOpen.insert(HardwarePage.helpKey("Buffer", device: d))
      }
    }
  }
  // Owner's review: every mark label at once (topology A's trim and buffer: "custom: timing trim, buffer"; the ES-3's
  // channels; the ES-5's pair; Live's output channel), with 24-code-point labels, Advanced closed.
  let customMarks: (RackBridgeState) -> Void = { st in
    st.setHardwareView {
      $0.edit { d in
        d.setFirstChannel("es3", inputs: false, first: 17)
        d.setPair("es5", 2)
        d.liveDevice.channel = 3
        d.setLabel("es3", "ES-3 Eurorack Case Row X")
      }
      $0.advancedOpen = false
    }
  }
  // Phase G: a new install (the first-run setup) with an ES-8, an ES-9, a MOTU and the speakers connected, and with
  // nothing connected; the ES-8 added from its row (its Edit form open, what it assumed); an ES-5 added on an ES-3
  // (host and pair in its form); an ES-8 over ADAT behind the MOTU (the ADAT line); the MOTU added as an interface
  // alone; topology A after Change… to the speakers (the sentence and its two buttons), and with Start this interface
  // empty awaiting its confirmation; the ES-3's form with a check error naming it.
  let firstRun = firstRunFixture()
  let addedEs8: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in p.add { d in d.addDevice(uid: "ES8-UID", name: "ES-8").map { d.addBase("es8", device: $0) } } }
  }
  let es5OnEs3: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "ES8-UID", name: "ES-8").map { d.addBase("es8", device: $0) } }
      p.add { $0.addBase("es3", device: "dev1") }
      p.add { $0.addExpander("es5", host: "es3") }
    }
  }
  let adat: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "MOTU-UID", name: "UltraLite-mk5").map { d.addBase("es8", device: $0, link: "adat") } }
    }
  }
  let interfaceOnly: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.edit { _ = $0.addDevice(uid: "MOTU-UID", name: "UltraLite-mk5") } } }
  var speakers = a
  speakers.devices.append(DetectedDeviceStatus(uid: "MB-UID", name: "MacBook Pro Speakers", outputs: 2, inputs: 0, rate: 48000))
  let changed: (RackBridgeState) -> Void = { st in st.setHardwareView { $0.edit { $0.replaceDevice("dev1", uid: "MB-UID", name: "MacBook Pro Speakers") } } }
  let startEmpty: (RackBridgeState) -> Void = { st in changed(st); st.setHardwareView { $0.removing = "empty:dev1" } }
  // Review round 1: an ES-5 on an ES-9 inside an aggregate (its two data channels in its form, moved up by 8).
  let es5OnEs9: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "MOTU-UID", name: "UltraLite-mk5").map { d.addBase("es9", device: $0) } }
      p.edit { $0.setFirstChannel("es9", inputs: false, first: 17) }
      p.add { $0.addExpander("es5", host: "es9") }
    }
  }
  // Phase H: Connected to first in an added module's form: an ES-3 on an ES-8's ADAT out (the ES-8's likely channels), an
  // ES-6 with an ES-7 on an ES-8 with an ES-3 (the header, the lightpipe line), the ES-8's removal leaving the ES-6 no
  // header on its interface (the line in the confirmation).
  let connectedEs3: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "ES8-UID", name: "ES-8").map { d.addBase("es8", device: $0) } }
      p.add { $0.add("es3", device: "dev1") }
    }
  }
  let connectedEs6: (RackBridgeState) -> Void = { st in
    connectedEs3(st)
    st.setHardwareView { p in
      p.add { $0.add("es6", device: "dev1") }
      p.add { $0.add("es7", device: "dev1") }
    }
  }
  // Phase H (recorded wiring): a standalone ES-8 on the ES-8's ADAT port; an ES-3 whose wiring the v4 migration chose
  // among several (the line asking to confirm it, It is wired so).
  let standaloneEs8: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "ES8-UID", name: "ES-8").map { d.addBase("es8", device: $0) } }
      p.add { $0.add("es8", device: "dev1") }
    }
  }
  let wiringConfirm: (RackBridgeState) -> Void = { st in
    connectedEs3(st)
    st.setHardwareView { p in p.edit { d in if let i = d.modules.firstIndex(where: { $0.id == "es3" }) { d.modules[i].wiringToConfirm = true } } }
  }
  let removeEs6Host: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "ES8-UID", name: "ES-8").map { d.addBase("es8", device: $0) } }
      p.add { $0.add("es6", device: "dev1") }
      p.editing = nil
      p.removing = "es8"
    }
  }
  // Addition A: an ES-6 moved onto the header of an ES-3 on the ES-8 record, whose one ADAT input the first ES-6 takes:
  // refused whole, the reason under Connected to.
  let connectRefused: (RackBridgeState) -> Void = { st in
    connectedEs6(st)
    st.setHardwareView { p in
      p.add { d in d.addDevice(uid: "CL-UID", name: "Clarett 8Pre").map { d.addBase("es3", device: $0) } }
      p.add { $0.add("es6", device: "dev2") }
      let why = p.draft.connectRefusal("es6-2", to: "host:es3", detected: [])
      p.refusedConnection = why.map { HardwarePage.RefusedConnection(module: "es6-2", text: $0) }
    }
  }
  var es3Error = a
  es3Error.studio.check = StudioCheck(serial: 1, error: "ES-3 out 1 is mapped to device output 17, but the device has 16 outputs")
  let es3Edit: (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in p.edit { $0.setFirstChannel("es3", inputs: false, first: 17) }; _ = p.nextCheck(); p.showModule("es3") }
  }
  return [("hardware-a", checked, addEs3), ("hardware-edit-es8", a, editEs8), ("hardware-ntx-generic", ntx, genericForm),
          ("hardware-usb-offline", usb, { _ in }), ("hardware-m6-repair", m6, { _ in }), ("hardware-refused", refused, { _ in }),
          ("hardware-unreadable", unreadable, { _ in }),
          ("hardware-full-chain", chain, editEsx), ("hardware-moved", a, moved), ("hardware-notice-replaced", notice, replaced),
          ("hardware-empty", empty, { _ in }), ("hardware-empty-generic", empty, emptyGeneric),
          ("hardware-two-interfaces", two, twoOpen), ("hardware-advanced-closed", a, advancedClosed),
          ("hardware-advanced-same-interface", a, advancedSame), ("hardware-custom-channels", custom, { _ in }),
          ("hardware-custom-marks", a, customMarks), ("hardware-help-open", two, helpOpen),
          ("hardware-first-run", firstRun, { _ in }), ("hardware-first-run-nothing", firstRunFixture([]), { _ in }),
          ("hardware-added-es8", firstRun, addedEs8), ("hardware-es5-on-es3", firstRun, es5OnEs3),
          ("hardware-adat-es8", firstRun, adat), ("hardware-interface-only", firstRun, interfaceOnly),
          ("hardware-change-misfit", speakers, changed), ("hardware-change-start-empty", speakers, startEmpty),
          ("hardware-field-error", es3Error, es3Edit), ("hardware-es5-on-es9", firstRun, es5OnEs9),
          ("hardware-connected-es3", firstRun, connectedEs3), ("hardware-connected-es6", firstRun, connectedEs6),
          ("hardware-remove-es6-host", firstRun, removeEs6Host), ("hardware-standalone-es8", firstRun, standaloneEs8),
          ("hardware-wiring-confirm", firstRun, wiringConfirm), ("hardware-connect-refused", firstRun, connectRefused)]
}

/// Hardware page 0.2.1: Advanced's state each of these states must end in once the page has appeared (open by itself on
/// a custom studio, closed on an ordinary one, the user's choice kept). Phase D: a custom trim or buffer (topology A's)
/// no longer opens it ("hardware-edit-es8"); Live's channel 3 still does ("hardware-two-interfaces"). Phase G: custom
/// channels and a pair are in the module's Edit form, so they no longer open it ("hardware-custom-channels").
let hardwareAdvancedExpected: [String: Bool] = [
  "hardware-empty": false, "hardware-two-interfaces": true, "hardware-advanced-closed": false,
  "hardware-advanced-same-interface": true, "hardware-custom-channels": false, "hardware-edit-es8": false,
  "hardware-custom-marks": false, "hardware-help-open": true,
]

/// Phase D: the setup draft's states the Rack bar shows, on topology A: an edit (the ES-3 removed, its two held jacks
/// lost) checking, valid, with a long check error, refused by the plug-in, and in `moved` (another editor's setup without
/// the ES-5). (name, snapshot, what the editor did)
@MainActor func barStates() -> [(String, Snapshot, @MainActor (RackBridgeState) -> Void)] {
  let a = load("snapshot-studio-a")
  var valid = a
  valid.studio.check = StudioCheck(serial: 1, error: "")
  var longError = a
  longError.studio.check = StudioCheck(serial: 1, error: "ES-3 2 out 1 is mapped to device output 17, but the device has 16 "
    + "outputs; ES-5: its data output (ES-8 out 7) is not mapped")
  var refused = valid
  refused.commandError = "setStudio: 'MOTU UltraLite-mk5 Rack1 Expert Sleepers' is not connected"
  let removeEs3: @MainActor (RackBridgeState) -> Void = { st in st.setHardwareView { p in p.edit { $0.remove("es3") }; _ = p.nextCheck() } }
  let moved: @MainActor (RackBridgeState) -> Void = { st in
    st.setHardwareView { $0.edit { $0.liveDevice = DraftLiveDevice() } }
    var other = a
    var d = HardwareDraft.decode(a.studio.json)
    d.remove("es5")
    other.studio.json = d.json()
    st.applySnapshot(try! JSONEncoder().encode(other))
  }
  return [("bar-checking", a, { st in st.setHardwareView { $0.edit { $0.remove("es3") } } }), ("bar-valid", valid, removeEs3),
          ("bar-error", longError, removeEs3), ("bar-refused", refused, removeEs3), ("bar-moved", a, moved)]
}

/// Phase D: Audio and timing and Diagnostics in their states: topology A (two interfaces, Live elsewhere), its draft
/// with a trim and a buffer edited and Live moved to the ES-8, the running fixture (Live on RackBridge's interface, a
/// timing trim not yet applied), two interface records, the foreign tap failed. (name, snapshot, what the editor did, the
/// page)
@MainActor func audioPages() -> [(String, Snapshot, @MainActor (RackBridgeState) -> Void, @MainActor () -> AnyView)] {
  let a = load("snapshot-studio-a")
  let audio: @MainActor () -> AnyView = { AnyView(AudioTimingView()) }
  let draft: @MainActor (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in p.edit(trim: "dev1", ms: 0.4); p.edit(buffer: "dev2", frames: 256); p.edit { $0.liveDevice = DraftLiveDevice() } }
  }
  let two = hardwarePages().first { $0.0 == "hardware-two-interfaces" }!.1
  let failed = devicePages()[1].1
  var noInputs = a   // no module in the setup has an input: Inputs is one grey line
  noInputs.studio.ports.removeAll { $0.kind == StudioPort.input }
  noInputs.inputs.ports = []
  return [("Audio and timing, no inputs", noInputs, { _ in }, audio), ("Audio and timing, two interfaces", a, { _ in }, audio), ("Audio and timing, draft", a, draft, audio),
          ("Audio and timing, own interface", load("snapshot-running"), { $0.trimDraft = 0.5 }, audio),
          ("Audio and timing, two records", two, { _ in }, audio), ("Audio and timing, tap failed", failed, { _ in }, audio),
          ("Diagnostics, tap failed", failed, { _ in }, { AnyView(DiagnosticsView()) })]
}

/// Phase E: snapshot-running (instance 7 "Clock A", a Clock; the ES-8 behind the Clarett, "dev1") playing with no notice
/// (its command refusal, rewind, bridge warning, test level, trim run and aborted panel cleared), then `edit`.
func problemFixture(_ edit: (inout Snapshot) -> Void) -> Snapshot {
  var s = load("snapshot-running")
  s.commandError = nil
  s.bridge.restartRequested = false
  s.bridge.warning = ""
  s.test = nil
  s.trim = TrimRunStatus()
  s.calibration = CalibrationStatus()
  edit(&s)
  return s
}

/// Phase E: the setup's interface not connected (a first use's default setup, a cable out): its record offline, the
/// bridge stopped with the start error RackBridge's bridge gives then.
func goOffline(_ s: inout Snapshot) {
  s.bridge.state = .stopped
  s.bridge.error = "'Clarett' is not connected"
  s.studio.devices[0].status = "offline"
}

/// Phase E: the rack's problems and the running notices with Show: the interface not connected; failed (an error at its
/// start); lost; Live on another interface at another rate (44.1 kHz against the Clarett's 48); three notices (the
/// rewind, Live elsewhere, the bridge's warning); the header crowded (the offline notice, then a refused command over four lines at 420 pt, the
/// rewind, the bridge's warning: "and 2 more" at the cap), and crowded while playing (the long command and the rewind above
/// Live elsewhere's Show: 0.2.1's cut hid that row whole).
func offlineFixture() -> Snapshot { problemFixture(goOffline) }
func failedFixture() -> Snapshot {
  problemFixture { s in
    s.bridge.state = .error
    s.bridge.error = "could not read the sample rate of 'Clarett'"
    s.studio.devices[0].status = "error"
    s.studio.devices[0].error = s.bridge.error
  }
}
func lostFixture() -> Snapshot { problemFixture { s in s.bridge.state = .lost; s.studio.devices[0].status = "offline" } }
func elsewhereFixture() -> Snapshot { problemFixture { $0.hostSampleRate = 44100 } }
func threeFixture() -> Snapshot {
  problemFixture { s in
    s.hostSampleRate = 44100
    s.bridge.restartRequested = true
    s.bridge.warning = "silence not confirmed before stop"
  }
}
func crowdedFixture() -> Snapshot {
  problemFixture { s in
    goOffline(&s)
    s.commandError = "setStudio: ES-3 2 out 1 is mapped to device output 17, but the device has 16 outputs; ES-5: its data "
      + "output (ES-8 out 7) is not mapped; MOTU UltraLite-mk5 Rack1: channel 3 is used twice"
    s.bridge.restartRequested = true
    s.bridge.warning = "silence not confirmed before stop"
  }
}
/// Review round 1 of phase E: the setup with no record of the instance's interface (the bridge stopped with "config: the
/// setup has no device"): the draft has no interface either, so Edit setup offers its Add rows.
/// Phase G: what a new install's plug-in sends (its first-run setup: no interface, no module; the bridge's start refused
/// for want of a device), from snapshot-no-device, with `detected` connected.
func firstRunFixture(_ detected: [DetectedDeviceStatus] = [
  DetectedDeviceStatus(uid: "ES8-UID", name: "ES-8", outputs: 16, inputs: 12, rate: 48000),
  DetectedDeviceStatus(uid: "ES9-UID", name: "ES-9", outputs: 16, inputs: 14, rate: 48000),
  DetectedDeviceStatus(uid: "MOTU-UID", name: "UltraLite-mk5", outputs: 22, inputs: 18, rate: 48000),
  DetectedDeviceStatus(uid: "MB-UID", name: "MacBook Pro Speakers", outputs: 2, inputs: 0, rate: 48000),
]) -> Snapshot {
  var s = load("snapshot-no-device")
  s.studio.json = #"{"devices":[],"liveDevice":{"channel":1,"name":"","uid":""},"modules":[],"nextDeviceId":1}"#
  s.studio.devices = []
  s.studio.ports = []
  s.inputs.ports = []
  s.instanceDevice = ""
  s.liveDevice = LiveDeviceRef()
  s.bridge.state = .error
  s.bridge.error = "config: the studio has no device"
  s.bridge.device = ""
  s.bridge.liveDevice = ""
  s.config.deviceTrimMs = [:]
  s.config.deviceBufferFrames = [:]
  s.devices = detected
  return s
}

func noInterfaceFixture() -> Snapshot {
  problemFixture { s in
    s.bridge.state = .stopped
    s.bridge.error = "config: the studio has no device"
    s.studio.devices = []
    var d = HardwareDraft.decode(s.studio.json)
    d.devices = []
    s.studio.json = d.json()
  }
}
func crowdedPlayingFixture() -> Snapshot {
  var s = crowdedFixture()
  s.bridge.state = .running
  s.bridge.error = ""
  s.studio.devices[0].status = "running"
  s.hostSampleRate = 44100
  return s
}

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
  // M5: the dense Voice page as the plug-in sends it; a CV page with a Grid and an Input envelope and a square LFO; a
  // Mixer with a Loop and a Gate envelope (hand-edited: the note shows) and generator routes.
  let dense = load("snapshot-modulators")
  var cvMod = cv
  cvMod.instance.cv.mod.lfo[0].shape = "square"
  cvMod.instance.cv.mod.env[0].trigger = "grid"
  cvMod.instance.cv.mod.env[0].division = "1/16"
  cvMod.instance.cv.mod.env[0].divisionKind = "triplet"
  cvMod.instance.cv.routes += [RouteSettings(id: 13, source: "env1", dest: "cvLevel", index: 2, mode: "calibrated",
                                             quantize: false, on: true, amount: 0.5, offset: 0, slewMs: 0)]
  cvMod.mod.values = [4.9, -5, 10, 2.5]
  var mixerMod = mixer
  mixerMod.instance.mixer.mod.env[0].trigger = "loop"   // the Loop row's own line (the fixtures have none)
  mixerMod.instance.mixer.mod.env[1].trigger = "gate"
  mixerMod.instance.mixer.mod.lfo[1].polarity = "unipolar"
  mixerMod.instance.mixer.routes += [RouteSettings(id: 14, source: "lfo2", dest: "mixer", index: 2, mode: "calibrated",
                                                   quantize: false, on: true, amount: 1, offset: 0, slewMs: 0)]
  mixerMod.mod.values = [0, 5, 0, 0]
  // M6 Phase C: a square free LFO (Width shows) and a synced one, a Gate (Trigger button), an Input (threshold and
  // button), a Grid and a Loop envelope, a hand-edited Gate envelope outside a Voice (the note).
  var squareFree = dense
  squareFree.instance.voice.mod.lfo[0].shape = "square"
  squareFree.instance.voice.mod.lfo[0].rateMode = "free"
  squareFree.instance.voice.mod.lfo[0].width = 25
  // M7 Task 16 (schema 7): the Device page while the engine is foreign (the timing lines: aligned, the Live timeline held
  // after a dropout, the cut counters) and with an input the device cannot carry (the note under the meters).
  var skipped = voice
  skipped.inputs.skipped = "ES-8 in 2: device input 100 does not exist"
  let pages: [(String, Snapshot, Int, String?)] = [
    ("voice", voice, 0, nil), ("cv", cv, 0, nil), ("mixer", mixer, 0, nil), ("audio", voice, 1, nil),
    ("audio-skipped", skipped, 1, nil),
    ("audio-denied", denied, 1, nil), ("jack", voice, 2, nil), ("jack-refused", denied, 2, nil),
    ("voice-dense", dense, 0, nil), ("cv-mod", cvMod, 0, nil), ("mixer-mod", mixerMod, 0, nil),
    ("voice-dense-lfo1", dense, 0, "lfo1"), ("voice-dense-lfo1-square", squareFree, 0, "lfo1"),
    ("voice-dense-env1", dense, 0, "env1"), ("voice-dense-env2", dense, 0, "env2"),
    ("cv-mod-env1", cvMod, 0, "env1"), ("mixer-mod-env1", mixerMod, 0, "env1"), ("mixer-mod-env2", mixerMod, 0, "env2"),
  ] + studioAPages().map { ($0.0, $0.1, $0.2, nil) } + devicePages().map { ($0.0, $0.1, 1, nil) } + longChainPages()
  for (name, snap, kind, open) in pages {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    if let open { st.revealModulator(open) }
    for (w, h, tag) in [(600.0, 560.0, "600"), (420.0, 320.0, "420"), (600.0, 2400.0, "tall600"), (420.0, 2400.0, "tall420")] {
      let size = CGSize(width: w, height: h)
      switch kind {
      case 1:   // phase D: the 0.2.1 Device page's content, on Audio and timing and on Diagnostics
        render(AudioTimingView().environmentObject(st), "\(out)/\(name)-\(tag).png", size: size)
        render(DiagnosticsView().environmentObject(st),
               "\(out)/\(name.replacingOccurrences(of: "audio", with: "diagnostics"))-\(tag).png", size: size)
      case 2, 3: render(rackPage(kind, name).environmentObject(st), "\(out)/\(name)-\(tag).png", size: size)
      default:
        if tag.hasPrefix("tall") {
          let v: AnyView = snap.instance.role == "voice" ? AnyView(VoiceView()) :
            snap.instance.role == "cv" ? AnyView(CvView()) : AnyView(MixerView())
          render(v.environmentObject(st), "\(out)/\(name)-\(tag).png", size: size)
        } else {
          render(RackBridgeRootView(state: st), "\(out)/\(name)-\(tag).png", size: size)
        }
      }
    }
  }
  // M7 Task 18: the Hardware page's states, alone at the four sizes and in the whole editor at 600 and 420.
  for (name, snap, configure) in hardwarePages() {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    configure(st)
    for (w, h, tag) in [(600.0, 560.0, "600"), (420.0, 320.0, "420"), (600.0, 2400.0, "tall600"), (420.0, 2400.0, "tall420")] {
      render(HardwareView().environmentObject(st).environment(\.menusInert, true), "\(out)/\(name)-\(tag).png", size: CGSize(width: w, height: h))
    }
  }
}
print("rendered")

// MARK: - M4 fixes, Task 3: the Output trim rows' readings and the scroll on focus / Return

var failures = 0
func fail(_ what: String) { print("FAIL: \(what)"); failures += 1 }

/// An interaction this harness could not drive offscreen: a Live item at the gate, never counted as verified.
var notChecked = 0
func notCheckedOffscreen(_ what: String) { print("NOT CHECKED offscreen (Live item): \(what)"); notChecked += 1 }

/// The end of a section: its line, then no focus taken (no key window of this app, the app neither active nor frontmost).
@MainActor func sectionDone(_ line: String) {
  print(line)
  if let w = NSApp.keyWindow { fail("after \"\(line)\": a harness window is key (\(type(of: w)))") }
  if NSApp.isActive { fail("after \"\(line)\": the harness app is active") }
  if NSWorkspace.shared.frontmostApplication?.processIdentifier == ProcessInfo.processInfo.processIdentifier {
    fail("after \"\(line)\": the harness app is frontmost")
  }
}

@MainActor func spin(_ seconds: Double) { RunLoop.main.run(until: Date().addingTimeInterval(seconds)) }

@MainActor func descendants(_ v: NSView) -> [NSView] { v.subviews + v.subviews.flatMap { descendants($0) } }

// MARK: - Instance and Rack, phases A and B: the two levels' renders (render only, both modes)

/// Phase B: what a voice's calibration page shows for `st` ("panel", "opening", "refused"), from the state's own request.
@MainActor func calibratePageKind(_ st: RackBridgeState, voice: Int) -> String {
  switch CalibratePage.of(voice: voice, request: st.calibrationRequest, snapshot: st.snapshot ?? Snapshot()) {
  case .panel: return "panel"
  case .opening: return "opening"
  case .refused: return "refused"
  }
}

MainActor.assumeIsolated {
  // Phase D: a focus's scroll without its animation, which never advances in a window that is never on screen.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  // Each place of the two levels in the whole editor at 600 x 560 and 420 x 320, reached through the adapter
  // (`RackBridgeState.go`) as the buttons do: the hub's pages through the hub. snapshot-running: instance 7 "Clock A",
  // an aborted calibration panel on voice 1 with no holder, a test level armed on ES-8 out 3, an input trim shown on
  // ES-8 in 1, voice 1's pitch on ES-8 out 3. Phase B: a voice's calibration page in its three states (the default
  // sendCommand answers nothing, so the plug-in's answer is applied after `go`: `answer`) and the tables.
  var voice = load("snapshot-running")
  voice.instance.role = "voice"
  voice.instance.voice.voices = 2
  var order = voice
  order.bridge.renderOrder = BridgeStatus.beforeHost   // the order notice with Restart audio
  var longLabel = voice
  longLabel.instance.label = "Lead synth with a very long track name"
  var wideLabel = voice
  wideLabel.instance.label = "鍵盤とシンセサイザーのリード音色トラック名"   // 20 CJK characters, 60 bytes
  var wrapping = voice
  wrapping.bridge.state = .error
  wrapping.bridge.error = "config: ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's "
    + "ADAT ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels"
  let studioA = load("snapshot-studio-a")
  var noPanel = voice
  noPanel.calibration = CalibrationStatus()
  var refusal = noPanel   // another instance holds the run: the plug-in's refusal of the open
  refusal.commandError = "openCalibration: voice 2 of 'Bass' is calibrating"
  refusal.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass")
  let result = load("snapshot-calibration")   // a result on voice 1; the library's table selected (its curve)
  var noTables = noPanel
  noTables.calibrations = []
  var longTable = result   // a 60-byte name (the library allows 64): shortened in the middle, Delete beside it
  longTable.calibrations = ["Cwejman VCO-6 green, left case, after a long warm-up, run 12"]
  let answer: (Snapshot) -> (@MainActor (RackBridgeState) -> Void) = { s in { $0.applySnapshot(try! JSONEncoder().encode(s)) } }
  // Phase C: the overview empty, with the ES-8 alone, with ES-8, ES-5, ES-3 and a 16-output module, with jacks held by
  // this and other instances, with a test level; a jack's page free, held by another instance and by this one, with the
  // test level armed, an input during a trim run, the first and the last jack of a module, the ES-5's data jack, a jack
  // of another interface.
  var empty = voice
  var noModules = HardwareDraft.decode(voice.studio.json)
  noModules.modules = []
  empty.studio.json = noModules.json()
  empty.studio.ports = []
  empty.inputs.ports = []
  empty.test = nil
  var es8Only = voice
  var noEs5 = HardwareDraft.decode(voice.studio.json)
  noEs5.remove("es5")
  es8Only.studio.json = noEs5.json()
  es8Only.studio.ports = voice.studio.ports.filter { $0.module != "es5" }.map { p in
    var q = p
    if q.reserved == "ES-5 data" { q.reserved = nil }
    return q
  }
  es8Only.test = nil
  var held = studioA   // "Bass" (9) on ES-8 out 1, "Drums é" (2) on ES-3 out 1, this instance (4 "Mod") on ES-3 out 2
  held.studio.ports[0].owner = PortOwner(instanceId: 9, label: "Bass", role: "voice", signal: "pitch1")
  var tested = voice   // the fixture's level on ES-8 out 3, held as "Test" by this instance
  tested.studio.ports[2].owner = PortOwner(instanceId: 7, label: "Clock A", role: "calibrate", signal: "test")
  var inputsOff = studioA   // the inputs switched off: an input page offers Turn inputs on (the Device switch command)
  inputsOff.inputs.allowed = false
  var noInputs = studioA   // no module in the setup has an input: Audio and timing's Inputs is one grey line
  noInputs.studio.ports.removeAll { $0.kind == StudioPort.input }
  noInputs.inputs.ports = []
  // Phase D: Edit setup, Audio and timing, Diagnostics; the Rack bar (barStates) on Edit setup, Audio and timing, the
  // overview and a jack; a focus on each page; Audio and timing with Live on another interface, on RackBridge's own with
  // a timing trim not applied, with the draft's rows changed, with the inputs switched off, with the interface stopped.
  let bar = Dictionary(uniqueKeysWithValues: barStates().map { ($0.0, ($0.1, $0.2)) })
  let audio = Dictionary(uniqueKeysWithValues: audioPages().map { ($0.0, ($0.1, $0.2)) })
  let twoInterfaces = hardwarePages().first { $0.0 == "hardware-two-interfaces" }!.1
  var es5TakesJack = studioA   // "Bass" (9) on ES-8 out 3
  es5TakesJack.studio.ports[2].owner = PortOwner(instanceId: 9, label: "Bass", role: "voice", signal: "pitch 1")
  var es5Elsewhere = studioA   // "Gates" (11) on ES-5 gate 1
  es5Elsewhere.studio.ports[16].owner = PortOwner(instanceId: 11, label: "Gates", role: "cv", signal: "gate 1")
  var stopped = studioA
  stopped.bridge.state = .stopped
  stopped.studio.devices[0].status = "stopped"
  stopped.bridge.error = "device 'UltraLite-mk5' not found"
  let barExpected: [String: Bool] = [   // the bar shows, and whether it is in `moved`
    "rack-setup-es5-takes-jack": false, "rack-setup-es5-elsewhere": false,
    "rack-setup-checking": false, "rack-setup-draft": false, "rack-setup-moved": true, "rack-setup-refused-apply": false,
    "rack-audio-draft": false, "rack-audio-moved": true, "rack-overview-draft": false, "jack-draft": false,
  ]
  // (PNG name, snapshot, place, the plug-in's answer after go, what a calibration page must show)
  let entries: [(String, Snapshot, Place, (@MainActor (RackBridgeState) -> Void)?, String?)] = [
    ("rack-overview", voice, .rack, nil, nil), ("rack-overview-notice", order, .rack, nil, nil),
    ("rack-overview-long-label", longLabel, .rack, nil, nil), ("rack-overview-wide-label", wideLabel, .rack, nil, nil),
    ("rack-empty", empty, .rack, nil, nil), ("rack-es8-only", es8Only, .rack, nil, nil),
    ("rack-es8-es5-16", sixteenOutputs(), .rack, nil, nil), ("rack-held", held, .rack, nil, nil),
    ("rack-test", tested, .rack, nil, nil),
    ("jack-free", studioA, .jack(port: "es8.out3"), nil, nil), ("jack-held", held, .jack(port: "es8.out1"), nil, nil),
    ("jack-mine", studioA, .jack(port: "es3.out2"), nil, nil), ("jack-test", tested, .jack(port: "es8.out3"), nil, nil),
    ("jack-input-trim", trimRunning(), .jack(port: "es8.in1"), nil, nil),
    ("jack-first", voice, .jack(port: "es5.gate1"), nil, nil), ("jack-last", voice, .jack(port: "es8.in4"), nil, nil),
    ("jack-reserved", voice, .jack(port: "es8.out7"), nil, nil), ("jack-elsewhere", studioA, .jack(port: "generic.out1"), nil, nil),
    ("jack-inputs-off", inputsOff, .jack(port: "es8.in1"), nil, nil),
    ("rack-setup", studioA, .setup(focus: nil), nil, nil),
    ("rack-setup-checking", bar["bar-checking"]!.0, .setup(focus: nil), bar["bar-checking"]!.1, nil),
    ("rack-setup-draft", bar["bar-valid"]!.0, .setup(focus: nil), bar["bar-valid"]!.1, nil),
    ("rack-setup-moved", bar["bar-moved"]!.0, .setup(focus: nil), bar["bar-moved"]!.1, nil),
    ("rack-setup-refused-apply", bar["bar-refused"]!.0, .setup(focus: nil), bar["bar-refused"]!.1, nil),
    ("rack-setup-two-interfaces", twoInterfaces, .setup(focus: nil), nil, nil),
    ("rack-setup-focus-live", twoInterfaces, .setup(focus: .livePlaysOn), nil, nil),
    ("rack-audio", studioA, .audio(focus: nil), nil, nil),
    ("rack-audio-own", audio["Audio and timing, own interface"]!.0, .audio(focus: nil), audio["Audio and timing, own interface"]!.1, nil),
    ("rack-audio-draft", studioA, .audio(focus: nil), audio["Audio and timing, draft"]!.1, nil),
    ("rack-audio-moved", bar["bar-moved"]!.0, .audio(focus: nil), bar["bar-moved"]!.1, nil),
    ("rack-audio-inputs-off", inputsOff, .audio(focus: nil), nil, nil),
    ("rack-audio-no-inputs", noInputs, .audio(focus: nil), nil, nil),
    ("rack-audio-not-running", stopped, .audio(focus: nil), nil, nil),
    ("rack-audio-focus", studioA, .audio(focus: .interface("dev2")), nil, nil),
    ("rack-diagnostics", voice, .diagnostics, nil, nil),
    ("rack-diagnostics-foreign", load("snapshot-foreign"), .diagnostics, nil, nil),
    ("rack-overview-draft", bar["bar-valid"]!.0, .rack, bar["bar-valid"]!.1, nil),
    ("jack-draft", bar["bar-checking"]!.0, .jack(port: "es8.out3"), bar["bar-checking"]!.1, nil),
    ("voice-calibrate", voice, .calibrate(voice: 1), answer(voice), "panel"),   // the fixture's aborted panel, its message
    ("voice-calibrate-opening", noPanel, .calibrate(voice: 1), nil, "opening"),   // no answer yet
    ("voice-calibrate-refused", noPanel, .calibrate(voice: 1), answer(refusal), "refused"),
    ("voice-calibrate-listen", load("snapshot-listen"), .calibrate(voice: 1), nil, "panel"),   // open already: nothing sent
    ("voice-calibrate-result", result, .calibrate(voice: 1), nil, "panel"),
    ("voice-tables", result, .tables, nil, nil),
    ("voice-tables-empty", noTables, .tables, nil, nil),
    ("voice-tables-long-name", longTable, .tables, nil, nil),
    ("voice-status-wrapping", wrapping, .role, nil, nil),
    // Phase E: the notices with Show on the instance level (each kind, three, the header crowded) and the rack's; the
    // overview's recovery in each state; each Show's place with its focus (scrolled and flashed in the render).
    ("notice-offline", offlineFixture(), .role, nil, nil), ("notice-refused", load("snapshot-studio-refused"), .role, nil, nil),
    ("notice-failed", failedFixture(), .role, nil, nil), ("notice-elsewhere", elsewhereFixture(), .role, nil, nil),
    ("notices-three", threeFixture(), .role, nil, nil), ("notices-crowded", crowdedFixture(), .role, nil, nil),
    ("notices-crowded-playing", crowdedPlayingFixture(), .role, nil, nil),
    ("rack-overview-offline", offlineFixture(), .rack, nil, nil),
    ("rack-overview-refused", load("snapshot-studio-refused"), .rack, nil, nil),
    ("rack-overview-failed", failedFixture(), .rack, nil, nil), ("rack-overview-lost", lostFixture(), .rack, nil, nil),
    ("rack-setup-offline", offlineFixture(), .setup(focus: .audioInterface), nil, nil),
    ("rack-setup-refused", load("snapshot-studio-refused"), .setup(focus: .refused), nil, nil),
    ("rack-audio-failed", failedFixture(), .audio(focus: .playing), nil, nil),
    ("rack-setup-crowded", crowdedFixture(), .setup(focus: nil), nil, nil),
    ("rack-setup-no-interface", noInterfaceFixture(), .setup(focus: .audioInterface), nil, nil),
    ("jack-failed", failedFixture(), .jack(port: "es8.out3"), nil, nil),   // the rack header says why on a jack too
    // Phase G: a new install, on the instance, the overview and Edit setup (where the notice's Show leads).
    ("notice-first-run", firstRunFixture(), .role, nil, nil), ("rack-overview-first-run", firstRunFixture(), .rack, nil, nil),
    ("rack-setup-first-run", firstRunFixture(), .setup(focus: .audioInterface), nil, nil),
    ("rack-setup-first-run-nothing", firstRunFixture([]), .setup(focus: .audioInterface), nil, nil),
    // Review round 1: the ES-5 moved to the pair whose output 3 "Bass" holds: the bar lists the loss before Apply.
    ("rack-setup-es5-takes-jack", es5TakesJack, .setup(focus: nil),
     { st in st.setHardwareView { p in p.edit { $0.setPair("es5", 2) }; p.showModule("es5") } }, nil),
    // Phase G review: the ES-5 moved onto an ES-3 on the other interface (the MOTU): "Gates" on its gate 1 no longer
    // reaches it from the ES-8 the instance plays on, so the bar lists that loss like the others.
    ("rack-setup-es5-elsewhere", es5Elsewhere, .setup(focus: nil),
     { st in st.setHardwareView { p in p.edit { d in let es3 = d.addBase("es3", device: "dev2"); d.setHost("es5", es3) }; p.showModule("es5") } }, nil),
  ]
  var rendered = 0
  for (name, snap, place, after, kind) in entries {
    for (w, h, tag) in [(600.0, 560.0, "600"), (420.0, 320.0, "420")] {
      let st = RackBridgeState()
      st.applySnapshot(try! JSONEncoder().encode(snap))
      if place.isRack, place != .rack { st.go(.rack) }
      st.go(place)
      after?(st)
      if st.place != place {
        fail("could not reach \(place) for \(name)")
        continue
      }
      if let kind, case .calibrate(let v) = place, calibratePageKind(st, voice: v) != kind {
        fail("\(name): the calibration page shows \(calibratePageKind(st, voice: v)), not \(kind)")
      }
      if (st.rackBar != nil) != (barExpected[name] != nil) || st.rackBar.map({ $0.moved }) != barExpected[name] {
        fail("\(name): the Rack bar is \(st.rackBar.map { $0.moved ? "in moved" : "shown" } ?? "not shown")")
      }
      if name == "rack-setup-es5-takes-jack", st.rackBar?.lines.contains(where: { $0.text == "Apply: Bass (pitch 1) loses its port." }) != true {
        fail("\(name): the bar does not list the jack the ES-5 takes: \(st.rackBar?.lines.map(\.text) ?? [])")
      }
      if name == "rack-setup-es5-elsewhere", st.rackBar?.lines.contains(where: { $0.text == "Apply: Gates (gate 1) loses its port." }) != true {
        fail("\(name): the bar does not list the gate the ES-5 takes to another interface: \(st.rackBar?.lines.map(\.text) ?? [])")
      }
      if case .jack(let p) = place, let d = JackDetail(st.snapshot ?? Snapshot(), port: p) {   // Previous / Next at the ends
        if name == "jack-first", d.previous != nil { fail("\(name): Previous is enabled on the module's first jack") }
        if name == "jack-last", d.next != nil { fail("\(name): Next is enabled on the module's last jack") }
      }
      render(RackBridgeRootView(state: st), "\(out)/\(name)-\(tag).png", size: CGSize(width: w, height: h))
      rendered += 1
    }
  }
  if rendered == 0 { fail("the two levels: no place rendered") }
  print("the two levels: \(rendered) renders")
}
MainActor.assumeIsolated { sectionDone("the two levels rendered") }

// MARK: - 0.3.0 Live pass: rows inside their sections' boxes, render only

/// Two sections of a grouped Form whose first rows carry the same explicit id get mixed up (`SectionRow`): Audio and
/// timing's Playing now drew its last row, Restart audio, below its box. Here a page's controls (buttons by title, menus
/// by title, every editable text field) are each checked on their own line just inside where a section's box begins
/// (x 23–26 pt; the boxes start at 20 pt at both widths): the box's fill must show there, not the page's background
/// (sampled at the window's left edge on the same line).
enum BoxedControl {
  case button(String, small: Bool)   // every push button titled so
  case menu(String)                  // every regular-size menu titled so
  case fields                        // every editable text field
}

/// The window frames of `control` under `host`, with what each is.
@MainActor func boxedFrames(_ host: NSView, _ control: BoxedControl) -> [(String, NSRect)] {
  switch control {
  case .button(let title, let small):
    let font = NSFont.systemFont(ofSize: small ? NSFont.smallSystemFontSize : NSFont.systemFontSize)
    let want = Double((title as NSString).size(withAttributes: [.font: font]).width) + (small ? 20.2 : 24.4)
    return descendants(host).filter { String(describing: type(of: $0)) == "_FocusRingView" }
      .map { $0.convert($0.bounds, to: nil) }.filter { abs(Double($0.width) - want) <= (small ? 3 : 1) }
      .map { (title, $0) }
  case .menu(let title):
    return menuRingFrames(host, title: title).map { (title, $0) }
  case .fields:   // the page's own, in its scroll view (not the instance header's label)
    guard let scroll = descendants(host).compactMap({ $0 as? NSScrollView }).max(by: { $0.frame.height < $1.frame.height }) else { return [] }
    return descendants(scroll).compactMap { $0 as? NSTextField }.filter(\.isEditable)
      .map { ("a text field", $0.convert($0.bounds, to: nil)) }
  }
}

/// `snap` at `place` (after `after`) laid out at 600 and 420 pt, tall enough that nothing scrolls: each control in
/// `controls` must be found (`want` of them at least) and sit inside its section's box. The number checked.
@MainActor func boxedRows(_ name: String, _ snap: Snapshot, _ place: Place?, after: (@MainActor (RackBridgeState) -> Void)? = nil,
                          _ controls: [(BoxedControl, Int)]) -> Int {
  var checked = 0
  for (w, h) in [(600.0, 1400.0), (420.0, 1700.0)] {
    autoreleasepool {
      let st = RackBridgeState()
      st.applySnapshot(try! JSONEncoder().encode(snap))
      if let place {
        if place.isRack, place != .rack { st.go(.rack) }
        st.go(place)
      }
      after?(st)
      let host = NSHostingView(rootView: RackBridgeRootView(state: st).frame(width: w, height: h))
      host.frame = NSRect(x: 0, y: 0, width: w, height: h)
      let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
      win.contentView = host
      win.appearance = NSAppearance(named: .darkAqua)
      host.layoutSubtreeIfNeeded()
      spin(0.4)
      for (control, want) in controls {
        let frames = boxedFrames(host, control)
        if frames.count < want { fail("\(name) at \(Int(w)) pt: \(frames.count) of \(control), not \(want)") }
        for (what, r) in frames {
          let b = host.convert(r, from: nil)
          let edge = meanColour(host, NSRect(x: 23, y: b.midY - 2, width: 3, height: 4))
          let page = meanColour(host, NSRect(x: 3, y: b.midY - 2, width: 3, height: 4))
          let d = zip(edge, page).map { abs($0 - $1) }.max() ?? 0
          if d < 0.012 {
            fail("\(name) at \(Int(w)) pt: the row of \(what) at y \(Int(r.minY)) is drawn outside its section's box (the page's background beside it, Δ \(String(format: "%.3f", d)))")
          }
          checked += 1
        }
      }
    }
  }
  return checked
}

/// Audio and timing with messages in Playing now and in Inputs at once (a latency residual; the inputs off), also with
/// no input ports (Inputs then begins with its message); a jack's input with messages in Input and in Input trim at once
/// (the inputs off, a cancelled run); a Mixer whose route ids equal its slot numbers; Edit setup with two interfaces (each
/// one's record in Audio interface and its own Modules section, both keyed by its device id) and a module's form open.
@MainActor func withResidual(_ s: Snapshot) -> Snapshot {
  var s = s
  s.bridge.residuals = ["ES-8 +0.1 ms"]
  return s
}

MainActor.assumeIsolated {
  let a = load("snapshot-studio-a")
  var noInputs = withResidual(a)
  noInputs.studio.ports.removeAll { $0.kind == StudioPort.input }
  noInputs.inputs.ports = []
  var jack = trimRunning()
  jack.inputs.enabled = false
  jack.trim = TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .aborted, error: "cancelled")
  var mixer = load("snapshot-running")
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputs = [1, 2]
  mixer.instance.mixer.outputPorts = ["es8.out4", "es8.out5", nil, nil, nil, nil, nil, nil]
  mixer.instance.mixer.routes = [RouteSettings(id: 1, source: "es8.in2", dest: "mixer", index: 1, on: true, amount: 1),
                                 RouteSettings(id: 2, source: "lfo1", dest: "mixer", index: 2, on: true, amount: 0.5)]
  let two = hardwarePages().first { $0.0 == "hardware-two-interfaces" }!
  let jackModel = JackDetail(jack, port: "es8.in1")
  let trimModel = TrimPanelModel(jack, inputPort: "es8.in1", referencePort: nil)
  if jackModel?.inputLines.isEmpty != false || trimModel.lines.isEmpty { fail("rows in boxes: the jack case lacks a message in Input or in Input trim") }
  if MixerModel.outputs(mixer).map(\.slot) != [1, 2] { fail("rows in boxes: the Mixer case has slots \(MixerModel.outputs(mixer).map(\.slot))") }
  var checked = 0
  checked += boxedRows("Audio and timing", a, .audio(focus: nil), [(.button("Restart audio", small: false), 1), (.button("Turn on", small: true), 1), (.fields, 2)])
  checked += boxedRows("Audio and timing, messages in Playing now and Inputs", withResidual(a), .audio(focus: nil),
                       [(.button("Restart audio", small: false), 1), (.button("Turn on", small: true), 1), (.fields, 2)])
  checked += boxedRows("Audio and timing, no input ports", noInputs, .audio(focus: nil), [(.button("Restart audio", small: false), 1), (.fields, 2)])
  checked += boxedRows("an input jack, messages in Input and Input trim", jack, .jack(port: "es8.in1"),
                       [(.button("Turn inputs on", small: true), 1), (.button("Start", small: true), 1)])
  checked += boxedRows("Mixer, route ids equal to slots", mixer, nil, [(.fields, 2)])
  checked += boxedRows("Edit setup, two interfaces", two.1, .setup(focus: nil), after: { st in two.2(st); st.setHardwareView { $0.editing = "es8" } },
                       [(.menu(HardwareTitle.change), 2), (.button(HardwareText.removeInterface, small: false), 2),
                        (.menu("Add a module"), 2), (.fields, 1)])
  print("rows in boxes: \(checked) controls checked inside their sections' boxes")
}
MainActor.assumeIsolated { sectionDone("rows inside their sections' boxes checked") }

// MARK: - Hardware page 0.2.1 (step 6): every Hardware page state's widths, render only

/// The accent the probe hosts are given (`.accentColor`: `.tint` does not reach `Color.accentColor`), so `flashBand` does not
/// depend on the machine's accent colour.
let probeAccent = Color(red: 0.0, green: 0.35, blue: 1.0)

/// Phase D: the top of the band a jump's flash draws (`JumpTarget`: the accent colour behind a row, across most of the
/// page's width), in points from the top of `host`; nil when no such band is drawn. A pixel row counts when at least 60 %
/// of its samples between 10 % and 90 % of the width are tinted (blue above red by 0.12: the accent at 25 % over a light
/// or dark row); a control's accent (a switch, a caption) is far narrower.
@MainActor func flashBand(_ host: NSView) -> CGFloat? {
  let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
  host.cacheDisplay(in: host.bounds, to: rep)
  let w = rep.pixelsWide, h = rep.pixelsHigh
  for y in stride(from: 0, to: h, by: 2) {
    var tinted = 0, n = 0
    for x in stride(from: w / 10, to: w * 9 / 10, by: 4) {
      n += 1
      if let c = rep.colorAt(x: x, y: y)?.usingColorSpace(.deviceRGB), c.blueComponent - c.redComponent > 0.12 { tinted += 1 }
    }
    if tinted * 10 >= n * 6 { return CGFloat(y) * host.bounds.height / CGFloat(h) }
  }
  return nil
}

/// Phase D: the instance header's Rack button with its dot drawn (`InstanceHeader`: an orange disc over the button's top
/// right corner): orange pixels in a 14 pt square around that corner; nil when the button is not found.
@MainActor func rackDotShown(_ host: NSView) -> Bool? {
  guard let ring = focusRingFrame(host, title: "Rack") else { return nil }
  let r = host.convert(ring, from: nil)
  let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
  host.cacheDisplay(in: host.bounds, to: rep)
  let k = CGFloat(rep.pixelsWide) / host.bounds.width
  let top = host.isFlipped ? r.minY : r.maxY
  var orange = 0
  for x in Int((r.maxX - 9) * k)..<Int((r.maxX + 5) * k) {
    for yy in Int((top - 7) * k)..<Int((top + 7) * k) {
      let y = host.isFlipped ? yy : rep.pixelsHigh - 1 - yy
      guard x >= 0, y >= 0, x < rep.pixelsWide, y < rep.pixelsHigh,
            let c = rep.colorAt(x: x, y: y)?.usingColorSpace(.deviceRGB) else { continue }
      if c.redComponent > 0.75 && c.greenComponent > 0.3 && c.greenComponent < 0.8 && c.blueComponent < 0.35 { orange += 1 }
    }
  }
  return orange >= 4
}

MainActor.assumeIsolated {
  // Every Hardware page state at 396 pt (420 pt in Live, whose text is about 6 % wider) with Live's LabeledContent: no
  // view past the window, and no more than 396 pt asked for with nothing proposed. Render only: each page is laid out in
  // a window that is never ordered in, nothing is clicked (`menusInert`), so no menu, popover or panel can open; the
  // guard counts any menu that does. Also Advanced's state once the page has appeared (`hardwareAdvancedExpected`).
  var menusOpened = 0
  let menuGuard = NotificationCenter.default.addObserver(forName: NSMenu.didBeginTrackingNotification, object: nil, queue: nil) { n in
    menusOpened += 1
    let menu = n.object as? NSMenu
    RunLoop.main.perform(inModes: [.eventTracking, .default, .common]) { menu?.cancelTrackingWithoutAnimation() }
  }
  let width: CGFloat = 396
  let ideal = NSHostingView(rootView: AnyView(EmptyView()))
  var checked = 0
  for (name, snap, configure) in hardwarePages() {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    configure(st)
    let view = HardwareView().environmentObject(st).labeledContentStyle(LiveLabeledContent()).environment(\.menusInert, true)
    let host = NSHostingView(rootView: AnyView(view.frame(width: width, height: 2400)))
    host.frame = NSRect(x: 0, y: 0, width: width, height: 2400)
    let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
    win.contentView = host
    host.layoutSubtreeIfNeeded()
    spin(0.2)
    let past = pastTheWindow(host, width: width)
    if !past.isEmpty { fail("\(name) at 420 pt with Live's text (\(Int(width)) pt here): \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))") }
    if let want = hardwareAdvancedExpected[name], st.hardware.advancedOpen != want {
      fail("\(name): Advanced \(st.hardware.advancedOpen ? "open" : "closed") once the page appeared, not \(want ? "open" : "closed")")
    }
    win.contentView = nil
    // The ideal width, in a page built afresh (its own state, as configured).
    let fresh = RackBridgeState()
    fresh.applySnapshot(try! JSONEncoder().encode(snap))
    configure(fresh)
    ideal.rootView = AnyView(HardwareView().environmentObject(fresh).environment(\.menusInert, true).labeledContentStyle(LiveLabeledContent()))
    ideal.layoutSubtreeIfNeeded()
    let w = ideal.intrinsicContentSize.width
    ideal.rootView = AnyView(EmptyView())
    if w > width + 0.5 { fail("\(name): asks for \(Int(w.rounded())) pt with nothing proposed, more than \(Int(width)) (420 pt in Live)") }
    checked += 1
  }
  // Phase C: the overview with one interface (no interface heading) and two ("On <interface>").
  for (name, snap) in [("Overview, two interfaces", load("snapshot-studio-a")), ("Overview, one interface", load("snapshot-running"))] {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    let host = NSHostingView(rootView: AnyView(RackOverviewView().environmentObject(st).labeledContentStyle(LiveLabeledContent())
      .environment(\.menusInert, true).frame(width: width, height: 2400)))
    host.frame = NSRect(x: 0, y: 0, width: width, height: 2400)
    let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
    win.contentView = host
    host.layoutSubtreeIfNeeded()
    spin(0.2)
    let past = pastTheWindow(host, width: width)
    if !past.isEmpty { fail("\(name) at \(Int(width)) pt: \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))") }
    win.contentView = nil
    ideal.rootView = AnyView(RackOverviewView().environmentObject(st).environment(\.menusInert, true).labeledContentStyle(LiveLabeledContent()))
    ideal.layoutSubtreeIfNeeded()
    let w = ideal.intrinsicContentSize.width
    ideal.rootView = AnyView(EmptyView())
    if w > width + 0.5 { fail("\(name): asks for \(Int(w.rounded())) pt with nothing proposed, more than \(Int(width))") }
    checked += 1
  }
  // Phase D: Audio and timing and Diagnostics in their states, and the Rack bar in each of its states, alone as it sits
  // under the rack header: nothing past 396 pt, and no more than 396 pt asked for.
  let barPage: @MainActor (RackBridgeState) -> AnyView = { st in AnyView(st.rackBar.map { RackBarView(bar: $0, place: .setup(focus: nil)) }) }
  let phaseD: [(String, Snapshot, @MainActor (RackBridgeState) -> Void, @MainActor (RackBridgeState) -> AnyView)] =
    audioPages().map { p in (p.0, p.1, p.2, { _ in p.3() }) } + barStates().map { ($0.0, $0.1, $0.2, barPage) }
  for (name, snap, configure, make) in phaseD {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    configure(st)
    if name.hasPrefix("bar-"), st.rackBar == nil { fail("\(name): no Rack bar") }
    let host = NSHostingView(rootView: AnyView(make(st).environmentObject(st).labeledContentStyle(LiveLabeledContent())
      .environment(\.menusInert, true).frame(width: width, height: 2400)))
    host.frame = NSRect(x: 0, y: 0, width: width, height: 2400)
    let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
    win.contentView = host
    host.layoutSubtreeIfNeeded()
    spin(0.2)
    let past = pastTheWindow(host, width: width)
    if !past.isEmpty { fail("\(name) at \(Int(width)) pt: \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))") }
    win.contentView = nil
    ideal.rootView = AnyView(make(st).environmentObject(st).environment(\.menusInert, true).labeledContentStyle(LiveLabeledContent()))
    ideal.layoutSubtreeIfNeeded()
    let w = ideal.intrinsicContentSize.width
    ideal.rootView = AnyView(EmptyView())
    if w > width + 0.5 { fail("\(name): asks for \(Int(w.rounded())) pt with nothing proposed, more than \(Int(width))") }
    checked += 1
    // The whole state, to look at (the editor's renders show only its top).
    let slug = name.lowercased().replacingOccurrences(of: ", ", with: "-").replacingOccurrences(of: " ", with: "-")
    render(make(st).environmentObject(st).environment(\.menusInert, true)
             .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top).background(.windowBackground),
           "\(out)/\(slug)-tall420.png", size: CGSize(width: 420, height: 2400))
  }
  NotificationCenter.default.removeObserver(menuGuard)
  if menusOpened > 0 { fail("the Hardware page's width checks opened \(menusOpened) real menus") }
  print("Hardware page, overview, Audio and timing, Diagnostics and Rack bar states checked at 396 pt and for their ideal width: \(checked)")

  // Review in Live: a "custom" mark's press must scroll Advanced's row into view (with Advanced closed, and already
  // open). Render only: the page in a short window never ordered in; the request goes in as the mark's action sets it;
  // the page's scroll view must have moved. Without the scroll animation: offscreen it may never advance (it did not
  // with the displays in another state), while the check is about the row's id being found.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  for (name, open) in [("Advanced closed", false), ("Advanced open", true)] {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(load("snapshot-studio-a")))
    st.setHardwareView { p in
      p.edit { $0.liveDevice.channel = 3 }   // Phase G: Live's channel is the field Advanced holds
      p.advancedOpen = open
    }
    let host = NSHostingView(rootView: AnyView(HardwareView().environmentObject(st).environment(\.menusInert, true)
      .frame(width: 600, height: 420)))
    host.frame = NSRect(x: 0, y: 0, width: 600, height: 420)
    let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
    win.contentView = host
    host.layoutSubtreeIfNeeded()
    spin(0.4)
    let scroll = descendants(host).compactMap { $0 as? NSScrollView }.max { $0.frame.height < $1.frame.height }
    let before = scroll?.contentView.bounds.origin.y ?? 0
    st.setHardwareView { $0.showInAdvanced(HardwarePage.AdvancedTarget.live) }
    spin(1.0)
    host.layoutSubtreeIfNeeded()
    let after = scroll?.contentView.bounds.origin.y ?? 0
    if scroll == nil { fail("custom mark, \(name): no scroll view found in the page") }
    else if after <= before + 1 { fail("custom mark, \(name): the page did not scroll (\(Int(before)) → \(Int(after)))") }
    else { print("custom mark, \(name): scrolled \(Int(before)) → \(Int(after))") }
    if !st.hardware.advancedOpen { fail("custom mark, \(name): Advanced not open") }
    win.contentView = nil
  }

  // Phase D: a place's focus brings its row into view and flashes it, as a mark's jump does: Edit setup at Live plays on
  // (two interface records, a short window: the row is below the fold), Audio and timing at the second interface's block
  // (where Edit setup's "custom: timing trim, buffer" mark leads), Edit setup at the Audio interface (near the top: the
  // row comes to the window's top edge, its section title above it), and a focus naming no row (an interface the setup lacks: no scroll, no flash drawn). The page alone in a
  // window never ordered in; the flash is looked at while it lasts (1.2 s): the requested row is the one tinted
  // (`JumpTarget`), and the tint must be drawn inside the window (review round 1: a scroll to another row failed nothing).
  let two = hardwarePages().first { $0.0 == "hardware-two-interfaces" }!.1
  let focusCases: [(String, Snapshot, @MainActor () -> AnyView, String, Bool?, Bool)] = [   // (…, row, scrolls, drawn)
    ("Edit setup at Live plays on", two, { AnyView(HardwareView(focus: .livePlaysOn)) }, SetupFocus.livePlaysOn.row, true, true),
    ("Audio and timing at an interface", load("snapshot-studio-a"), { AnyView(AudioTimingView(focus: .interface("dev2"))) },
     AudioFocus.interface("dev2").row, true, true),
    ("Edit setup at the Audio interface", two, { AnyView(HardwareView(focus: .audioInterface)) }, SetupFocus.audioInterface.row,
     nil, true),
    ("Audio and timing at a missing interface", load("snapshot-studio-a"), { AnyView(AudioTimingView(focus: .interface("dev9"))) },
     AudioFocus.interface("dev9").row, false, false),
  ]
  for (name, snap, make, row, scrolls, drawn) in focusCases {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    let host = NSHostingView(rootView: AnyView(make().environmentObject(st).environment(\.menusInert, true)
      .accentColor(probeAccent).frame(width: 600, height: 260)))
    host.frame = NSRect(x: 0, y: 0, width: 600, height: 260)
    let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
    win.contentView = host
    host.layoutSubtreeIfNeeded()
    let scroll = descendants(host).compactMap { $0 as? NSScrollView }.max { $0.frame.height < $1.frame.height }
    let before = scroll?.contentView.bounds.origin.y ?? 0
    let band = flashBand(host)
    spin(0.6)
    host.layoutSubtreeIfNeeded()
    let after = scroll?.contentView.bounds.origin.y ?? 0
    let landed = flashBand(host)
    if band != nil { fail("focus, \(name): a flash is drawn before the jump") }
    if st.hardware.highlighted != row { fail("focus, \(name): the flash names \(String(describing: st.hardware.highlighted)), not \(row)") }
    if drawn && landed == nil { fail("focus, \(name): the requested row's flash is not drawn in the window") }
    if !drawn && landed != nil { fail("focus, \(name): a flash is drawn for a row the page lacks") }
    if scrolls == true && after <= before + 1 { fail("focus, \(name): the page did not scroll (\(Int(before)) → \(Int(after)))") }
    // The row lands a little below the top edge (`RowJump.anchor`), so the section title above it stays in view.
    if scrolls == true, let y = landed, y < 24 { fail("focus, \(name): the row sits at the window's top edge (y \(Int(y))), its section title is hidden") }
    if scrolls == false && abs(after - before) > 1 { fail("focus, \(name): the page scrolled (\(Int(before)) → \(Int(after)))") }
    spin(1.2)
    if st.hardware.highlighted != nil { fail("focus, \(name): the flash did not end") }
    if flashBand(host) != nil { fail("focus, \(name): the flash is still drawn after it ended") }
    if !st.hardware.helpOpen.isEmpty || st.rackBar != nil { fail("focus, \(name): the jump changed the draft or opened a text") }
    print("focus, \(name): \(after != before ? "scrolled \(Int(before)) → \(Int(after)), " : "")"
          + (landed.map { "flash drawn at y \(Int($0))" } ?? "no flash drawn"))
    win.contentView = nil
  }

  // A focus jump waits 0.15 s before it scrolls and flashes: a navigation inside that delay drops it (`RowJump.focus`), so
  // the old page's callback sets no highlight.
  do {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(two))
    st.go(.rack)
    st.go(.setup(focus: .livePlaysOn))
    let host = NSHostingView(rootView: AnyView(HardwareView(focus: .livePlaysOn).environmentObject(st)
      .environment(\.menusInert, true).accentColor(probeAccent).frame(width: 600, height: 260)))
    host.frame = NSRect(x: 0, y: 0, width: 600, height: 260)
    let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
    win.contentView = host
    host.layoutSubtreeIfNeeded()
    st.go(.audio(focus: nil))
    spin(0.6)
    if st.hardware.highlighted != nil { fail("focus left before its delay: the old jump set the highlight \(String(describing: st.hardware.highlighted))") }
    print("focus left before its delay: no highlight set")
    win.contentView = nil
  }

  // An info text open (inline, under its title): Escape closes it and is consumed (Live would close the plug-in window
  // on it), through the editor's key path (`EditorRootView.performEditKey`); a stand-in closer is registered. The window
  // is never ordered in.
  let root = EditorRootView(frame: NSRect(x: 0, y: 0, width: 200, height: 100))
  let win = OffscreenWindow(contentRect: root.frame, styleMask: [.titled], backing: .buffered, defer: false)
  win.contentView = root
  let esc = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: win.windowNumber, context: nil, characters: "\u{1B}", charactersIgnoringModifiers: "\u{1B}",
                             isARepeat: false, keyCode: 53)!
  if esc.window !== win {
    print("info text Escape: skipped (an event cannot name a window that was never ordered in)")
  } else {
    var closed = 0
    var otherClosed = 0
    let otherEditor = EditorRootView()
    InfoHelp.shared.opened(HelpToken(), owner: root) { closed += 1 }
    InfoHelp.shared.opened(HelpToken(), owner: otherEditor) { otherClosed += 1 }
    if !root.performEditKey(esc) { fail("Escape with an info text open was not consumed: it would reach Live") }
    if closed != 1 { fail("Escape closed \(closed) info texts, not the one open") }
    if otherClosed != 0 { fail("Escape in one editor closed another editor's info text") }
    InfoHelp.shared.closeAll(owner: otherEditor)
    if root.performEditKey(esc) { fail("Escape with no info text open was consumed: it must stay Live's") }
    print("info text Escape checked")
  }
  win.contentView = nil
}
MainActor.assumeIsolated { sectionDone("the Hardware page's widths checked (render only)") }
// MARK: - Instance and Rack, phase A: the Rack button and Back keep their place (render only, both modes)

/// The one AppKit button titled `title` (or so labelled for accessibility) under `host`, in window coordinates; nil
/// when there is none or several.
/// SwiftUI on macOS 15+ draws a push button itself, no NSButton (seen offscreen, 2026-11-13), and puts a focus ring view
/// (`_FocusRingView`) with the button's frame over it: then the button is the one ring as wide as `title` at the button's
/// font plus a push button's insets (measured: 24.0–24.4 pt regular, so ±1 pt: a 68.5 pt button of the calibration panel
/// sits 1.5 pt from "‹ Voice"; 20.2 pt small, measured on one title only, so ±3 pt).
@MainActor func buttonFrame(_ host: NSView, title: String) -> NSRect? {
  let hits = descendants(host).compactMap { $0 as? NSButton }.filter { $0.title == title || $0.accessibilityLabel() == title }
  if hits.count == 1, let b = hits.first { return b.convert(b.bounds, to: nil) }
  return hits.isEmpty ? focusRingFrame(host, title: title) : nil
}

/// The one focus ring under `host` as wide as a SwiftUI push button titled `title` (`small`: `.controlSize(.small)`), in
/// window coordinates; nil when none or several.
@MainActor func focusRingFrame(_ host: NSView, title: String, small: Bool = false) -> NSRect? {
  let font = NSFont.systemFont(ofSize: small ? NSFont.smallSystemFontSize : NSFont.systemFontSize)
  let want = Double((title as NSString).size(withAttributes: [.font: font]).width) + (small ? 20.2 : 24.4)
  let rings = descendants(host).filter { String(describing: type(of: $0)) == "_FocusRingView" }
    .map { $0.convert($0.bounds, to: nil) }.filter { abs(Double($0.width) - want) <= (small ? 3 : 1) }
  return rings.count == 1 ? rings[0] : nil
}

/// A click (down, up) at the middle of `r` (window coordinates) in an ordered-in offscreen panel: how a SwiftUI-drawn
/// button is pressed here.
@MainActor func click(_ panel: NSPanel, _ r: NSRect) {
  mouse(panel, .leftMouseDown, NSPoint(x: r.midX, y: r.midY))
  mouse(panel, .leftMouseUp, NSPoint(x: r.midX, y: r.midY))
}

/// `view` laid out in an OffscreenWindow `width` wide and 260 pt tall; `body` gets the host; then the window goes.
@MainActor func inHeaderWindow(_ view: AnyView, width: CGFloat, _ body: (NSView) -> Void) {
  let host = NSHostingView(rootView: view.frame(width: width, height: 260, alignment: .top))
  host.frame = NSRect(x: 0, y: 0, width: width, height: 260)
  let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
  win.contentView = host
  host.layoutSubtreeIfNeeded()
  spin(0.1)
  body(host)
  win.contentView = nil
}

MainActor.assumeIsolated {
  // In Live the old page picker moved with the status line, so a click landed on another page. The Rack button and
  // Back sit on their header's first row: their frames must not change with the status or the notices below them, at
  // 396 and 420 pt (Live's minimum), 600 pt (the default) and 900 pt, and nothing may reach past the window.
  let short = load("snapshot-running")
  var long = short
  long.bridge.state = .error
  long.bridge.error = "ES-8 buffer too large for Live's block (512 frames against 64)"
  var wrapping = long
  wrapping.bridge.error = "config: ES-8 over USB plays on device outputs 1–8 and inputs 1–4, but its saved channels are the Clarett's "
    + "ADAT ones (outs 11–18, ins 13–16): on the Hardware page, use the ES-8's USB channels"
  var order = short
  order.bridge.renderOrder = BridgeStatus.beforeHost
  var wide = short
  wide.instance.label = "鍵盤とシンセサイザーのリード音色トラック名"   // 20 CJK characters, inside the 64-byte label
  let unreadable: @MainActor (RackBridgeState) -> Void = { $0.applySnapshot(Data("{}".utf8)) }
  // Phase D: the Rack button's mark while a setup draft is not applied must not move it.
  let draft: @MainActor (RackBridgeState) -> Void = { st in
    st.setHardwareView { $0.edit { $0.liveDevice = DraftLiveDevice() } }
    if st.rackBar == nil { fail("the header's draft fixture shows no Rack bar") }
  }
  var compared = 0
  var found = 0
  @MainActor func check(_ what: String, width: CGFloat, _ make: () -> AnyView, _ states: [(String, Snapshot, (@MainActor (RackBridgeState) -> Void)?)],
                        title: @MainActor (RackBridgeState) -> String) {
    var frames: [(String, NSRect)] = []
    for (name, snap, after) in states {
      let st = RackBridgeState()
      st.applySnapshot(try! JSONEncoder().encode(snap))
      after?(st)
      let t = title(st)
      inHeaderWindow(AnyView(make().environmentObject(st)), width: width) { host in
        let past = pastTheWindow(host, width: width)
        if !past.isEmpty { fail("\(what) at \(Int(width)) pt, \(name): \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))") }
        guard let r = buttonFrame(host, title: t) else {
          fail("\(what) at \(Int(width)) pt, \(name): no single button titled \(t)")
          return
        }
        found += 1
        if r.maxX > width { fail("\(what) at \(Int(width)) pt, \(name): \(t) reaches x = \(r.maxX)") }
        frames.append((name, r))
      }
    }
    guard let first = frames.first else { return }
    for f in frames.dropFirst() {
      compared += 1
      if f.1 != first.1 { fail("\(what) at \(Int(width)) pt: \(first.0) puts the button at \(first.1), \(f.0) at \(f.1)") }
    }
  }
  let backOnHub: @MainActor (RackBridgeState) -> String = { st in
    "‹ " + (Place.rack.backTitle(label: st.snapshot?.instance.label ?? "", width: ButtonTitle.width) ?? "")
  }
  for width in [396.0, 420.0, 600.0, 900.0] {
    check("instance header", width: width, { AnyView(InstanceHeader()) },
          [("short", short, nil), ("long", long, nil), ("wrapping", wrapping, nil), ("a setup draft", short, draft),
           ("crowded notices", crowdedFixture(), nil)],
          title: { _ in "Rack" })
    check("rack header", width: width, { AnyView(RackHeader(place: .rack)) },
          [("no notice", short, nil), ("a notice", order, nil), ("unreadable", short, unreadable),
           ("crowded notices", crowdedFixture(), nil)], title: backOnHub)
    check("rack header, wide label", width: width, { AnyView(RackHeader(place: .rack)) }, [("wide", wide, nil)], title: backOnHub)
    check("rack header on a page", width: width, { AnyView(RackHeader(place: .setup(focus: nil))) },
          [("no notice", short, nil), ("a notice", order, nil), ("unreadable", short, unreadable),
           ("crowded notices", crowdedFixture(), nil)], title: { _ in "‹ Rack" })
    check("rack header on a jack", width: width, { AnyView(RackHeader(place: .jack(port: "es8.out3"))) },
          [("no notice", short, nil), ("a notice", order, nil), ("unreadable", short, unreadable)], title: { _ in "‹ Rack" })
    check("back row", width: width, { AnyView(InstanceBackRow(place: .calibrate(voice: 1))) },
          [("short", short, nil), ("wrapping", wrapping, nil)], title: { _ in "‹ Voice" })
    check("back row, tables", width: width, { AnyView(InstanceBackRow(place: .tables)) },
          [("short", short, nil), ("wrapping", wrapping, nil)], title: { _ in "‹ Voice" })
  }
  if compared == 0 { fail("the header place check compared no frame") }
  print("header places: \(found) buttons found, \(compared) frames compared")
  // Phase D (review round 1): the Rack button's dot as drawn, at 420 pt: absent with no draft, drawn with a pending draft,
  // absent again after Revert setup and after a completed Apply setup (the plug-in's answer, as RackBridge.mm sends it).
  let applied: @MainActor (RackBridgeState) -> Void = { st in
    st.setHardwareView { p in p.edit { $0.liveDevice = DraftLiveDevice() }; _ = p.nextCheck() }
    var checked = short
    checked.studio.check = StudioCheck(serial: 1, error: "")
    st.applySnapshot(try! JSONEncoder().encode(checked))
    st.applyHardware()
    spin(0.2)   // the send delay: the setStudio goes out (to no plug-in)
    var answer = checked
    answer.studio.json = st.hardware.draft.json()
    answer.commandError = nil   // the fixture carries another command's refusal; an Apply completes only without one
    st.applySnapshot(try! JSONEncoder().encode(answer))
  }
  var dots = 0
  for (name, configure, want) in [("no draft", nil, false), ("a setup draft", draft, true),
                                  ("Revert setup", { (st: RackBridgeState) in draft(st); st.revertHardware() }, false),
                                  ("Apply setup", applied, false)] as [(String, (@MainActor (RackBridgeState) -> Void)?, Bool)] {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(short))
    configure?(st)
    if (st.rackBar != nil) != want { fail("the Rack button's dot, \(name): the draft is \(st.rackBar == nil ? "not held" : "held")") }
    inHeaderWindow(AnyView(InstanceHeader().environmentObject(st)), width: 420) { host in
      guard let shown = rackDotShown(host) else { fail("the Rack button's dot, \(name): no Rack button"); return }
      if shown != want { fail("the Rack button's dot, \(name): \(shown ? "drawn" : "not drawn")") }
      dots += 1
    }
  }
  print("the Rack button's dot checked in \(dots) states")
  // Phase E: a notice's Show stays in view and the list keeps 0.2.1's height (72 pt; past it a text is cut short, its
  // tooltip whole): one notice, three, the header crowded (the offline notice above a four-line command refusal, two more
  // under it: the cut leaves some out, shown as "and N more", counted inside the 72 pt) and crowded while playing (the command and the rewind above Live elsewhere's Show), at 396, 420 and 600 pt,
  // on both headers. The one Show button (a small push button) must lie inside the notice area, above the header's bottom
  // padding: a row cut by the list's clip keeps its focus ring where it was laid out, below that line. The list may add
  // no more than its 72 pt and its 8 pt spacing to the header.
  var shows = 0
  var leftOutCases = 0, wholeCases = 0
  for width in [396.0, 420.0, 600.0] {
    for (header, make) in [("instance header", { AnyView(InstanceHeader()) }), ("rack header", { AnyView(RackHeader(place: .rack)) }),
                           ("rack header on a page", { AnyView(RackHeader(place: .setup(focus: nil))) })] as [(String, () -> AnyView)] {
      @MainActor func height(_ snap: Snapshot) -> CGFloat {
        let st = RackBridgeState()
        st.applySnapshot(try! JSONEncoder().encode(snap))
        let fit = NSHostingView(rootView: AnyView(make().environmentObject(st).frame(width: width)))
        fit.layoutSubtreeIfNeeded()
        return fit.fittingSize.height
      }
      let bare = height(problemFixture { _ in })
      for (name, snap) in [("one notice", offlineFixture()), ("three notices", threeFixture()), ("crowded", crowdedFixture()),
                           ("crowded, playing", crowdedPlayingFixture())] {
        let h = height(snap)
        if h - bare > NoticeList.maxHeight + 8.5 {
          fail("\(header) at \(Int(width)) pt, \(name): the notices take \(Int(h - bare)) pt, more than \(Int(NoticeList.maxHeight)) and the spacing")
        }
        let st = RackBridgeState()
        st.applySnapshot(try! JSONEncoder().encode(snap))
        var placed: NoticeStack.Placement?
        inHeaderWindow(AnyView(make().environmentObject(st).environment(\.noticePlacementReporter) { placed = $0 }), width: width) { host in
          // "and N more": shown exactly when the layout left a row out, with the count the model gave.
          let want = Notices.hint(for: Notices.list(for: snap, rack: header != "instance header", place: header == "rack header on a page" ? .setup(focus: nil) : nil), maxHeight: Double(NoticeList.maxHeight), spacing: 4)
          if let p = placed {
            if p.leftOut > 0 { leftOutCases += 1 } else { wholeCases += 1 }
            if p.hintShown != (p.leftOut > 0) || p.leftOut != (want?.count ?? 0) {
              fail("\(header) at \(Int(width)) pt, \(name): \(p.leftOut) of \(p.rows) notices left out, the line \(p.hintShown ? "shown" : "absent"), the model says \(want?.text ?? "no line")")
            }
          } else {
            fail("\(header) at \(Int(width)) pt, \(name): the notice stack placed nothing")
          }
          guard let r = focusRingFrame(host, title: "Show", small: true) else {
            fail("\(header) at \(Int(width)) pt, \(name): no single Show button")
            return
          }
          let listBottom = 260 - h + 12   // window coordinates grow upwards; the header is at the top of the 260 pt window
          if r.minY < listBottom - 1 || r.maxY > 260 || r.maxX > width {
            fail("\(header) at \(Int(width)) pt, \(name): the Show button at \(r) is outside the notice area (its bottom at y \(Int(listBottom)))")
          }
          shows += 1
        }
      }
    }
  }
  print("notices' Show buttons in view: \(shows)")
  if leftOutCases == 0 || wholeCases == 0 { fail("the \"and N more\" check saw \(leftOutCases) cut lists and \(wholeCases) whole ones") }
  // The heights the model assumes for a row, a row with a button and the line (`NoticeFit.lineHeight` ...) are what macOS draws.
  let measure = RackBridgeState()
  func rowHeight(_ v: AnyView) -> Double { Double(NSHostingView(rootView: v).fittingSize.height) }
  let rows: [(String, Double, Double)] = [
    ("a row", rowHeight(AnyView(NoticeRow(notice: Notice(level: .warning, text: "x", action: nil, id: "x")).environmentObject(measure))), NoticeFit.lineHeight),
    ("a row with Show", rowHeight(AnyView(NoticeRow(notice: Notice(level: .warning, text: "x", action: .show(.rack), id: "x")).environmentObject(measure))), NoticeFit.buttonRowHeight),
    ("a row with Restart audio", rowHeight(AnyView(NoticeRow(notice: Notice(level: .warning, text: "x", action: .restartAudio, id: "x")).environmentObject(measure))), NoticeFit.buttonRowHeight),
    ("the line", rowHeight(AnyView(NoticeHintRow(hint: NoticeHint(leftOut: [Notice(level: .info, text: "x", action: nil, id: "x")])))), NoticeFit.hintHeight),
  ]
  for (what, got, assumed) in rows where abs(got - assumed) > 0.5 { fail("\(what) is \(got) pt, the model assumes \(assumed)") }
  print("the model's row heights match the layout's: \(rows.map { $0.1 })")
}
MainActor.assumeIsolated { sectionDone("the Rack button's and Back's place across status lines and notices checked") }

if renderOnly {
  print(failures == 0 ? "render-only run: no failure" : "render-only run: \(failures) failures")
  exit(failures == 0 ? 0 : 1)
}

/// The page's scroll view (the Form's) and its one +T reading field (phase C: a jack's page has one output trim; no other field
/// on the page has that placeholder). SwiftUI builds its accessibility tree only for an accessibility client, so the
/// field is found by its placeholder, not its label.
@MainActor func findField(in host: NSView) -> (NSScrollView, NSTextField)? {
  guard let scroll = descendants(host).compactMap({ $0 as? NSScrollView }).first else { return nil }
  let fields = descendants(host).compactMap { $0 as? NSTextField }.filter { $0.placeholderString?.hasPrefix("+") == true }   // the +T reading's placeholder, "+5 V"
  guard fields.count == 1, let f = fields.first else { print("found \(fields.count) V+ fields, not 1"); return nil }
  return (scroll, f)
}

/// Hosts the jack page of `port` for `st` at 420 x 320 in a non-activating panel off every screen, never made key.
@MainActor func trimPanel(_ st: RackBridgeState, port: String) -> (NSPanel, NSHostingView<AnyView>) {
  let size = CGSize(width: 420, height: 320)
  let page = JackDetailView(port: port).environmentObject(st).frame(width: size.width, height: size.height)
  let host = NSHostingView(rootView: AnyView(page))
  host.frame = NSRect(origin: .zero, size: size)
  let panel = OffscreenPanel(contentRect: host.frame, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = host
  panel.appearance = NSAppearance(named: .darkAqua)
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()   // ordered in (off screen) so its views are live; never key
  if NSScreen.screens.contains(where: { $0.frame.intersects(panel.frame) }) { fail("the harness panel is on a screen: \(panel.frame)") }
  host.layoutSubtreeIfNeeded()
  spin(0.4)
  return (panel, host)
}

/// M4 fixes, Task 3, moved to the jack's page in phase C: the stored reading shows in the V+ field; typing, three
/// snapshot pushes and Return keep the page where it was and store the typed text; another editor on the same store sees
/// an edit at its next push, the snapshot identical.
@MainActor func trimInteraction(_ base: Snapshot) {
  let defaults = UserDefaults(suiteName: "RackBridgeLayoutHarness")!
  for out in [3, 6] {
    for f in [OutputTrimReadings.Field.vPlus, .vMinus] {
      defaults.removeObject(forKey: OutputTrimReadings.key(port: "es8.out\(out)", f))
      defaults.removeObject(forKey: OutputTrimReadings.olderKey(out: out, f))
    }
    defaults.removeObject(forKey: OutputTrimReadings.levelKey(port: "es8.out\(out)"))
  }
  let memory = OutputTrimReadings(defaults: defaults)
  let frontBefore = NSWorkspace.shared.frontmostApplication?.processIdentifier
  // 1. The state, out 6's V+ seeded through the memory, out 6's page at the minimum editor size.
  let st = RackBridgeState(trimReadingsMemory: memory)
  let data = try! JSONEncoder().encode(base)
  st.applySnapshot(data)
  memory.set(port: "es8.out6", .vPlus, "4.94")
  let (panel, host) = trimPanel(st, port: "es8.out6")
  // 2. The field shows the stored reading (no field editor needed).
  guard let (scroll, field) = findField(in: host) else {
    fail("no V+ field on out 6's page")
    return
  }
  if field.stringValue != "4.94" { fail("out 6 V+ shows \"\(field.stringValue)\", not the stored \"4.94\"") }
  // 3. The field mid-page (the page scrolls only when it is taller than the window).
  if let doc = scroll.documentView {
    let r = field.convert(field.bounds, to: doc)
    let clip = scroll.contentView.bounds
    let y = r.midY - clip.height / 2   // the clip view's bounds origin is in the document's coordinates either way
    scroll.contentView.scroll(to: NSPoint(x: clip.minX, y: max(0, min(y, doc.frame.height - clip.height))))
    scroll.reflectScrolledClipView(scroll.contentView)
  }
  spin(0.3)
  let before = scroll.contentView.bounds.origin.y
  // 4. Focus without a key window.
  panel.makeFirstResponder(field)
  spin(0.1)
  if panel.isKeyWindow || NSApp.keyWindow != nil { fail("the harness panel became key") }
  if let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === field {
    // 5. Type one character at the end.
    let end = NSRange(location: (editor.string as NSString).length, length: 0)
    editor.setSelectedRange(end)
    if editor.selectedRange() != end { fail("the field editor's selection is \(editor.selectedRange()), not \(end)") }
    editor.insertText("1", replacementRange: end)
    spin(0.1)
    // 6. Three snapshot pushes that change, 250 ms apart.
    var published = 0
    let sink = st.objectWillChange.sink { published += 1 }
    var snap = base
    for _ in 0..<3 {
      snap.inputs.ports[0].meter.volts += 0.25
      snap.bridge.generation += 1
      st.applySnapshot(try! JSONEncoder().encode(snap))
      spin(0.25)
    }
    sink.cancel()
    if published < 3 { fail("the snapshot pushes published \(published) times, not at least 3") }
    // 7. Return.
    panel.firstResponder?.doCommand(by: #selector(NSResponder.insertNewline(_:)))
    spin(0.3)
    let dy = scroll.contentView.bounds.origin.y - before
    print(String(format: "trim focus scroll: moved %.1f pt", dy))
    if abs(dy) > 4 { fail("scroll") }
    // 8. The typed character reached the stored reading.
    if memory.pair(port: "es8.out6").vPlus != "4.941" { fail("out 6 V+ stored \"\(memory.pair(port: "es8.out6").vPlus)\", not \"4.941\"") }
  } else {
    print("NOT REPRODUCIBLE: no field editor; typing, Return and the scroll are unverified offscreen")
  }
  // 9. Another editor on the same store, on out 3's page, sees an edit at its next push, the snapshot identical.
  let st2 = RackBridgeState(trimReadingsMemory: OutputTrimReadings(defaults: defaults))
  st2.applySnapshot(data)   // records
  let (panel2, host2) = trimPanel(st2, port: "es8.out3")
  var published2 = 0
  let sink2 = st2.objectWillChange.sink { published2 += 1 }
  st.setTrimReading(port: "es8.out3", .vPlus, "4.97", level: 5)
  st2.applySnapshot(data)
  spin(0.2)
  sink2.cancel()
  if published2 != 1 { fail("the second editor published \(published2) times at an identical push, not once") }
  if let (_, f3) = findField(in: host2) {
    if f3.stringValue != "4.97" { fail("the second editor's out 3 V+ shows \"\(f3.stringValue)\", not \"4.97\"") }
  } else {
    fail("no V+ field on out 3's page in the second editor")
  }
  _ = frontBefore   // the owner may switch apps meanwhile: `sectionDone` checks this app never comes to the front
  panel.orderOut(nil)
  panel2.orderOut(nil)
  for out in [3, 6] {
    for f in [OutputTrimReadings.Field.vPlus, .vMinus] { defaults.removeObject(forKey: OutputTrimReadings.key(port: "es8.out\(out)", f)) }
    defaults.removeObject(forKey: OutputTrimReadings.levelKey(port: "es8.out\(out)"))
  }
}

MainActor.assumeIsolated {
  // A Voice on snapshot-running with no panel (the trim on out 6, then out 3).
  var entries = load("snapshot-running")
  entries.instance.role = "voice"
  entries.instance.voice.voices = 2
  entries.calibration.voice = nil
  trimInteraction(entries)
}
MainActor.assumeIsolated { sectionDone("trim interaction checked") }

// MARK: - Codex review (M4 fixes): a slider's typed draft reaches the host when the editor closes

/// RackBridge::CloseEditor's order on a real ParamSlider: a draft typed into the readout (no Return, still focused),
/// then flushPendingEdits, then the delegate dropped (sends stop), then the view torn down (onDisappear). The value
/// must be sent once, before the drop. Needs a field editor to type; without one it says so and checks nothing more.
@MainActor func sliderCloseFlush() {
  var connected = true
  var sent: [Double] = []
  let fine = Int(kParamFine)
  let send: @MainActor (Int, Double) -> Void = { idx, v in if connected && idx == fine { sent.append(v) } }
  let st = RackBridgeState(doEdit: send)
  let size = CGSize(width: 420, height: 60)
  let row = ParamSlider(param: fine, title: "Fine", readout: .fine).environmentObject(st).frame(width: size.width)
  let host = NSHostingView(rootView: AnyView(row))
  host.frame = NSRect(origin: .zero, size: size)
  let panel = OffscreenPanel(contentRect: host.frame, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = host
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  host.layoutSubtreeIfNeeded()
  spin(0.3)
  if st.pendingDrafts.count != 1 { fail("the slider registered \(st.pendingDrafts.count) draft applies, not 1") }
  guard let field = descendants(host).compactMap({ $0 as? NSTextField }).first(where: { $0.isEditable }) else {
    fail("no readout field on the slider")
    return
  }
  panel.makeFirstResponder(field)
  spin(0.1)
  if let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === field {
    editor.selectAll(nil)
    editor.insertText("12", replacementRange: editor.selectedRange())
    spin(0.1)
    if !sent.isEmpty { fail("typing sent \(sent) before the close") }
    st.flushPendingEdits()          // CloseEditor: before dropEditorDelegate
    connected = false               // dropEditorDelegate
    panel.contentView = nil         // the views go: onDisappear (and the focus loss) apply nothing more
    spin(0.2)
    let want = ParamScale.fine.normalized(12)
    if sent != [want] { fail("the close sent \(sent), not [\(want)] once before the delegate drop") }
    if st.pendingDrafts.count != 0 { fail("\(st.pendingDrafts.count) draft applies still registered after the close") }
  } else {
    print("NOT REPRODUCIBLE: no field editor; the slider's close flush is unverified offscreen")
    panel.contentView = nil
  }
  panel.orderOut(nil)
}

MainActor.assumeIsolated { sliderCloseFlush() }
MainActor.assumeIsolated { sectionDone("slider close flush checked") }
/// The same close, after the CV range changed under the mounted slider (0-5 V to +-10 V): the flush must parse the
/// typed 3 with the range now showing (65 %, +3 V), not the one the slider first appeared with (60 %).
final class RangeModel: ObservableObject { @Published var range = "0to5" }
struct RangeSlider: View {
  @ObservedObject var model: RangeModel
  let param: Int
  var body: some View { ParamSlider(param: param, title: "CV", readout: .cv(range: model.range)) }
}

@MainActor func sliderCloseFlushAfterRangeChange() {
  var sent: [Double] = []
  let cv = Int(kParamCv1)
  let st = RackBridgeState(doEdit: { idx, v in if idx == cv { sent.append(v) } })
  let model = RangeModel()
  let size = CGSize(width: 420, height: 60)
  let row = RangeSlider(model: model, param: cv).environmentObject(st).frame(width: size.width)
  let host = NSHostingView(rootView: AnyView(row))
  host.frame = NSRect(origin: .zero, size: size)
  let panel = OffscreenPanel(contentRect: host.frame, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = host
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  host.layoutSubtreeIfNeeded()
  spin(0.3)
  model.range = "pm10"                 // the slot's range changes; the slider stays mounted
  spin(0.3)
  guard let field = descendants(host).compactMap({ $0 as? NSTextField }).first(where: { $0.isEditable }) else {
    fail("no readout field on the CV slider")
    return
  }
  panel.makeFirstResponder(field)
  spin(0.1)
  if let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === field {
    editor.selectAll(nil)
    editor.insertText("3", replacementRange: editor.selectedRange())
    spin(0.1)
    st.flushPendingEdits()
    panel.contentView = nil
    spin(0.2)
    let want = ParamScale.cvPercent.normalized(65)
    if sent != [want] { fail("after a range change the close sent \(sent), not [\(want)] (+3 V on +-10 V)") }
  } else {
    print("NOT REPRODUCIBLE: no field editor; the range-change close flush is unverified offscreen")
    panel.contentView = nil
  }
  panel.orderOut(nil)
}

MainActor.assumeIsolated { sliderCloseFlushAfterRangeChange() }
MainActor.assumeIsolated { sectionDone("slider close flush after a range change checked") }

// MARK: - M6 fix A: the knob's wheel, its first click, its type-in, its column; the numeric field's draft tint

/// A knob's snapshot value; `send` records each edit and, as `RackBridge::OnMessage` does, answers with a snapshot
/// showing it before it returns.
final class KnobModel: ObservableObject {
  @Published var value: Double
  var sent: [Double] = []
  init(_ v: Double) { value = v }
}

struct KnobHost: View {
  @ObservedObject var model: KnobModel
  let title: String
  let scale: KnobScale
  let format: NumericFormat
  var body: some View {
    KnobControl(title: title, value: model.value, scale: scale, format: format) { v in
      model.sent.append(v)
      model.value = v
    }
  }
}

/// `view` in a non-activating panel off every screen, never made key (the first click on a plug-in window that is not
/// key is what a non-key panel gets).
@MainActor func offscreenPanel<V: View>(_ view: V, size: CGSize) -> (NSPanel, NSHostingView<AnyView>) {
  let host = NSHostingView(rootView: AnyView(view.environmentObject(RackBridgeState()).frame(width: size.width, height: size.height)))
  host.frame = NSRect(origin: .zero, size: size)
  let panel = OffscreenPanel(contentRect: host.frame, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = host
  panel.appearance = NSAppearance(named: .darkAqua)
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  host.layoutSubtreeIfNeeded()
  spin(0.4)
  return (panel, host)
}

@MainActor func knobFaces(_ host: NSView) -> [KnobAnchorNSView] {
  descendants(host).compactMap { $0 as? KnobAnchorNSView }.sorted { $0.convert($0.bounds, to: nil).minX < $1.convert($1.bounds, to: nil).minX }
}

@MainActor func mouse(_ panel: NSPanel, _ type: NSEvent.EventType, _ p: NSPoint, clicks: Int = 1) {
  let e = NSEvent.mouseEvent(with: type, location: p, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: panel.windowNumber, context: nil, eventNumber: 0, clickCount: clicks, pressure: 1)!
  panel.sendEvent(e)
  spin(0.03)
}

/// A mouse event through the app's queue (posted, dequeued, sent), so it is `NSApp.currentEvent` while it is handled.
@MainActor func mouseThroughApp(_ panel: NSPanel, _ type: NSEvent.EventType, _ p: NSPoint, flags: NSEvent.ModifierFlags) {
  let e = NSEvent.mouseEvent(with: type, location: p, modifierFlags: flags, timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: panel.windowNumber, context: nil, eventNumber: 0, clickCount: 1, pressure: 1)!
  NSApp.postEvent(e, atStart: false)
  let deadline = Date().addingTimeInterval(1)
  while Date() < deadline {
    // Only the left button's events: draining the rest (AppKit's own) lets the harness become the active app.
    guard let got = NSApp.nextEvent(matching: [.leftMouseDown, .leftMouseDragged, .leftMouseUp], until: Date().addingTimeInterval(0.05),
                                    inMode: .default, dequeue: true) else { continue }
    NSApp.sendEvent(got)
    if got.type == type { break }
  }
  spin(0.03)
}

@MainActor func knobChecks() {
  let size = CGSize(width: 200, height: 120)
  // 1. Codex gate 1 #1, review 1-5 #1: ten wheel lines, one at a time, each answered by a snapshot before the next.
  //    Each must step on from the last (a monitor that kept the value from when the pointer arrived repeats one step).
  let attack = KnobModel(10)
  var (panel, host) = offscreenPanel(KnobHost(model: attack, title: "Attack", scale: .envTime(default: 10), format: .milliseconds), size: size)
  if let wheel = knobFaces(host).first?.anchor?.onWheel {
    for i in 0..<10 {
      if !wheel(KnobWheel.Event(location: .zero, time: Double(i)), 1, false) { fail("wheel line \(i + 1) passed to the page") }
      spin(0.05)
    }
    let rising = zip(attack.sent, attack.sent.dropFirst()).allSatisfy { $0 < $1 }
    if attack.sent.count != 10 || !rising { fail("ten wheel lines over Attack at 10 ms sent \(attack.sent), not ten rising steps") }
  } else {
    fail("no wheel handler on the Attack knob")
  }
  // 2. Review 1-5 #3: the rest of a trackpad gesture that began elsewhere (the page scrolled the knob under the
  //    pointer) passes to the page and turns nothing; one that begins over the knob turns it.
  attack.sent = []
  if let wheel = knobFaces(host).first?.anchor?.onWheel {
    if wheel(KnobWheel.Event(phase: .changed, location: .zero, time: 20), 1, false) { fail("a gesture that began elsewhere was taken") }
    if wheel(KnobWheel.Event(phase: .changed, momentum: true, location: .zero, time: 20.1), 1, false) { fail("another gesture's coasting was taken") }
    spin(0.05)
    if !attack.sent.isEmpty { fail("a gesture that began elsewhere sent \(attack.sent)") }
    _ = wheel(KnobWheel.Event(phase: .began, location: .zero, time: 21), 1, false)
    spin(0.05)
    if attack.sent.count != 1 { fail("a gesture that began over the knob sent \(attack.sent), not one step") }
  }
  panel.contentView = nil
  panel.orderOut(nil)
  // 3. Review 1-5 #2: the knob takes a drag in a window that is not key (the click that would activate it).
  let sustain = KnobModel(70)
  (panel, host) = offscreenPanel(KnobHost(model: sustain, title: "Sustain", scale: .sustain(), format: .percent), size: size)
  if let face = knobFaces(host).first {
    let r = face.convert(face.bounds, to: nil)
    let c = NSPoint(x: r.midX, y: r.midY)
    mouse(panel, .leftMouseDown, c)
    for i in 1...5 { mouse(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y + Double(i) * 4)) }
    mouse(panel, .leftMouseUp, NSPoint(x: c.x, y: c.y + 20))
    spin(0.2)
    if sustain.value != 80 { fail("a 20 pt drag up on Sustain at 70 % in a window not key left it at \(sustain.value), not 80") }
    // 3b. A click focuses the knob (the face is now a button inside): ↑ steps it.
    spin(0.5)
    mouse(panel, .leftMouseDown, c)
    mouse(panel, .leftMouseUp, c)
    spin(0.5)
    let up = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                              windowNumber: panel.windowNumber, context: nil, characters: "\u{F700}",
                              charactersIgnoringModifiers: "\u{F700}", isARepeat: false, keyCode: 126)!
    panel.sendEvent(up)
    spin(0.2)
    if sustain.value != 81 { print("NOT REPRODUCIBLE or FAILED: ↑ after a click left Sustain at \(sustain.value), not 81 (key focus offscreen)") }
    // 4. Codex gate 1 #3, review 1-5 #6: double-click, type 50, Return: the value goes and the type-in closes.
    sustain.sent = []
    spin(0.5)   // past the double-click interval from the drag
    mouse(panel, .leftMouseDown, c, clicks: 1)
    mouse(panel, .leftMouseUp, c, clicks: 1)
    mouse(panel, .leftMouseDown, c, clicks: 2)
    mouse(panel, .leftMouseUp, c, clicks: 2)
    spin(0.4)
    let fields = descendants(host).compactMap { $0 as? NSTextField }.filter { $0.isEditable }
    if fields.count != 1 {
      fail("a double-click on Sustain opened \(fields.count) type-in fields, not 1")
    } else if let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === fields[0] {
      editor.selectAll(nil)
      editor.insertText("50", replacementRange: editor.selectedRange())
      spin(0.1)
      panel.firstResponder?.doCommand(by: #selector(NSResponder.insertNewline(_:)))
      spin(0.3)
      if sustain.sent != [50] { fail("typing 50 and Return sent \(sustain.sent), not [50]") }
      let open = descendants(host).compactMap { $0 as? NSTextField }.filter { $0.isEditable }.count
      if open != 0 { fail("Return left the knob's type-in open") }
      // 4b. Fix C, gate A #7: Escape handed to the field editor as EditorRootView hands it (its keyDown, the event
      //     never reaching the window) drops the typed text and closes the type-in.
      sustain.sent = []
      spin(0.5)
      mouse(panel, .leftMouseDown, c, clicks: 1)
      mouse(panel, .leftMouseUp, c, clicks: 1)
      mouse(panel, .leftMouseDown, c, clicks: 2)
      mouse(panel, .leftMouseUp, c, clicks: 2)
      spin(0.4)
      if let editor = panel.firstResponder as? NSTextView {
        editor.selectAll(nil)
        editor.insertText("20", replacementRange: editor.selectedRange())
        spin(0.1)
        let esc = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                                   windowNumber: panel.windowNumber, context: nil, characters: "\u{1B}",
                                   charactersIgnoringModifiers: "\u{1B}", isARepeat: false, keyCode: 53)!
        editor.keyDown(with: esc)
        spin(0.3)
        if !sustain.sent.isEmpty { fail("Escape in the type-in sent \(sustain.sent), not nothing") }
        let stillOpen = descendants(host).compactMap { $0 as? NSTextField }.filter { $0.isEditable }.count
        if stillOpen != 0 { fail("Escape left the knob's type-in open") }
      } else {
        print("NOT REPRODUCIBLE: the reopened type-in has no field editor offscreen; Escape is unverified")
      }
      // 4c. Fix C, gate A #6: Option-click resets from the click's own flags (a synthetic event's; the keyboard here
      //     holds no key), dispatched as the app dispatches it, so it is NSApp.currentEvent.
      sustain.sent = []
      spin(0.6)
      mouseThroughApp(panel, .leftMouseDown, c, flags: .option)
      mouseThroughApp(panel, .leftMouseUp, c, flags: .option)
      spin(0.6)
      if sustain.sent.last != 70 { fail("Option-click on Sustain sent \(sustain.sent), not the default 70") }
      // 4d. Fix C, gate A #2: a Shift-drag is fine from the drag's own flags: 20 pt up moves 70 % by 1, not 10.
      spin(0.6)
      mouseThroughApp(panel, .leftMouseDown, c, flags: .shift)
      for i in 1...5 { mouseThroughApp(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y + Double(i) * 4), flags: .shift) }
      mouseThroughApp(panel, .leftMouseUp, NSPoint(x: c.x, y: c.y + 20), flags: .shift)
      spin(0.3)
      if sustain.value != 71 { fail("a 20 pt Shift-drag up on Sustain at 70 % left it at \(sustain.value), not 71") }
    } else {
      print("NOT REPRODUCIBLE: the type-in has no field editor offscreen; Return closing it is unverified")
    }
  } else {
    fail("no Sustain knob face")
  }
  panel.contentView = nil
  panel.orderOut(nil)
  // 5. Review 1-5 #7: the knobs beside a time knob stay put as its readout's width changes.
  let a = KnobModel(0.5), d = KnobModel(300)
  let row = HStack(alignment: .top, spacing: 10) {
    KnobHost(model: a, title: "Attack", scale: .envTime(default: 10), format: .milliseconds)
    KnobHost(model: d, title: "Decay", scale: .envTime(default: 300), format: .milliseconds)
  }
  (panel, host) = offscreenPanel(row, size: CGSize(width: 300, height: 120))
  var xs: [CGFloat] = []
  for v in [0.5, 0.512, 450, 1200, 30_000] {
    a.value = v
    spin(0.1)
    host.layoutSubtreeIfNeeded()
    if let decay = knobFaces(host).last { xs.append(decay.convert(decay.bounds, to: nil).minX) }
  }
  if xs.count != 5 || xs.contains(where: { abs($0 - xs[0]) > 0.5 }) { fail("Decay's face moved as Attack's readout changed: x \(xs)") }
  panel.contentView = nil
  panel.orderOut(nil)
  // 6. Review 1-5 #4: a typed, unapplied value tints the field (the same field focused without a draft is not tinted).
  let field = NumericFieldView(title: "Delay", value: 450, format: .milliseconds, width: 80, commit: { _ in })
  (panel, host) = offscreenPanel(field, size: CGSize(width: 120, height: 40))
  if let tf = descendants(host).compactMap({ $0 as? NSTextField }).first(where: { $0.isEditable }) {
    panel.makeFirstResponder(tf)
    spin(0.2)
    if let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === tf {
      let r = tf.convert(tf.bounds, to: host)
      let spot = NSRect(x: r.minX + 4, y: r.midY - 2, width: 6, height: 4)   // left of the trailing-aligned text
      let before = meanColour(host, spot)
      editor.insertText("1", replacementRange: NSRange(location: (editor.string as NSString).length, length: 0))
      spin(0.2)
      let after = meanColour(host, spot)
      let dist = zip(before, after).map { abs($0 - $1) }.max() ?? 0
      if dist < 0.02 { fail(String(format: "the draft tint is invisible: the field's colour moved %.3f", dist)) }
    } else {
      print("NOT REPRODUCIBLE: no field editor; the draft tint is unverified offscreen")
    }
  } else {
    fail("no numeric field")
  }
  panel.contentView = nil
  panel.orderOut(nil)
}

/// The mean RGB of `rect` (in `host`'s coordinates) as `host` draws it.
@MainActor func meanColour(_ host: NSView, _ rect: NSRect) -> [CGFloat] {
  let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
  host.cacheDisplay(in: host.bounds, to: rep)
  let k = CGFloat(rep.pixelsWide) / host.bounds.width
  var sum: [CGFloat] = [0, 0, 0]
  var n: CGFloat = 0
  for x in Int(rect.minX * k)..<Int(rect.maxX * k) {
    for y in Int(rect.minY * k)..<Int(rect.maxY * k) {
      let row = host.isFlipped ? y : rep.pixelsHigh - 1 - y
      guard let c = rep.colorAt(x: x, y: row)?.usingColorSpace(.deviceRGB) else { continue }
      sum[0] += c.redComponent; sum[1] += c.greenComponent; sum[2] += c.blueComponent
      n += 1
    }
  }
  return n == 0 ? sum : sum.map { $0 / n }
}

MainActor.assumeIsolated { knobChecks() }
MainActor.assumeIsolated { sectionDone("knob wheel, first click, type-in, column and draft tint checked") }

// MARK: - Codex gate D 4 (M5 fixes): a Modulators draft and a change of role

/// The dense Voice page in an off-screen panel, Env 2's row open (M6: an Input envelope; its threshold is the row's only
/// field, "Threshold"), and "7" typed into it without Return. `then` gets the state; afterwards the panel goes. The
/// commands the editor sent, as JSON objects, are returned; nil when there is no field editor offscreen.
@MainActor func modulatorDraft(_ base: Snapshot, then: (RackBridgeState) -> Void) -> [[String: Any]]? {
  var sent: [[String: Any]] = []
  let st = RackBridgeState(sendCommand: { data in
    if let o = try? JSONSerialization.jsonObject(with: data) as? [String: Any] { sent.append(o) }
  })
  st.applySnapshot(try! JSONEncoder().encode(base))
  st.revealModulator("env2")
  let size = CGSize(width: 520, height: 2400)
  let host = NSHostingView(rootView: AnyView(RackBridgeRootView(state: st).frame(width: size.width, height: size.height)))
  host.frame = NSRect(origin: .zero, size: size)
  let panel = OffscreenPanel(contentRect: host.frame, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = host
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  host.layoutSubtreeIfNeeded()
  spin(0.4)
  defer {
    panel.contentView = nil
    spin(0.2)
    panel.orderOut(nil)
  }
  let rates = descendants(host).compactMap { $0 as? NSTextField }.filter { $0.placeholderString == "Threshold" && $0.isEnabled }
  guard rates.count == 1 else {
    fail("found \(rates.count) enabled threshold fields on the dense Voice page, not 1 (Env 2)")
    return nil
  }
  panel.makeFirstResponder(rates[0])
  spin(0.1)
  guard let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === rates[0] else { return nil }
  editor.selectAll(nil)
  editor.insertText("7", replacementRange: editor.selectedRange())
  spin(0.1)
  if !sent.isEmpty { fail("typing the Env 2 threshold sent \(sent) before any commit") }
  then(st)
  spin(0.3)
  panel.contentView = nil   // the fields' onDisappear: a draft still open commits now
  spin(0.2)
  return sent
}

MainActor.assumeIsolated {
  let voice = load("snapshot-modulators")
  // 1. A state load switches the role to CV under the open draft: the Voice page goes, and its field's commit must
  //    not edit the CV role's Env 2.
  var cv = voice
  cv.instance.role = "cv"
  if let sent = modulatorDraft(voice, then: { $0.applySnapshot(try! JSONEncoder().encode(cv)) }) {
    let mods = sent.filter { $0["cmd"] as? String == "setModulator" }
    if !mods.isEmpty { fail("after a state load to CV the Voice draft sent \(mods)") }
  } else {
    print("NOT REPRODUCIBLE: no field editor; the Modulators draft across a state load is unverified offscreen")
  }
  // 2. An explicit role switch: the draft applies first, to the Voice envelope it was typed for, then setRole goes out.
  if let sent = modulatorDraft(voice, then: { $0.setRole("cv") }) {
    let cmds = sent.map { $0["cmd"] as? String ?? "?" }
    if cmds != ["setModulator", "setRole"] { fail("the role switch sent \(cmds), not [setModulator, setRole]") }
    if let m = sent.first, m["index"] as? Int != 2 || m["thresholdV"] as? Double != 7 || m["kind"] as? String != "env" {
      fail("the flushed draft sent \(m), not Env 2's threshold at 7 V")
    }
  } else {
    print("NOT REPRODUCIBLE: no field editor; the Modulators draft before a role switch is unverified offscreen")
  }
  // 3. Codex plan round 2 #2: a same-role recall (the state-load count moves, the field stays) drops the open draft;
  //    a new one typed after it applies at the editor's close flush, through the field's current commit.
  var recalled = voice
  recalled.stateLoads += 1
  recalled.instance.voice.mod.env[1].thresholdV = 2
  if let sent = modulatorDraft(voice, then: { st in
    st.applySnapshot(try! JSONEncoder().encode(recalled))
    spin(0.2)
    guard let panel = NSApp.windows.first(where: { $0 is OffscreenPanel && $0.isVisible }),
          let editor = panel.firstResponder as? NSTextView else {
      fail("no field editor after the recall")
      return
    }
    editor.selectAll(nil)
    editor.insertText("8", replacementRange: editor.selectedRange())
    spin(0.1)
    st.pendingDrafts.flush()   // the close flush (RackBridge::CloseEditor), before the views go
    spin(0.1)
  }) {
    let mods = sent.filter { $0["cmd"] as? String == "setModulator" }
    if mods.contains(where: { $0["thresholdV"] as? Double == 7 }) { fail("the draft typed before the recall was applied: \(mods)") }
    if !mods.contains(where: { $0["thresholdV"] as? Double == 8 && $0["expectStateLoads"] as? Int == recalled.stateLoads }) {
      fail("the draft typed after the recall was lost at the close flush: \(sent)")
    }
  } else {
    print("NOT REPRODUCIBLE: no field editor; the Modulators draft after a recall is unverified offscreen")
  }
  // 4. Codex plan round 3 #4: an unmounted page keeps none of its fields' and knobs' close-flush callbacks alive.
  final class WeakBox { weak var box: LatestCallback?; init(_ b: LatestCallback) { box = b } }
  var made: [WeakBox] = []
  LatestCallback.made = { made.append(WeakBox($0)) }
  autoreleasepool { _ = modulatorDraft(voice, then: { _ in }) }
  LatestCallback.made = nil
  spin(1.5)
  let alive = made.filter { $0.box != nil }.count
  if made.isEmpty { fail("the dense Voice page made no close-flush callbacks: the check saw nothing") }
  if alive > 0 { fail("\(alive) close-flush callbacks outlived their page") }
}
MainActor.assumeIsolated { sectionDone("modulator drafts across a role change checked") }

// MARK: - Instance and Rack, phase A: navigation through the adapter (RackBridgeState.go, design §4.1)

/// Holds the state for a `sendCommand` closure made before it.
final class StateBox { weak var st: RackBridgeState? }

@MainActor func commandObject(_ data: Data) -> [String: Any] {
  ((try? JSONSerialization.jsonObject(with: data)) as? [String: Any]) ?? [:]
}
@MainActor func commandName(_ data: Data) -> String { commandObject(data)["cmd"] as? String ?? "?" }

MainActor.assumeIsolated {
  // 1. go while busy, with an unreadable snapshot, or with none does nothing: no typed draft applied (the adapter's own
  //    guard comes before its flush, and EditorCore.go refuses too, so only a draft and the commands sent show it), no
  //    command sent, the place unchanged.
  let running = load("snapshot-running")
  @MainActor func refused(_ what: String, _ setup: @MainActor (RackBridgeState) -> Void) {
    var sent: [String] = []
    let st = RackBridgeState(sendCommand: { sent.append(commandName($0)) })
    setup(st)
    var applied = 0
    _ = st.pendingDrafts.register { applied += 1 }
    let before = st.place
    sent.removeAll()
    st.go(.rack)
    if applied != 0 { fail("go(.rack) \(what) applied the typed drafts (\(applied) runs)") }
    if !sent.isEmpty { fail("go(.rack) \(what) sent \(sent)") }
    if st.place != before { fail("go(.rack) \(what) moved the editor to \(st.place)") }
  }
  refused("while busy") { st in
    st.applySnapshot(try! JSONEncoder().encode(running))
    st.send(.restart)
    if st.editable { fail("the busy fixture is editable") }
  }
  refused("with an unreadable snapshot") { st in
    st.applySnapshot(try! JSONEncoder().encode(running))
    st.applySnapshot(Data("{}".utf8))
    if st.editable { fail("the unreadable fixture is editable") }
  }
  refused("with no snapshot") { st in
    if st.snapshot != nil { fail("the no-snapshot fixture has a snapshot") }
  }

  // 2. A snapshot re-entering during a cleanup's send finds the new place, and moves nothing back. The fixture shows an
  //    input trim run on ES-8 in 1; here the level is armed on ES-8 out 2 and the panel is open on voice 1.
  var s = running
  s.instance.role = "voice"
  s.instance.voice.voices = 1
  s.test = TestLevel(port: "es8.out2", volts: 5)
  s.calibration.voice = 1
  s.calibration.phase = .idle
  s.calibration.holder = CalibrationHolder(instanceId: s.instanceId, voice: 1, label: s.instance.label)
  var answer = s
  answer.test = nil   // the release's answer: the panel and the trim run still show
  let box = StateBox()
  var seen: [(String, Place?)] = []
  let st = RackBridgeState(sendCommand: { data in
    let cmd = commandName(data)
    seen.append((cmd, box.st?.place))
    if cmd == "testLevel" { box.st?.applySnapshot(try! JSONEncoder().encode(answer)) }   // pushed inside the send, as the plug-in does
  })
  box.st = st
  st.applySnapshot(try! JSONEncoder().encode(s))
  st.go(.rack)
  st.go(.jack(port: "es8.out2"))   // phase C: the rack's maintenance place
  seen = []
  st.go(.rack)
  let names = seen.map { $0.0 }
  if names != ["testLevel", "closeCalibration", "closeInputTrim"] { fail("leaving ES-8 out 2's page sent \(names)") }
  if seen.contains(where: { $0.1 != .rack }) { fail("a cleanup went out before the place changed: \(seen)") }
  if st.place != .rack { fail("after the re-entrant snapshot the editor is at \(st.place), not the hub") }
}
MainActor.assumeIsolated { sectionDone("go while busy and a re-entrant cleanup snapshot checked") }

MainActor.assumeIsolated {
  // 3. A restart sent from a jack's page (phase C; phase A: the hub's Calibrate page), through the adapter: the label
  //    and the cleanups go out after busy is stored (sentAt nil); each one's answer re-enters and neither clears busy nor
  //    completes the outstanding Apply (HardwarePage.follow); the restart goes out after the delay with sentAt set, and
  //    its answer completes both.
  let box = StateBox()
  var s = load("snapshot-running")   // a level on ES-8 out 3, an aborted panel on voice 1, a trim run shown on ES-8 in 1
  s.instance.label = "Clock A"
  s.instance.labelFollowsTrack = false
  var answer = s
  answer.test = nil
  answer.calibration = CalibrationStatus()
  answer.trim = TrimRunStatus()
  answer.instance.label = "Bass"
  var order: [String] = []
  var problems: [String] = []
  let st = RackBridgeState(sendCommand: { data in
    let cmd = commandName(data)
    order.append(cmd)
    guard let st = box.st else { return }
    if cmd == "restart" {
      if st.core.busy?.sentAt == nil { problems.append("the restart went out with busy \(String(describing: st.core.busy))") }
      st.applySnapshot(try! JSONEncoder().encode(answer))   // its answer, pushed inside the send
      return
    }
    if st.core.busy == nil || st.core.busy?.sentAt != nil { problems.append("\(cmd) went out with busy \(String(describing: st.core.busy))") }
    st.applySnapshot(try! JSONEncoder().encode(answer))
    if st.core.busy == nil { problems.append("\(cmd)'s answer cleared busy before the restart went out") }
    if !st.hardware.applyPending { problems.append("\(cmd)'s answer completed the outstanding Apply") }
  })
  box.st = st
  st.applySnapshot(try! JSONEncoder().encode(s))
  st.go(.rack)
  st.go(.jack(port: "es8.out3"))
  st.labelDraft = "Bass"
  st.setHardwareView { $0.applied() }   // an Apply outstanding, as applyHardware leaves it just before its send
  order = []
  st.send(.restart)
  if order != ["setLabel", "testLevel", "closeCalibration", "closeInputTrim"] { fail("Restart audio sent \(order) as busy was raised") }
  spin(0.3)   // the tick: the restart goes out
  if order.last != "restart" { fail("the restart did not go out after the delay: \(order)") }
  if st.core.busy != nil { fail("the restart's answer left busy raised") }
  if st.hardware.applyPending { fail("the restart's answer did not complete the Apply") }
  for p in problems { fail(p) }
}
MainActor.assumeIsolated { sectionDone("a restart's cleanups through the adapter checked") }

/// 4. A threshold typed on the dense Voice page (no Return) is applied by Rack, before the place changes, once, with
/// its own payload. Returns false when no field editor exists offscreen.
@MainActor func rackAndBackFlush() -> Bool {
  let box = StateBox()
  var sent: [(cmd: String, o: [String: Any], place: Place?)] = []
  let st = RackBridgeState(sendCommand: { data in
    let o = commandObject(data)
    sent.append((o["cmd"] as? String ?? "?", o, box.st?.place))
  })
  box.st = st
  let snap = load("snapshot-modulators")
  st.applySnapshot(try! JSONEncoder().encode(snap))
  st.revealModulator("env2")
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: CGSize(width: 520, height: 2400))
  defer {
    panel.contentView = nil
    spin(0.2)
    panel.orderOut(nil)
  }
  guard let field = descendants(host).compactMap({ $0 as? NSTextField })
    .first(where: { $0.placeholderString == "Threshold" && $0.isEnabled }) else {
    fail("no enabled Env 2 threshold field on the dense Voice page")
    return true
  }
  panel.makeFirstResponder(field)
  spin(0.1)
  guard let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === field else { return false }
  editor.selectAll(nil)
  editor.insertText("7", replacementRange: editor.selectedRange())
  spin(0.1)
  if !sent.isEmpty { fail("typing the threshold sent \(sent.map { $0.cmd }) before Rack") }
  st.go(.rack)
  spin(0.3)
  let mods = sent.filter { $0.cmd == "setModulator" }
  if mods.count != 1 { fail("Rack with a typed threshold sent \(sent.map { $0.cmd }), not one setModulator") }
  if let m = mods.first {
    if m.place != .role { fail("the draft went out at \(String(describing: m.place)), after the place changed") }
    if m.o["kind"] as? String != "env" || m.o["index"] as? Int != 2 || m.o["thresholdV"] as? Double != 7 {
      fail("the flushed draft sent \(m.o), not Env 2's threshold at 7 V")
    }
    if m.o["expectRole"] as? String != snap.instance.role || m.o["expectStateLoads"] as? Int != snap.stateLoads {
      fail("the flushed draft carries the stamp \(String(describing: m.o["expectRole"])) / \(String(describing: m.o["expectStateLoads"]))")
    }
  }
  if st.place != .rack { fail("Rack went to \(st.place)") }
  st.go(.role)
  spin(0.3)
  panel.contentView = nil   // the page's fields go: nothing more may commit
  spin(0.2)
  if sent.filter({ $0.cmd == "setModulator" }).count != 1 { fail("Back or the teardown sent the draft again: \(sent.map { $0.cmd })") }
  return true
}

MainActor.assumeIsolated {
  if rackAndBackFlush() { sectionDone("a typed draft applied by Rack checked") }
  else { notCheckedOffscreen("a typed threshold applied by Rack (no field editor)"); sectionDone("a typed draft applied by Rack") }
}

/// 5. The label typed without Return is committed when Rack takes the instance header away: one setLabel, the draft
/// cleared, the hub's Back reading the new label, nothing more after Back and the teardown. `clear`: the field emptied
/// to follow the track name again. Returns false when no field editor exists offscreen.
@MainActor func labelAcrossRack(clear: Bool) -> Bool {
  let box = StateBox()
  var sent: [[String: Any]] = []
  let st = RackBridgeState(sendCommand: { data in
    let o = commandObject(data)
    sent.append(o)
    if o["cmd"] as? String == "setLabel", let st = box.st, var a = st.snapshot {   // the plug-in's answer, inside the send
      let typed = o["label"] as? String ?? ""
      a.instance.label = typed.isEmpty ? "Track 1" : typed
      a.instance.labelFollowsTrack = typed.isEmpty
      st.applySnapshot(try! JSONEncoder().encode(a))
    }
  })
  box.st = st
  var s = load("snapshot-running")
  s.instance.label = clear ? "Bass" : "Clock A"
  s.instance.labelFollowsTrack = false
  st.applySnapshot(try! JSONEncoder().encode(s))
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.2)
    panel.orderOut(nil)
  }
  guard let field = descendants(host).compactMap({ $0 as? NSTextField }).first(where: { $0.placeholderString == "Track name" }) else {
    fail("no label field in the instance header")
    return true
  }
  panel.makeFirstResponder(field)
  spin(0.1)
  guard let editor = panel.firstResponder as? NSTextView, (editor.delegate as AnyObject?) === field else { return false }
  editor.selectAll(nil)
  if clear { editor.delete(nil) } else { editor.insertText("Bass", replacementRange: editor.selectedRange()) }
  spin(0.1)
  if !sent.isEmpty { fail("typing the label sent \(sent) before Rack") }
  if let rack = descendants(host).compactMap({ $0 as? NSButton }).first(where: { $0.title == "Rack" }) {
    rack.performClick(nil)
  } else if let r = focusRingFrame(host, title: "Rack") {
    click(panel, r)   // the SwiftUI-drawn button, clicked where it is
  } else {
    notCheckedOffscreen("the Rack button's own click (no AppKit button); the label commit checked through RackBridgeState.go")
    st.go(.rack)
  }
  spin(0.3)
  let want = clear ? "" : "Bass"
  let labels = sent.filter { $0["cmd"] as? String == "setLabel" }
  if labels.count != 1 || labels.first?["label"] as? String != want { fail("Rack after typing the label sent \(labels), not one setLabel \"\(want)\"") }
  if let d = st.labelDraft { fail("the label draft \"\(d)\" stayed after Rack") }
  if st.place != .rack { fail("Rack went to \(st.place)") }
  let back = "Back to \"\(clear ? "Track 1" : "Bass")\""
  if Place.rack.backTitle(label: st.snapshot?.instance.label ?? "", width: ButtonTitle.width) != back {
    fail("the hub's Back would read \(String(describing: Place.rack.backTitle(label: st.snapshot?.instance.label ?? "", width: ButtonTitle.width))), not \(back)")
  }
  if buttonFrame(host, title: "‹ " + back) == nil { fail("no button titled ‹ \(back) in the rack header") }
  st.go(.role)
  spin(0.3)
  panel.contentView = nil
  spin(0.2)
  if sent.filter({ $0["cmd"] as? String == "setLabel" }).count != 1 { fail("Back or the teardown committed the label again: \(sent)") }
  return true
}

MainActor.assumeIsolated {
  var driven = 0
  for clear in [false, true] {
    if labelAcrossRack(clear: clear) { driven += 1 }
    else { notCheckedOffscreen("a label \(clear ? "cleared" : "typed") without Return, committed by Rack (no field editor)") }
  }
  sectionDone(driven == 2 ? "the label committed by Rack checked" : "the label committed by Rack (\(driven) of 2 driven)")
}

/// 6. Calibrate… on a voice row, the plug-in opens the panel, Back: openCalibration, then closeCalibration and
/// closeInputTrim, once each; no late close from the page's teardown. The buttons are pressed through accessibility when SwiftUI built the tree
/// offscreen, else the sequence runs through RackBridgeState.go and the buttons' wiring is a Live item.
MainActor.assumeIsolated {
  var s = load("snapshot-running")
  s.instance.role = "voice"
  s.instance.voice.voices = 1
  s.calibration = CalibrationStatus()   // no panel; voice 1 plays on ES-8 out 3
  s.test = nil                          // nothing else for Back to end
  s.trim = TrimRunStatus()
  guard VoiceCalibration.button(s, voice: 1).enabled else {
    fail("voice 1 of the fixture cannot calibrate: \(VoiceCalibration.button(s, voice: 1))")
    return
  }
  var open = s
  open.calibration.voice = 1
  open.calibration.holder = CalibrationHolder(instanceId: s.instanceId, voice: 1, label: s.instance.label)
  var cmds: [String] = []
  let st = RackBridgeState(sendCommand: { cmds.append(commandName($0)) })
  st.applySnapshot(try! JSONEncoder().encode(s))
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: CGSize(width: 600, height: 560))
  if let ax = axElement(host, "Calibrate voice 1") { _ = ax.accessibilityPerformPress() }
  else if let r = focusRingFrame(host, title: "Calibrate…", small: true) { click(panel, r) }
  else {
    notCheckedOffscreen("the voice row's Calibrate… button (no accessibility element); its sequence checked through RackBridgeState.go")
    st.go(.calibrate(voice: 1))
  }
  spin(0.2)
  if cmds != ["openCalibration"] || st.place != .calibrate(voice: 1) { fail("Calibrate… sent \(cmds) and went to \(st.place)") }
  if calibratePageKind(st, voice: 1) != "opening" { fail("before the plug-in's answer the page shows \(calibratePageKind(st, voice: 1))") }
  st.applySnapshot(try! JSONEncoder().encode(open))   // the plug-in opened the panel
  spin(0.3)
  if st.calibrationRequest != .open || calibratePageKind(st, voice: 1) != "panel" {
    fail("after the plug-in's answer the request is \(String(describing: st.calibrationRequest)), the page \(calibratePageKind(st, voice: 1))")
  }
  if let b = descendants(host).compactMap({ $0 as? NSButton }).first(where: { $0.title == "‹ Voice" }) { b.performClick(nil) }
  else if let r = focusRingFrame(host, title: "‹ Voice") { click(panel, r) }
  else if let ax = axElement(host, "Back to the Voice page") { _ = ax.accessibilityPerformPress() }
  else {
    notCheckedOffscreen("the Back row's button (no AppKit button, no accessibility element); Back checked through RackBridgeState.go")
    st.go(.role)
  }
  spin(0.2)
  st.applySnapshot(try! JSONEncoder().encode(s))      // the panel closed
  spin(0.3)
  if cmds != ["openCalibration", "closeCalibration", "closeInputTrim"] {
    fail("Calibrate… then Back sent \(cmds), not openCalibration then the two closes once")
  }
  if st.place != .role { fail("Back went to \(st.place)") }
  panel.contentView = nil
  spin(0.2)
  if cmds.count != 3 { fail("the page's teardown sent \(cmds.dropFirst(3))") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("Calibrate… then Back checked") }

/// 7. Escape and ⌘Z through the unchanged AppKit root (`EditorRootView.performEditKey`) while each place is mounted: ⌘Z
/// with an edit in the history is the editor's and sends the restore; Escape with nothing open is Live's (not consumed);
/// neither moves the place.
MainActor.assumeIsolated {
  var sent: [String] = []
  let st = RackBridgeState(sendCommand: { sent.append(commandName($0)) })
  let snap = load("snapshot-modulators")
  st.applySnapshot(try! JSONEncoder().encode(snap))
  let frame = NSRect(x: 0, y: 0, width: 600, height: 560)
  let root = EditorRootView(frame: frame)
  root.onUndo = { redo in redo ? st.redo() : st.undo() }
  let host = NSHostingView(rootView: RackBridgeRootView(state: st).frame(width: frame.width, height: frame.height))
  host.frame = root.bounds
  root.addSubview(host)
  let panel = OffscreenPanel(contentRect: frame, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = root
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  root.layoutSubtreeIfNeeded()
  spin(0.4)
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  let esc = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: panel.windowNumber, context: nil, characters: "\u{1B}", charactersIgnoringModifiers: "\u{1B}",
                             isARepeat: false, keyCode: 53)!
  var places: [Place] = [.role, .rack, .setup(focus: nil), .audio(focus: nil), .diagnostics, .jack(port: "es8.out1"), .tables]
  if VoiceCalibration.button(snap, voice: 1).enabled { places.append(.calibrate(voice: 1)) }
  else { notCheckedOffscreen("Escape and ⌘Z on a voice's calibration page (voice 1 of snapshot-modulators cannot calibrate)") }
  var undos = 0, escapes = 0
  for (i, p) in places.enumerated() {
    // Through the role page first: a calibration place is not entered straight from another one (`go` refuses it),
    // and the list has the hub's Calibrate, then the tables, then a voice's calibration page.
    if st.place != .role { st.go(.role); spin(0.2) }
    st.go(p)
    spin(0.3)
    guard st.place == p else { fail("could not reach \(p) for the keys"); continue }
    panel.makeFirstResponder(nil)
    sent = []
    st.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 0.37 + Double(i)))   // an edit for ⌘Z, as a knob sends it
    if !sent.contains("setModulator") { fail("the edit on \(p) sent \(sent)"); continue }
    if !root.performEditKey(commandZ(panel)) { fail("⌘Z on \(p) was not the editor's") }
    if !sent.contains("restoreModulation") { fail("⌘Z on \(p) sent \(sent), no restore") }
    if st.place != p { fail("⌘Z moved the editor from \(p) to \(st.place)") }
    undos += 1
    if esc.window === panel {
      if root.performEditKey(esc) { fail("Escape with nothing open on \(p) was consumed: it must stay Live's") }
      if st.place != p { fail("Escape moved the editor from \(p) to \(st.place)") }
      escapes += 1
    }
  }
  if undos == 0 { fail("⌘Z was checked on no place") }
  if escapes == 0 { notCheckedOffscreen("Escape on each place (the key event names no window offscreen)") }
  print("keys on the levels: ⌘Z on \(undos) places, Escape on \(escapes)")
}
MainActor.assumeIsolated { sectionDone("Escape and ⌘Z on each place checked") }

// MARK: - Instance and Rack, phase B: the calibration page and the tables through the adapter

/// A `RackBridgeState` on a scripted plug-in: each command's name goes into `sent`; `answer` (by command name) gives the
/// snapshot the plug-in pushes inside the send, as RackBridge.mm's OnMessage does; nil pushes none.
@MainActor final class ScriptedEditor {
  var sent: [String] = []
  var answer: (String) -> Snapshot? = { _ in nil }
  private(set) var st: RackBridgeState!

  init(_ first: Snapshot) {
    st = RackBridgeState(sendCommand: { [unowned self] data in
      let cmd = commandName(data)
      self.sent.append(cmd)
      if let s = self.answer(cmd) { self.st.applySnapshot(try! JSONEncoder().encode(s)) }
    })
    push(first)
  }

  func push(_ s: Snapshot) { st.applySnapshot(try! JSONEncoder().encode(s)) }
}

/// snapshot-running as a Voice with `voices` voices (voice 1 on ES-8 out 3, voice 2 on ES-8 out 2), with no panel, no
/// test level, no input trim run and no command error: nothing for Back to end but what the check opens.
@MainActor func calibrationFixture(voices: Int = 1) -> Snapshot {
  var s = load("snapshot-running")
  s.instance.role = "voice"
  s.instance.voice.voices = voices
  s.calibration = CalibrationStatus()
  s.test = nil
  s.trim = TrimRunStatus()
  s.commandError = nil
  return s
}

/// `s` with this instance's panel open on `voice`, holding the run.
@MainActor func withPanel(_ s: Snapshot, voice: Int) -> Snapshot {
  var o = s
  o.calibration.voice = voice
  o.calibration.phase = .idle
  o.calibration.holder = CalibrationHolder(instanceId: s.instanceId, voice: voice, label: s.instance.label)
  return o
}

/// The Back row's button pressed: a click at its focus ring, else through the adapter (a Live item).
@MainActor func pressBack(_ panel: NSPanel, _ host: NSView, _ st: RackBridgeState) {
  if let r = focusRingFrame(host, title: "‹ Voice") { click(panel, r) }
  else {
    notCheckedOffscreen("the Back row's button (no focus ring); Back checked through RackBridgeState.go")
    st.go(.role)
  }
  spin(0.2)
}

MainActor.assumeIsolated {
  // 8. Calibrate… refused by the plug-in (another instance took the run): the page stays and shows the refusal; a later
  //    command's snapshot clears commandError (and the header's notice) but not the page's text; Back sends the two
  //    closes once (no-ops at the plug-in), and nothing more at the page's teardown.
  let s = calibrationFixture()
  var refusal = s
  refusal.commandError = "openCalibration: voice 2 of 'Bass' is calibrating"
  refusal.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass")
  var later = refusal
  later.commandError = nil
  let ed = ScriptedEditor(s)
  ed.answer = { cmd in cmd == "openCalibration" ? refusal : cmd == "setLabel" ? later : nil }
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  if let r = focusRingFrame(host, title: "Calibrate…", small: true) { click(panel, r) }
  else {
    notCheckedOffscreen("the voice row's Calibrate… button (no focus ring); the refusal checked through RackBridgeState.go")
    ed.st.go(.calibrate(voice: 1))
  }
  spin(0.2)
  let want = CalibrationRequest.refused("voice 2 of 'Bass' is calibrating")
  if ed.sent != ["openCalibration"] || ed.st.place != .calibrate(voice: 1) { fail("Calibrate… sent \(ed.sent) and went to \(ed.st.place)") }
  if ed.st.calibrationRequest != want { fail("the refused open left the request \(String(describing: ed.st.calibrationRequest))") }
  if calibratePageKind(ed.st, voice: 1) != "refused" { fail("the refused page shows \(calibratePageKind(ed.st, voice: 1))") }
  ed.st.labelDraft = "Lead"   // a later command from the header
  ed.st.commitLabel()
  spin(0.1)
  if ed.st.snapshot?.commandError != nil { fail("the later command's snapshot still carries \(ed.st.snapshot?.commandError ?? "")") }
  if ed.st.calibrationRequest != want { fail("after a later command the request is \(String(describing: ed.st.calibrationRequest))") }
  ed.sent = []
  pressBack(panel, host, ed.st)
  if ed.sent != ["closeCalibration", "closeInputTrim"] { fail("Back from the refused page sent \(ed.sent)") }
  if ed.st.place != .role || ed.st.calibrationRequest != nil { fail("Back went to \(ed.st.place), request \(String(describing: ed.st.calibrationRequest))") }
  panel.contentView = nil
  spin(0.2)
  if ed.sent.count != 2 { fail("the refused page's teardown sent \(ed.sent.dropFirst(2))") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("a refused Calibrate… checked") }

MainActor.assumeIsolated {
  // 9. Manage calibration tables… then Back: nothing sent either way. The item is in the voice row's table menu, which this harness
  //    never opens (a real menu would pop up on the owner's screen): its wiring is a Live item, the sequence runs
  //    through RackBridgeState.go. Back is the Back row's button.
  var s = load("snapshot-calibration")   // a Voice; the library's table selected
  s.calibration.voice = nil
  s.calibration.phase = .idle
  s.calibration.holder = nil
  let ed = ScriptedEditor(s)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  notCheckedOffscreen("the table menu's Manage calibration tables… item (the harness opens no menu); the tables page reached through RackBridgeState.go")
  ed.st.go(.tables)
  spin(0.3)
  if ed.st.place != .tables || !ed.sent.isEmpty { fail("Manage calibration tables… went to \(ed.st.place) and sent \(ed.sent)") }
  if focusRingFrame(host, title: "Rescan") == nil { notCheckedOffscreen("the tables page's Rescan button (no focus ring): the page's content") }
  pressBack(panel, host, ed.st)
  if ed.st.place != .role || !ed.sent.isEmpty { fail("Back from the tables went to \(ed.st.place) and sent \(ed.sent)") }
  panel.contentView = nil
  spin(0.2)
  if !ed.sent.isEmpty { fail("the tables page's teardown sent \(ed.sent)") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("Manage calibration tables… then Back checked") }

MainActor.assumeIsolated {
  // 10. A role change while the calibration page shows the panel. By the user (the header's role picker calls
  //     RackBridgeState.setRole; the picker is a menu this harness never opens): the closes go out before setRole and
  //     the editor is on the role page, nothing more at the teardown. By a state load (a snapshot with another role):
  //     the forced exit sends the closes and applies no typed draft.
  let s = calibrationFixture()
  let open = withPanel(s, voice: 1)
  var cv = s
  cv.instance.role = "cv"
  let ed = ScriptedEditor(s)
  ed.answer = { cmd in cmd == "openCalibration" ? open : cmd == "setRole" ? cv : nil }
  let (panel, _) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  ed.st.go(.calibrate(voice: 1))
  spin(0.2)
  if ed.st.calibrationRequest != .open { fail("the open's answer left the request \(String(describing: ed.st.calibrationRequest))") }
  ed.sent = []
  ed.st.setRole("cv")
  spin(0.3)
  if ed.sent != ["closeCalibration", "closeInputTrim", "setRole"] { fail("a role change on the calibration page sent \(ed.sent)") }
  if ed.st.place != .role { fail("after the role change the editor is at \(ed.st.place)") }
  panel.contentView = nil
  spin(0.2)
  if ed.sent.count != 3 { fail("the calibration page's teardown sent \(ed.sent.dropFirst(3))") }
  panel.orderOut(nil)

  let ed2 = ScriptedEditor(s)
  ed2.answer = { cmd in cmd == "openCalibration" ? open : nil }
  ed2.st.go(.calibrate(voice: 1))
  var applied = 0
  _ = ed2.st.pendingDrafts.register { applied += 1 }
  ed2.sent = []
  var loaded = open   // the plug-in invalidates the run on a role change and keeps the panel
  loaded.instance.role = "cv"
  loaded.stateLoads += 1
  loaded.calibration.phase = .aborted
  loaded.calibration.error = "roleChanged"
  loaded.calibration.holder = nil
  ed2.push(loaded)
  if ed2.sent != ["closeCalibration", "closeInputTrim"] { fail("a role-changing state load on the calibration page sent \(ed2.sent)") }
  if ed2.st.place != .role { fail("after the state load the editor is at \(ed2.st.place)") }
  if applied != 0 { fail("the state load's forced exit applied a typed draft") }
}
MainActor.assumeIsolated { sectionDone("a role change on the calibration page checked") }

MainActor.assumeIsolated {
  // 11. The voice removed under its calibration page (a state load of the same role with one voice fewer). The plug-in
  //     ends the run ("voicesChanged") and keeps the aborted panel: the page stays, shows it, sends nothing; Back closes
  //     it. A page that shows no panel for a voice no longer active (refused here) goes back to the Voice page with the
  //     closes.
  let s = calibrationFixture(voices: 2)
  let open = withPanel(s, voice: 2)
  var fewer = open
  fewer.instance.voice.voices = 1
  fewer.stateLoads += 1
  fewer.calibration.phase = .aborted
  fewer.calibration.error = "voicesChanged"
  fewer.calibration.holder = nil
  let ed = ScriptedEditor(s)
  ed.answer = { cmd in cmd == "openCalibration" ? open : nil }
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  ed.st.go(.calibrate(voice: 2))
  spin(0.2)
  ed.sent = []
  ed.push(fewer)
  spin(0.2)
  if ed.st.place != .calibrate(voice: 2) || !ed.sent.isEmpty { fail("the aborted panel of a removed voice: at \(ed.st.place), sent \(ed.sent)") }
  if calibratePageKind(ed.st, voice: 2) != "panel" { fail("the aborted panel of a removed voice is not shown: \(calibratePageKind(ed.st, voice: 2))") }
  pressBack(panel, host, ed.st)
  if ed.sent != ["closeCalibration", "closeInputTrim"] || ed.st.place != .role { fail("Back from the aborted panel sent \(ed.sent), at \(ed.st.place)") }
  panel.contentView = nil
  spin(0.2)
  panel.orderOut(nil)

  var refusal = s
  refusal.commandError = "openCalibration: voice 2 of 'Bass' is calibrating"
  refusal.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass")
  let ed2 = ScriptedEditor(s)
  ed2.answer = { cmd in cmd == "openCalibration" ? refusal : nil }
  ed2.st.go(.calibrate(voice: 2))
  if calibratePageKind(ed2.st, voice: 2) != "refused" { fail("voice 2's refused page shows \(calibratePageKind(ed2.st, voice: 2))") }
  ed2.sent = []
  var gone = s
  gone.instance.voice.voices = 1
  gone.stateLoads += 1
  ed2.push(gone)
  if ed2.sent != ["closeCalibration", "closeInputTrim"] || ed2.st.place != .role {
    fail("the refused page of a removed voice sent \(ed2.sent), at \(ed2.st.place)")
  }
}
MainActor.assumeIsolated { sectionDone("a voice removed under its calibration page checked") }

MainActor.assumeIsolated {
  // 12. The panel's own Close: closeCalibration; its answer shows no panel, so the page goes back to the Voice page and
  //     sends the closes of any exit (no-ops by then): closeCalibration, closeCalibration, closeInputTrim.
  let s = calibrationFixture()
  let open = withPanel(s, voice: 1)
  let ed = ScriptedEditor(s)
  ed.answer = { cmd in cmd == "openCalibration" ? open : cmd == "closeCalibration" ? s : nil }
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  ed.st.go(.calibrate(voice: 1))
  spin(0.3)
  ed.sent = []
  if let r = focusRingFrame(host, title: "Close", small: true) { click(panel, r) }
  else {
    notCheckedOffscreen("the panel's Close button (no focus ring); Close checked through RackBridgeState.closeCalibration")
    ed.st.closeCalibration()
  }
  spin(0.2)
  if ed.sent != ["closeCalibration", "closeCalibration", "closeInputTrim"] { fail("the panel's Close sent \(ed.sent)") }
  if ed.st.place != .role { fail("after the panel's Close the editor is at \(ed.st.place)") }
  panel.contentView = nil
  spin(0.2)
  if ed.sent.count != 3 { fail("the page's teardown after Close sent \(ed.sent.dropFirst(3))") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("the panel's Close back to the Voice page checked") }

// MARK: - Instance and Rack, phase C: the overview and a jack's page through the adapter

/// The focus rings of the overview's jack buttons (26 pt circles), the top row first, each row left to right, in window
/// coordinates (y grows upwards).
@MainActor func jackButtonFrames(_ host: NSView) -> [NSRect] {
  descendants(host).filter { String(describing: type(of: $0)) == "_FocusRingView" }
    .map { $0.convert($0.bounds, to: nil) }
    .filter { abs($0.width - JackButton.size) <= 1 && abs($0.height - JackButton.size) <= 1 }
    .sorted { $0.maxY != $1.maxY ? $0.maxY > $1.maxY : $0.minX < $1.minX }
}

/// The focus rings under `host` as wide as a push button titled `title`, left to right (`focusRingFrame` wants exactly
/// one; "+5 V" and "−5 V" are as wide as each other, so the test level row has two).
@MainActor func focusRingFrames(_ host: NSView, title: String, small: Bool = false) -> [NSRect] {
  let font = NSFont.systemFont(ofSize: small ? NSFont.smallSystemFontSize : NSFont.systemFontSize)
  let want = Double((title as NSString).size(withAttributes: [.font: font]).width) + (small ? 20.2 : 24.4)
  return descendants(host).filter { String(describing: type(of: $0)) == "_FocusRingView" }
    .map { $0.convert($0.bounds, to: nil) }.filter { abs(Double($0.width) - want) <= (small ? 3 : 1) }
    .sorted { $0.minX < $1.minX }
}

/// The button titled `title` pressed: a click at its focus ring (`leftmost`: the leftmost of the rings that width), else
/// `fallback` (the button's action through `RackBridgeState`) with a Live item line.
@MainActor func press(_ panel: NSPanel, _ host: NSView, _ title: String, small: Bool = false, leftmost: Bool = false,
                      _ fallback: () -> Void) {
  if let r = leftmost ? focusRingFrames(host, title: title, small: small).first : focusRingFrame(host, title: title, small: small) {
    click(panel, r)
  }
  else {
    notCheckedOffscreen("the \(title) button (no focus ring); its action run through RackBridgeState")
    fallback()
  }
  spin(0.2)
}

/// snapshot-running (instance 7 "Clock A", a Clock) with no test level, no input trim run and no panel: nothing for a
/// jack's Back to end but what the check arms.
@MainActor func rackFixture() -> Snapshot {
  var s = load("snapshot-running")
  s.test = nil
  s.trim = TrimRunStatus()
  s.calibration = CalibrationStatus()
  s.commandError = nil
  return s
}

MainActor.assumeIsolated {
  // 13. The overview's first jack button (ES-8 out 1), then Back: nothing sent on the way in (a jack opens and arms
  //     nothing), the two idempotent closes on the way out, nothing more at the page's teardown.
  let ed = ScriptedEditor(rackFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  ed.st.go(.rack)
  spin(0.3)
  if let first = jackButtonFrames(host).first { click(panel, first) }
  else {
    notCheckedOffscreen("the overview's jack buttons (no focus ring); ES-8 out 1's page opened through RackBridgeState.go")
    ed.st.go(.jack(port: "es8.out1"))
  }
  spin(0.3)
  if ed.st.place != .jack(port: "es8.out1") || !ed.sent.isEmpty { fail("the first jack button went to \(ed.st.place) and sent \(ed.sent)") }
  press(panel, host, "‹ Rack") { ed.st.go(.rack) }
  if ed.sent != ["closeCalibration", "closeInputTrim"] || ed.st.place != .rack { fail("Back from the jack sent \(ed.sent), at \(ed.st.place)") }
  panel.contentView = nil
  spin(0.2)
  if ed.sent.count != 2 { fail("the jack page's teardown sent \(ed.sent.dropFirst(2))") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("a jack's button then Back checked") }

MainActor.assumeIsolated {
  // 14. A fit belongs to its jack, and Next and Previous arm nothing. ES-8 out 2 and out 3 carry the same DMM readings
  //     at the same level (±5 V), so only the page's identity per place (`ContentView`'s `.id(place)`) can drop a fit when
  //     the page changes jack: the readings' handlers see no change. On out 2: +5 V arms (the command's port and volts
  //     asserted; the plug-in's answer built from them); Fit; Apply output trim sends the release and the two closes as
  //     busy is raised, then the trim after the delay (design §4.1); the plug-in refuses the trim, so the fit stays
  //     pending, and Apply output trim, pressed again, sends it again: Apply is enabled right before the move. +5 V again;
  //     Next sends the release and the closes, arrives on out 3 with no level; Apply output trim there sends nothing (no
  //     fit came along); Previous sends the closes only; Apply output trim on out 2 sends nothing (its fit went with the
  //     page). Every button is clicked where it is drawn: a missing focus ring fails (no adapter stands in).
  let defaults = UserDefaults(suiteName: "RackBridgeLayoutHarness")!
  let ports = ["es8.out2", "es8.out3"]
  func clearReadings() {
    for port in ports {
      for f in [OutputTrimReadings.Field.vPlus, .vMinus] { defaults.removeObject(forKey: OutputTrimReadings.key(port: port, f)) }
      defaults.removeObject(forKey: OutputTrimReadings.levelKey(port: port))
    }
  }
  clearReadings()
  let memory = OutputTrimReadings(defaults: defaults)
  for port in ports {
    _ = memory.set(port: port, .vPlus, "4.95", level: 5)
    _ = memory.set(port: port, .vMinus, "-5.05", level: 5)
  }
  var current = rackFixture()   // ES-8 out 2 carries a DMM trim already (1.02, −1 mV): the new fit differs from it
  var sent: [String] = []
  var levels: [(port: String, volts: Double?)] = []
  /// Per command sent: busy raised and the restart not yet sent ("raised"), sent ("sent"), or no busy ("idle").
  var busyWhen: [String] = []
  let box = StateBox()
  let st = RackBridgeState(sendCommand: { data in
    let cmd = commandName(data)
    let o = commandObject(data)
    sent.append(cmd)
    let b = box.st?.core.busy
    busyWhen.append(b == nil ? "idle" : b?.sentAt == nil ? "raised" : "sent")
    var answer = current   // the plug-in's answer, inside the send, from the command's own arguments
    answer.commandError = nil
    switch cmd {
    case "testLevel":
      let port = o["port"] as? String ?? "?"
      let volts = o["volts"] as? Double
      levels.append((port, volts))
      for i in answer.studio.ports.indices where answer.studio.ports[i].owner?.signal == Signal.test { answer.studio.ports[i].owner = nil }
      if let v = volts, let i = answer.studio.ports.firstIndex(where: { $0.name == port }) {
        answer.test = TestLevel(port: port, volts: v)
        answer.studio.ports[i].owner = PortOwner(instanceId: answer.instanceId, label: answer.instance.label, role: "calibrate",
                                                 signal: Signal.test)
      } else {
        answer.test = nil
      }
    case "setOutputTrim":
      answer.commandError = "setOutputTrim: refused by the harness"   // the config keeps its trim: the fit stays pending
    default:
      break
    }
    current = answer
    box.st?.applySnapshot(try! JSONEncoder().encode(answer))
  }, trimReadingsMemory: memory)
  box.st = st
  st.applySnapshot(try! JSONEncoder().encode(current))
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
    clearReadings()
  }
  /// The button titled `title` clicked at its focus ring; false (and a FAIL) when there is none.
  @MainActor func tap(_ title: String, small: Bool = false, leftmost: Bool = false) -> Bool {
    let r = leftmost ? focusRingFrames(host, title: title, small: small).first : focusRingFrame(host, title: title, small: small)
    guard let r else {
      fail("check 14: no focus ring for \(title) on \(st.place)")
      return false
    }
    click(panel, r)
    spin(0.3)   // past the restart's send delay
    return true
  }
  st.go(.rack)
  st.go(.jack(port: "es8.out2"))
  spin(0.3)
  guard tap("+5 V", small: true, leftmost: true) else { return }
  if levels.map(\.port) != ["es8.out2"] || levels.map(\.volts) != [5] || st.snapshot?.test != TestLevel(port: "es8.out2", volts: 5) {
    fail("+5 V on out 2 sent \(levels), level \(String(describing: st.snapshot?.test))")
  }
  guard tap("Fit") else { return }
  sent = []
  busyWhen = []
  levels = []
  guard tap("Apply output trim") else { return }
  if sent != ["testLevel", "closeCalibration", "closeInputTrim", "setOutputTrim"] || busyWhen != ["raised", "raised", "raised", "sent"] {
    fail("Apply output trim sent \(sent) with busy \(busyWhen), not the cleanups while raised, then the trim")
  }
  if levels.count != 1 || levels.first?.port != "es8.out2" || levels.first?.volts != nil { fail("Apply's cleanup released \(levels)") }
  sent = []
  guard tap("Apply output trim") else { return }
  if sent != ["closeCalibration", "closeInputTrim", "setOutputTrim"] {
    fail("after a refused trim Apply output trim sent \(sent): the pending fit must keep it enabled")
  }
  guard tap("+5 V", small: true, leftmost: true) else { return }
  sent = []
  levels = []
  guard tap("Next ›") else { return }
  if sent != ["testLevel", "closeCalibration", "closeInputTrim"] || levels.count != 1 || levels.first?.volts != nil
    || levels.first?.port != "es8.out2" {
    fail("Next with a level armed sent \(sent), levels \(levels)")
  }
  if st.place != .jack(port: "es8.out3") || st.snapshot?.test != nil { fail("Next went to \(st.place), level \(String(describing: st.snapshot?.test))") }
  sent = []
  guard tap("Apply output trim") else { return }
  if !sent.isEmpty { fail("a fit came along to ES-8 out 3: Apply output trim sent \(sent)") }
  sent = []
  guard tap("‹ Previous") else { return }
  if sent != ["closeCalibration", "closeInputTrim"] || st.place != .jack(port: "es8.out2") {
    fail("Previous sent \(sent) and went to \(st.place): it must arm nothing")
  }
  sent = []
  guard tap("Apply output trim") else { return }
  if !sent.isEmpty { fail("ES-8 out 2's fit survived Next and Previous: Apply output trim sent \(sent)") }
}
MainActor.assumeIsolated { sectionDone("Previous and Next with a level and a fit, and Apply output trim, checked") }

MainActor.assumeIsolated {
  // 15. Another editor applies a setup without the ES-5 while ES-5 gate 3's page is shown: the snapshot without the port
  //     takes the editor to the overview with the two closes, and applies no typed draft (a forced exit skips the flush).
  let s = rackFixture()
  var without = s
  var d = HardwareDraft.decode(s.studio.json)
  d.remove("es5")
  without.studio.json = d.json()
  without.studio.ports.removeAll { $0.module == "es5" }
  let ed = ScriptedEditor(s)
  let (panel, _) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  ed.st.go(.rack)
  ed.st.go(.jack(port: "es5.gate3"))
  spin(0.3)
  var applied = 0
  _ = ed.st.pendingDrafts.register { applied += 1 }
  ed.sent = []
  ed.push(without)
  spin(0.3)
  if ed.st.place != .rack || ed.sent != ["closeCalibration", "closeInputTrim"] {
    fail("a snapshot without the jack's port left the editor at \(ed.st.place), sent \(ed.sent)")
  }
  if applied != 0 { fail("the forced exit from the jack applied a typed draft") }
  panel.contentView = nil
  spin(0.2)
  if ed.sent.count != 2 { fail("the overview's teardown sent \(ed.sent.dropFirst(2))") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("a jack whose port went checked") }

MainActor.assumeIsolated {
  // 16. A state load that changes the role while ES-8 out 2's page shows a level (the role picker is on the instance
  //     level only): the plug-in releases the level itself; the editor stays on the jack and sends nothing; Back then
  //     sends the closes only.
  var s = rackFixture()
  s.instance.role = "voice"
  s.test = TestLevel(port: "es8.out2", volts: 5)
  var loaded = s
  loaded.instance.role = "cv"
  loaded.stateLoads += 1
  loaded.test = nil
  let ed = ScriptedEditor(s)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  ed.st.go(.rack)
  ed.st.go(.jack(port: "es8.out2"))
  spin(0.3)
  ed.sent = []
  ed.push(loaded)
  spin(0.3)
  if ed.st.place != .jack(port: "es8.out2") || !ed.sent.isEmpty { fail("a role-changing load on a jack moved to \(ed.st.place), sent \(ed.sent)") }
  press(panel, host, "‹ Rack") { ed.st.go(.rack) }
  if ed.sent != ["closeCalibration", "closeInputTrim"] { fail("Back after the load sent \(ed.sent)") }
  panel.contentView = nil
  spin(0.2)
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("a role change under a jack checked") }

// MARK: - Instance and Rack, phase D: the Rack bar, Edit setup and Audio and timing through the adapter

/// Phase D: a `RackBridgeState` on a scripted plug-in that answers as RackBridge.mm does, inside the send: checkStudio
/// with a valid check of its serial; setStudio by taking the draft and its maps (or refusing it: `refuse`); every other
/// command with the snapshot as it is. Each command's name goes into `sent`, its object into `objects`, and whether busy
/// was raised ("raised"), sent ("sent") or not ("idle") as it went out into `busyWhen`.
@MainActor final class SetupRig {
  var current: Snapshot
  var sent: [String] = []
  var objects: [[String: Any]] = []
  var busyWhen: [String] = []
  var refuse: String?
  private(set) var st: RackBridgeState!

  init(_ first: Snapshot) {
    current = first
    st = RackBridgeState(sendCommand: { [unowned self] data in
      let o = commandObject(data)
      let cmd = o["cmd"] as? String ?? "?"
      self.sent.append(cmd)
      self.objects.append(o)
      let b = self.st.core.busy
      self.busyWhen.append(b == nil ? "idle" : b?.sentAt == nil ? "raised" : "sent")
      var a = self.current
      a.commandError = nil
      switch cmd {
      case "checkStudio":
        a.studio.check = StudioCheck(serial: o["serial"] as? Int ?? 0, error: "")
      case "setStudio":
        if let r = self.refuse {
          a.commandError = "setStudio: \(r)"
        } else {
          a.studio.json = self.st.hardware.draft.json()   // the command carries the draft (`HardwarePage.applyCommand`)
          if let t = o["deviceTrimMs"] as? [String: Double] { a.config.deviceTrimMs = t }
          if let f = o["deviceBufferFrames"] as? [String: Int] { a.config.deviceBufferFrames = f }
        }
      case "setTrimMs":
        a.config.trimMs = o["value"] as? Double ?? a.config.trimMs
      default:
        break
      }
      self.current = a
      self.st.applySnapshot(try! JSONEncoder().encode(a))
    })
    push(first)
  }

  func push(_ s: Snapshot) {
    current = s
    st.applySnapshot(try! JSONEncoder().encode(s))
  }

  func clear() {
    sent = []
    objects = []
    busyWhen = []
  }
}

/// The button titled `title` clicked at its focus ring; false (and a FAIL naming `check`) when there is none.
@MainActor func tap(_ check: String, _ panel: NSPanel, _ host: NSView, _ title: String, _ st: RackBridgeState) -> Bool {
  guard let r = focusRingFrame(host, title: title) else {
    fail("\(check): no focus ring for \(title) on \(st.place)")
    return false
  }
  click(panel, r)
  return true
}

MainActor.assumeIsolated {
  // 17. An edit on Edit setup shows the Rack bar (its check went out once, after the debounce); its Revert setup drops
  //     the draft: the bar goes, nothing is applied. No Revert setup before the edit. Every button clicked where drawn.
  let rig = SetupRig(rackFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: rig.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  rig.st.go(.rack)
  rig.st.go(.setup(focus: nil))
  spin(0.3)
  if focusRingFrame(host, title: RackBar.revert) != nil { fail("check 17: a Revert setup button with no draft") }
  rig.clear()
  rig.st.editHardware { $0.remove("es5") }   // what the ES-5's Remove, then Remove, does
  spin(0.5)   // the debounce, the check and its answer
  if rig.sent != ["checkStudio"] { fail("check 17: the edit sent \(rig.sent), not one checkStudio") }
  if rig.st.rackBar?.canApply != true { fail("check 17: the checked draft cannot be applied: \(String(describing: rig.st.rackBar))") }
  guard tap("check 17", panel, host, RackBar.revert, rig.st) else { return }
  spin(0.3)
  if rig.st.rackBar != nil || rig.st.hardware.changed(rig.current) { fail("check 17: Revert setup left the draft") }
  if focusRingFrame(host, title: RackBar.revert) != nil { fail("check 17: the bar stayed after Revert setup") }
  if rig.sent.contains("setStudio") { fail("check 17: Revert setup applied: \(rig.sent)") }
  rig.st.go(.rack)
  rig.st.go(.role)
  spin(0.3)
  if rackDotShown(host) != false { fail("check 17: after Revert setup the Rack button's dot is \(String(describing: rackDotShown(host)))") }
}
MainActor.assumeIsolated { sectionDone("an edit then Revert setup from the bar checked") }

MainActor.assumeIsolated {
  // 18. Apply setup from the bar on Audio and timing, a place with no cleanup: Return there commits no setup; the press
  //     raises busy and sends nothing; the setStudio goes out after the send delay with busy sent, carrying the buffer
  //     edited on this page; its answer completes the Apply (the bar goes, nothing to apply). Then Return on Edit setup
  //     applies a valid draft (the bar's default button there only).
  let rig = SetupRig(rackFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: rig.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  rig.st.go(.rack)
  rig.st.go(.audio(focus: nil))
  spin(0.3)
  rig.st.setDeviceBuffer("dev1", frames: 256)   // the Buffer menu's choice
  spin(0.5)
  if rig.st.rackBar?.canApply != true { fail("check 18: the buffer's draft cannot be applied: \(String(describing: rig.st.rackBar))") }
  let ret = keyEvent(panel, .keyDown, "\r", keyCode: 36)
  rig.clear()
  _ = panel.performKeyEquivalent(with: ret)
  spin(0.3)
  if !rig.sent.isEmpty { fail("check 18: Return on Audio and timing sent \(rig.sent)") }
  guard tap("check 18", panel, host, RackBar.apply, rig.st) else { return }
  if rig.st.core.busy == nil || rig.st.core.busy?.sentAt != nil { fail("check 18: the press left busy \(String(describing: rig.st.core.busy))") }
  if !rig.sent.isEmpty { fail("check 18: Apply setup on Audio and timing sent \(rig.sent) as busy was raised: no cleanup belongs there") }
  spin(0.3)
  if rig.sent != ["setStudio"] || rig.busyWhen != ["sent"] { fail("check 18: Apply setup sent \(rig.sent) with busy \(rig.busyWhen)") }
  if (rig.objects.last?["deviceBufferFrames"] as? [String: Int])?["dev1"] != 256 {
    fail("check 18: the setStudio carries \(String(describing: rig.objects.last?["deviceBufferFrames"])), not dev1's 256")
  }
  if rig.st.core.busy != nil || rig.st.rackBar != nil { fail("check 18: after the answer busy is \(String(describing: rig.st.core.busy)), the bar \(String(describing: rig.st.rackBar))") }
  // Return on Edit setup: the bar's Apply setup is the default button there.
  rig.st.go(.rack)
  rig.st.go(.setup(focus: nil))
  rig.st.editHardware { $0.remove("es5") }
  spin(0.5)
  rig.clear()
  _ = panel.performKeyEquivalent(with: keyEvent(panel, .keyDown, "\r", keyCode: 36))
  spin(0.3)
  if rig.sent == ["setStudio"] { print("check 18: Return on Edit setup applied the setup") }
  else if rig.sent.isEmpty { notCheckedOffscreen("Return on Edit setup presses Apply setup (the key equivalent reached no button offscreen)") }
  else { fail("check 18: Return on Edit setup sent \(rig.sent)") }
}
MainActor.assumeIsolated { sectionDone("Apply setup from the bar on Audio and timing checked") }

MainActor.assumeIsolated {
  // 19. One draft for the whole rack, kept across Back: an edit on Edit setup; ‹ Rack, the bar on the overview;
  //     ‹ Back to "Clock A", the draft still held (the Rack button's mark); Rack, Edit setup: the same draft; then a buffer
  //     edited on Audio and timing joins it, and Apply setup sends one setStudio with both.
  let rig = SetupRig(rackFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: rig.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  rig.st.go(.rack)
  rig.st.go(.setup(focus: nil))
  spin(0.3)
  rig.st.editHardware { $0.remove("es5") }
  spin(0.5)
  let draft = rig.st.hardware.draft
  guard tap("check 19", panel, host, "‹ Rack", rig.st) else { return }
  spin(0.3)
  if rig.st.place != .rack || focusRingFrame(host, title: RackBar.apply) == nil { fail("check 19: at \(rig.st.place), no Apply setup in the bar") }
  guard tap("check 19", panel, host, "‹ Back to \"Clock A\"", rig.st) else { return }
  spin(0.3)
  if rig.st.place != .role || rig.st.rackBar == nil { fail("check 19: at \(rig.st.place) the draft is \(rig.st.rackBar == nil ? "gone" : "held")") }
  if rackDotShown(host) != true { fail("check 19: with the draft held the Rack button's dot is \(String(describing: rackDotShown(host)))") }
  guard tap("check 19", panel, host, "Rack", rig.st) else { return }
  spin(0.3)
  rig.st.go(.setup(focus: nil))
  spin(0.3)
  if rig.st.hardware.draft != draft || rig.st.rackBar?.canApply != true { fail("check 19: back on Edit setup the draft changed or cannot be applied") }
  rig.st.go(.rack)
  rig.st.go(.audio(focus: nil))
  spin(0.3)
  rig.st.setDeviceBuffer("dev1", frames: 512)
  spin(0.5)
  rig.clear()
  guard tap("check 19", panel, host, RackBar.apply, rig.st) else { return }
  spin(0.3)
  let o = rig.objects.first { $0["cmd"] as? String == "setStudio" }
  let modules = ((o?["studio"] as? [String: Any])?["modules"] as? [[String: Any]])?.compactMap { $0["id"] as? String } ?? []
  if rig.sent != ["setStudio"] || modules.contains("es5") || modules.isEmpty || (o?["deviceBufferFrames"] as? [String: Int])?["dev1"] != 512 {
    fail("check 19: Apply setup sent \(rig.sent) with modules \(modules) and buffers \(String(describing: o?["deviceBufferFrames"]))")
  }
  if rig.st.rackBar != nil { fail("check 19: the bar stayed after the Apply") }
  rig.st.go(.rack)
  rig.st.go(.role)
  spin(0.3)
  if rackDotShown(host) != false { fail("check 19: after Apply setup the Rack button's dot is \(String(describing: rackDotShown(host)))") }
}
MainActor.assumeIsolated { sectionDone("one draft across Back and two pages, applied once, checked") }

MainActor.assumeIsolated {
  // 20. Audio and timing's own buttons (the timing trim shows in every configuration; here Live is on the Clarett): Revert
  //     setup leaves the timing trim's unapplied value; Apply timing trim raises busy and sends setTrimMs after the delay
  //     with no cleanup; Restart audio the same with restart. Neither touches the setup draft.
  let rig = SetupRig(rackFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: rig.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  rig.st.go(.rack)
  rig.st.go(.audio(focus: nil))
  spin(0.3)
  rig.st.editHardware { $0.remove("es5") }
  spin(0.5)
  rig.st.trimDraft = 0.5   // the stepper's step
  spin(0.2)
  guard tap("check 20", panel, host, RackBar.revert, rig.st) else { return }
  spin(0.3)
  if rig.st.rackBar != nil || rig.st.trimDraft != 0.5 { fail("check 20: Revert setup left the bar \(String(describing: rig.st.rackBar)), the timing trim \(String(describing: rig.st.trimDraft))") }
  rig.clear()
  guard tap("check 20", panel, host, "Apply timing trim", rig.st) else { return }
  if rig.st.core.busy == nil || !rig.sent.isEmpty { fail("check 20: Apply timing trim sent \(rig.sent) as busy was raised (busy \(String(describing: rig.st.core.busy)))") }
  spin(0.3)
  if rig.sent != ["setTrimMs"] || rig.busyWhen != ["sent"] || rig.objects.first?["value"] as? Double != 0.5 || rig.st.trimDraft != nil {
    fail("check 20: Apply timing trim sent \(rig.objects) with busy \(rig.busyWhen), draft \(String(describing: rig.st.trimDraft))")
  }
  rig.clear()
  guard tap("check 20", panel, host, "Restart audio", rig.st) else { return }
  if rig.st.core.busy == nil || !rig.sent.isEmpty { fail("check 20: Restart audio sent \(rig.sent) as busy was raised") }
  spin(0.3)
  if rig.sent != ["restart"] || rig.busyWhen != ["sent"] { fail("check 20: Restart audio sent \(rig.sent) with busy \(rig.busyWhen)") }
  if rig.st.rackBar != nil || rig.st.place != .audio(focus: nil) { fail("check 20: the restarts moved the editor or left a draft") }
}
MainActor.assumeIsolated { sectionDone("Apply timing trim, Revert setup's reach and Restart audio checked") }

// 0.3.0 Live pass: a click into Part of the setup's last Timing trim field, the page scrolled to its bottom, focused it
// and scrolled the page up (Live: about 100 pt; here 270 pt, the field below the window), so a double-click's second
// click missed it. The Form scrolls a newly focused row into view; the field's row shared its id with Playing now's
// UltraLite row (`SectionRow`), and the scroll landed elsewhere. Each page below at 600 x 560 and 420 x 320, each of its
// own text fields (in the page's scroll view, enabled) clicked with nothing focused before, twice: with the page at its
// bottom (only a field wholly in view there is clicked: that mode promises nothing) and with the field moved to 40 pt
// above the window's bottom edge (that mode promises the field in view: one that is not fails). Its own field editor must
// take the keyboard, the page must stay where it was and the field in view. At each width at least `want` clicks.
@MainActor func focusStays(_ name: String, _ snap: Snapshot, _ place: Place?, after: (@MainActor (RackBridgeState) -> Void)? = nil,
                           want: Int) -> [String] {
  var counts: [String] = []
  for size in [CGSize(width: 600, height: 560), CGSize(width: 420, height: 320)] {
    var clicked = 0
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    if let place {
      if place.isRack, place != .rack { st.go(.rack) }
      st.go(place)
    }
    after?(st)
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: size)
    defer {
      panel.contentView = nil
      spin(0.1)
      panel.orderOut(nil)
    }
    let at = "\(name) at \(Int(size.width)) pt"
    defer {
      if clicked < want { fail("focus scroll, \(at): \(clicked) clicks into text fields, not \(want) or more") }
      counts.append("\(name) \(Int(size.width)) pt: \(clicked)")
    }
    guard let scroll = descendants(host).compactMap({ $0 as? NSScrollView }).max(by: { $0.frame.height < $1.frame.height }),
          let doc = scroll.documentView else {
      fail("focus scroll, \(at): no scroll view")
      continue
    }
    let view = scroll.convert(scroll.bounds, to: nil)
    let count = descendants(scroll).compactMap { $0 as? NSTextField }.filter { $0.isEditable && $0.isEnabled }.count
    for k in 0..<count {
      for atBottom in [true, false] {
        // The fields again each time: a click may rebuild rows.
        let fields = descendants(scroll).compactMap { $0 as? NSTextField }.filter { $0.isEditable && $0.isEnabled }
          .sorted { doc.convert($0.bounds, from: $0).minY < doc.convert($1.bounds, from: $1).minY }
        guard fields.count == count else { fail("focus scroll, \(at): \(fields.count) text fields, then \(count)"); break }
        let f = fields[k]
        panel.makeFirstResponder(nil)
        spin(0.1)
        let top = max(0, doc.frame.height - scroll.contentView.bounds.height)
        let y = atBottom ? top : min(top, max(0, doc.convert(f.bounds, from: f).maxY + 40 - scroll.contentView.bounds.height))
        scroll.contentView.scroll(to: NSPoint(x: 0, y: y))
        scroll.reflectScrolledClipView(scroll.contentView)
        spin(0.3)
        let r = f.convert(f.bounds, to: nil)
        if !view.contains(r) {
          // At the page's bottom a field higher up is out of view: not clicked, not counted. Moved into view, it must be.
          if !atBottom { fail("focus scroll, \(at): the text field at y \(Int(r.minY)) in the window is not wholly in view after scrolling it to 40 pt above the bottom edge") }
          continue
        }
        let before = scroll.contentView.bounds.origin.y
        click(panel, r)
        spin(0.6)
        let after = scroll.contentView.bounds.origin.y
        let now = f.convert(f.bounds, to: nil)
        let how = atBottom ? "the page at its bottom" : "the field near the bottom edge"
        if f.currentEditor() == nil || panel.firstResponder !== f.currentEditor() {
          fail("focus scroll, \(at), \(how): the click at y \(Int(r.minY)) did not give that field the keyboard (first responder: \(panel.firstResponder.map { String(describing: type(of: $0)) } ?? "none"))")
        }
        if abs(after - before) > 0.5 || !view.contains(now) {
          fail("focus scroll, \(at), \(how): a click into the field at y \(Int(r.minY)) scrolled the page from y \(Int(before)) to \(Int(after)) (the field now at y \(Int(now.minY)))")
        }
        clicked += 1
      }
    }
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  return counts
}

MainActor.assumeIsolated {
  let a = load("snapshot-studio-a")
  var mixer = load("snapshot-running")
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputPorts = ["es8.out4", "es8.out5", nil, nil, nil, nil, nil, nil]
  mixer.instance.mixer.routes = [RouteSettings(id: 1, source: "es8.in2", dest: "mixer", index: 1, on: true, amount: 1),
                                 RouteSettings(id: 2, source: "lfo1", dest: "mixer", index: 2, on: true, amount: 0.5)]
  let two = hardwarePages().first { $0.0 == "hardware-two-interfaces" }!
  let counts = focusStays("Audio and timing", a, .audio(focus: nil), want: 2)
    + focusStays("Mixer, route ids equal to slots", mixer, nil, want: 2)
    + focusStays("Edit setup, two interfaces", two.1, .setup(focus: nil), after: { st in two.2(st); st.setHardwareView { $0.editing = "es8" } }, want: 1)
  print("focus scroll: clicks into text fields checked: \(counts.joined(separator: "; "))")
}
MainActor.assumeIsolated { sectionDone("text fields focused without scrolling checked") }

MainActor.assumeIsolated {
  // 21. Another editor applies a setup while this one holds a draft: the bar shows `moved` with its two choices and no
  //     Apply setup; Continue with my changes checks the draft again over the new setup; a second change, then Use the applied
  //     setup, drops the draft for the setup applied.
  let rig = SetupRig(rackFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: rig.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  rig.st.go(.rack)
  rig.st.go(.setup(focus: nil))
  spin(0.3)
  rig.st.editHardware { $0.liveDevice = DraftLiveDevice() }
  spin(0.5)
  var other = rig.current
  var d = HardwareDraft.decode(other.studio.json)
  d.remove("es5")
  other.studio.json = d.json()
  rig.push(other)
  spin(0.3)
  if rig.st.rackBar?.moved != true { fail("check 21: another editor's setup did not put the bar in moved") }
  if focusRingFrame(host, title: RackBar.apply) != nil || focusRingFrame(host, title: RackBar.useApplied) == nil {
    fail("check 21: in moved the bar shows Apply setup or lacks Use the applied setup")
  }
  rig.clear()
  guard tap("check 21", panel, host, RackBar.keep, rig.st) else { return }
  spin(0.3)
  if rig.sent != ["checkStudio"] || rig.st.rackBar?.moved != false || rig.st.rackBar?.canApply != true {
    fail("check 21: Continue with my changes sent \(rig.sent), the bar \(String(describing: rig.st.rackBar))")
  }
  var third = other
  var e = HardwareDraft.decode(third.studio.json)
  e.remove("es8")
  third.studio.json = e.json()
  rig.push(third)
  spin(0.3)
  guard tap("check 21", panel, host, RackBar.useApplied, rig.st) else { return }
  spin(0.3)
  if rig.st.rackBar != nil || rig.st.hardware.draft != HardwareDraft.decode(third.studio.json) {
    fail("check 21: Use the applied setup left the bar \(String(describing: rig.st.rackBar)) or another draft")
  }
  if rig.sent.contains("setStudio") { fail("check 21: something was applied: \(rig.sent)") }
}
MainActor.assumeIsolated { sectionDone("the bar's moved state and its two choices checked") }

// MARK: - Instance and Rack, phase E: the notices' Show and the overview's recovery through the adapter

/// Phase E (review round 1): a typed draft as a field registers it (`PendingDrafts`). When the adapter's flush runs it,
/// it writes "flush" into the editor's `sent` (so its order against the commands shows) and notes the place it ran in.
@MainActor final class FlushWatch {
  var places: [Place] = []
  private var token = 0
  private weak var st: RackBridgeState?

  init(_ ed: ScriptedEditor) {
    st = ed.st
    token = ed.st.pendingDrafts.register { [unowned self, unowned ed] in
      self.places.append(ed.st.place)
      ed.sent.append("flush")
    }
  }

  func stop() { st?.pendingDrafts.unregister(token) }
}

/// Phase E: the header's Show button under `host` clicked at its focus ring: the topmost ring as wide as a small push
/// button titled "Show" (a page may hold another small button as wide: the calibration panel's Close); false (and a
/// FAIL naming `check`) when there is none.
@MainActor func pressShow(_ check: String, _ panel: NSPanel, _ host: NSView, _ st: RackBridgeState) -> Bool {
  // The ring closest to a "Show" button's own width, the topmost of equals (a scrolled page may hold another small button
  // within the width tolerance, "Done" or "Edit").
  let want = Double(("Show" as NSString).size(withAttributes: [.font: NSFont.systemFont(ofSize: NSFont.smallSystemFontSize)]).width) + 20.2
  let rings = focusRingFrames(host, title: "Show", small: true)
  let best = rings.map { abs(Double($0.width) - want) }.min() ?? 0
  guard let r = rings.filter({ abs(Double($0.width) - want) <= best + 0.01 }).max(by: { $0.maxY < $1.maxY }) else {
    fail("\(check): no Show button on \(st.place)")
    return false
  }
  click(panel, r)
  return true
}

/// A notice's Show pressed on the page it points to, as the button does: the editor's own `show` (the button's call).
/// Used where the row is on screen and the button is therefore not drawn (checks 29 and 29b); check 23 clicks the button.
@MainActor func showDirectly(_ st: RackBridgeState, _ to: Place) -> Bool {
  st.show(to)
  return true
}

/// The page's scroll view moved to its top or its bottom (the largest scroll view under `host`); the y it ended at, or nil
/// when there is none.
@MainActor func scrollPage(_ host: NSView, toBottom: Bool) -> CGFloat? {
  guard let scroll = descendants(host).compactMap({ $0 as? NSScrollView }).max(by: { $0.frame.height < $1.frame.height }),
        let doc = scroll.documentView else { return nil }
  let y = toBottom ? max(0, doc.frame.height - scroll.contentView.bounds.height) : 0
  scroll.contentView.scroll(to: NSPoint(x: 0, y: y))
  scroll.reflectScrolledClipView(scroll.contentView)
  return y
}

MainActor.assumeIsolated {
  // 22. Show from the instance level to each kind of place: Edit setup at the Audio interface (the interface not
  //     connected: the numbered lines), at the refused setup's reason, at Live plays on (Live elsewhere); Audio and timing
  //     at Playing now (the interface failed); Edit setup at its Add rows (no interface in the setup); and from the
  //     crowded header at 420 x 320. Each: a typed draft applied first, on the place left (the adapter's flush, review
  //     round 1), then nothing sent (no maintenance place left), the place and its focus reached, the row's flash drawn
  //     in the window, gone after 1.2 s.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  let cases: [(String, Snapshot, Place, CGSize)] = [
    ("not connected", offlineFixture(), .setup(focus: .audioInterface), CGSize(width: 600, height: 560)),
    ("refused", load("snapshot-studio-refused"), .setup(focus: .refused), CGSize(width: 600, height: 560)),
    ("Live elsewhere", elsewhereFixture(), .setup(focus: .livePlaysOn), CGSize(width: 600, height: 560)),
    ("failed", failedFixture(), .audio(focus: .playing), CGSize(width: 600, height: 560)),
    ("no interface", noInterfaceFixture(), .setup(focus: .audioInterface), CGSize(width: 600, height: 560)),
    ("crowded, 420 x 320", crowdedFixture(), .setup(focus: .audioInterface), CGSize(width: 420, height: 320)),
  ]
  for (name, snap, target, size) in cases {
    let ed = ScriptedEditor(snap)
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: size)
    spin(0.3)
    let flush = FlushWatch(ed)
    if pressShow("check 22, \(name)", panel, host, ed.st) {
      spin(0.6)
      host.layoutSubtreeIfNeeded()
      let row = target.rowInPlace(for: target)   // the focus's row
      if ed.st.place != target || ed.sent != ["flush"] || flush.places != [.role] {
        fail("check 22, \(name): Show went to \(ed.st.place) and sent \(ed.sent), the draft applied on \(flush.places)")
      }
      if ed.st.hardware.highlighted != row { fail("check 22, \(name): the flash names \(String(describing: ed.st.hardware.highlighted)), not \(String(describing: row))") }
      let band = flashBand(host)
      if band == nil { fail("check 22, \(name): the row's flash is not drawn in the window") }
      spin(1.2)
      if flashBand(host) != nil { fail("check 22, \(name): the flash is still drawn after 1.2 s") }
      print("check 22, \(name): Show opened \(ed.st.place)" + (band.map { ", flash drawn at y \(Int($0))" } ?? ""))
    }
    flush.stop()
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
}
MainActor.assumeIsolated { sectionDone("Show from the instance level to each place checked") }

/// Check 23 (design §4.2): a notice's Show on the page it points to is drawn only while its row is off screen.
@MainActor func checkShowOnItsOwnPage() {
  // A notice's Show on the page it points to: no button while its row is on screen (the text stays); with the row off
  // screen the button is there, and a click scrolls the row into view and flashes it without leaving. Edit setup with no
  // focus, the offline notice's row, the page scrolled to its bottom; Audio and timing at an interface's block (the
  // page opens scrolled there, Playing now above the window), the failed notice's row. The place stays, no typed draft is
  // applied (the page is not left), nothing is sent, the row flashes, and with the row on screen the button goes.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  for (name, snap, page, row, scrollFirst) in [("Edit setup", offlineFixture(), Place.setup(focus: nil), SetupFocus.audioInterface.row, true),
                                               ("Audio and timing", failedFixture(), Place.audio(focus: .interface("dev1")), AudioFocus.playing.row, false)] {
    let ed = ScriptedEditor(snap)
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 300))
    ed.st.go(.rack)
    ed.st.go(page)
    spin(1.8)   // a focus's own flash (Audio and timing at the interface) is over
    var applied = 0
    let token = ed.st.pendingDrafts.register { applied += 1 }
    ed.sent = []
    if scrollFirst {
      if !ed.st.visibleRows.contains(row) { fail("check 23, \(name): the row \(row) is not reported on screen at the top (\(ed.st.visibleRows.sorted()))") }
      if focusRingFrame(host, title: "Show", small: true) != nil { fail("check 23, \(name): a Show button with its row on screen") }
      if let y = scrollPage(host, toBottom: true), y > 0 { spin(0.5); host.layoutSubtreeIfNeeded() }
      else { fail("check 23, \(name): the page does not scroll in a 300 pt window") }
    }
    if ed.st.visibleRows.contains(row) { fail("check 23, \(name): the row \(row) is reported on screen, off it (\(ed.st.visibleRows.sorted()))") }
    if pressShow("check 23, \(name)", panel, host, ed.st) {
      spin(0.6)
      host.layoutSubtreeIfNeeded()
      if ed.st.place != page || applied != 0 || !ed.sent.isEmpty {
        fail("check 23, \(name): Show moved the editor to \(ed.st.place), applied \(applied) drafts, sent \(ed.sent)")
      }
      if ed.st.hardware.highlighted != row || flashBand(host) == nil {
        fail("check 23, \(name): the flash names \(String(describing: ed.st.hardware.highlighted)), drawn: \(flashBand(host) != nil); "
             + "on screen: \(ed.st.visibleRows.sorted())")
      }
      if !ed.st.visibleRows.contains(row) { fail("check 23, \(name): the row did not come into view (\(ed.st.visibleRows.sorted()))") }
      spin(1.4)
      if focusRingFrame(host, title: "Show", small: true) != nil { fail("check 23, \(name): the Show button stayed with its row on screen") }
    }
    ed.st.pendingDrafts.unregister(token)
    spin(1.3)
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
}
MainActor.assumeIsolated { checkShowOnItsOwnPage() }
MainActor.assumeIsolated { sectionDone("Show on the page it points to checked") }

MainActor.assumeIsolated {
  // 29. A Show pressed on its own page, then the page left within the jump's 0.15 s delay (review round 1 and the plan's
  //     confirmation): the old page's callback neither takes the request through its gone scroll view nor flashes a row
  //     for the page arrived at; the request is dropped with the page (none waits for a later Edit setup). Three ways
  //     on: another page (Audio and timing); Edit setup again with no focus (the same place, a new page: a place
  //     comparison alone let the old callback take the request); Edit setup at Live plays on (a newer focus jump: it
  //     lands, and the abandoned request does not wait on).
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  for (name, next, row) in [("to Audio and timing", Place.audio(focus: nil), nil as String?),
                            ("back to Edit setup", Place.setup(focus: nil), nil),
                            ("back to Edit setup at Live plays on", Place.setup(focus: .livePlaysOn), SetupFocus.livePlaysOn.row)] {
    let ed = ScriptedEditor(offlineFixture())
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
    ed.st.go(.rack)
    ed.st.go(.setup(focus: nil))
    spin(0.5)
    if showDirectly(ed.st, .setup(focus: .audioInterface)) {
      spin(0.05)   // the page has seen the request (its callback waits for the delay)
      if ed.st.hardware.scrollTarget != SetupFocus.audioInterface.row {
        notCheckedOffscreen("check 29, \(name): the request was taken before the page was left")
      }
      ed.st.go(.rack)
      ed.st.go(next)
      spin(0.6)
      host.layoutSubtreeIfNeeded()
      if ed.st.hardware.scrollTarget != nil || ed.st.hardware.highlighted != row || (flashBand(host) != nil) != (row != nil) {
        fail("check 29, \(name): after leaving Edit setup the request is \(String(describing: ed.st.hardware.scrollTarget)), the flash "
             + "names \(String(describing: ed.st.hardware.highlighted)), drawn: \(flashBand(host) != nil)")
      }
      spin(1.3)
    }
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
}
MainActor.assumeIsolated { sectionDone("Show then leaving the page within the jump's delay checked") }

MainActor.assumeIsolated {
  // 29b. Two editors (two instances, two RackBridgeStates; the plan's confirmation: the jump's activation was
  //      process-wide). A's Show on its Edit setup and B's Edit setup at Live plays on (a focus jump) within one delay,
  //      in both orders: neither cancels nor takes the other's; both rows flash, each in its own window.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  for showFirst in [true, false] {
    let name = showFirst ? "A's Show first" : "B's focus first"
    let a = ScriptedEditor(offlineFixture()), b = ScriptedEditor(offlineFixture())
    let (pa, ha) = offscreenPanel(RackBridgeRootView(state: a.st), size: CGSize(width: 600, height: 560))
    let (pb, hb) = offscreenPanel(RackBridgeRootView(state: b.st), size: CGSize(width: 600, height: 560))
    a.st.go(.rack)
    a.st.go(.setup(focus: nil))
    b.st.go(.rack)
    spin(0.5)
    var pressed = true
    if showFirst {
      pressed = showDirectly(a.st, .setup(focus: .audioInterface))
      spin(0.05)
      b.st.go(.setup(focus: .livePlaysOn))
    } else {
      b.st.go(.setup(focus: .livePlaysOn))
      spin(0.05)   // B's page appeared: its focus jump waits for the delay
      pressed = showDirectly(a.st, .setup(focus: .audioInterface))
    }
    if pressed {
      spin(0.6)
      ha.layoutSubtreeIfNeeded()
      hb.layoutSubtreeIfNeeded()
      if a.st.hardware.scrollTarget != nil || a.st.hardware.highlighted != SetupFocus.audioInterface.row || flashBand(ha) == nil {
        fail("check 29b, \(name): A's request is \(String(describing: a.st.hardware.scrollTarget)), its flash names "
             + "\(String(describing: a.st.hardware.highlighted)), drawn: \(flashBand(ha) != nil)")
      }
      if b.st.hardware.highlighted != SetupFocus.livePlaysOn.row || flashBand(hb) == nil {
        fail("check 29b, \(name): B's focus flash names \(String(describing: b.st.hardware.highlighted)), drawn: \(flashBand(hb) != nil)")
      }
      if a.st.place != .setup(focus: nil) || b.st.place != .setup(focus: .livePlaysOn) {
        fail("check 29b, \(name): A at \(a.st.place), B at \(b.st.place)")
      }
      spin(1.3)
    }
    for p in [pa, pb] {
      p.contentView = nil
      spin(0.1)
      p.orderOut(nil)
    }
  }
}
MainActor.assumeIsolated { sectionDone("two editors' jumps checked") }

MainActor.assumeIsolated {
  // 24. Show while busy (an audio restart under way, no answer yet): refused: disabled, and a click on it or the
  //     adapter's own call moves nothing and sends nothing (design §2.3: no navigation under the busy overlay).
  let ed = ScriptedEditor(offlineFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  spin(0.3)
  let ring = focusRingFrame(host, title: "Show", small: true)
  if ring == nil { fail("check 24: no Show button before the restart") }
  ed.st.send(.restart)
  spin(0.2)   // the restart goes out; its answer never comes (busy stays up to its 3 s timeout)
  ed.sent = []
  if ed.st.canShow(.setup(focus: .audioInterface)) { fail("check 24: Show is enabled while busy") }
  if let ring { click(panel, ring) }
  spin(0.3)
  ed.st.show(.setup(focus: .audioInterface))
  if ed.st.place != .role || !ed.sent.isEmpty { fail("check 24: Show while busy went to \(ed.st.place), sent \(ed.sent)") }
  if ed.st.core.busy == nil { fail("check 24: busy ended before the check") }
}
MainActor.assumeIsolated { sectionDone("Show while busy checked") }

MainActor.assumeIsolated {
  // 25. Show from a jack's page with a test level armed (Live elsewhere's Show, in the rack header): a typed draft is
  //     applied first, on the jack (the adapter's flush), then the jack's cleanups (the release, then the two closes, as
  //     Back sends them), then Edit setup at Live plays on, flashed.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  var s = elsewhereFixture()
  s.test = TestLevel(port: "es8.out2", volts: 5)
  let ed = ScriptedEditor(s)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  ed.st.go(.rack)
  ed.st.go(.jack(port: "es8.out2"))
  spin(0.3)
  ed.sent = []
  let flush = FlushWatch(ed)
  defer { flush.stop() }
  guard pressShow("check 25", panel, host, ed.st) else { return }
  spin(0.6)
  host.layoutSubtreeIfNeeded()
  if ed.sent != ["flush", "testLevel", "closeCalibration", "closeInputTrim"] || flush.places != [.jack(port: "es8.out2")] {
    fail("check 25: Show from the jack sent \(ed.sent), the draft applied on \(flush.places)")
  }
  if ed.st.place != .setup(focus: .livePlaysOn) || flashBand(host) == nil {
    fail("check 25: Show from the jack went to \(ed.st.place), flash drawn: \(flashBand(host) != nil)")
  }
  spin(1.3)
}
MainActor.assumeIsolated { sectionDone("Show from a jack with a test level armed checked") }

MainActor.assumeIsolated {
  // 26. Between calibration places (no notice leads to one, design §4.2): on voice 1's calibration page a Show into
  //     voice 2's is refused (disabled; the adapter's call moves nothing, applies no draft, sends nothing, as go refuses
  //     it); Live elsewhere's Show (the instance header) applies the typed draft on the calibration page, closes the
  //     panel, then goes to Edit setup.
  var s = withPanel(calibrationFixture(voices: 2), voice: 1)
  s.hostSampleRate = 44100
  let ed = ScriptedEditor(s)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  ed.st.go(.calibrate(voice: 1))
  spin(0.3)
  if ed.st.place != .calibrate(voice: 1) || !ed.sent.isEmpty { fail("check 26: voice 1's page at \(ed.st.place), sent \(ed.sent)") }
  let flush = FlushWatch(ed)
  defer { flush.stop() }
  if ed.st.canShow(.calibrate(voice: 2)) { fail("check 26: a Show into voice 2's calibration page is enabled on voice 1's") }
  ed.st.show(.calibrate(voice: 2))
  if ed.st.place != .calibrate(voice: 1) || !ed.sent.isEmpty {
    fail("check 26: a Show into another calibration page went to \(ed.st.place), sent \(ed.sent)")
  }
  guard pressShow("check 26", panel, host, ed.st) else { return }
  spin(0.6)
  if ed.sent != ["flush", "closeCalibration", "closeInputTrim"] || flush.places != [.calibrate(voice: 1)]
    || ed.st.place != .setup(focus: .livePlaysOn) {
    fail("check 26: Show from the calibration page sent \(ed.sent), at \(ed.st.place), the draft applied on \(flush.places)")
  }
  spin(1.3)
}
MainActor.assumeIsolated { sectionDone("Show from a calibration page checked") }

MainActor.assumeIsolated {
  // 27. A notice whose condition ends while its place is shown: the offline notice's Show to Edit setup (the numbered
  //     lines); the interface comes back (a playing snapshot): the notice and its Show go, the numbered lines go, the
  //     place stays, nothing is sent; the overview then offers no recovery.
  let ed = ScriptedEditor(offlineFixture())
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  spin(0.3)
  guard pressShow("check 27", panel, host, ed.st) else { return }
  spin(0.3)
  let place = ed.st.place
  if place != .setup(focus: .audioInterface) || SetupSteps.lines(ed.st.snapshot!, draft: ed.st.hardware.draft).isEmpty {
    fail("check 27: Show went to \(place), numbered lines \(SetupSteps.lines(ed.st.snapshot!, draft: ed.st.hardware.draft))")
  }
  ed.sent = []
  ed.push(problemFixture { _ in })
  spin(0.3)
  if focusRingFrame(host, title: "Show", small: true) != nil { fail("check 27: the Show button stayed after the interface came back") }
  if !SetupSteps.lines(ed.st.snapshot!, draft: ed.st.hardware.draft).isEmpty { fail("check 27: the numbered lines stayed") }
  if ed.st.place != place || !ed.sent.isEmpty { fail("check 27: the interface's return moved the editor to \(ed.st.place), sent \(ed.sent)") }
  ed.st.go(.rack)
  spin(0.3)
  if RackOverview(ed.st.snapshot!).recovery != nil || focusRingFrame(host, title: "Edit setup") != nil {
    fail("check 27: the overview still offers a recovery")
  }
}
MainActor.assumeIsolated { sectionDone("a notice whose condition ends on its place checked") }

MainActor.assumeIsolated {
  // 28. The overview's recovery (design §2.2). A refused setup: Start from a working setup opens Edit setup at the reason
  //     and asks for the recovery draft (the plug-in's answer carries it: the recovered draft opens, its check follows);
  //     with a draft of this editor's own it opens Edit setup and asks nothing (a held draft is never replaced from
  //     outside Edit setup). The interface not connected: Edit setup opens at the Audio interface; failed: Audio and
  //     timing at Playing now.
  HardwareView.animatesScroll = false
  defer { HardwareView.animatesScroll = true }
  let refused = load("snapshot-studio-refused")
  @MainActor func onOverview(_ snap: Snapshot, _ body: (ScriptedEditor, NSPanel, NSView) -> Void) {
    let ed = ScriptedEditor(snap)
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
    body(ed, panel, host)
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  onOverview(refused) { ed, panel, host in
    ed.answer = { $0 == "draftFromMigrated" ? refused : nil }   // the refused snapshot carries the recovery draft
    ed.st.go(.rack)
    spin(0.3)
    guard tap("check 28", panel, host, HardwareText.recover, ed.st) else { return }
    spin(0.3)
    if ed.st.place != .setup(focus: .refused) || ed.sent.first != "draftFromMigrated" || ed.sent.filter({ $0 == "draftFromMigrated" }).count != 1 {
      fail("check 28: Start from a working setup went to \(ed.st.place), sent \(ed.sent)")
    }
    if !ed.st.hardware.holdsEdit(refused) { fail("check 28: the recovery draft did not open") }
  }
  onOverview(refused) { ed, panel, host in
    ed.st.go(.rack)
    ed.st.go(.setup(focus: nil))
    ed.st.editHardware { $0.liveDevice = DraftLiveDevice() }   // a draft of this editor's own
    spin(0.5)
    let draft = ed.st.hardware.draft
    ed.st.go(.rack)
    spin(0.3)
    ed.sent = []
    guard tap("check 28", panel, host, HardwareText.recover, ed.st) else { return }
    spin(0.3)
    if ed.st.place != .setup(focus: .refused) || ed.sent.contains("draftFromMigrated") || ed.st.hardware.draft != draft {
      fail("check 28: with a draft held Start from a working setup went to \(ed.st.place), sent \(ed.sent), draft kept: \(ed.st.hardware.draft == draft)")
    }
  }
  for (name, snap, button, target) in [("not connected", offlineFixture(), "Edit setup", Place.setup(focus: .audioInterface)),
                                       ("failed", failedFixture(), "Audio and timing", Place.audio(focus: .playing))] {
    onOverview(snap) { ed, panel, host in
      ed.st.go(.rack)
      spin(0.3)
      guard tap("check 28, \(name)", panel, host, button, ed.st) else { return }
      spin(0.6)
      host.layoutSubtreeIfNeeded()
      if ed.st.place != target || flashBand(host) == nil { fail("check 28, \(name): \(button) went to \(ed.st.place), flash drawn: \(flashBand(host) != nil)") }
      spin(1.3)
    }
  }
}
MainActor.assumeIsolated { sectionDone("the overview's recovery checked") }

// MARK: - M6 Task 14 (fix A carry-forward): the Trigger button takes the click that would activate the window

/// The Trigger button alone, centred in a non-key panel (the plug-in window that is not key): a press and a release
/// must send `triggerEnvelope` on, then off. A plain gesture on a Text loses that first click (review 1-5 #2).
MainActor.assumeIsolated {
  var sent: [[String: Any]] = []
  let st = RackBridgeState(sendCommand: { data in
    if let o = try? JSONSerialization.jsonObject(with: data) as? [String: Any] { sent.append(o) }
  })
  st.applySnapshot(try! JSONEncoder().encode(load("snapshot-modulators")))   // a Voice; Env 1 is a Gate envelope
  let size = CGSize(width: 160, height: 60)
  let (panel, _) = offscreenPanel(TriggerButton(index: 1, title: "Env 1").environmentObject(st), size: size)
  let c = NSPoint(x: size.width / 2, y: size.height / 2)
  mouse(panel, .leftMouseDown, c)
  spin(0.1)
  let pressed = sent.map { "\($0["cmd"] as? String ?? "?") \($0["on"] as? Bool ?? false)" }
  mouse(panel, .leftMouseUp, c)
  spin(0.1)
  let all = sent.map { "\($0["cmd"] as? String ?? "?") \($0["on"] as? Bool ?? false)" }
  if pressed != ["triggerEnvelope true"] { fail("a press on Trigger in a window not key sent \(pressed), not [triggerEnvelope true]") }
  if all != ["triggerEnvelope true", "triggerEnvelope false"] { fail("a press and release on Trigger sent \(all), not on then off") }
  // Fix D (Codex gate 3): the mouse leaves the button while held and lets go outside it: released.
  sent = []
  spin(0.3)
  mouse(panel, .leftMouseDown, c)
  mouse(panel, .leftMouseDragged, NSPoint(x: c.x + 60, y: c.y + 40))
  mouse(panel, .leftMouseDragged, NSPoint(x: size.width + 200, y: size.height + 100))
  mouse(panel, .leftMouseUp, NSPoint(x: size.width + 200, y: size.height + 100))
  spin(0.1)
  let outside = sent.map { "\($0["cmd"] as? String ?? "?") \($0["on"] as? Bool ?? false)" }
  if outside != ["triggerEnvelope true", "triggerEnvelope false"] { fail("a press on Trigger let go outside it sent \(outside), not on then off") }
  if sent.contains(where: { $0["index"] as? Int != 1 }) { fail("Trigger sent \(sent), not Env 1") }
  panel.contentView = nil
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("trigger button in a window not key checked") }

// MARK: - Codex confirmation of fix D #1: a state load lets the Trigger button's press go

/// The Trigger button under the page root's `editEpoch` (as `ContentView` sets it from the snapshot).
struct TriggerUnderEpoch: View {
  @ObservedObject var st: RackBridgeState
  var body: some View {
    TriggerButton(index: 1, title: "Env 1").environmentObject(st).environment(\.editEpoch, st.snapshot?.stateLoads ?? 0)
  }
}

/// The SwiftUI accessibility element labelled `label` under `root`, if SwiftUI built one offscreen.
@MainActor func axElement(_ root: Any, _ label: String, depth: Int = 0) -> NSAccessibilityProtocol? {
  guard depth < 40, let e = root as? NSAccessibilityProtocol else { return nil }
  if e.accessibilityLabel() == label { return e }
  for c in e.accessibilityChildren() ?? [] {
    if let hit = axElement(c, label, depth: depth + 1) { return hit }
  }
  return nil
}

MainActor.assumeIsolated {
  // The plug-in lets the buttons go at a state load (RackBridge mTrigger.mask(recalls)). A press the editor still thought
  // held kept the next activation from sending `on` again: the button looked pressed, the envelope stayed released.
  var sent: [[String: Any]] = []
  let st = RackBridgeState(sendCommand: { data in
    if let o = try? JSONSerialization.jsonObject(with: data) as? [String: Any] { sent.append(o) }
  })
  var snap = load("snapshot-modulators")   // a Voice; Env 1 is a Gate envelope
  st.applySnapshot(try! JSONEncoder().encode(snap))
  let size = CGSize(width: 160, height: 60)
  let (panel, host) = offscreenPanel(TriggerUnderEpoch(st: st), size: size)
  let ons = { sent.map { "\($0["cmd"] as? String ?? "?") \($0["on"] as? Bool ?? false)" } }
  let c = NSPoint(x: size.width / 2, y: size.height / 2)
  // The pointer holds it across a recall: the recall lets it go (off, harmless where the plug-in let it go already), and
  // the hand still on it presses again.
  mouse(panel, .leftMouseDown, c)
  snap.stateLoads += 1
  st.applySnapshot(try! JSONEncoder().encode(snap))
  spin(0.1)
  mouse(panel, .leftMouseDragged, NSPoint(x: c.x + 3, y: c.y))
  spin(0.1)
  if ons() != ["triggerEnvelope true", "triggerEnvelope false", "triggerEnvelope true"] {
    fail("Trigger held across a recall sent \(ons()), not on, off at the recall, then on again")
  }
  mouse(panel, .leftMouseUp, NSPoint(x: c.x + 3, y: c.y))
  spin(0.1)
  if ons().last != "triggerEnvelope false" { fail("Trigger released after a recall sent \(ons())") }
  // VoiceOver: a pulse, a recall, a second activation before the pulse ends: on again; then a pointer press: its own.
  sent = []
  if let ax = axElement(host, "Env 1 trigger") {
    _ = ax.accessibilityPerformPress()
    spin(0.05)
    snap.stateLoads += 1
    st.applySnapshot(try! JSONEncoder().encode(snap))
    spin(0.05)
    _ = ax.accessibilityPerformPress()
    spin(0.05)
    if ons() != ["triggerEnvelope true", "triggerEnvelope false", "triggerEnvelope true"] {
      fail("VoiceOver's Trigger across a recall sent \(ons()), not on, off at the recall, then on again")
    }
    snap.stateLoads += 1
    st.applySnapshot(try! JSONEncoder().encode(snap))
    spin(0.05)
    sent = []
    mouse(panel, .leftMouseDown, c)
    if ons() != ["triggerEnvelope true"] { fail("a pointer press after a recall during a pulse sent \(ons()), not on") }
    mouse(panel, .leftMouseUp, c)
    spin(0.6)   // the old pulse's timer: nothing more
    if ons() != ["triggerEnvelope true", "triggerEnvelope false"] { fail("the pointer's press after a recall sent \(ons())") }
  } else {
    print("note: no accessibility element offscreen; VoiceOver's Trigger across a recall checked on the button's box")
    // What the view does instead, on its box: VoiceOver's action is `pulse()`, the recall's handler `release()`.
    var said: [Bool] = []
    let box = TriggerPressBox()
    box.send = { said.append($0) }
    box.pulse()
    box.release()   // the recall
    box.pulse()     // before the first pulse would have ended
    if said != [true, false, true] { fail("a VoiceOver pulse, a recall, a pulse sent \(said), not on, off, on") }
    box.release()   // another recall
    box.press(.pointer)
    spin(0.6)
    if said != [true, false, true, false, true] || box.held != .pointer {
      fail("a pointer press after a recall during a pulse sent \(said) and holds \(String(describing: box.held))")
    }
  }
  panel.contentView = nil
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("trigger button across a state load checked") }

// MARK: - M6 Task 14 (fix A carry-forward: 60 pt knob columns): LFO 1's open row keeps its lines' places

/// The dense Voice page with LFO 1 open in an off-screen panel: where each knob named `title` sits (window points, top
/// down). Fix D (Codex gate 4 #2): picked by name; the route rows' Depth and Offset knobs are on the page too.
@MainActor func lfo1Knobs(_ snap: Snapshot, _ title: String) -> [NSRect] {
  let st = RackBridgeState()
  st.applySnapshot(try! JSONEncoder().encode(snap))
  st.revealModulator("lfo1")
  let size = CGSize(width: 420, height: 2400)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: size)
  defer {
    panel.contentView = nil
    spin(0.2)
    panel.orderOut(nil)
  }
  return knobFaces(host).filter { $0.title == title }.map { $0.convert($0.bounds, to: nil) }
    .map { NSRect(x: $0.minX, y: size.height - $0.maxY, width: $0.width, height: $0.height) }
}

MainActor.assumeIsolated {
  // Design §9.2: Width appearing (Square) must not move the timing line, and the Rate knob and the division menu swap in
  // one place. Fix D (review 13-14 #5): nor sideways, whatever the division's name.
  let dense = load("snapshot-modulators")   // LFO 1: a synced triangle, 1/8.
  var square = dense
  square.instance.voice.mod.lfo[0].shape = "square"
  var free = dense
  free.instance.voice.mod.lfo[0].rateMode = "free"
  var squareFree = square
  squareFree.instance.voice.mod.lfo[0].rateMode = "free"
  var longDivision = dense
  longDivision.instance.voice.mod.lfo[0].division = "8bars"
  longDivision.instance.voice.mod.lfo[0].divisionKind = "triplet"
  var smooth = dense
  smooth.instance.voice.mod.lfo[0].shape = "smoothRandom"
  var tops: [String: CGFloat] = [:]
  var lefts: [String: CGFloat] = [:]
  for (name, snap) in [("synced triangle", dense), ("synced square", square), ("free triangle", free), ("free square", squareFree),
                       ("synced 8 bars T", longDivision), ("synced smooth random", smooth)] {
    let phase = lfo1Knobs(snap, "Phase")
    guard phase.count == 1 else { fail("found \(phase.count) Phase knobs on the dense Voice page with LFO 1 open (\(name)), not 1"); continue }
    tops[name] = phase[0].minY
    lefts[name] = phase[0].minX
  }
  if Set(tops.values).count > 1 { fail("LFO 1's Phase knob moves with the shape and the timing: \(tops.sorted { $0.key < $1.key })") }
  if Set(lefts.values).count > 1 { fail("LFO 1's Phase knob moves sideways with the shape and the timing: \(lefts.sorted { $0.key < $1.key })") }
}
MainActor.assumeIsolated { sectionDone("LFO 1's lines keep their places") }

// MARK: - Fix D (Codex gate 4 #1): the Depth knob's held value across a change of its conversion

/// The editRoute amounts sent for route `id`, in order.
func amounts(_ sent: [[String: Any]], id: Int) -> [Double] {
  sent.filter { $0["cmd"] as? String == "editRoute" && $0["id"] as? Int == id }.compactMap { $0["amount"] as? Double }
}

MainActor.assumeIsolated {
  // Route 2: LFO 2 (unipolar, a 10 V peak) → pitch, calibrated, amount 0.02: +2.40 st. One wheel line up holds the knob
  // at its new depth (in semitones) until a snapshot shows it; the route's mode changes to Raw meanwhile (another
  // editor, a recall): the same amount is now +0.20 V. One line down must step from +0.20 V, not from the held semitones
  // read as volts (2.41 V: amount 0.24, twelve times the depth, on a step down).
  var sent: [[String: Any]] = []
  let st = RackBridgeState(sendCommand: { data in
    if let o = try? JSONSerialization.jsonObject(with: data) as? [String: Any] { sent.append(o) }
  })
  var snap = load("snapshot-modulators")
  st.applySnapshot(try! JSONEncoder().encode(snap))
  let size = CGSize(width: 520, height: 2400)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: size)
  defer {
    panel.contentView = nil
    spin(0.2)
    panel.orderOut(nil)
  }
  let depths = knobFaces(host).filter { $0.title == "Depth" }.sorted { $0.convert($0.bounds, to: nil).maxY > $1.convert($1.bounds, to: nil).maxY }
  guard depths.count == 8, let wheel = depths[1].anchor?.onWheel else {
    fail("found \(depths.count) Depth knobs on the dense Voice page, not 8 with a wheel handler")
    return
  }
  _ = wheel(KnobWheel.Event(location: .zero, time: 200), 1, false)
  spin(0.1)
  guard let up = amounts(sent, id: 2).last, up > 0.02 else { fail("a wheel line up on route 2's Depth sent \(amounts(sent, id: 2))"); return }
  snap.instance.voice.routes[1].mode = "raw"
  st.applySnapshot(try! JSONEncoder().encode(snap))
  spin(0.1)
  _ = wheel(KnobWheel.Event(location: .zero, time: 201), -1, false)
  spin(0.1)
  let after = amounts(sent, id: 2)
  if after.count != 2 || !(after[1] < 0.02) {
    fail("a wheel line down on route 2's Depth after its mode went Raw sent \(after.dropFirst()), not an amount under 0.02 (+0.20 V)")
  }
}
MainActor.assumeIsolated { sectionDone("the Depth knob across a change of its unit checked") }

// MARK: - Fix D (review 13-14 #1): only the open panel animates; the thumbnails are static

MainActor.assumeIsolated {
  for open in [nil, "lfo1", "env1"] as [String?] {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(load("snapshot-modulators")))
    if let open { st.revealModulator(open) } else { st.toggleModulatorsSection(routed: true); st.toggleModulatorsSection(routed: false) }
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: st), size: CGSize(width: 520, height: 2400))
    let dots = descendants(host).compactMap { $0 as? PanelDotNSView }
    if dots.count != (open == nil ? 0 : 1) { fail("\(open ?? "all collapsed"): \(dots.count) moving dots, not \(open == nil ? 0 : 1) (the thumbnails are static)") }
    if dots.contains(where: { $0.animating }) { fail("\(open ?? "?"): a panel animates in a window off every screen") }
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
}
MainActor.assumeIsolated { sectionDone("the panels' animation checked") }

// MARK: - Codex confirmation of fix D #2: a window uncovered after the dot's horizon shows the dot where it stopped

MainActor.assumeIsolated {
  // Covered (here: off every screen, so no timer runs) while the dot still moved; uncovered after its horizon passed: the
  // occlusion change must put the dot at its last place, though no timer starts.
  let panel = OffscreenPanel(contentRect: NSRect(x: 0, y: 0, width: 100, height: 40), styleMask: [.titled, .nonactivatingPanel],
                             backing: .buffered, defer: false)
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  let v = PanelDotNSView(frame: NSRect(x: 0, y: 0, width: 100, height: 40))
  panel.contentView = v
  panel.orderFrontRegardless()
  let start = Date()
  let horizon = 0.2
  v.update(until: start.addingTimeInterval(horizon)) { t in ShapePoint(x: min(1, t.timeIntervalSince(start) / horizon), y: 0.5) }
  let before = v.dotFrame?.minX ?? -1
  spin(horizon + 0.15)
  NotificationCenter.default.post(name: NSWindow.didChangeOcclusionStateNotification, object: panel)
  spin(0.05)
  let after = v.dotFrame?.minX ?? -1
  // x = 1: 4 pt inset, 92 pt across, less the dot's radius (fix H7: the dot is a sublayer).
  let end = 4 + 92 - PanelDotNSView.radius
  if v.dotFrame == nil || abs(after - end) > 1 { fail("the dot uncovered after its horizon sits at x \(after) (was \(before)), not \(end)") }
  if v.animating { fail("the dot animates past its horizon") }
  panel.contentView = nil
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("the panel's dot after an uncover checked") }

// MARK: - Fix E (review 17-18 #1, gate C step 4): no row state lays a page out wider than the window

/// `snap` with its active role's generators changed by `f`.
func withMod(_ snap: Snapshot, _ f: (inout ModulatorSettings) -> Void) -> Snapshot {
  var s = snap
  switch s.instance.role {
  case "cv": f(&s.instance.cv.mod)
  case "mixer": f(&s.instance.mixer.mod)
  default: f(&s.instance.voice.mod)
  }
  return s
}

/// Every state a role page's modulator rows can show: the section closed, open with every row collapsed, each LFO open
/// in each shape, polarity and timing, each envelope open with each trigger (a Gate one outside a Voice: the note).
func rowStates(_ base: Snapshot) -> [(name: String, snap: Snapshot, open: String?, sectionOpen: Bool)] {
  var out: [(String, Snapshot, String?, Bool)] = [("section closed", base, nil, false), ("rows collapsed", base, nil, true)]
  for n in 0..<2 {
    for shape in ModulatorChoices.shapes.map(\.id) {
      for polarity in ModulatorChoices.polarities.map(\.id) {
        for rate in ModulatorChoices.rateModes.map(\.id) {
          let s = withMod(base) { m in
            m.lfo[n].shape = shape
            m.lfo[n].polarity = polarity
            m.lfo[n].rateMode = rate
          }
          out.append(("LFO \(n + 1) \(shape) \(polarity) \(rate)", s, "lfo\(n + 1)", true))
        }
      }
    }
    for trigger in ModulatorChoices.triggers.map(\.id) {
      out.append(("Env \(n + 1) \(trigger)", withMod(base) { $0.env[n].trigger = trigger }, "env\(n + 1)", true))
    }
  }
  return out
}

/// The views of `host` reaching past its window's width `width` (window points), as one line each.
@MainActor func pastTheWindow(_ host: NSView, width: CGFloat) -> [String] {
  descendants(host).compactMap { v in
    let r = v.convert(v.bounds, to: nil)
    guard r.width > 0, r.minX < -0.5 || r.maxX > width + 0.5 else { return nil }
    return "\(String(describing: type(of: v)).prefix(60)) x \(Int(r.minX))…\(Int(r.maxX))"
  }
}

MainActor.assumeIsolated {
  // At 420 pt (the editor's minimum) and 400 pt, no view of the page may reach past the window, whatever row is open. Live
  // draws text about 6 % wider than this harness (memory note: live-swiftui-layout-debugging), so a page must also fit at
  // 396 pt (420 / 1.06): every line then keeps at least 6 % of its width free at 420, its text's 6 % included. The whole
  // editor (header and page) at 420 too.
  var voiceRaw = load("snapshot-modulators")   // routes of every kind: Raw pitch from an input and from an LFO too
  voiceRaw.instance.voice.routes[1].mode = "raw"
  voiceRaw.instance.voice.routes[4].mode = "raw"
  var cv = load("snapshot-running")
  cv.instance.role = "cv"
  cv.instance.cv.routes += [RouteSettings(id: 11, source: "es8.in2", dest: "cvLevel", index: 1, mode: "calibrated",
                                          quantize: false, on: true, amount: -1.5, offset: -100, slewMs: 2500),
                            RouteSettings(id: 13, source: "env1", dest: "cvLevel", index: 2, mode: "calibrated",
                                          quantize: false, on: true, amount: 0.5, offset: 0, slewMs: 0),
                            RouteSettings(id: 15, source: "lfo2", dest: "cvLevel", index: 3, mode: "raw",
                                          quantize: false, on: false, amount: 1, offset: 0, slewMs: 0)]
  var mixer = load("snapshot-running")
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputs = [2, 6, 7]
  mixer.instance.mixer.routes += [RouteSettings(id: 12, source: "es8.in3", dest: "mixer", index: 6, mode: "calibrated",
                                                quantize: false, on: true, amount: 2, offset: -10, slewMs: 10000),
                                  RouteSettings(id: 14, source: "lfo2", dest: "mixer", index: 2, mode: "calibrated",
                                                quantize: false, on: true, amount: 1, offset: 0, slewMs: 0)]
  mixer.portErrors["mix7"] = "ES-5 data"
  var found: [String] = []
  var states = 0
  // The Raw routes' page differs from the dense one in its routes only: its rows collapsed suffice. The whole editor: Voice.
  // T17b-1: the CV page on the long chain: every envelope trigger with its input on the 24-code-point label.
  var cvLong = longChainPages()[0].1
  cvLong.instance.cv.mod.env[1].inputPort = "generic-2.in12"
  for (page, base, everyRow) in [("Voice", load("snapshot-modulators"), true), ("Voice, Raw routes", voiceRaw, false), ("CV", cv, true),
                                 ("Mixer", mixer, true), ("CV, long labels", cvLong, true)] {
    for (width, whole) in [(420.0, true), (420.0, false), (400.0, false), (396.0, false)] where !whole || page == "Voice" {
      autoreleasepool {   // the page's views go now (AttributeGraph's table is finite)
        let st = RackBridgeState()
        st.applySnapshot(try! JSONEncoder().encode(base))
        let pageView: AnyView = base.instance.role == "voice" ? AnyView(VoiceView()) :
          base.instance.role == "cv" ? AnyView(CvView()) : AnyView(MixerView())
        let view: AnyView = whole ? AnyView(RackBridgeRootView(state: st)) : AnyView(pageView.environmentObject(st))
        let (panel, host) = offscreenPanel(view, size: CGSize(width: width, height: 2400))
        for (name, snap, open, sectionOpen) in rowStates(base) where everyRow || open == nil {
          st.applySnapshot(try! JSONEncoder().encode(snap))
          st.revealModulator(open ?? "lfo1")
          if open == nil { st.toggleModulator("lfo1") }
          if !sectionOpen { st.toggleModulatorsSection(routed: true) }
          host.layoutSubtreeIfNeeded()
          spin(0.02)
          states += 1
          let past = pastTheWindow(host, width: width)
          if !past.isEmpty {
            found.append("\(page)\(whole ? " (whole editor)" : ""), \(name), at \(Int(width)) pt: \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))")
          }
        }
        panel.contentView = nil
        spin(0.05)
        panel.orderOut(nil)
      }
    }
  }
  for line in found.prefix(16) { fail(line) }
  if found.count > 16 { fail("… and \(found.count - 16) more row states past the window") }
  print("row states checked at 420, 400 and 396 pt: \(states)")
}
MainActor.assumeIsolated { sectionDone("page widths across the row states checked") }

// MARK: - Fix E (gate C step 3): a press anywhere in an open row's body leaves the row open; Trigger fires in the page

/// A click at `p` (window points). On an AppKit control (a checkbox, the segmented picker, a field) its mouse-up waits in
/// the app's queue, where the control's own tracking loop takes it; anywhere else (SwiftUI's views) both go to the window,
/// as the other checks send them. (A SwiftUI click whose mouse-up came through the app's queue, or both through it, left
/// SwiftUI cancelling the next press about 1.4 s in: this harness's app is never active.)
@MainActor func click(_ panel: NSPanel, _ p: NSPoint) {
  let t = ProcessInfo.processInfo.systemUptime
  guard let root = panel.contentView, let hit = root.hitTest(root.convert(p, from: nil)), hit is NSControl || hit is NSText else {
    for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
      panel.sendEvent(NSEvent.mouseEvent(with: type, location: p, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                                         windowNumber: panel.windowNumber, context: nil, eventNumber: 0, clickCount: 1, pressure: 1)!)
      spin(0.01)
    }
    return
  }
  let down = NSEvent.mouseEvent(with: .leftMouseDown, location: p, modifierFlags: [], timestamp: t, windowNumber: panel.windowNumber,
                                context: nil, eventNumber: 0, clickCount: 1, pressure: 1)!
  let up = NSEvent.mouseEvent(with: .leftMouseUp, location: p, modifierFlags: [], timestamp: t + 0.01, windowNumber: panel.windowNumber,
                              context: nil, eventNumber: 0, clickCount: 1, pressure: 0)!
  NSApp.postEvent(up, atStart: false)
  panel.sendEvent(down)
  if let e = NSApp.nextEvent(matching: .leftMouseUp, until: Date().addingTimeInterval(0.02), inMode: .default, dequeue: true) {
    NSApp.sendEvent(e)   // the control did not take it
  }
  spin(0.01)
}

MainActor.assumeIsolated {
  // Gate C (an older build, in Live): holding Trigger did not fire and the mouse-up collapsed Env 1's row. The line's
  // button is an overlay of the line alone (fix E), so nothing in the body can reach it: clicks on a grid over each open
  // row's body (the panel, every menu, knob, checkbox, field, the Trigger button and the gaps between) must leave the row
  // open; a click on the line itself must close it (the grid would otherwise prove nothing). Then Trigger, held two
  // seconds in the page right after a click on it, sends on, and off only at the release, and the row stays open. The
  // rows' menus are inert here (`menusInert`): a real menu opened from this offscreen window pops up on the owner's screen.
  // Should one open all the same, it is closed at once and the check fails.
  var menusOpened = 0
  let menuGuard = NotificationCenter.default.addObserver(forName: NSMenu.didBeginTrackingNotification, object: nil, queue: nil) { n in
    menusOpened += 1
    let menu = n.object as? NSMenu
    RunLoop.main.perform(inModes: [.eventTracking, .default, .common]) { menu?.cancelTrackingWithoutAnimation() }
  }
  defer {
    NotificationCenter.default.removeObserver(menuGuard)
    if menusOpened > 0 { fail("the open rows' check opened \(menusOpened) real menus") }
  }
  let dense = load("snapshot-modulators")
  var squareFree = dense
  squareFree.instance.voice.mod.lfo[0].shape = "square"
  squareFree.instance.voice.mod.lfo[0].rateMode = "free"
  var cvGrid = dense
  cvGrid.instance.role = "cv"
  cvGrid.instance.cv.mod.env[0].trigger = "grid"
  var mixerLoop = dense
  mixerLoop.instance.role = "mixer"
  mixerLoop.instance.mixer.mod.env[0].trigger = "loop"
  let width: CGFloat = 420, height: CGFloat = 2400
  for (name, snap, open) in [("LFO 1, synced triangle", dense, "lfo1"), ("LFO 1, free square", squareFree, "lfo1"),
                             ("Env 1, Gate", dense, "env1"), ("Env 2, Input", dense, "env2"), ("CV Env 1, Grid", cvGrid, "env1"),
                             ("Mixer Env 1, Loop", mixerLoop, "env1")] {
    var sent: [[String: Any]] = []
    let st = RackBridgeState(sendCommand: { data in
      if let o = try? JSONSerialization.jsonObject(with: data) as? [String: Any] { sent.append(o) }
    })
    st.applySnapshot(try! JSONEncoder().encode(snap))
    let page: AnyView = snap.instance.role == "voice" ? AnyView(VoiceView()) :
      snap.instance.role == "cv" ? AnyView(CvView()) : AnyView(MixerView())
    let (panel, host) = offscreenPanel(page.environmentObject(st).environment(\.menusInert, true), size: CGSize(width: width, height: height))
    defer {
      panel.contentView = nil
      spin(0.1)
      panel.orderOut(nil)
    }
    // The body's extent: from just under the line to the row's end (the page's height open less its height collapsed).
    guard let doc = descendants(host).compactMap({ $0 as? NSScrollView }).first?.documentView else { fail("\(name): no page scroll view"); continue }
    st.revealModulator(open)   // the section open, every row collapsed
    st.toggleModulator(open)
    host.layoutSubtreeIfNeeded()
    spin(0.2)
    let closed = doc.frame.height
    st.revealModulator(open)
    host.layoutSubtreeIfNeeded()
    spin(0.3)
    guard let dot = descendants(host).compactMap({ $0 as? PanelDotNSView }).first else { fail("\(name): no open panel"); continue }
    let panelFrame = dot.convert(dot.bounds, to: nil)   // window points, y up
    let trigger = open.hasPrefix("env")
    let bodyTop = panelFrame.maxY + (trigger ? 6 + 24 + 6 : 6)   // an envelope's trigger line sits above its panel
    let bodyBottom = bodyTop - (doc.frame.height - closed)
    // The line closes the row (the chevron and the name, just above the body).
    click(panel, NSPoint(x: 30, y: bodyTop + 8))
    spin(0.1)
    if st.disclosure.expanded != nil { fail("\(name): a click on the row's line left it open (\(st.disclosure.expanded ?? "nil")): the grid proves nothing") }
    st.revealModulator(open)
    host.layoutSubtreeIfNeeded()
    spin(0.2)
    var leaks: [String] = []
    var y = bodyTop - 3
    while y > bodyBottom + 3 {
      var x: CGFloat = 6
      while x < width - 20 {
        click(panel, NSPoint(x: x, y: y))
        if st.disclosure.expanded != open {
          leaks.append("(\(Int(x)), \(Int(bodyTop - y)) pt into the body)")
          st.revealModulator(open)
          spin(0.05)
        }
        x += 28
      }
      y -= 16
    }
    if !leaks.isEmpty { fail("\(name): clicks in the open row's body toggled its disclosure at \(leaks.prefix(4).joined(separator: ", "))") }
    // Trigger, held in the page: found along the trigger line, then pressed for a second and released.
    guard trigger, snap.instance.role == "voice" else { continue }
    st.applySnapshot(try! JSONEncoder().encode(snap))   // whatever the grid's clicks sent, the settings as they were
    let lineY = panelFrame.maxY + 6 + 12
    var at: NSPoint?
    var x: CGFloat = 30
    while at == nil, x < width - 30 {
      sent = []
      click(panel, NSPoint(x: x, y: lineY))
      if sent.contains(where: { $0["cmd"] as? String == "triggerEnvelope" }) { at = NSPoint(x: x, y: lineY) }
      x += 6
    }
    guard let at else { fail("\(name): no Trigger button on the trigger line"); continue }
    // Fix F (gate E: in Live a hold never fired and its mouse-up collapsed the row): the window delivers the press to
    // Trigger's own AppKit view, which nothing in the page covers, across the button (`at` is within 6 pt of its left end).
    let ons = { sent.map { "\($0["cmd"] as? String ?? "?") \($0["on"] as? Bool ?? false)" } }
    if let frame = panel.contentView?.superview {   // the window's own view: its hitTest takes window points, as AppKit's
      for dx in [0.0, 10, 20, 30] {
        let hit = frame.hitTest(NSPoint(x: at.x + dx, y: at.y))
        if !(hit is TriggerMouseNSView) {
          fail("\(name): the window gives a press \(Int(dx)) pt into the Trigger to \(hit.map { String(describing: type(of: $0)).prefix(60) } ?? "nothing"), not Trigger's AppKit view")
        }
      }
    }
    // Held two seconds, real mouse events sent to the window: on at once and alone for the whole hold (looked at every
    // half second), off only at the release, the row open.
    for route in ["the window", "the app's queue"] {
      spin(0.5)
      if route == "the app's queue" {
        // Fix E's lead: after a click that came through the app's queue, SwiftUI cancelled the next press ~1.4 s in.
        mouseThroughApp(panel, .leftMouseDown, at, flags: [])
        mouseThroughApp(panel, .leftMouseUp, at, flags: [])
        spin(0.3)
      }
      sent = []
      if route == "the window" { mouse(panel, .leftMouseDown, at) } else { mouseThroughApp(panel, .leftMouseDown, at, flags: []) }
      var during: [String] = []
      for _ in 0..<4 {
        spin(0.5)
        if ons() != ["triggerEnvelope true"] { during = ons(); break }
      }
      if route == "the window" { mouse(panel, .leftMouseUp, at) } else { mouseThroughApp(panel, .leftMouseUp, at, flags: []) }
      spin(0.2)
      if !during.isEmpty || ons().first != "triggerEnvelope true" {
        fail("\(name): Trigger held two seconds through \(route) sent \(during.isEmpty ? ons() : during) during the hold, not on alone")
      }
      if ons() != ["triggerEnvelope true", "triggerEnvelope false"] { fail("\(name): Trigger held and released through \(route) sent \(ons()), not on then off") }
      if st.disclosure.expanded != open { fail("\(name): releasing Trigger through \(route) left the row \(st.disclosure.expanded ?? "collapsed")") }
      st.revealModulator(open)
    }
  }
}
MainActor.assumeIsolated { sectionDone("open rows' bodies and the Trigger button in the page checked") }

// MARK: - Fix E (review 17-18 #2, Codex gate 5 #2, #3): who gets ⌘Z, the window made key by an edit, a drag that ends unseen

/// LFO 1's Rate as a knob sending through the state (`setModulator`), as the rows send; `off` disables it.
final class RateKnobModel: ObservableObject { @Published var off = false }
struct RateKnob: View {
  @ObservedObject var st: RackBridgeState
  @ObservedObject var model: RateKnobModel
  var body: some View {
    KnobControl(title: "Rate", value: st.snapshot?.instance.voice.mod.lfo[0].rateHz ?? 1, scale: .lfoRate(default: 1), format: .hertz) {
      st.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: $0))
    }
    .environmentObject(st)
    .disabled(model.off)
  }
}

/// A ⌘Z (or ⇧⌘Z) key-down in `panel`.
@MainActor func commandZ(_ panel: NSWindow, shift: Bool = false) -> NSEvent {
  NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: shift ? [.command, .shift] : [.command],
                   timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: panel.windowNumber, context: nil,
                   characters: "z", charactersIgnoringModifiers: shift ? "Z" : "z", isARepeat: false, keyCode: 6)!
}

/// A view that takes the keyboard focus (a stand-in for a focused control).
final class FocusableView: NSView { override var acceptsFirstResponder: Bool { true } }

MainActor.assumeIsolated {
  // 1. Review 17-18 #2: Live's clicks leave its plug-in window not key, so ⌘Z went to Live's main window. A knob's drag, and
  //    an edit it sends (here a wheel line), make the window key, as the view controller wires it (state.onEdit).
  var sent: [[String: Any]] = []
  let st = RackBridgeState(sendCommand: { data in
    if let o = try? JSONSerialization.jsonObject(with: data) as? [String: Any] { sent.append(o) }
  })
  st.applySnapshot(try! JSONEncoder().encode(load("snapshot-modulators")))
  let model = RateKnobModel()
  let size = NSRect(x: 0, y: 0, width: 300, height: 160)
  let root = EditorRootView(frame: NSRect(x: 0, y: 40, width: 300, height: 120))
  var undos: [Bool] = []
  root.onUndo = { redo in undos.append(redo); return redo ? st.redo() : st.undo() }
  var edits = 0
  st.onEdit = { [weak root] in
    edits += 1
    root?.editorEdited()
  }
  let knobHost = NSHostingView(rootView: RateKnob(st: st, model: model).frame(width: 300, height: 120))
  knobHost.frame = root.bounds
  root.addSubview(knobHost)
  let sibling = NSTextField(frame: NSRect(x: 10, y: 8, width: 120, height: 24))   // the host's field beside the editor
  let container = NSView(frame: size)
  container.addSubview(root)
  container.addSubview(sibling)
  let panel = OffscreenPanel(contentRect: size, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = container
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  container.layoutSubtreeIfNeeded()
  spin(0.4)
  defer {
    st.onEdit = nil
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  guard let face = knobFaces(knobHost).first else { fail("no Rate knob"); return }
  let r = face.convert(face.bounds, to: nil)
  let c = NSPoint(x: r.midX, y: r.midY)
  if panel.isKeyWindow { fail("the ⌘Z panel was key before any edit") }
  let keyAsked = keyRequests
  mouse(panel, .leftMouseDown, c)
  mouse(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y + 4))
  let atDragStart = edits
  for i in 2...3 { mouse(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y + Double(i) * 4)) }
  mouse(panel, .leftMouseUp, NSPoint(x: c.x, y: c.y + 12))
  spin(0.2)
  if atDragStart < 1 { fail("a knob's drag did not ask for the key window as it began: ⌘Z during it would go to the host") }
  let afterDrag = edits
  if let wheel = face.anchor?.onWheel {
    _ = wheel(KnobWheel.Event(location: .zero, time: 500), 1, false)
    spin(0.1)
    if edits <= afterDrag { fail("a wheel line's edit did not ask for the key window") }
  }
  // The harness's panels never become key (they take no focus from the owner): the requests are counted instead.
  if keyRequests <= keyAsked { fail("the edits never asked for the key window (makeKey)") }
  if !sent.contains(where: { $0["cmd"] as? String == "setModulator" }) { fail("the Rate knob sent \(sent), no setModulator") }
  // 2. ⌘Z with the focus in the editor (or nobody's, the editor alone in the window) goes to the history.
  panel.makeFirstResponder(nil)
  if !root.performEditKey(commandZ(panel)) || undos != [false] { fail("⌘Z with the focus nobody's went \(undos), not to the history") }
  // 3. Codex gate 5 #2: an editable field beside the editor (the host's) keeps its ⌘Z.
  undos = []
  panel.makeFirstResponder(sibling)
  spin(0.1)
  if (panel.firstResponder as? NSTextView)?.isEditable == true {
    if root.performEditKey(commandZ(panel)) || !undos.isEmpty { fail("⌘Z in the host's field beside the editor went to the editor's history") }
  } else {
    print("NOT REPRODUCIBLE: no field editor for the sibling field offscreen; its ⌘Z is unverified")
  }
  // 4. A second editor in the same window: the one holding the focus takes ⌘Z, the other passes; nobody's focus: neither.
  let other = EditorRootView(frame: NSRect(x: 150, y: 0, width: 150, height: 40))
  let otherFocus = FocusableView(frame: other.bounds)
  other.addSubview(otherFocus)
  var otherUndos = 0
  other.onUndo = { _ in otherUndos += 1; return true }
  container.addSubview(other)
  undos = []
  panel.makeFirstResponder(otherFocus)
  if root.performEditKey(commandZ(panel)) || !undos.isEmpty { fail("⌘Z with another editor's view focused went to this editor") }
  if !other.performEditKey(commandZ(panel)) || otherUndos != 1 { fail("⌘Z with its own view focused did not reach the other editor") }
  panel.makeFirstResponder(nil)
  if root.performEditKey(commandZ(panel)) || other.performEditKey(commandZ(panel)) { fail("⌘Z with two editors and the focus nobody's was taken") }
  other.removeFromSuperview()
  // 5. Codex gate 5 #3: a drag SwiftUI cancels (no onEnded; its gesture state resets) ends its undo grouping, so a later
  //    edit is a step of its own. The one way found to have SwiftUI cancel a press offscreen: after a click delivered
  //    through the app's queue (this harness's app is never active), it cancels the next press about 1.4 s in (seen first
  //    on the Trigger button: its gesture state reset without onEnded). The knob held still for two seconds.
  let empty = NSPoint(x: 280, y: 150)
  let t = ProcessInfo.processInfo.systemUptime
  for (type, dt) in [(NSEvent.EventType.leftMouseDown, 0.0), (.leftMouseUp, 0.01)] {
    NSApp.postEvent(NSEvent.mouseEvent(with: type, location: empty, modifierFlags: [], timestamp: t + dt, windowNumber: panel.windowNumber,
                                       context: nil, eventNumber: 0, clickCount: 1, pressure: 1)!, atStart: false)
  }
  while let e = NSApp.nextEvent(matching: [.leftMouseDown, .leftMouseUp], until: Date().addingTimeInterval(0.05), inMode: .default,
                                dequeue: true) {
    NSApp.sendEvent(e)
  }
  spin(0.3)
  mouse(panel, .leftMouseDown, c)
  for i in 1...3 { mouse(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y - Double(i) * 4)) }
  if st.core.gesture == nil { fail("a drag on the Rate knob opened no undo grouping") }
  spin(2)
  let cancelledOpen = st.core.gesture != nil
  mouse(panel, .leftMouseUp, NSPoint(x: c.x, y: c.y - 12))
  spin(0.2)
  if cancelledOpen {
    // Either SwiftUI did not cancel this time (then the mouse-up's onEnded closes it now) or the cancel left it open.
    if st.core.gesture == nil { print("NOT REPRODUCIBLE: SwiftUI did not cancel the held drag; the cancel path is unverified") }
    else { fail("a drag SwiftUI cancelled left its undo grouping open: later edits would merge into it") }
  }
  // Disabled mid-drag: the grouping ends too.
  mouse(panel, .leftMouseDown, c)
  for i in 1...3 { mouse(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y + Double(i) * 4)) }
  model.off = true
  spin(0.2)
  if st.core.gesture != nil { fail("a drag whose knob was disabled left its undo grouping open") }
  mouse(panel, .leftMouseUp, NSPoint(x: c.x, y: c.y + 12))
  model.off = false
  spin(0.2)
}
MainActor.assumeIsolated { sectionDone("⌘Z ownership, the key window after an edit and a cut-off drag checked") }

// MARK: - Fix E (review 17-18 #4): an applied undo drops the value a knob holds after its last edit

/// A knob whose edits no snapshot answers (the value stays), under `restoreEpoch`.
final class HeldKnobModel: ObservableObject {
  @Published var epoch = 0
  var sent: [Double] = []
}
struct HeldKnob: View {
  @ObservedObject var model: HeldKnobModel
  var body: some View {
    KnobControl(title: "Attack", value: 10, scale: .envTime(default: 10), format: .milliseconds) { model.sent.append($0) }
      .environment(\.restoreEpoch, model.epoch)
  }
}

MainActor.assumeIsolated {
  // A wheel line holds the knob at its new value for a second (no snapshot shows it yet). An undo acknowledged meanwhile
  // (the restore serial moves) puts the snapshot's value back on the knob: the next line steps from 10 ms again, not on
  // from the held value.
  let model = HeldKnobModel()
  let (panel, host) = offscreenPanel(HeldKnob(model: model), size: CGSize(width: 200, height: 120))
  defer {
    panel.contentView = nil
    panel.orderOut(nil)
  }
  guard let wheel = knobFaces(host).first?.anchor?.onWheel else { fail("no wheel handler on the held knob"); return }
  _ = wheel(KnobWheel.Event(location: .zero, time: 600), 1, false)
  spin(0.05)
  model.epoch += 1
  spin(0.1)
  _ = wheel(KnobWheel.Event(location: .zero, time: 601), 1, false)
  spin(0.05)
  if model.sent.count != 2 || model.sent[1] != model.sent[0] {
    fail("after an acknowledged undo the knob stepped on from its held value: sent \(model.sent), not the same step from 10 ms twice")
  }
}
MainActor.assumeIsolated { sectionDone("a knob's held value across an applied undo checked") }

// MARK: - Fix F (gate E): every section of every page fits 420 pt as Live lays it out

/// A LabeledContent as Live's plug-in window laid it out (gate E's AX frames at 420 pt: Voice 1's Gate menu at x = 421,
/// its readout clipped at the left): the label and the content side by side, each at its one-line width, where this
/// harness's Form stacks them under each other once they do not fit.
struct LiveLabeledContent: LabeledContentStyle {
  func makeBody(configuration: Configuration) -> some View {
    HStack(alignment: .firstTextBaseline, spacing: 8) {
      VStack(alignment: .leading, spacing: 2) { configuration.label }.fixedSize()
      Spacer(minLength: 0)
      configuration.content.fixedSize()
    }
  }
}

MainActor.assumeIsolated {
  // Every page, whole (each of its sections), alone at 396 pt with Live's LabeledContent: Live draws text about 6 % wider
  // than this harness (memory note: live-swiftui-layout-debugging), so each row's one-line width must stay within 94 % of
  // what 420 pt gives it. (The page alone: the editor's root holds 420 pt at least. The header alone for the same reason.)
  // The fix E check above covers the modulator rows' states; here each page shows its modulators' section open.
  let running = load("snapshot-running")   // a Clock
  var voice = running
  voice.instance.role = "voice"
  voice.instance.voice.voices = 2
  var entries = voice   // phase B: no panel (a calibration page opening or refused)
  entries.calibration.voice = nil
  var noTables = entries
  noTables.calibrations = []
  var longTable = load("snapshot-calibration")
  longTable.calibrations = ["Cwejman VCO-6 green, left case, after a long warm-up, run 12"]   // 60 bytes (the library allows 64)
  var cv = running
  cv.instance.role = "cv"
  var mixer = running
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputs = [2, 6, 7]
  mixer.portErrors["mix7"] = "ES-5 data"
  var voiceErrors = load("snapshot-modulators")   // every voice line's error and caption under it
  voiceErrors.portErrors[Signal.pitch(1)] = "taken by Drums"
  voiceErrors.portErrors[Signal.aux(2)] = "ES-5 data"
  var wideLabel = voice
  wideLabel.instance.label = "鍵盤とシンセサイザーのリード音色トラック名"   // 20 CJK characters, 60 bytes
  let width: CGFloat = 396
  var found: [String] = []
  let pages: [(String, Snapshot, () -> AnyView)] = [
    ("Instance header", voice, { AnyView(InstanceHeader()) }),
    ("Back row (calibration)", voice, { AnyView(InstanceBackRow(place: .calibrate(voice: 1))) }),
    ("Back row (tables)", voice, { AnyView(InstanceBackRow(place: .tables)) }),
    ("Rack header", voice, { AnyView(RackHeader(place: .rack)) }),
    ("Rack header (wide label)", wideLabel, { AnyView(RackHeader(place: .rack)) }),
    ("Rack header (page)", voice, { AnyView(RackHeader(place: .setup(focus: nil))) }),
    ("Rack header (jack)", voice, { AnyView(RackHeader(place: .jack(port: "es8.out3"))) }),
    ("Instance header (notices crowded)", crowdedFixture(), { AnyView(InstanceHeader()) }),
    ("Rack header (notices crowded)", crowdedFixture(), { AnyView(RackHeader(place: .setup(focus: nil))) }),
    ("Instance header (notices crowded, playing)", crowdedPlayingFixture(), { AnyView(InstanceHeader()) }),
    ("Rack overview (not connected)", offlineFixture(), { AnyView(RackOverviewView()) }),
    ("Rack overview (failed)", failedFixture(), { AnyView(RackOverviewView()) }),
    ("Rack overview (lost)", lostFixture(), { AnyView(RackOverviewView()) }),
    ("Rack overview", running, { AnyView(RackOverviewView()) }),
    ("Voice (dense)", load("snapshot-modulators"), { AnyView(VoiceView()) }),
    ("Voice (errors)", voiceErrors, { AnyView(VoiceView()) }),
    ("Voice", voice, { AnyView(VoiceView()) }),
    ("CV", cv, { AnyView(CvView()) }), ("Mixer", mixer, { AnyView(MixerView()) }), ("Clock", running, { AnyView(ClockView()) }),
    ("Audio and timing", running, { AnyView(AudioTimingView()) }),
    ("Audio and timing (denied)", load("snapshot-routes"), { AnyView(AudioTimingView()) }),
    ("Audio and timing (no device)", load("snapshot-no-device"), { AnyView(AudioTimingView()) }),
    ("Audio and timing (two interfaces)", load("snapshot-studio-a"), { AnyView(AudioTimingView()) }),
    ("Diagnostics", running, { AnyView(DiagnosticsView()) }), ("Diagnostics (denied)", load("snapshot-routes"), { AnyView(DiagnosticsView()) }),
    ("Diagnostics (no device)", load("snapshot-no-device"), { AnyView(DiagnosticsView()) }),
    ("Jack (test level)", voice, { AnyView(JackDetailView(port: "es8.out3")) }),
    ("Jack (input, trim shown)", voice, { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Jack (refused)", load("snapshot-routes"), { AnyView(JackDetailView(port: "es8.out3")) }),
    ("Rack overview (two interfaces)", load("snapshot-studio-a"), { AnyView(RackOverviewView()) }),
    ("Rack overview (16 outputs)", sixteenOutputs(), { AnyView(RackOverviewView()) }),
    ("Rack overview (refused)", load("snapshot-studio-refused"), { AnyView(RackOverviewView()) }),
    ("Jack (free)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "es8.out3")) }),
    ("Jack (held)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "es3.out2")) }),
    ("Jack (gate)", running, { AnyView(JackDetailView(port: "es5.gate1")) }),
    ("Jack (reserved)", running, { AnyView(JackDetailView(port: "es8.out7")) }),
    ("Jack (another interface)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "generic.out1")) }),
    ("Jack (input, inputs off)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Jack (input, trim running)", trimRunning(), { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Jack (input, inputs switched off)", inputsSwitchedOff(), { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Calibration page (aborted)", voice, { AnyView(CalibratePageView(voice: 1, request: .open)) }),
    ("Calibration page (listen)", load("snapshot-listen"), { AnyView(CalibratePageView(voice: 1, request: .open)) }),
    ("Calibration page (result)", load("snapshot-calibration"), { AnyView(CalibratePageView(voice: 1, request: .open)) }),
    ("Calibration page (opening)", entries, { AnyView(CalibratePageView(voice: 1, request: .requested)) }),
    ("Calibration page (refused)", entries, { AnyView(CalibratePageView(voice: 1, request: .refused("voice 2 of 'Bass' is calibrating"))) }),
    ("Calibration tables", load("snapshot-calibration"), { AnyView(TablesView()) }),
    ("Calibration tables (none)", noTables, { AnyView(TablesView()) }),
    ("Calibration tables (long name)", longTable, { AnyView(TablesView()) }),
  ] + studioAPages().map { p in
    (p.0, p.1, { p.2 >= 2 ? rackPage(p.2, p.0) : p.1.instance.role == "mixer" ? AnyView(MixerView()) : AnyView(VoiceView()) })
  } + devicePages().flatMap { p in [(p.0, p.1, { AnyView(AudioTimingView()) }), ("Diagnostics, \(p.0)", p.1, { AnyView(DiagnosticsView()) })] }
    + longChainPages().map { p in
    (p.0, p.1, { p.2 >= 2 ? rackPage(p.2, p.0) : p.1.instance.role == "mixer" ? AnyView(MixerView()) :
                 p.1.instance.role == "cv" ? AnyView(CvView()) : AnyView(VoiceView()) })
  }
  for (name, snap, make) in pages {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    st.revealModulator("lfo1")   // the modulators' section open, every row collapsed
    st.toggleModulator("lfo1")
    let view = make().environmentObject(st).labeledContentStyle(LiveLabeledContent()).environment(\.menusInert, true)
    autoreleasepool {   // the page's views go now, not at the process's end (AttributeGraph's table is finite)
      let (panel, host) = offscreenPanel(view, size: CGSize(width: width, height: 2400))
      let past = pastTheWindow(host, width: width)
      if !past.isEmpty { found.append("\(name) at 420 pt with Live's text (\(Int(width)) pt here): \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))") }
      panel.contentView = nil
      spin(0.05)
      panel.orderOut(nil)
    }
  }
  // M7 Task 18: every Hardware page state.
  for (name, snap, configure) in hardwarePages() {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    configure(st)
    let view = HardwareView().environmentObject(st).labeledContentStyle(LiveLabeledContent()).environment(\.menusInert, true)
    autoreleasepool {
      let (panel, host) = offscreenPanel(view, size: CGSize(width: width, height: 2400))
      let past = pastTheWindow(host, width: width)
      if !past.isEmpty { found.append("\(name) at 420 pt with Live's text (\(Int(width)) pt here): \(past.count) views past the window, \(past.prefix(2).joined(separator: "; "))") }
      panel.contentView = nil
      spin(0.05)
      panel.orderOut(nil)
    }
  }
  for line in found { fail(line) }
  print("pages checked at 420 pt with Live's widths: \(pages.count + hardwarePages().count)")
}
MainActor.assumeIsolated { sectionDone("every page's sections at 420 pt with Live's widths checked") }

// MARK: - Fix G (gate F): no page or row state asks for more width than the window gives it

/// One hosting view for every measurement: a fresh one per row state left its graphs behind until AttributeGraph ran
/// out of room (abort after ~130 pages).
@MainActor let idealHost = NSHostingView(rootView: AnyView(EmptyView()))

/// The width `view` asks for when nothing is proposed (SwiftUI's ideal size: the hosting view's intrinsic content size,
/// what `sizeThatFits(.unspecified)` gives). Each text counts at its one-line width unless its frame caps its ideal width.
/// With Live's LabeledContent (fix F): a grouped Form asks for 490 pt for any row with a label (a Toggle, a Stepper, a
/// Picker, a LabeledContent) whatever it holds, which would hide every other row; with the label and the content side
/// by side, each at its one-line width (as Live laid them out), each row asks for what it holds.
@MainActor func idealWidth<V: View>(_ view: V) -> CGFloat {
  idealHost.rootView = AnyView(view.labeledContentStyle(LiveLabeledContent()))
  idealHost.layoutSubtreeIfNeeded()
  let w = idealHost.intrinsicContentSize.width
  idealHost.rootView = AnyView(EmptyView())
  return w
}

/// `view` laid out at its ideal width, to `<out>/../ideal/<name>.png` (outside the PNG directory the page count reads):
/// the line that sets the width is the one reaching both sides.
@MainActor func renderIdeal<V: View>(_ view: V, _ name: String, width: CGFloat) {
  let dir = URL(fileURLWithPath: out).deletingLastPathComponent().appendingPathComponent("ideal").path
  try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
  render(view, "\(dir)/\(name.replacingOccurrences(of: " ", with: "-").replacingOccurrences(of: ",", with: "")).png",
         size: CGSize(width: width, height: 2400))
}

MainActor.assumeIsolated {
  // Gate F (Live, 420 pt): the page was laid out about 25 pt wider than the window and centred, the Routes and Modulators
  // footers on one line clipped at both ends, with every row collapsed; the checks above passed. Those place the page at
  // a width this harness proposes; a line Live lays out at its one-line width (a footer, a summary in a row) is never
  // seen by them. So each page, alone, with the modulators' section open and every row collapsed, and each role page in
  // every row state of the fix E check, must ask for no more than 396 pt (420 / 1.06, Live's wider text) when nothing
  // is proposed, with Live's LabeledContent: then no line at its one-line width can push the page past 420 pt. (Not the
  // header: its status line is a ViewThatFits, whose ideal width is its longest candidate's by design; Live lays it out
  // at the window's width, gate F.) No click, so no menu can open; the guard counts any that does.
  var menusOpened = 0
  let menuGuard = NotificationCenter.default.addObserver(forName: NSMenu.didBeginTrackingNotification, object: nil, queue: nil) { n in
    menusOpened += 1
    let menu = n.object as? NSMenu
    RunLoop.main.perform(inModes: [.eventTracking, .default, .common]) { menu?.cancelTrackingWithoutAnimation() }
  }
  defer {
    NotificationCenter.default.removeObserver(menuGuard)
    if menusOpened > 0 { fail("the ideal-width check opened \(menusOpened) real menus") }
  }
  let limit: CGFloat = 396
  let running = load("snapshot-running")
  var voice = running
  voice.instance.role = "voice"
  voice.instance.voice.voices = 2
  var entries = voice   // phase B: no panel (a calibration page opening or refused)
  entries.calibration.voice = nil
  var noTables = entries
  noTables.calibrations = []
  var longTable = load("snapshot-calibration")
  longTable.calibrations = ["Cwejman VCO-6 green, left case, after a long warm-up, run 12"]   // 60 bytes (the library allows 64)
  var cv = running
  cv.instance.role = "cv"
  cv.instance.cv.routes += [RouteSettings(id: 11, source: "es8.in2", dest: "cvLevel", index: 1, mode: "calibrated",
                                          quantize: false, on: true, amount: -1.5, offset: -100, slewMs: 2500),
                            RouteSettings(id: 13, source: "env1", dest: "cvLevel", index: 2, mode: "calibrated",
                                          quantize: false, on: true, amount: 0.5, offset: 0, slewMs: 0),
                            RouteSettings(id: 15, source: "lfo2", dest: "cvLevel", index: 3, mode: "raw",
                                          quantize: false, on: false, amount: 1, offset: 0, slewMs: 0)]
  var mixer = running
  mixer.instance.role = "mixer"
  mixer.instance.mixer.outputs = [2, 6, 7]
  mixer.instance.mixer.routes += [RouteSettings(id: 12, source: "es8.in3", dest: "mixer", index: 6, mode: "calibrated",
                                                quantize: false, on: true, amount: 2, offset: -10, slewMs: 10000),
                                  RouteSettings(id: 14, source: "lfo2", dest: "mixer", index: 2, mode: "calibrated",
                                                quantize: false, on: true, amount: 1, offset: 0, slewMs: 0)]
  mixer.portErrors["mix7"] = "ES-5 data"
  var voiceErrors = load("snapshot-modulators")
  voiceErrors.portErrors[Signal.pitch(1)] = "taken by Drums"
  voiceErrors.portErrors[Signal.aux(2)] = "ES-5 data"
  var voiceRaw = load("snapshot-modulators")
  voiceRaw.instance.voice.routes[1].mode = "raw"
  voiceRaw.instance.voice.routes[4].mode = "raw"
  let rolePage: (Snapshot) -> AnyView = { s in
    s.instance.role == "voice" ? AnyView(VoiceView()) : s.instance.role == "cv" ? AnyView(CvView()) :
      s.instance.role == "mixer" ? AnyView(MixerView()) : AnyView(ClockView())
  }
  let pages: [(String, Snapshot, () -> AnyView)] = [
    ("Voice (dense)", load("snapshot-modulators"), { rolePage(load("snapshot-modulators")) }),
    ("Voice (errors)", voiceErrors, { rolePage(voiceErrors) }), ("Voice", voice, { rolePage(voice) }),
    ("Voice (Raw routes)", voiceRaw, { rolePage(voiceRaw) }),
    ("Rack overview", running, { AnyView(RackOverviewView()) }),
    ("Rack overview (not connected)", offlineFixture(), { AnyView(RackOverviewView()) }),
    ("Rack overview (failed)", failedFixture(), { AnyView(RackOverviewView()) }),
    ("Rack overview (lost)", lostFixture(), { AnyView(RackOverviewView()) }),
    ("CV", cv, { rolePage(cv) }), ("Mixer", mixer, { rolePage(mixer) }), ("Clock", running, { AnyView(ClockView()) }),
    ("Audio and timing", running, { AnyView(AudioTimingView()) }),
    ("Audio and timing (denied)", load("snapshot-routes"), { AnyView(AudioTimingView()) }),
    ("Audio and timing (no device)", load("snapshot-no-device"), { AnyView(AudioTimingView()) }),
    ("Audio and timing (two interfaces)", load("snapshot-studio-a"), { AnyView(AudioTimingView()) }),
    ("Diagnostics", running, { AnyView(DiagnosticsView()) }), ("Diagnostics (denied)", load("snapshot-routes"), { AnyView(DiagnosticsView()) }),
    ("Diagnostics (no device)", load("snapshot-no-device"), { AnyView(DiagnosticsView()) }),
    ("Jack (test level)", voice, { AnyView(JackDetailView(port: "es8.out3")) }),
    ("Jack (input, trim shown)", voice, { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Jack (refused)", load("snapshot-routes"), { AnyView(JackDetailView(port: "es8.out3")) }),
    ("Rack overview (two interfaces)", load("snapshot-studio-a"), { AnyView(RackOverviewView()) }),
    ("Rack overview (16 outputs)", sixteenOutputs(), { AnyView(RackOverviewView()) }),
    ("Rack overview (refused)", load("snapshot-studio-refused"), { AnyView(RackOverviewView()) }),
    ("Jack (free)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "es8.out3")) }),
    ("Jack (held)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "es3.out2")) }),
    ("Jack (gate)", running, { AnyView(JackDetailView(port: "es5.gate1")) }),
    ("Jack (reserved)", running, { AnyView(JackDetailView(port: "es8.out7")) }),
    ("Jack (another interface)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "generic.out1")) }),
    ("Jack (input, inputs off)", load("snapshot-studio-a"), { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Jack (input, trim running)", trimRunning(), { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Jack (input, inputs switched off)", inputsSwitchedOff(), { AnyView(JackDetailView(port: "es8.in1")) }),
    ("Calibration page (aborted)", voice, { AnyView(CalibratePageView(voice: 1, request: .open)) }),
    ("Calibration page (listen)", load("snapshot-listen"), { AnyView(CalibratePageView(voice: 1, request: .open)) }),
    ("Calibration page (result)", load("snapshot-calibration"), { AnyView(CalibratePageView(voice: 1, request: .open)) }),
    ("Calibration page (opening)", entries, { AnyView(CalibratePageView(voice: 1, request: .requested)) }),
    ("Calibration page (refused)", entries, { AnyView(CalibratePageView(voice: 1, request: .refused("voice 2 of 'Bass' is calibrating"))) }),
    ("Calibration tables", load("snapshot-calibration"), { AnyView(TablesView()) }),
    ("Calibration tables (none)", noTables, { AnyView(TablesView()) }),
    ("Calibration tables (long name)", longTable, { AnyView(TablesView()) }),
  ] + studioAPages().map { p in
    (p.0, p.1, { p.2 >= 2 ? rackPage(p.2, p.0) : p.1.instance.role == "mixer" ? AnyView(MixerView()) : AnyView(VoiceView()) })
  } + devicePages().flatMap { p in [(p.0, p.1, { AnyView(AudioTimingView()) }), ("Diagnostics, \(p.0)", p.1, { AnyView(DiagnosticsView()) })] }
    + longChainPages().map { p in
    (p.0, p.1, { p.2 >= 2 ? rackPage(p.2, p.0) : p.1.instance.role == "mixer" ? AnyView(MixerView()) :
                 p.1.instance.role == "cv" ? AnyView(CvView()) : AnyView(VoiceView()) })
  }
  var found: [String] = []
  for (name, snap, make) in pages {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    st.revealModulator("lfo1")   // the modulators' section open, every row collapsed
    st.toggleModulator("lfo1")
    let view = make().environmentObject(st).environment(\.menusInert, true)
    let w = idealWidth(view)
    if w > limit + 0.5 {
      found.append("\(name): asks for \(Int(w.rounded())) pt with nothing proposed, more than \(Int(limit)) (420 pt in Live)")
      renderIdeal(view.labeledContentStyle(LiveLabeledContent()), name, width: w)
    }
  }
  // M7 Task 18: every Hardware page state.
  for (name, snap, configure) in hardwarePages() {
    let st = RackBridgeState()
    st.applySnapshot(try! JSONEncoder().encode(snap))
    configure(st)
    let view = HardwareView().environmentObject(st).environment(\.menusInert, true)
    let w = idealWidth(view)
    if w > limit + 0.5 {
      found.append("\(name): asks for \(Int(w.rounded())) pt with nothing proposed, more than \(Int(limit)) (420 pt in Live)")
      renderIdeal(view.labeledContentStyle(LiveLabeledContent()), name, width: w)
    }
  }
  // Every row state of the role pages (fix E's), each in a page built afresh so its ideal width is the state's own.
  var states = 0
  // T17b-1: the long input label's two Input states (every state of that page is placed by the fix E check above; all
  // of them here outgrew AttributeGraph's table in one process).
  var cvLong = longChainPages()[0].1
  cvLong.instance.cv.mod.env[1].inputPort = "generic-2.in12"
  for (page, base) in [("Voice", load("snapshot-modulators")), ("CV", cv), ("Mixer", mixer), ("CV, long labels", cvLong)] {
    for (name, snap, open, sectionOpen) in rowStates(base) where page != "CV, long labels" || name.hasSuffix(" input") {
      let st = RackBridgeState()
      st.applySnapshot(try! JSONEncoder().encode(snap))
      st.revealModulator(open ?? "lfo1")
      if open == nil { st.toggleModulator("lfo1") }
      if !sectionOpen { st.toggleModulatorsSection(routed: true) }
      let view = rolePage(snap).environmentObject(st).environment(\.menusInert, true)
      let w = idealWidth(view)
      states += 1
      if w > limit + 0.5 {
        found.append("\(page), \(name): asks for \(Int(w.rounded())) pt with nothing proposed, more than \(Int(limit))")
        if found.count <= 24 { renderIdeal(view.labeledContentStyle(LiveLabeledContent()), "\(page) \(name)", width: w) }
      }
    }
  }
  for line in found.prefix(24) { fail(line) }
  if found.count > 24 { fail("… and \(found.count - 24) more pages or row states asking for more than \(Int(limit)) pt") }
  print("ideal widths checked: \(pages.count) pages, \(states) row states")
}
MainActor.assumeIsolated { sectionDone("every page's ideal width checked") }

// MARK: - Fix H5 (the Live checklist, Note 3): a collapsed line's summary never paints over its routing caption

/// `view` drawn at `size` in `appearance` to a bitmap.
@MainActor func bitmap<V: View>(_ view: V, size: CGSize, dark: Bool) -> NSBitmapImageRep {
  let host = NSHostingView(rootView: view.frame(width: size.width, height: size.height).background(Color(nsColor: .windowBackgroundColor)))
  host.frame = NSRect(origin: .zero, size: size)
  let win = OffscreenWindow(contentRect: host.frame, styleMask: [.titled], backing: .buffered, defer: false)
  win.contentView = host
  win.appearance = NSAppearance(named: dark ? .darkAqua : .aqua)
  host.layoutSubtreeIfNeeded()
  spin(0.05)
  let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
  host.cacheDisplay(in: host.bounds, to: rep)
  win.contentView = nil
  return rep
}

@MainActor func differs(_ a: NSColor?, _ b: NSColor?) -> Bool {
  guard let a = a?.usingColorSpace(.deviceRGB), let b = b?.usingColorSpace(.deviceRGB) else { return false }
  return abs(a.redComponent - b.redComponent) + abs(a.greenComponent - b.greenComponent) + abs(a.blueComponent - b.blueComponent) > 0.03
}

/// A collapsed modulator line at `width`, its texts drawn `scale` times wider than laid out: the pixels the summary
/// paints inside the routing caption's frame (the line drawn without its summary shows where the caption is).
@MainActor func summaryOverCaption(title: String, summary: String, routedTo: String, routed: Bool, width: CGFloat,
                                   scale: CGFloat, dark: Bool) -> (pixels: Int, captionX: CGFloat) {
  func line(_ s: String) -> some View {
    ModulatorLineView(title: title, summary: s, routedTo: routedTo, routed: routed, expanded: false, toggle: {}) {
      Color.gray.opacity(0.3)
    }
    .environment(\.textDrawScale, scale)
  }
  let size = CGSize(width: width, height: 20)
  let with = bitmap(line(summary), size: size, dark: dark)
  let without = bitmap(line(""), size: size, dark: dark)
  let k = CGFloat(with.pixelsWide) / width
  // The caption is the line's last item: the first painted column after the thumbnail (10 + 6 + 44 + 6 + 40 pt) in the
  // line without its summary.
  let background = without.colorAt(x: Int(110 * k), y: 2)
  var first: Int?
  for x in Int(112 * k)..<without.pixelsWide where first == nil {
    for y in 0..<without.pixelsHigh where differs(without.colorAt(x: x, y: y), background) { first = x; break }
  }
  guard let cx = first else { return (-1, -1) }
  var n = 0
  for x in cx..<with.pixelsWide {
    for y in 0..<with.pixelsHigh where differs(with.colorAt(x: x, y: y), without.colorAt(x: x, y: y)) { n += 1 }
  }
  return (n, CGFloat(cx) / k)
}

MainActor.assumeIsolated {
  // Live draws text about 6 % wider than this harness measures (memory note); the line truncates the summary to its frame,
  // and before fix H5 nothing clipped what was drawn past it. At a Form row's width at 396 pt (420 / 1.06) and around it,
  // light and dark, both envelopes and both LFOs, routed and not.
  let voice = load("snapshot-modulators")
  var cases: [(String, String, String, Bool)] = []
  for env in [voice, withLongEnvelopes(voice)] {
    let m = ModulatorsSection(env)
    for r in m.envs { cases.append((r.title, r.summary, r.routedTo, r.routed)) }
    for r in m.lfos { cases.append((r.title, r.summary, r.routedTo, r.routed)) }
  }
  cases.append(("Env 1", "Input 3 · A 1.00 s · D 10.0 s · S 100 % · R 10.0 s", "not routed", false))
  cases.append(("Env 2", "Gate · A 20.0 ms · D 300 ms · S 40 % · R 600 ms", "→ Aux · voice 1 +2", true))
  var checked = 0
  var control = 0
  for (title, summary, routedTo, routed) in cases {
    for width in [300.0, 320.0, 336.0, 350.0] {
      for dark in [false, true] {
        let r = summaryOverCaption(title: title, summary: summary, routedTo: routedTo, routed: routed, width: width, scale: 1.06, dark: dark)
        checked += 1
        if r.pixels < 0 { fail("H5: no routing caption found in \(title) at \(Int(width)) pt"); continue }
        if r.pixels > 0 {
          fail("H5: \(title)'s summary paints \(r.pixels) px over its caption (x ≥ \(Int(r.captionX))) at \(Int(width)) pt\(dark ? ", dark" : ""): \"\(summary)\" / \"\(routedTo)\"")
        }
        control += summaryOverCaption(title: title, summary: summary, routedTo: routedTo, routed: routed, width: width, scale: 1, dark: dark).pixels
      }
    }
  }
  if control != 0 { fail("H5: the summary paints over its caption even drawn as laid out (\(control) px)") }
  print("collapsed lines' summaries against their captions checked: \(checked)")
}
MainActor.assumeIsolated { sectionDone("the collapsed lines' summaries checked") }

// MARK: - Fix H6 (the Live checklist, Note 1): a knob's type-in takes the keyboard on a double-click
// The panel never becomes key (it takes no focus from the owner): the type-in's request for the key window is counted
// (`keyRequests`), its first responder is checked in the panel, keys go to the panel (`panel.sendEvent`), and the clicks
// through the app's queue (so the knob's taps see them as the current event).

/// A mouse event with `clicks` through the app's queue (posted, dequeued, sent: `NSApp.currentEvent` while handled).
@MainActor func clickThroughApp(_ w: NSWindow, _ type: NSEvent.EventType, _ p: NSPoint, clicks: Int) {
  let e = NSEvent.mouseEvent(with: type, location: p, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: w.windowNumber, context: nil, eventNumber: 0, clickCount: clicks, pressure: 1)!
  NSApp.postEvent(e, atStart: false)
  let deadline = Date().addingTimeInterval(1)
  while Date() < deadline {
    guard let got = NSApp.nextEvent(matching: [.leftMouseDown, .leftMouseUp], until: Date().addingTimeInterval(0.05),
                                    inMode: .default, dequeue: true) else { continue }
    NSApp.sendEvent(got)
    if got.type == type { break }
  }
}

/// A double-click through the app's queue; `settle`: run the main queue a little after it.
@MainActor func doubleClickThroughApp(_ w: NSWindow, _ p: NSPoint, settle: Double = 0.3) {
  clickThroughApp(w, .leftMouseDown, p, clicks: 1)
  clickThroughApp(w, .leftMouseUp, p, clicks: 1)
  clickThroughApp(w, .leftMouseDown, p, clicks: 2)
  clickThroughApp(w, .leftMouseUp, p, clicks: 2)
  if settle > 0 { spin(settle) }
}

/// A key event for `w`.
@MainActor func keyEvent(_ w: NSWindow, _ type: NSEvent.EventType, _ chars: String, keyCode: UInt16,
                         flags: NSEvent.ModifierFlags = []) -> NSEvent {
  NSEvent.keyEvent(with: type, location: .zero, modifierFlags: flags, timestamp: ProcessInfo.processInfo.systemUptime,
                   windowNumber: w.windowNumber, context: nil, characters: chars, charactersIgnoringModifiers: chars,
                   isARepeat: false, keyCode: keyCode)!
}

/// A key's down and up sent to the panel (its first responder gets them; the panel is not key).
@MainActor func keyToPanel(_ w: NSWindow, _ chars: String, keyCode: UInt16, flags: NSEvent.ModifierFlags = []) {
  w.sendEvent(keyEvent(w, .keyDown, chars, keyCode: keyCode, flags: flags))
  w.sendEvent(keyEvent(w, .keyUp, chars, keyCode: keyCode, flags: flags))
}

/// Types `digits` into the panel.
@MainActor func typeToPanel(_ w: NSWindow, _ digits: String) {
  let codes: [Character: UInt16] = ["0": 29, "1": 18, "2": 19, "3": 20, "4": 21, "5": 23, "6": 22, "7": 26, "8": 28, "9": 25]
  for ch in digits { keyToPanel(w, String(ch), keyCode: codes[ch] ?? 0) }
}

@MainActor func returnToPanel(_ w: NSWindow) { keyToPanel(w, "\r", keyCode: 36) }

/// A host control that takes the keyboard when clicked (a stand-in for a host's own control beside the editor).
final class FocusTakingView: NSView {
  override var acceptsFirstResponder: Bool { true }
  override func mouseDown(with event: NSEvent) { window?.makeFirstResponder(self) }
}

/// A field editor whose paste is the harness's ("12"), never the owner's pasteboard.
final class SpyFieldEditor: NSTextView {
  var pastes = 0
  override func paste(_ sender: Any?) {
    pastes += 1
    insertText("12", replacementRange: selectedRange())
  }
}

/// The H6 panel: the type-in fields get `SpyFieldEditor` as their field editor. It is never key (canBecomeKey false), but
/// after a request for the key window it reads as key (`seemsKey`) until the test lets it resign, so the type-in's
/// "only while the window is key" rule can be exercised.
final class TypeInPanel: OffscreenPanel {
  var seemsKey = false
  override var isKeyWindow: Bool { seemsKey }
  override func makeKey() {
    keyRequests += 1
    seemsKey = true
  }
  /// The window resigns key, as AppKit tells it (the notification), without having been key.
  func seemToResignKey() {
    seemsKey = false
    NotificationCenter.default.post(name: NSWindow.didResignKeyNotification, object: self)
  }
  let spy: SpyFieldEditor = {
    let t = SpyFieldEditor()
    t.isFieldEditor = true
    return t
  }()
  override func fieldEditor(_ createFlag: Bool, for object: Any?) -> NSText? {
    object is KnobTypeInNSTextField ? spy : super.fieldEditor(createFlag, for: object)
  }
}

final class TypeInPage: ObservableObject {
  @Published var name = "Bass"
  @Published var fine = 0.0
  @Published var epoch = 0
  var fineSent: [Double] = []
}

/// The header's name field and a Fine field earlier on the page than two knobs (E1, E4 step 9).
struct TypeInPageView: View {
  @ObservedObject var page: TypeInPage
  let a: KnobModel
  let b: KnobModel
  var body: some View {
    VStack(alignment: .leading, spacing: 6) {
      TextField("Name", text: $page.name).frame(width: 140)
      NumericFieldView(title: "Fine", value: page.fine, format: .signed(unit: "ct", decimals: 0), width: 70) { v in
        page.fineSent.append(v)
        page.fine = v
      }
      HStack(spacing: 10) {
        KnobHost(model: a, title: "Attack", scale: .envTime(default: 10), format: .milliseconds)
        KnobHost(model: b, title: "Decay", scale: .envTime(default: 300), format: .milliseconds)
      }
    }
    .padding(8)
    .environment(\.editEpoch, page.epoch)
  }
}

MainActor.assumeIsolated {
  let page = TypeInPage()
  let a = KnobModel(10), b = KnobModel(300), other = KnobModel(40)
  let st = RackBridgeState()
  let size = NSRect(x: 0, y: 0, width: 520, height: 220)
  let root = EditorRootView(frame: NSRect(x: 0, y: 0, width: 260, height: 220))
  var undos = 0
  root.onUndo = { _ in undos += 1; return true }
  let host = NSHostingView(rootView: TypeInPageView(page: page, a: a, b: b).environmentObject(st).frame(width: 260, height: 220))
  host.frame = root.bounds
  root.addSubview(host)
  // A second editor in the same window (another plug-in's): its field is not ours.
  let root2 = EditorRootView(frame: NSRect(x: 260, y: 0, width: 260, height: 220))
  let host2 = NSHostingView(rootView: KnobHost(model: other, title: "Sustain", scale: .sustain(), format: .percent)
    .environmentObject(RackBridgeState()).frame(width: 260, height: 220))
  host2.frame = root2.bounds
  root2.addSubview(host2)
  let container = NSView(frame: size)
  container.addSubview(root)
  container.addSubview(root2)
  // A host control beside the editors, outside both roots, that takes the keyboard on a click (not a text field).
  let hostControl = FocusTakingView(frame: NSRect(x: 2, y: 2, width: 30, height: 12))
  container.addSubview(hostControl)
  let panel = TypeInPanel(contentRect: size, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = container
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  container.layoutSubtreeIfNeeded()
  spin(0.4)
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  let faces = knobFaces(host)
  guard faces.count == 2, let otherFace = knobFaces(host2).first else { fail("H6: the knobs are missing"); return }
  @MainActor func centre(_ f: NSView) -> NSPoint { let r = f.convert(f.bounds, to: nil); return NSPoint(x: r.midX, y: r.midY) }
  @MainActor func typeIn() -> KnobTypeInNSTextField? {
    (panel.firstResponder as? NSTextView).flatMap { ($0.delegate as AnyObject?) as? KnobTypeInNSTextField }
  }
  @MainActor func responder() -> String {
    guard let r = panel.firstResponder else { return "nobody" }
    if let t = r as? NSTextView, let d = t.delegate as? NSTextField { return "the field editor of \(type(of: d)) \"\(d.placeholderString ?? "")\"" }
    return String(describing: type(of: r))
  }
  @MainActor func open(_ face: NSView, _ name: String, settle: Double = 0.3) -> Bool {
    panel.seemsKey = false   // as after the user went elsewhere: each opening asks for the key window once
    let asked = keyRequests
    doubleClickThroughApp(panel, centre(face), settle: settle)
    if settle == 0 { spin(0.3) }
    guard let f = typeIn(), f.isDescendant(of: container) else {
      fail("H6: a double-click on \(name) left the keyboard with \(responder()), not its type-in")
      return false
    }
    if keyRequests == asked { fail("H6: the type-in on \(name) never asked for the key window") }
    return true
  }
  @MainActor func openTypeIns() -> Int { descendants(container).compactMap { $0 as? KnobTypeInNSTextField }.count }
  if panel.isKeyWindow || NSApp.keyWindow != nil { fail("H6: a harness window is key") }
  // 1. E4 step 9: double-click Attack; type 50, Return: Attack gets 50, the name and Fine stay.
  if open(faces[0], "Attack") {
    typeToPanel(panel, "50")
    returnToPanel(panel)
    spin(0.2)
    if a.sent != [50] { fail("H6: typing 50 and Return into Attack's type-in sent \(a.sent), not [50]") }
    if page.name != "Bass" || !page.fineSent.isEmpty { fail("H6: the keys reached the name (\(page.name)) or Fine (\(page.fineSent))") }
    if openTypeIns() != 0 { fail("H6: Return left the type-in open") }
  }
  // 2. E1's sequence: Return, and in the same turn a double-click on the next knob (no wait between them).
  if open(faces[0], "Attack (before the quick double-click)") {
    typeToPanel(panel, "60")
    returnToPanel(panel)
    if open(faces[1], "Decay at once after Attack's Return", settle: 0) {
      typeToPanel(panel, "70")
      returnToPanel(panel)
      spin(0.2)
      if a.sent.last != 60 || b.sent != [70] { fail("H6: Return then at once Decay: Attack \(a.sent), Decay \(b.sent), not …60 and [70]") }
      if page.name != "Bass" || !page.fineSent.isEmpty { fail("H6: the quick sequence reached the name or Fine") }
    }
  }
  // 3. A finished type-in never takes the keyboard back (Codex gate H1, confirmation H2): a type-in field put in the window,
  //    finished (Return) and the name field given the keyboard, all before the main queue runs the opening's queued
  //    retry; once it has run, the name field still has the keyboard. (Before 356c8d0 the retry took it back.)
  if let name = descendants(host).compactMap({ $0 as? NSTextField }).first(where: { $0.placeholderString == "Name" }) {
    let model = KnobTypeInModel()
    model.value = 10
    model.format = .milliseconds
    var ended = 0
    model.onEnd = { ended += 1 }
    let field = KnobTypeInNSTextField(frame: NSRect(x: 150, y: 190, width: 60, height: 19))
    field.model = model
    field.delegate = field
    model.field = field
    field.stringValue = model.text
    root.addSubview(field)   // takes the keyboard and queues its retry: the main queue does not run before the checks
    if let editor = field.currentEditor() as? NSTextView {
      _ = field.control(field, textView: editor, doCommandBy: #selector(NSResponder.insertNewline(_:)))
    } else {
      fail("H6: a type-in put in the window did not take the keyboard")
    }
    panel.makeFirstResponder(name)
    spin(0.3)   // the queued retry runs here
    if ended != 1 { fail("H6: Return ended the type-in \(ended) times, not once") }
    if (panel.firstResponder as? NSTextView)?.delegate as AnyObject? !== name {
      fail("H6: the finished type-in's queued retry took the keyboard back from the name field (\(responder()))")
    }
    field.removeFromSuperview()
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  // 4. Escape down and up through the editor's key monitor: cancels, both phases taken (never Live's), nothing sent.
  a.sent = []
  if open(faces[0], "Attack (Escape)") {
    typeToPanel(panel, "20")
    if !root.monitored(keyEvent(panel, .keyDown, "\u{1B}", keyCode: 53)) { fail("H6: the monitor passed Escape's key-down on") }
    if !root.monitored(keyEvent(panel, .keyUp, "\u{1B}", keyCode: 53)) { fail("H6: the monitor passed Escape's key-up on") }
    spin(0.2)
    if !a.sent.isEmpty { fail("H6: Escape in the type-in sent \(a.sent)") }
    if openTypeIns() != 0 { fail("H6: Escape left the type-in open") }
  }
  // 5. ⌘Z inside the box does nothing (consumed, not the history); ⌘A selects; ⌘V pastes (the spy's text, not the
  //    owner's pasteboard); then a blur applies and closes.
  if open(faces[0], "Attack (⌘Z, ⌘A, ⌘V, blur)") {
    typeToPanel(panel, "3")
    let before = undos
    if !root.monitored(commandZ(panel)) { fail("H6: ⌘Z inside the type-in passed on (to the host)") }
    if undos != before { fail("H6: ⌘Z inside the type-in ran the editor's undo") }
    if !root.monitored(keyEvent(panel, .keyDown, "a", keyCode: 0, flags: .command)) { fail("H6: ⌘A in the type-in was not taken") }
    if let t = panel.firstResponder as? NSTextView, t.selectedRange().length != (t.string as NSString).length {
      fail("H6: ⌘A selected \(t.selectedRange()) of \"\(t.string)\"")
    }
    let pastes = panel.spy.pastes
    if !root.monitored(keyEvent(panel, .keyDown, "v", keyCode: 9, flags: .command)) { fail("H6: ⌘V in the type-in was not taken") }
    if panel.spy.pastes != pastes + 1 { fail("H6: ⌘V did not paste into the type-in") }
    panel.makeFirstResponder(nil)
    spin(0.2)
    if a.sent.last != 12 { fail("H6: leaving the type-in after the paste sent \(a.sent), not 12") }
    if openTypeIns() != 0 { fail("H6: leaving the type-in left it open") }
  }
  // 6. ↑, Shift-↑ step from the value, each sent, the box open with the keyboard; a typed value then applies.
  a.sent = []
  if open(faces[0], "Attack (arrows)") {
    keyToPanel(panel, "\u{F700}", keyCode: 126)
    spin(0.1)
    keyToPanel(panel, "\u{F700}", keyCode: 126, flags: .shift)
    spin(0.1)
    if a.sent.count != 2 || !(a.sent[0] > 12 && a.sent[1] > a.sent[0]) { fail("H6: ↑ then Shift-↑ sent \(a.sent), not two rising steps") }
    if typeIn() == nil { fail("H6: a step cost the type-in the keyboard (\(responder()))") }
    typeToPanel(panel, "40")
    returnToPanel(panel)
    spin(0.2)
    if a.sent.last != 40 { fail("H6: a value typed after the steps sent \(a.sent), not …40") }
  }
  // 7. The editor closing mid-edit (the close flush) applies the typed value.
  if open(faces[1], "Decay (close flush)") {
    typeToPanel(panel, "25")
    st.pendingDrafts.flush()
    spin(0.1)
    if b.sent.last != 25 { fail("H6: the close flush sent \(b.sent), not 25") }
    panel.makeFirstResponder(nil)
    spin(0.2)
  }
  // 8. A state load mid-edit drops the typed text, and the box keeps the keyboard: a value typed afterwards applies.
  a.sent = []
  if open(faces[0], "Attack (recall)") {
    typeToPanel(panel, "45")
    page.epoch += 1
    spin(0.2)
    if typeIn() == nil { fail("H6: the state load cost the type-in the keyboard (\(responder()))") }
    returnToPanel(panel)
    spin(0.2)
    if !a.sent.isEmpty { fail("H6: a typed value survived a state load: sent \(a.sent)") }
    if open(faces[0], "Attack (after the recall)") {
      typeToPanel(panel, "46")
      returnToPanel(panel)
      spin(0.2)
      if a.sent != [46] { fail("H6: after the recall a typed 46 sent \(a.sent)") }
    }
  }
  // 9. SwiftUI's focus pass right after the opening (the keyboard taken away before any key): the box stays open and
  //    takes it back (review m5); later, a loss of the keyboard closes it.
  a.sent = []
  if open(faces[0], "Attack (early focus loss)", settle: 0.08) {   // well inside the type-in's grace after its opening
    panel.makeFirstResponder(nil)
    spin(0.2)
    if openTypeIns() != 1 || typeIn() == nil { fail("H6: an early loss of the keyboard closed the type-in or kept the keyboard away (\(responder()))") }
    typeToPanel(panel, "47")
    returnToPanel(panel)
    spin(0.2)
    if a.sent != [47] { fail("H6: after an early focus loss a typed 47 sent \(a.sent)") }
  }
  // 9a. Fix I1 (Codex gate I1): Escape while an untouched box is open but the keyboard is on a view of the editor that is
  //     no text (SwiftUI's focus pass, its retake still queued): the box is cancelled and both Escape phases are taken
  //     (never Live's, which would close the window), nothing sent, and the queued retake takes nothing back.
  a.sent = []
  if open(faces[0], "Attack (Escape during the focus pass)", settle: 0.08) {
    let proxy = FocusableView(frame: NSRect(x: 240, y: 2, width: 10, height: 10))
    root.addSubview(proxy)
    panel.makeFirstResponder(proxy)   // the main queue does not run before Escape: the retake is still pending
    if !root.monitored(keyEvent(panel, .keyDown, "\u{1B}", keyCode: 53)) { fail("H6/I1: Escape during the focus pass passed on to the host with the box open") }
    if !root.monitored(keyEvent(panel, .keyUp, "\u{1B}", keyCode: 53)) { fail("H6/I1: Escape's key-up during the focus pass passed on") }
    spin(0.3)
    if openTypeIns() != 0 { fail("H6/I1: Escape during the focus pass left the box open") }
    if typeIn() != nil { fail("H6/I1: the cancelled box's queued retake took the keyboard back") }
    if !a.sent.isEmpty { fail("H6/I1: Escape during the focus pass sent \(a.sent)") }
    proxy.removeFromSuperview()
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  // 9a2. Codex gate I2: the box's deferred blur pending while a host field outside the editors, or another editor in the
  //      window, holds the keyboard: Escape is theirs (passed on), the box is not cancelled by it and then closes through
  //      its own blur path, nothing sent.
  for (label, target) in [("a host field", "host"), ("another editor", "other")] {
    a.sent = []
    guard open(faces[0], "Attack (Escape with the focus on \(label))", settle: 0.08) else { continue }
    // A text field: a non-text taker looks like SwiftUI's focus pass, which the box takes the keyboard back from (H6).
    let taker = NSTextField(frame: NSRect(x: 40, y: 2, width: 60, height: 19))
    (target == "host" ? container : root2).addSubview(taker)
    panel.makeFirstResponder(taker)   // our box's blur decision is still queued
    let focusNow = root.focus()
    if focusNow != .foreignText && focusNow != .otherEditor { print("NOT REPRODUCIBLE: \(label) did not take the keyboard (\(focusNow))") }
    if root.monitored(keyEvent(panel, .keyDown, "\u{1B}", keyCode: 53)) { fail("H6/I2: this editor took Escape from \(label) while its box was closing") }
    if root.monitored(keyEvent(panel, .keyUp, "\u{1B}", keyCode: 53)) { fail("H6/I2: this editor took Escape's key-up from \(label)") }
    if descendants(container).compactMap({ $0 as? KnobTypeInNSTextField }).filter(\.isOpen).count != 1 { fail("H6/I2: Escape meant for \(label) cancelled our box") }
    spin(0.3)
    if openTypeIns() != 0 { fail("H6/I2: our box stayed open after \(label) took the keyboard") }
    if !a.sent.isEmpty { fail("H6/I2: the untouched box sent \(a.sent)") }
    taker.removeFromSuperview()
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  // 9b. A user's click on an empty part of the editor right after the opening (within 0.1 s, before any key) is a blur, not
  //     SwiftUI's focus pass: the box closes and does not take the keyboard back (Codex confirmation H2).
  a.sent = []
  if open(faces[0], "Attack (an early click elsewhere)", settle: 0.02) {
    let empty = NSPoint(x: 250, y: 6)   // the left editor's bottom-right corner: no control there
    clickThroughApp(panel, .leftMouseDown, empty, clicks: 1)
    clickThroughApp(panel, .leftMouseUp, empty, clicks: 1)
    spin(0.4)
    if openTypeIns() != 0 || typeIn() != nil { fail("H6: after an early click elsewhere the type-in stayed open or took the keyboard back (\(responder()))") }
    if !a.sent.isEmpty { fail("H6: an early click elsewhere sent \(a.sent) with nothing typed") }
  }
  // 9c. The window resigns key before the opening's queued retake runs (SwiftUI's focus pass took the keyboard first):
  //     no retake, and the box closes (Codex confirmation H3).
  if let name = descendants(host).compactMap({ $0 as? NSTextField }).first(where: { $0.placeholderString == "Name" }) {
    _ = name
    panel.seemsKey = false
    let model = KnobTypeInModel()
    model.value = 10
    model.format = .milliseconds
    var ended = 0
    model.onEnd = { ended += 1 }
    let field = KnobTypeInNSTextField(frame: NSRect(x: 150, y: 190, width: 60, height: 19))
    field.model = model
    field.delegate = field
    model.field = field
    field.stringValue = model.text
    let asked = keyRequests
    root.addSubview(field)          // the opening: one request for the key window, the keyboard, a retake queued
    panel.makeFirstResponder(nil)   // SwiftUI's focus pass takes the keyboard away (its decision queued too)
    panel.seemToResignKey()         // and the user goes elsewhere: before the main queue runs either
    spin(0.3)
    if keyRequests != asked + 1 { fail("H6: the type-in asked for the key window \(keyRequests - asked) times, not once") }
    if field.currentEditor() != nil { fail("H6: the type-in took the keyboard back after its window resigned key") }
    if ended != 1 { fail("H6: after the window resigned key the type-in ended \(ended) times, not once (it should close)") }
    field.removeFromSuperview()
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  // 9d. An early click (within 0.1 s of the opening) on a host control beside the editor, outside its root: the box
  //     closes, applies, and does not take the keyboard back from that control (Codex confirmation H3).
  a.sent = []
  if open(faces[0], "Attack (an early click on a host control)", settle: 0.02) {
    let r = hostControl.convert(hostControl.bounds, to: nil)
    let p = NSPoint(x: r.midX, y: r.midY)
    clickThroughApp(panel, .leftMouseDown, p, clicks: 1)
    clickThroughApp(panel, .leftMouseUp, p, clicks: 1)
    spin(0.4)
    if panel.firstResponder !== hostControl { fail("H6: after an early click on a host control the keyboard is with \(responder()), not the control") }
    if openTypeIns() != 0 { fail("H6: an early click on a host control left the type-in open") }
    if !a.sent.isEmpty { fail("H6: an early click on a host control sent \(a.sent) with nothing typed") }
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  // 9e. Re-parenting (Codex confirmation H4): an ended type-in that re-enters a window asks for nothing; an open one that
  //     re-enters never asks for the key window again (at most the keyboard, under the retake rules).
  do {
    let model = KnobTypeInModel()
    model.value = 10
    model.format = .milliseconds
    let field = KnobTypeInNSTextField(frame: NSRect(x: 150, y: 190, width: 60, height: 19))
    field.model = model
    field.delegate = field
    model.field = field
    field.stringValue = model.text
    panel.seemsKey = false
    let asked = keyRequests
    root.addSubview(field)   // the opening: one request
    spin(0.1)
    field.removeFromSuperview()
    panel.seemsKey = false   // the user went elsewhere meanwhile
    root.addSubview(field)   // re-entered while open
    spin(0.2)
    if keyRequests != asked + 1 { fail("H6: an open type-in that re-entered its window asked for the key window again (\(keyRequests - asked) requests)") }
    if field.currentEditor() != nil { fail("H6: an open type-in re-entered a window that is not key and took the keyboard") }
    model.cancel()           // ended (Escape)
    field.removeFromSuperview()
    panel.seemsKey = false
    root.addSubview(field)   // an ended box re-enters
    spin(0.2)
    if keyRequests != asked + 1 { fail("H6: an ended type-in that re-entered its window asked for the key window") }
    if field.currentEditor() != nil || field.watching { fail("H6: an ended type-in that re-entered its window took the keyboard or watches it") }
    field.removeFromSuperview()
    panel.makeFirstResponder(nil)
    spin(0.1)
  }
  // 9f. A window closed while both it and the field are still held (Codex confirmation H4): the box ends with its typed
  //     value applied, no monitor or observer is left, and nothing asks for the key window.
  do {
    var sent: [Double] = []
    let model = KnobTypeInModel()
    model.value = 10
    model.format = .milliseconds
    model.commit = { sent.append($0) }
    var ended = 0
    model.onEnd = { ended += 1 }
    let field = KnobTypeInNSTextField(frame: NSRect(x: 10, y: 10, width: 60, height: 19))
    field.model = model
    field.delegate = field
    model.field = field
    field.stringValue = model.text
    let held = TypeInPanel(contentRect: NSRect(x: 0, y: 0, width: 100, height: 40), styleMask: [.titled, .nonactivatingPanel],
                           backing: .buffered, defer: false)
    held.isReleasedWhenClosed = false
    let content = NSView(frame: NSRect(x: 0, y: 0, width: 100, height: 40))
    held.contentView = content
    held.setFrameOrigin(NSPoint(x: screens.maxX + 2400, y: screens.maxY + 2400))
    held.orderFrontRegardless()
    content.addSubview(field)   // the opening
    if let editor = field.currentEditor() as? NSTextView {
      editor.selectAll(nil)
      editor.insertText("33", replacementRange: editor.selectedRange())
    } else {
      fail("H6: the held window's type-in has no field editor")
    }
    let asked = keyRequests
    held.close()
    spin(0.2)
    if sent != [33] || ended != 1 { fail("H6: closing the held window sent \(sent) and ended the box \(ended) times, not [33] once") }
    if field.watching { fail("H6: closing the held window left the type-in's monitor or observers installed") }
    if keyRequests != asked { fail("H6: closing the held window asked for the key window") }
    withExtendedLifetime((held, field)) {}
  }
  // 10. Another editor's type-in in the same window: not ours (its ⌘Z and Escape are not ours to take).
  doubleClickThroughApp(panel, centre(otherFace))
  if let f = typeIn(), f.isDescendant(of: root2) {
    if root.focus() != .otherEditor { fail("H6: another editor's type-in reads as \(root.focus()) to this editor") }
    if root.monitored(commandZ(panel)) { fail("H6: this editor took ⌘Z from another editor's type-in") }
    if root.monitored(keyEvent(panel, .keyDown, "\u{1B}", keyCode: 53)) { fail("H6: this editor took Escape from another editor's type-in") }
    if root2.focus() != .ownField(editable: true) { fail("H6: the other editor does not see its own type-in") }
  } else {
    fail("H6: a double-click on the other editor's knob did not give it the keyboard (\(responder()))")
  }
}
MainActor.assumeIsolated { sectionDone("the knobs' type-in keyboard checked") }

// MARK: - Fix H7 (the Live checklist, Note 2): a tick of the open panel's dot costs no layout or redraw of the page
// Near the end: it swaps NSView's and CALayer's draw, invalidation and display methods for counting ones. Its panel never becomes key (InertPanel). Before the fix (the dot an
// NSView): 25 ticks drew the dot 25 times, no hosting-view layout (scratchpad/m6/fixh/h7-before.log).

/// Counts its layout and draw passes.
final class CountingHost<V: View>: NSHostingView<V> {
  var layouts = 0
  var draws = 0
  override func layout() { layouts += 1; super.layout() }
  override func draw(_ dirtyRect: NSRect) { draws += 1; super.draw(dirtyRect) }
}

/// Every draw, invalidation and layer display in the process while counting, by what and class (the test swaps NSView's
/// and CALayer's methods: an override of `draw(_:)` that skips super still needs an invalidation or a layer display).
nonisolated(unsafe) var drawsByClass: [String: Int] = [:]
nonisolated(unsafe) var counting = false
func countDraw(_ what: String, _ o: AnyObject) {
  if counting { drawsByClass["\(what) \(String(describing: type(of: o)))", default: 0] += 1 }
}
extension NSView {
  @objc func h7CountingDraw(_ r: NSRect) { countDraw("draw", self); h7CountingDraw(r) }   // the originals (swapped)
  @objc func h7CountingSetNeedsDisplay(_ flag: Bool) { if flag { countDraw("needsDisplay", self) }; h7CountingSetNeedsDisplay(flag) }
  @objc func h7CountingSetNeedsDisplayIn(_ r: NSRect) { countDraw("needsDisplayIn", self); h7CountingSetNeedsDisplayIn(r) }
  @objc func h7CountingUpdateLayer() { countDraw("updateLayer", self); h7CountingUpdateLayer() }
}
extension CALayer {
  @objc func h7CountingLayerDisplay() { countDraw("layer display", self); h7CountingLayerDisplay() }
  @objc func h7CountingLayerSetNeedsDisplay() { countDraw("layer needsDisplay", self); h7CountingLayerSetNeedsDisplay() }
  @objc func h7CountingLayerDraw(_ ctx: CGContext) { countDraw("layer draw", self); h7CountingLayerDraw(ctx) }
}

/// Where the test's dot is: the driver moves it.
final class DotDriver {
  var x = 0.1
  var y = 0.5
}

MainActor.assumeIsolated {
  func swap(_ c: AnyClass, _ original: Selector, _ counting: Selector) {
    if let a = class_getInstanceMethod(c, original), let b = class_getInstanceMethod(c, counting) { method_exchangeImplementations(a, b) }
    else { fail("H7: cannot instrument \(original)") }
  }
  swap(NSView.self, #selector(NSView.draw(_:)), #selector(NSView.h7CountingDraw(_:)))
  swap(NSView.self, NSSelectorFromString("setNeedsDisplay:"), #selector(NSView.h7CountingSetNeedsDisplay(_:)))
  swap(NSView.self, #selector(NSView.setNeedsDisplay(_:)), #selector(NSView.h7CountingSetNeedsDisplayIn(_:)))
  swap(NSView.self, #selector(NSView.updateLayer), #selector(NSView.h7CountingUpdateLayer))
  swap(CALayer.self, #selector(CALayer.display), #selector(CALayer.h7CountingLayerDisplay))
  swap(CALayer.self, #selector(CALayer.setNeedsDisplay as (CALayer) -> () -> Void), #selector(CALayer.h7CountingLayerSetNeedsDisplay))
  swap(CALayer.self, #selector(CALayer.draw(in:)), #selector(CALayer.h7CountingLayerDraw(_:)))
  let driver = DotDriver()
  let st = RackBridgeState()
  st.applySnapshot(try! JSONEncoder().encode({ () -> Snapshot in var s = Snapshot(); s.instanceId = 2; s.instance.role = "voice"; return s }()))
  // An open-row-like page: the panel's Canvas with the dot over it, among texts and a knob, so a layout pass has work.
  let page = VStack(alignment: .leading, spacing: 6) {
    Text("LFO 1  Sine 1.00 Hz  → Fine").font(.caption)
    Canvas { g, size in g.stroke(Path(CGRect(origin: .zero, size: size)), with: .color(.accentColor)) }
      .frame(height: 56)
      .overlay { PanelDot(until: nil) { [driver] _ in ShapePoint(x: driver.x, y: driver.y) } }
    HStack { ForEach(0..<6) { i in Text("Knob \(i)").font(.caption2) } }
    Text("Drag, scroll or double-click a knob; Option-click for its default.").font(.caption)
  }.padding(8).environmentObject(st)
  let size = NSRect(x: 0, y: 0, width: 400, height: 180)
  let host = CountingHost(rootView: AnyView(page.frame(width: 400, height: 180)))
  host.frame = size
  let panel = InertPanel(contentRect: size, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = host
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  host.layoutSubtreeIfNeeded()
  spin(0.5)
  guard let dotView = descendants(host).compactMap({ $0 as? PanelDotNSView }).first else {
    fail("H7: no panel dot"); return
  }
  if panel.isKeyWindow { fail("H7: the test panel became key") }
  @MainActor func run(_ name: String, ticks: Int, move: Bool) -> (layouts: Int, draws: Int, moved: Int, byClass: [String: Int]) {
    spin(0.2)
    host.layouts = 0
    host.draws = 0
    drawsByClass = [:]
    counting = true
    defer { counting = false }
    var moved = 0
    for _ in 0..<ticks {
      if move { driver.x = driver.x >= 0.9 ? 0.1 : driver.x + 0.02 }
      let before = dotView.dotFrame?.origin
      dotView.tick()
      if dotView.dotFrame?.origin != before { moved += 1 }
      spin(0.04)   // a 25 Hz tick's interval: the run loop commits in between
      panel.displayIfNeeded()   // the display pass an on-screen window gets each frame (offscreen, none runs by itself)
    }
    spin(0.1)
    let r = (host.layouts, host.draws, moved, drawsByClass)
    print("H7 \(name): \(ticks) ticks, dot moved \(moved), host layout() \(r.0), host draw \(r.1), draws by class \(r.3.sorted { $0.key < $1.key })")
    return r
  }
  // The dot is a sublayer of a layer-backed view whose layer follows its flipped geometry: y = 0.9 (near the top) sits
  // near the view's top in view coordinates.
  if dotView.layer?.isGeometryFlipped != true { fail("H7: the dot view's layer is not geometry-flipped: the dot would sit upside down") }
  driver.y = 0.9
  dotView.tick()
  if let f = dotView.dotFrame {
    let top = 4 + (1 - 0.9) * (dotView.bounds.height - 8)   // panelPoint's y for 0.9, in the flipped view
    if abs(f.midY - top) > 0.5 { fail("H7: the dot for y 0.9 sits at y \(f.midY) in its view, not \(top) (upside down?)") }
  } else {
    fail("H7: the dot is hidden")
  }
  driver.y = 0.5
  dotView.tick()
  host.layouts = 0
  drawsByClass = [:]
  counting = true
  dotView.needsDisplay = true
  panel.displayIfNeeded()
  counting = false
  host.needsLayout = true
  host.layoutSubtreeIfNeeded()
  if host.layouts < 1 || drawsByClass.isEmpty { fail("H7: the counters see nothing (layouts \(host.layouts), draws \(drawsByClass))") }
  let moving = run("dot moving", ticks: 25, move: true)
  _ = run("ticks, dot still", ticks: 25, move: false)
  _ = run("no ticks", ticks: 0, move: false)
  if moving.moved != 25 { fail("H7: the driver moved the dot \(moving.moved) times, not 25") }
  if moving.layouts > 0 { fail("H7: 25 dot ticks ran \(moving.layouts) layout passes of the hosting view") }
  let draws = moving.byClass.values.reduce(0, +) + moving.draws
  if draws > 1 { fail("H7: 25 dot ticks drew \(draws) times (\(moving.byClass)): a tick should only move a layer") }
  panel.contentView = nil
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("the panel dot's tick cost checked") }

// MARK: - Fix H8 (the Live checklist, Note 4): a held Trigger button lets go when its view leaves the window
// This proves the release cleanup (the VST3 window closing on Escape while Trigger is held), not that Escape reaches Live
// while the button is held: that stays the by-hand check (E9 step 2).

MainActor.assumeIsolated {
  let size = NSRect(x: 0, y: 0, width: 120, height: 40)
  let panel = InertPanel(contentRect: size, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  let container = NSView(frame: size)
  let button = TriggerMouseNSView(frame: NSRect(x: 10, y: 10, width: 60, height: 20))
  var downs = 0, ups = 0
  button.down = { downs += 1 }
  button.up = { ups += 1 }
  container.addSubview(button)
  panel.contentView = container
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  spin(0.1)
  let press = NSEvent.mouseEvent(with: .leftMouseDown, location: NSPoint(x: 40, y: 20), modifierFlags: [],
                                 timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: panel.windowNumber, context: nil,
                                 eventNumber: 0, clickCount: 1, pressure: 1)!
  button.mouseDown(with: press)
  if !button.holding || downs != 1 { fail("H8: the Trigger press did not hold (holding \(button.holding), downs \(downs))") }
  button.removeFromSuperview()   // the window closing (Escape on the VST3) takes the view out of its window
  spin(0.05)
  if button.holding || ups != 1 { fail("H8: the held Trigger did not let go when its view left the window (ups \(ups))") }
  panel.contentView = button   // back in a window and out again: no second release
  panel.contentView = nil
  if ups != 1 { fail("H8: the Trigger let go \(ups) times") }
  if panel.isKeyWindow { fail("H8: the test panel became key") }
  panel.orderOut(nil)
}
MainActor.assumeIsolated { sectionDone("the Trigger button's release on leaving the window checked") }

// MARK: - Fix I1 (the Live checklist, recheck of fix H): Escape after a knob took a drag or a click is Live's
// In Live, after a knob took a drag (Env 1 Attack) Escape no longer closed the plug-in window (VST3 and AU), and a click on
// an empty spot did not bring it back. The drag's press gives the knob SwiftUI's focus (its key proxy becomes the window's
// first responder) and nothing took it away. Before any knob drag Escape reaches the window with the window itself as
// first responder, and Live closes it. Escape must reach the window that way whenever no text box of ours is being edited
// (in an open type-in it stays the editor's: the H6 section's case 4). The panel records each Escape key-down that reaches
// the window and the first responder then; presses go through the app's queue, as Live delivers them.

/// A mouse event with `clicks` and `flags` through the app's queue (posted, dequeued, sent: `NSApp.currentEvent` while
/// handled).
@MainActor func pressThroughApp(_ w: NSWindow, _ type: NSEvent.EventType, _ p: NSPoint, clicks: Int = 1,
                                flags: NSEvent.ModifierFlags = []) {
  let e = NSEvent.mouseEvent(with: type, location: p, modifierFlags: flags, timestamp: ProcessInfo.processInfo.systemUptime,
                             windowNumber: w.windowNumber, context: nil, eventNumber: 0, clickCount: clicks, pressure: 1)!
  NSApp.postEvent(e, atStart: false)
  let deadline = Date().addingTimeInterval(1)
  while Date() < deadline {
    // Only the left button's events: draining the rest (AppKit's own) lets the harness become the active app.
    guard let got = NSApp.nextEvent(matching: [.leftMouseDown, .leftMouseDragged, .leftMouseUp], until: Date().addingTimeInterval(0.05),
                                    inMode: .default, dequeue: true) else { continue }
    NSApp.sendEvent(got)
    if got.type == type { break }
  }
  spin(0.03)
}

/// The I1 panel: notes the first responder at each Escape key-down that reaches the window (where Live's own handling
/// is, or above it). It answers Escape itself (no beep on the owner's machine).
final class EscapePanel: OffscreenPanel {
  var escapes: [NSResponder?] = []
  override func keyDown(with event: NSEvent) {
    if event.keyCode == 53 { escapes.append(firstResponder) } else { super.keyDown(with: event) }
  }
  override func keyUp(with event: NSEvent) {
    if event.keyCode != 53 { super.keyUp(with: event) }
  }
}

/// Escape down and up as the app dispatches it: the editor's key monitor first, then the window; true when the editor
/// took the key-down.
@MainActor func escapeThroughApp(_ root: EditorRootView, _ panel: NSWindow) -> Bool {
  let down = keyEvent(panel, .keyDown, "\u{1B}", keyCode: 53)
  let took = root.monitored(down)
  if !took { panel.sendEvent(down) }
  let up = keyEvent(panel, .keyUp, "\u{1B}", keyCode: 53)
  if !root.monitored(up) { panel.sendEvent(up) }
  return took
}

MainActor.assumeIsolated {
  let a = KnobModel(500), b = KnobModel(900)
  let size = NSRect(x: 0, y: 0, width: 260, height: 120)
  let root = EditorRootView(frame: size)
  var undos = 0
  root.onUndo = { _ in undos += 1; return true }
  let host = NSHostingView(rootView: HStack(spacing: 10) {
    KnobHost(model: a, title: "Attack", scale: .envTime(default: 10), format: .milliseconds)
    KnobHost(model: b, title: "Decay", scale: .envTime(default: 300), format: .milliseconds)
    Spacer()
  }.padding(8).environmentObject(RackBridgeState()).frame(width: 260, height: 120))
  host.frame = root.bounds
  root.addSubview(host)
  let container = NSView(frame: size)
  container.addSubview(root)
  let panel = EscapePanel(contentRect: size, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = container
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  container.layoutSubtreeIfNeeded()
  spin(0.4)
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  let faces = knobFaces(host)
  guard faces.count == 2 else { fail("I1: the knobs are missing"); return }
  @MainActor func centre(_ f: NSView) -> NSPoint { let r = f.convert(f.bounds, to: nil); return NSPoint(x: r.midX, y: r.midY) }
  @MainActor func inEditor(_ r: NSResponder?) -> Bool { (r as? NSView)?.isDescendant(of: root) ?? false }
  @MainActor func responder() -> String { panel.firstResponder.map { String(describing: type(of: $0)) } ?? "nobody" }
  @MainActor func escapeIsLive(_ when: String) {
    panel.escapes = []
    if escapeThroughApp(root, panel) { fail("I1: \(when): the editor took Escape with no text box of ours edited"); return }
    guard panel.escapes.count == 1 else { fail("I1: \(when): Escape reached the window \(panel.escapes.count) times, not once"); return }
    if let r = panel.escapes[0], inEditor(r) {
      fail("I1: \(when): Escape reached the window with the keyboard still on the editor's \(type(of: r)) (Live then keeps its window open)")
    }
  }
  @MainActor func drag(_ face: NSView) {
    let c = centre(face)
    pressThroughApp(panel, .leftMouseDown, c)
    for i in 1...4 { pressThroughApp(panel, .leftMouseDragged, NSPoint(x: c.x, y: c.y + Double(i) * 5)) }
    pressThroughApp(panel, .leftMouseUp, NSPoint(x: c.x, y: c.y + 20))
    spin(0.3)
  }
  // 1. Before any knob is touched: the window's.
  escapeIsLive("before any knob was touched")
  // 2. A drag on Attack: the knob holds SwiftUI's focus afterwards; Escape is still the window's.
  drag(faces[0])
  if a.sent.isEmpty { fail("I1: the drag on Attack sent nothing") }
  if !inEditor(panel.firstResponder) { fail("I1: the drag on Attack left the keyboard with \(responder()), not the knob (the fault's state)") }
  escapeIsLive("after a drag on Attack")
  // 3. A drag, then a click on an empty spot of the editor.
  drag(faces[0])
  pressThroughApp(panel, .leftMouseDown, NSPoint(x: 240, y: 20))
  pressThroughApp(panel, .leftMouseUp, NSPoint(x: 240, y: 20))
  spin(0.2)
  escapeIsLive("after a drag on Attack and a click on an empty spot")
  // 4. A click on Decay gives it the keyboard for ↑ / ↓: ↑ steps it; Escape afterwards is the window's.
  spin(NSEvent.doubleClickInterval)
  pressThroughApp(panel, .leftMouseDown, centre(faces[1]))
  pressThroughApp(panel, .leftMouseUp, centre(faces[1]))
  spin(0.3)
  let stepsBefore = b.sent.count
  keyToPanel(panel, "\u{F700}", keyCode: 126)
  spin(0.1)
  if !inEditor(panel.firstResponder) { fail("I1: a click on Decay left the keyboard with \(responder()), not the knob") }
  if b.sent.count != stepsBefore + 1 || b.value <= 900 { fail("I1: ↑ after a click on Decay sent \(b.sent.count - stepsBefore) edits (value \(b.value)), not one step up") }
  escapeIsLive("after a click on Decay and ↑")
  // 5. ⌘Z after a knob drag still goes to the editor's history.
  drag(faces[0])
  undos = 0
  if !root.monitored(keyEvent(panel, .keyDown, "z", keyCode: 6, flags: .command)) || undos != 1 {
    fail("I1: ⌘Z after a knob drag did not reach the editor's history (\(undos))")
  }
  escapeIsLive("after a drag on Attack and ⌘Z")
  if keyRequests < 0 || panel.isKeyWindow { fail("I1: the panel became key") }
}
MainActor.assumeIsolated { sectionDone("Escape after a knob's drag or click checked") }

// MARK: - Fix I2 (the Live checklist, recheck of fix H): quick Option-clicks on different knobs each reset their knob
// In Live, Option-clicks on different knobs with no pause reset only the first: AppKit counts clicks across views, so a
// click on another knob within the double-click interval arrives as click 2 (or 3), and the knob took it for the second
// click of a double-click. A genuine double-click on one knob still opens its type-in once and is not a second tap.

MainActor.assumeIsolated {
  let a = KnobModel(500), b = KnobModel(900), c = KnobModel(2000)
  let size = NSRect(x: 0, y: 0, width: 300, height: 120)
  let root = EditorRootView(frame: size)
  let host = NSHostingView(rootView: HStack(spacing: 10) {
    KnobHost(model: a, title: "Attack", scale: .envTime(default: 10), format: .milliseconds)
    KnobHost(model: b, title: "Decay", scale: .envTime(default: 300), format: .milliseconds)
    KnobHost(model: c, title: "Release", scale: .envTime(default: 100), format: .milliseconds)
    Spacer()
  }.padding(8).environmentObject(RackBridgeState()).frame(width: 300, height: 120))
  host.frame = root.bounds
  root.addSubview(host)
  let container = NSView(frame: size)
  container.addSubview(root)
  let panel = EscapePanel(contentRect: size, styleMask: [.titled, .nonactivatingPanel], backing: .buffered, defer: false)
  panel.contentView = container
  let screens = NSScreen.screens.reduce(NSRect.zero) { $0.union($1.frame) }
  panel.setFrameOrigin(NSPoint(x: screens.maxX + 2000, y: screens.maxY + 2000))
  panel.orderFrontRegardless()
  container.layoutSubtreeIfNeeded()
  spin(0.4)
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  let faces = knobFaces(host)
  guard faces.count == 3 else { fail("I2: the knobs are missing"); return }
  @MainActor func centre(_ f: NSView) -> NSPoint { let r = f.convert(f.bounds, to: nil); return NSPoint(x: r.midX, y: r.midY) }
  @MainActor func typeIns() -> Int { descendants(container).compactMap { $0 as? KnobTypeInNSTextField }.count }
  @MainActor func optionClick(_ face: NSView, clicks: Int) {
    pressThroughApp(panel, .leftMouseDown, centre(face), clicks: clicks, flags: .option)
    pressThroughApp(panel, .leftMouseUp, centre(face), clicks: clicks, flags: .option)
  }
  // 1. Option-clicks on Attack, Decay and Release with no pause, counted 1, 2, 3 as AppKit counts them.
  for (i, face) in faces.enumerated() { optionClick(face, clicks: i + 1) }
  spin(0.3)
  if a.value != 10 || b.value != 300 || c.value != 100 {
    fail("I2: quick Option-clicks on three knobs left Attack \(a.value), Decay \(b.value), Release \(c.value), not 10, 300, 100")
  }
  if typeIns() != 0 { fail("I2: quick clicks on different knobs opened \(typeIns()) type-in(s)") }
  // 2. A genuine Option-double-click on Attack: one reset (its second click is no second tap), its type-in opens once.
  spin(NSEvent.doubleClickInterval + 0.1)
  a.value = 500
  a.sent = []
  spin(0.1)
  optionClick(faces[0], clicks: 1)
  optionClick(faces[0], clicks: 2)
  spin(0.3)
  if a.sent != [10] { fail("I2: an Option-double-click on Attack sent \(a.sent), not one reset to 10") }
  if typeIns() != 1 { fail("I2: an Option-double-click on Attack left \(typeIns()) type-ins open, not 1") }
  if typeIns() > 0 { _ = escapeThroughApp(root, panel) }
  spin(0.2)
  if typeIns() != 0 { fail("I2: Escape left Attack's type-in open") }
  // 3. A click on an empty spot, then at once an Option-click on Release (counted 2): Release resets.
  spin(NSEvent.doubleClickInterval + 0.1)
  c.value = 2000
  spin(0.1)
  pressThroughApp(panel, .leftMouseDown, NSPoint(x: 290, y: 10))
  pressThroughApp(panel, .leftMouseUp, NSPoint(x: 290, y: 10))
  optionClick(faces[2], clicks: 2)
  spin(0.3)
  if c.value != 100 { fail("I2: an Option-click on Release right after a click elsewhere left it at \(c.value), not 100") }
  if typeIns() != 0 { fail("I2: a click elsewhere then on Release opened a type-in") }
  // 4. A click on Attack, then at once a double-click on Decay (counted 2 and 3): Decay's type-in opens, once.
  spin(NSEvent.doubleClickInterval + 0.1)
  pressThroughApp(panel, .leftMouseDown, centre(faces[0]))
  pressThroughApp(panel, .leftMouseUp, centre(faces[0]))
  for n in 2...3 {
    pressThroughApp(panel, .leftMouseDown, centre(faces[1]), clicks: n)
    pressThroughApp(panel, .leftMouseUp, centre(faces[1]), clicks: n)
  }
  spin(0.3)
  if typeIns() != 1 { fail("I2: a double-click on Decay right after a click on Attack left \(typeIns()) type-ins open, not 1") }
  if typeIns() > 0 { _ = escapeThroughApp(root, panel) }
  spin(0.2)
  if panel.isKeyWindow { fail("I2: the panel became key") }
}
MainActor.assumeIsolated { sectionDone("quick Option-clicks on different knobs checked") }
/// H5: `s` with Env 1 an Input envelope and Env 2 a Gate one, their summaries at their longest.
func withLongEnvelopes(_ s: Snapshot) -> Snapshot {
  var t = s
  t.instance.voice.mod.env[0].trigger = "input"
  t.instance.voice.mod.env[0].attackMs = 1000
  t.instance.voice.mod.env[1].trigger = "gate"
  t.instance.voice.mod.env[1].releaseMs = 10000
  return t
}

// MARK: - Phase G (setup for anyone's rig): the first run's Add rows, Change… under modules, Remove interface on its row

MainActor.assumeIsolated {
  // 30. A new install's Edit setup: nothing is added by itself; an ES-8's row adds the interface with its module, whose
  //     Edit form opens (what it assumed, to change); another interface's "Add as interface" adds the interface alone.
  //     Each button clicked where drawn, in the whole editor at 600 x 560.
  for (name, detected, title) in [("an ES-8", [DetectedDeviceStatus(uid: "ES8-UID", name: "ES-8", outputs: 16, inputs: 12, rate: 48000)],
                                   "Add an ES-8 here"),
                                  ("another interface", [DetectedDeviceStatus(uid: "MOTU-UID", name: "UltraLite-mk5", outputs: 22,
                                                                              inputs: 18, rate: 48000)], HardwareText.addAsInterface)] {
    let ed = ScriptedEditor(firstRunFixture(detected))
    let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
    ed.st.go(.rack)
    ed.st.go(.setup(focus: .audioInterface))
    spin(0.4)
    if !ed.st.hardware.draft.devices.isEmpty || ed.sent.contains("checkStudio") {
      fail("check 30, \(name): the draft changed before any click (\(ed.st.hardware.draft.devices), sent \(ed.sent))")
    }
    if tap("check 30, \(name)", panel, host, title, ed.st) {
      spin(0.4)   // past the check's debounce
      let d = ed.st.hardware.draft
      let uid = detected[0].uid
      if title == HardwareText.addAsInterface {
        if d.devices.map(\.uid) != [uid] || !d.modules.isEmpty || ed.st.hardware.editing != nil {
          fail("check 30, \(name): Add as interface gave \(d.devices.map(\.uid)), modules \(d.modules.map(\.id)), editing \(String(describing: ed.st.hardware.editing))")
        }
      } else if d.devices.map(\.uid) != [uid] || d.modules.map(\.id) != ["es8"] || ed.st.hardware.editing != "es8" {
        fail("check 30, \(name): the row gave \(d.devices.map(\.uid)), modules \(d.modules.map(\.id)), editing \(String(describing: ed.st.hardware.editing))")
      }
      if !ed.sent.contains("checkStudio") || ed.sent.contains("setStudio") { fail("check 30, \(name): sent \(ed.sent)") }
      print("check 30, \(name): \(title) gave \(d.modules.map(\.id)), editing \(ed.st.hardware.editing ?? "nothing"), sent \(ed.sent)")
    }
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  notCheckedOffscreen("the Add a module menu and a form's Connected to and Pair menus (real menus); their actions are Core's (AddListTests, ConnectedToTests) and check 33's")
}
MainActor.assumeIsolated { sectionDone("check 30: a new install's Add rows checked") }

MainActor.assumeIsolated {
  // 31. Change… to an interface that cannot hold the modules (the menu's action, run as it runs it: real menus are never
  //     clicked here): the sentence's Keep the modules leaves the draft and hides it; another such Change… asks again,
  //     and Start this interface empty, then Remove these modules, empties that interface only. Nothing is applied.
  var s = load("snapshot-studio-a")
  s.devices += [DetectedDeviceStatus(uid: "MB-UID", name: "MacBook Pro Speakers", outputs: 2, inputs: 0, rate: 48000),
                DetectedDeviceStatus(uid: "UA-UID", name: "USB Audio", outputs: 4, inputs: 0, rate: 48000)]
  let ed = ScriptedEditor(s)
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  ed.st.go(.rack)
  ed.st.go(.setup(focus: nil))
  ed.st.editHardware { $0.replaceDevice("dev1", uid: "MB-UID", name: "MacBook Pro Speakers") }
  spin(0.4)
  let detected = HardwarePage.detected(ed.st.snapshot ?? s)
  if ed.st.hardware.misfit("dev1", detected: detected) == nil { fail("check 31: no sentence after Change… to the speakers") }
  if tap("check 31", panel, host, HardwareText.keepModules, ed.st) {
    spin(0.2)
    if ed.st.hardware.misfit("dev1", detected: detected) != nil || ed.st.hardware.draft.modules.count != 4 {
      fail("check 31: Keep the modules left the sentence, or the modules \(ed.st.hardware.draft.modules.map(\.id))")
    }
  }
  ed.st.editHardware { $0.replaceDevice("dev1", uid: "UA-UID", name: "USB Audio") }
  spin(0.2)
  if ed.st.hardware.misfit("dev1", detected: detected) == nil { fail("check 31: another Change… did not ask again") }
  if tap("check 31", panel, host, HardwareText.startEmpty, ed.st) {
    spin(0.2)
    if ed.st.hardware.removing != "empty:dev1" { fail("check 31: Start this interface empty asked nothing (\(String(describing: ed.st.hardware.removing)))") }
    if tap("check 31", panel, host, HardwareText.removeModules, ed.st) {
      spin(0.4)
      let d = ed.st.hardware.draft
      if d.modules.map(\.id) != ["generic"] || d.devices.map(\.id) != ["dev1", "dev2"] || ed.st.hardware.removing != nil {
        fail("check 31: Remove these modules left modules \(d.modules.map(\.id)), devices \(d.devices.map(\.id)), removing \(String(describing: ed.st.hardware.removing))")
      }
      if ed.st.rackBar == nil { fail("check 31: the emptied interface is not an unapplied change in the Rack bar") }
      print("check 31: kept, asked again, emptied: modules \(d.modules.map(\.id)), sent \(ed.sent)")
    }
  }
  if ed.sent.contains("setStudio") { fail("check 31: something was applied: \(ed.sent)") }
}
MainActor.assumeIsolated { sectionDone("check 31: Change… under modules checked") }

MainActor.assumeIsolated {
  // 32. Remove interface sits on the interface's row (Audio interface section): its button opens the confirmation there,
  //     whose own Remove interface removes the interface with its modules (Phase G: it was at the bottom of Advanced).
  let ed = ScriptedEditor(load("snapshot-running"))
  let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 560))
  defer {
    panel.contentView = nil
    spin(0.1)
    panel.orderOut(nil)
  }
  ed.st.go(.rack)
  ed.st.go(.setup(focus: .audioInterface))
  spin(0.4)
  if ed.st.hardware.advancedOpen { fail("check 32: Advanced is open, so the button may be Advanced's") }
  // "Add a module" (a menu further down) is as wide as "Remove interface" to the point: the topmost ring of that width is
  // the interface row's button, then its confirmation's (both above the Modules section).
  @MainActor func topmost(_ title: String) -> Bool {
    guard let r = focusRingFrames(host, title: title).max(by: { $0.minY < $1.minY }) else {
      fail("check 32: no focus ring for \(title) on \(ed.st.place)")
      return false
    }
    click(panel, r)
    return true
  }
  if topmost(HardwareText.removeInterface) {
    spin(0.2)
    if ed.st.hardware.removing != "device:dev1" { fail("check 32: Remove interface asked nothing (\(String(describing: ed.st.hardware.removing)))") }
    if topmost(HardwareText.removeInterface) {
      spin(0.4)
      if !ed.st.hardware.draft.devices.isEmpty || !ed.st.hardware.draft.modules.isEmpty {
        fail("check 32: the confirmation left \(ed.st.hardware.draft.devices.map(\.id)), \(ed.st.hardware.draft.modules.map(\.id))")
      }
      print("check 32: removed from the interface's row: devices \(ed.st.hardware.draft.devices.map(\.id)), sent \(ed.sent)")
    }
  }
}
MainActor.assumeIsolated { sectionDone("check 32: Remove interface on its row checked") }

/// The focus rings under `host` as wide as a SwiftUI menu showing `title` (measured offscreen, 2026-11-14: the title's
/// width at the system font plus 47.5–48 pt for "Change…", "Add a module", "The same interface"), top to bottom, in window
/// coordinates.
@MainActor func menuRingFrames(_ host: NSView, title: String) -> [NSRect] {
  let want = Double((title as NSString).size(withAttributes: [.font: NSFont.systemFont(ofSize: NSFont.systemFontSize)]).width) + 47.8
  return descendants(host).filter { String(describing: type(of: $0)) == "_FocusRingView" }
    .map { $0.convert($0.bounds, to: nil) }.filter { abs(Double($0.width) - want) <= 1.5 && abs($0.height - 24) <= 1 }
    .sorted { $0.minY > $1.minY }
}

// MARK: - Phase H ("Connected to"): one flat Add a module list; Connected to first in every module's form

MainActor.assumeIsolated {
  // 33. Each enabled entry of Add a module (its action run as the menu item runs it: real menus are never clicked here)
  //     adds its module and opens its Edit form with Connected to as the first field, showing the connection the module
  //     was given, above the fields that depend on it and the label (an ES-6's Lightpipe to under its Connected to). Three
  //     setups between them enable every entry but the generic one (its own form): an ES-8 on USB with an ES-3, an ES-6
  //     and an ES-5; a MOTU alone; a MOTU with an ES-3. In the whole editor, 600 pt wide and tall enough for the form.
  //     Review h3: the entry runs `addFromMenu` with the editor's detected devices, as the menu does; a fourth setup's MOTU
  //     names an ADAT bank each way, which a module on its own ADAT port then takes (Task 5); the fields Connected to sets
  //     (its steppers, an ES-5's Pair, an expander's Header) are each there once, between Connected to and Label.
  var namedMotu = firstRunFixture()
  if let k = namedMotu.devices.firstIndex(where: { $0.uid == "MOTU-UID" }) {
    namedMotu.devices[k].outputNames = (1...10).map { "Out \($0)" } + (1...8).map { "ADAT A \($0)" } + (19...22).map { "Out \($0)" }
    namedMotu.devices[k].inputNames = (1...8).map { "In \($0)" } + (1...8).map { "ADAT A \($0)" } + (17...18).map { "In \($0)" }
  }
  let setups: [(String, Snapshot, (inout HardwareDraft) -> Void)] = [
    ("an ES-8 with an ES-3, an ES-6 and an ES-5", firstRunFixture(), { d in
      _ = d.addDevice(uid: "ES8-UID", name: "ES-8")
      d.addBase("es8", device: "dev1")
      d.addBase("es3", device: "dev1")
      d.addBase("es6", device: "dev1")
      d.addExpander("es5", host: "es8")
    }),
    ("a MOTU alone", firstRunFixture(), { d in _ = d.addDevice(uid: "MOTU-UID", name: "UltraLite-mk5") }),
    // Phase H: the plain ES-8's one ADAT input is the first setup's ES-6's; an ES-6 on a MOTU's ES-3 sends its
    // lightpipe to the MOTU's own ADAT input.
    ("a MOTU with an ES-3", firstRunFixture(), { d in
      _ = d.addDevice(uid: "MOTU-UID", name: "UltraLite-mk5")
      d.addBase("es3", device: "dev1")
    }),
    ("a MOTU naming its ADAT banks, with an ES-3", namedMotu, { d in
      _ = d.addDevice(uid: "MOTU-UID", name: "UltraLite-mk5")
      d.addBase("es3", device: "dev1")
    }),
  ]
  var covered = Set<String>()
  for (name, snapshot, build) in setups {
    let detected = HardwarePage.detected(snapshot)
    let names = !detected.allSatisfy { $0.outputNames.isEmpty && $0.inputNames.isEmpty }
    var probe = HardwareDraft()
    build(&probe)
    var opened: [String] = []
    for c in probe.addChoices(device: "dev1") where c.why == nil && c.type != "generic" {
      let ed = ScriptedEditor(snapshot)
      let (panel, host) = offscreenPanel(RackBridgeRootView(state: ed.st), size: CGSize(width: 600, height: 1600))
      ed.st.go(.rack)
      ed.st.go(.setup(focus: nil))
      ed.st.editHardware(build)
      spin(0.3)
      let before = ed.st.hardware.draft
      ed.st.addHardware { $0.addFromMenu(c.type, device: "dev1", detected: detected) }   // what the entry's button runs
      spin(0.4)
      let d = ed.st.hardware.draft
      defer {
        panel.contentView = nil
        spin(0.1)
        panel.orderOut(nil)
      }
      guard let id = ed.st.hardware.editing, let m = d.modules.first(where: { $0.id == id }), d != before else {
        fail("check 33, \(name), \(c.title): added nothing or opened no form (editing \(String(describing: ed.st.hardware.editing)))")
        continue
      }
      // SwiftUI draws the menu itself (no accessibility element offscreen): it is the focus ring as wide as a menu showing
      // the connection's title, between the row's Done and the form's Label field; the steppers below it.
      let want = d.connection(id)?.title ?? "?"
      guard let done = focusRingFrame(host, title: "Done") else {
        fail("check 33, \(name), \(c.title): no Done button on \(m.label)'s row")
        continue
      }
      let fields = descendants(host).compactMap { $0 as? NSTextField }.filter { $0.isEditable && $0.stringValue == m.label }
        .map { $0.convert($0.bounds, to: nil) }
      guard let label = fields.first, fields.count == 1 else {
        fail("check 33, \(name), \(c.title): \(fields.count) Label fields showing \(m.label)")
        continue
      }
      guard let menu = menuRingFrames(host, title: want).first(where: { $0.maxY <= done.minY && $0.minY >= label.maxY }) else {
        fail("check 33, \(name), \(c.title): no Connected to showing \(want) between \(m.label)'s Done and its Label field")
        continue
      }
      // The fields that depend on it, each there exactly once and between Connected to and Label: the steppers (First
      // output / First input, an ES-5's two data channels), an ES-5's Pair, an expander's Header. Everything under the
      // row's Done is counted, so one moved below Label (or missing) fails too.
      let firstChannels = m.onDevice && m.type != "generic" ? [m.outs, m.ins].filter { !($0 ?? []).isEmpty }.count : 0
      let wantSteppers = firstChannels + (m.dataChannels?.count == 2 ? 2 : 0)
      let steppers = descendants(host).compactMap { $0 as? NSStepper }.map { $0.convert($0.bounds, to: nil) }.filter { $0.maxY <= done.minY }
      if steppers.count != wantSteppers {
        fail("check 33, \(name), \(c.title): \(steppers.count) steppers under \(m.label)'s Done, \(wantSteppers) expected")
      }
      var dependent = steppers.map { ("a stepper", $0) }
      for t in [m.pair.map { "outs \(2 * $0 - 1)/\(2 * $0)" }, m.header.map { "header \($0)" }].compactMap({ $0 }) {
        let rings = menuRingFrames(host, title: t).filter { $0.maxY <= done.minY }
        if rings.count != 1 { fail("check 33, \(name), \(c.title): \(rings.count) menus showing \(t) under \(m.label)'s Done, 1 expected") }
        dependent += rings.map { (t, $0) }
      }
      for (what, f) in dependent where !(f.maxY <= menu.minY && f.minY >= label.maxY) {
        fail("check 33, \(name), \(c.title): \(what) (y \(Int(f.minY))) is not between Connected to (y \(Int(menu.minY))) and Label (y \(Int(label.maxY)))")
      }
      // Task 5 through the menu's path: on an interface that names an ADAT bank, a module on its own ADAT port takes it.
      if names, ["es3", "es6", "es8"].contains(m.type), m.adatPort == nil, m.type != "es8" || m.link == "adat",
         !d.onNamedAdatChannels(id, detected: detected) {
        fail("check 33, \(name), \(c.title): \(m.label) is not on the banks the interface names ADAT (outs \(m.outs ?? []), ins \(m.ins ?? []))")
      }
      // An ES-6's Lightpipe to follows its Connected to.
      if m.type == "es6", let lp = ed.st.hardware.draft.lightpipe(id)?.title {
        let rings = menuRingFrames(host, title: lp).filter { $0.maxY <= menu.minY && $0.minY >= label.maxY }
        if rings.isEmpty { fail("check 33, \(name), \(c.title): no Lightpipe to showing \(lp) under Connected to") }
      }
      opened.append("\(c.title): \(want)" + (names && d.onNamedAdatChannels(id, detected: detected)
        ? " (named banks \(HardwareDraft.runs(m.outs ?? []))/\(HardwareDraft.runs(m.ins ?? [])))" : ""))
      covered.insert(c.type)
    }
    print("check 33, \(name): \(opened.joined(separator: "; "))")
  }
  let all = Set(HardwareDraft.addOrder).subtracting(["generic"])
  if covered != all { fail("check 33: entries never added: \(all.subtracting(covered).sorted())") }
}
MainActor.assumeIsolated { sectionDone("check 33: Add a module's entries open Connected to first") }

print(notChecked == 0 ? "every new interaction driven offscreen" : "\(notChecked) interactions NOT CHECKED offscreen: Live items")
exit(failures == 0 ? 0 : 1)
