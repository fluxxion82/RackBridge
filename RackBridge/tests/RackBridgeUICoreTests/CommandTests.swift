import XCTest
@testable import RackBridgeUICore

final class CommandTests: XCTestCase {
  private func text(_ c: EditorCommand) -> String { String(decoding: c.payload, as: UTF8.self) }

  /// The shapes `RackBridge::HandleCommand` reads.
  func testPayloads() throws {
    XCTAssertEqual(text(.setLabel("Bass")), #"{"cmd":"setLabel","label":"Bass","schema":1}"#)
    XCTAssertEqual(text(.setLabel("")), #"{"cmd":"setLabel","label":"","schema":1}"#)
    XCTAssertEqual(text(.setPort("run", "es5.gate2")), #"{"cmd":"setPort","port":"es5.gate2","schema":1,"signal":"run"}"#)
    XCTAssertEqual(text(.setPort("reset", nil)), #"{"cmd":"setPort","port":null,"schema":1,"signal":"reset"}"#)
    XCTAssertEqual(text(.setDevice("Clarett 8Pre")), #"{"cmd":"setDevice","name":"Clarett 8Pre","schema":1}"#)
    // JSONSerialization prints 17 significant digits; the plug-in parses the same double back.
    let trim = try JSONSerialization.jsonObject(with: EditorCommand.setTrimMs(-0.3).payload) as? [String: Any]
    XCTAssertEqual(trim?["cmd"] as? String, "setTrimMs")
    XCTAssertEqual(trim?["value"] as? Double, -0.3)
    XCTAssertEqual(trim?.count, 3)
    XCTAssertEqual(text(.setTrimMs(.nan)), #"{"cmd":"setTrimMs","schema":1,"value":0}"#)
    XCTAssertEqual(text(.setEs5(false)), #"{"cmd":"setEs5","enabled":false,"schema":1}"#)
    XCTAssertEqual(text(.restart), #"{"cmd":"restart","schema":1}"#)
    XCTAssertEqual(text(.setPort("cv3", nil)), #"{"cmd":"setPort","port":null,"schema":1,"signal":"cv3"}"#)
    XCTAssertEqual(text(.setRole("voice")), #"{"cmd":"setRole","role":"voice","schema":1}"#)
    XCTAssertEqual(text(.setVoice(mode: "poly", legato: nil, voices: 3, velocityRange: nil, modSource: nil)),
                   #"{"cmd":"setVoice","mode":"poly","schema":1,"voices":3}"#)
    XCTAssertEqual(text(.setVoice(mode: nil, legato: true, voices: nil, velocityRange: "8v", modSource: "aftertouch")),
                   #"{"cmd":"setVoice","legato":true,"modSource":"aftertouch","schema":1,"velocityRange":"8v"}"#)
    XCTAssertEqual(text(.setTable(voice: 2, name: "")), #"{"cmd":"setTable","name":"","schema":1,"voice":2}"#)
    XCTAssertEqual(text(.setCvSlot(slot: 8, range: "pm10", slewMs: nil)), #"{"cmd":"setCvSlot","range":"pm10","schema":1,"slot":8}"#)
    XCTAssertEqual(text(.setCvSlot(slot: 1, range: nil, slewMs: 250)), #"{"cmd":"setCvSlot","schema":1,"slewMs":250,"slot":1}"#)
    XCTAssertEqual(text(.setCvSlot(slot: 1, range: nil, slewMs: .nan)), #"{"cmd":"setCvSlot","schema":1,"slewMs":0,"slot":1}"#)
    // Task 17b: the wire's name forms (Task 17a; the plug-in still reads the numeric ones, which the editor no longer sends).
    XCTAssertEqual(text(.testLevel(port: "es3.out2", volts: 5)), #"{"cmd":"testLevel","port":"es3.out2","schema":1,"volts":5}"#)
    XCTAssertEqual(text(.testLevel(port: "es3.out2", volts: nil)), #"{"cmd":"testLevel","port":"es3.out2","schema":1,"volts":null}"#)
    XCTAssertEqual(text(.setOutputTrim(port: "es3.out2", scale: 1.01, offset: 0.002)),
                   #"{"cmd":"setOutputTrim","offset":0.002,"port":"es3.out2","scale":1.01,"schema":1}"#)
    XCTAssertEqual(text(.importCalibration(path: "/tmp/a.txt", name: "A")),
                   #"{"cmd":"importCalibration","name":"A","path":"\/tmp\/a.txt","schema":1}"#)
    XCTAssertEqual(text(.deleteCalibration("A")), #"{"cmd":"deleteCalibration","name":"A","schema":1}"#)
    XCTAssertEqual(text(.rescanCalibrations), #"{"cmd":"rescanCalibrations","schema":1}"#)
    XCTAssertEqual(text(.openCalibration(voice: 2)), #"{"cmd":"openCalibration","schema":1,"voice":2}"#)
    XCTAssertEqual(text(.setListenInput(uid: "AppleUSBAudioEngine:Focusrite:1", channel: 13)),
                   #"{"channel":13,"cmd":"setListenInput","deviceUID":"AppleUSBAudioEngine:Focusrite:1","schema":1}"#)
    XCTAssertEqual(text(.startCalibration(name: "VCO-6 green", a4: 440, lo: -4, hi: 7.5)),
                   #"{"a4":440,"cmd":"startCalibration","hi":7.5,"lo":-4,"name":"VCO-6 green","schema":1}"#)
    XCTAssertEqual(text(.startCalibration(name: "x", a4: .nan, lo: .infinity, hi: -.infinity)),
                   #"{"a4":440,"cmd":"startCalibration","hi":7.5,"lo":-4,"name":"x","schema":1}"#)
    XCTAssertEqual(text(.cancelCalibration), #"{"cmd":"cancelCalibration","schema":1}"#)
    XCTAssertEqual(text(.saveCalibration(use: true)), #"{"cmd":"saveCalibration","schema":1,"use":true}"#)
    XCTAssertEqual(text(.saveCalibration(use: false, name: "VCO 2")),
                   #"{"cmd":"saveCalibration","name":"VCO 2","schema":1,"use":false}"#)
    XCTAssertEqual(text(.closeCalibration), #"{"cmd":"closeCalibration","schema":1}"#)
    XCTAssertEqual(text(.selectCalibration("A")), #"{"cmd":"selectCalibration","name":"A","schema":1}"#)
    XCTAssertEqual(text(.selectCalibration(nil)), #"{"cmd":"selectCalibration","name":null,"schema":1}"#)
  }

  /// M4: the route, Mixer, inputs and trim commands as `RackBridge::HandleCommand` (route_commands.h) reads them.
  func testM4Payloads() throws {
    XCTAssertEqual(text(.addRoute(RouteFields(source: "es8.in2", dest: "pitch", index: 0))),
                   #"{"cmd":"addRoute","dest":"pitch","index":0,"schema":1,"source":"es8.in2"}"#)
    XCTAssertEqual(text(.addRoute(RouteFields(source: "es8.in1", dest: "pitch", index: 1, mode: "raw", quantize: false, on: false,
                                              amount: -0.5, offset: 1.25, slewMs: 40))),
                   #"{"amount":-0.5,"cmd":"addRoute","dest":"pitch","index":1,"mode":"raw","offset":1.25,"on":false,"quantize":false,"schema":1,"slewMs":40,"source":"es8.in1"}"#)
    // Task 17b: the plan's lines, exactly.
    XCTAssertEqual(text(.addRoute(RouteFields(source: "es9.in3", dest: "mixer", index: 3))),
                   #"{"cmd":"addRoute","dest":"mixer","index":3,"schema":1,"source":"es9.in3"}"#)
    XCTAssertEqual(text(.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es9.in3"))),
                   #"{"cmd":"setModulator","index":1,"inputPort":"es9.in3","kind":"env","schema":1}"#)
    XCTAssertEqual(text(.startInputTrim(inputPort: "es9.in3", referencePort: "es3.out1")),
                   #"{"cmd":"startInputTrim","inputPort":"es9.in3","referencePort":"es3.out1","schema":1}"#)
    XCTAssertEqual(text(.setMixerOutput(slot: 3, port: "es3.out2")), #"{"cmd":"setMixerOutput","port":"es3.out2","schema":1,"slot":3}"#)
    XCTAssertEqual(text(.setMixerOutput(slot: 3, port: nil)), #"{"cmd":"setMixerOutput","port":null,"schema":1,"slot":3}"#)
    XCTAssertEqual(text(.editRoute(id: 7, RouteFields(on: true))), #"{"cmd":"editRoute","id":7,"on":true,"schema":1}"#)
    XCTAssertEqual(text(.editRoute(id: 7, RouteFields(amount: .nan, offset: .infinity))),
                   #"{"cmd":"editRoute","id":7,"schema":1}"#, "a non-finite number is left out")
    XCTAssertEqual(text(.removeRoute(id: 3)), #"{"cmd":"removeRoute","id":3,"schema":1}"#)
    XCTAssertEqual(text(.setInputs(false)), #"{"cmd":"setInputs","enabled":false,"schema":1}"#)
    XCTAssertEqual(text(.requestInputs), #"{"cmd":"requestInputs","schema":1}"#)
    XCTAssertEqual(text(.cancelInputTrim), #"{"cmd":"cancelInputTrim","schema":1}"#)
    XCTAssertEqual(text(.closeInputTrim), #"{"cmd":"closeInputTrim","schema":1}"#)
    XCTAssertTrue(EditorCommand.setInputs(false).restartsAudio)
    XCTAssertEqual(EditorCommand.setInputs(false).busyText, "Switching the inputs off…")
    XCTAssertEqual(EditorCommand.setInputs(true).busyText, "Switching the inputs on…")
    for cmd: EditorCommand in [.addRoute(RouteFields()), .editRoute(id: 1, RouteFields()), .removeRoute(id: 1),
                               .setMixerOutput(slot: 1, port: "es8.out1"), .startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2"),
                               .cancelInputTrim, .closeInputTrim] {
      XCTAssertFalse(cmd.restartsAudio, cmd.name)
      XCTAssertEqual(cmd.busyText, "", cmd.name)
    }
    // requestInputs restarts only for a failed start (EditorCore raises the busy state then), so it says so.
    XCTAssertFalse(EditorCommand.requestInputs.restartsAudio)
    XCTAssertEqual(EditorCommand.requestInputs.busyText, "Restarting audio…")
    XCTAssertTrue(RouteFields().isEmpty)
    // M6: the Trigger button, pressed and released.
    XCTAssertEqual(text(.triggerEnvelope(index: 1, on: true)), #"{"cmd":"triggerEnvelope","index":1,"on":true,"schema":1}"#)
    XCTAssertEqual(text(.triggerEnvelope(index: 2, on: false)), #"{"cmd":"triggerEnvelope","index":2,"on":false,"schema":1}"#)
    XCTAssertFalse(EditorCommand.triggerEnvelope(index: 1, on: true).restartsAudio)
    // M6 (fable round 1 #3): undo and redo restore the role's modulation state as a whole.
    var m = ModulatorSettings()
    m.lfo[1].shape = "square"
    let r = RouteSettings(id: 4, source: "lfo2", dest: "aux", index: 1, on: false, amount: 0.5, offset: 1)
    let o = EditorCommand.restoreModulation(ModulationState(mod: m, routes: [r]), serial: 12).object
    XCTAssertEqual(o["cmd"] as? String, "restoreModulation")
    XCTAssertEqual(o["serial"] as? Int, 12, "the snapshot that acknowledges it carries it back")
    let generators = try XCTUnwrap(o["generators"] as? [[String: Any]])
    XCTAssertEqual(generators.count, 4, "LFO 1, LFO 2, Env 1, Env 2, every field")
    XCTAssertEqual(generators[1]["kind"] as? String, "lfo")
    XCTAssertEqual(generators[1]["index"] as? Int, 2)
    XCTAssertEqual(generators[1]["shape"] as? String, "square")
    XCTAssertEqual(generators[2]["kind"] as? String, "env")
    XCTAssertEqual(generators[2]["attackMs"] as? Double, 10)
    XCTAssertEqual(generators[2]["trigger"] as? String, "loop")
    let routes = try XCTUnwrap(o["routes"] as? [[String: Any]])
    XCTAssertEqual(routes.count, 1)
    XCTAssertEqual(routes[0]["id"] as? Int, 4)
    XCTAssertEqual(routes[0]["source"] as? String, "lfo2", "by name (Task 17b)")
    XCTAssertEqual(routes[0]["dest"] as? String, "aux")
    XCTAssertEqual(routes[0]["on"] as? Bool, false)
    XCTAssertEqual(routes[0]["offset"] as? Double, 1)
    XCTAssertFalse(EditorCommand.restoreModulation(ModulationState(mod: m, routes: []), serial: 1).restartsAudio)
    // M6 (Codex plan round 2 #1): an edit the history records, and a restore, carries the state it was made against.
    let stamp = EditStamp(role: "voice", stateLoads: 2)
    XCTAssertEqual(String(decoding: EditorCommand.removeRoute(id: 4).payload(stamp: stamp), as: UTF8.self),
                   #"{"cmd":"removeRoute","expectRole":"voice","expectStateLoads":2,"id":4,"schema":1}"#)
    XCTAssertEqual(String(decoding: EditorCommand.setLabel("x").payload(stamp: stamp), as: UTF8.self),
                   #"{"cmd":"setLabel","label":"x","schema":1}"#)
    for c in [EditorCommand.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 2)),
              .addRoute(RouteFields(source: "es8.in1", dest: "pitch", index: 0)), .editRoute(id: 1, RouteFields(on: true)),
              .restoreModulation(ModulationState(mod: m, routes: []), serial: 1)] {
      XCTAssertTrue(c.takesStamp, c.name)
    }
    XCTAssertFalse(EditorCommand.triggerEnvelope(index: 1, on: true).takesStamp)
    // M5: setModulator carries the kind, the index and only the fields given; a non-finite number is left out.
    XCTAssertEqual(text(.setModulator(kind: .lfo, index: 2, ModulatorFields(shape: "square", rateHz: 2.5, resetOnNote: true))),
                   #"{"cmd":"setModulator","index":2,"kind":"lfo","rateHz":2.5,"resetOnNote":true,"schema":1,"shape":"square"}"#)
    XCTAssertEqual(text(.setModulator(kind: .env, index: 1, ModulatorFields(division: "1/8", trigger: "grid", sustain: .nan, inputPort: "es8.in3"))),
                   #"{"cmd":"setModulator","division":"1\/8","index":1,"inputPort":"es8.in3","kind":"env","schema":1,"trigger":"grid"}"#)
    XCTAssertFalse(EditorCommand.setModulator(kind: .lfo, index: 1, ModulatorFields()).restartsAudio)
    XCTAssertEqual(EditorCommand.setModulator(kind: .lfo, index: 1, ModulatorFields()).busyText, "")
    XCTAssertTrue(ModulatorFields().isEmpty)
    XCTAssertTrue(Choices.roles.contains(Choice(id: "mixer", title: "Mixer")))
  }

  func testWhichCommandsRestartAudio() {
    XCTAssertTrue(EditorCommand.setDevice("x").restartsAudio)
    XCTAssertTrue(EditorCommand.setTrimMs(0).restartsAudio)
    XCTAssertTrue(EditorCommand.setEs5(true).restartsAudio)
    XCTAssertTrue(EditorCommand.restart.restartsAudio)
    XCTAssertFalse(EditorCommand.setLabel("x").restartsAudio)
    XCTAssertFalse(EditorCommand.setPort("clock", nil).restartsAudio)
    XCTAssertEqual(EditorCommand.restart.busyText, "Restarting audio…")
    XCTAssertTrue(EditorCommand.setOutputTrim(port: "es8.out1", scale: 1, offset: 0).restartsAudio)
    XCTAssertEqual(EditorCommand.setOutputTrim(port: "es8.out1", scale: 1, offset: 0).busyText, "Applying the output trim…")
    let plain: [EditorCommand] = [
      .setRole("voice"), .setVoice(mode: "poly", legato: nil, voices: nil, velocityRange: nil, modSource: nil),
      .setTable(voice: 1, name: ""), .setCvSlot(slot: 1, range: "pm5", slewMs: nil), .testLevel(port: "es8.out1", volts: 5),
      .importCalibration(path: "/tmp/a.txt", name: "A"), .deleteCalibration("A"), .rescanCalibrations,
      .openCalibration(voice: 1), .setListenInput(uid: "x", channel: 1), .startCalibration(name: "x", a4: 440, lo: -4, hi: 7.5),
      .cancelCalibration, .saveCalibration(use: false), .closeCalibration, .selectCalibration(nil),
    ]
    for cmd in plain {
      XCTAssertFalse(cmd.restartsAudio, cmd.name)
      XCTAssertEqual(cmd.busyText, "", cmd.name)
    }
  }

  func testTrimSteps() {
    XCTAssertEqual(TrimMs.clamped(0.04), 0)
    XCTAssertEqual(TrimMs.clamped(0.26), 0.3)
    XCTAssertEqual(TrimMs.clamped(-0.3), -0.3)
    XCTAssertEqual(TrimMs.clamped(80), 50)
    XCTAssertEqual(TrimMs.clamped(-80), -50)
    XCTAssertEqual(TrimMs.clamped(.infinity), 0)
  }

  func testParamScales() {
    let rate = ParamScale.rate
    XCTAssertEqual(rate.value(fromNormalized: 0), 0)
    XCTAssertEqual(rate.value(fromNormalized: 0.8), 4)
    XCTAssertEqual(rate.value(fromNormalized: 0.79), 4)
    XCTAssertEqual(rate.value(fromNormalized: 1), 5)
    XCTAssertEqual(rate.normalized(4), 0.8, accuracy: 1e-12)
    XCTAssertEqual(rate.normalized(9), 1)
    let pw = ParamScale.pulseWidthMs
    XCTAssertEqual(pw.value(fromNormalized: 0), 1)
    XCTAssertEqual(pw.value(fromNormalized: 1), 50)
    XCTAssertEqual(pw.value(fromNormalized: 4.0 / 49.0), 5, accuracy: 1e-9)
    XCTAssertEqual(pw.normalized(5), 4.0 / 49.0, accuracy: 1e-12)
    XCTAssertEqual(pw.constrain(5.04), 5.0, accuracy: 1e-9)
    XCTAssertEqual(pw.constrain(0), 1)
    XCTAssertEqual(pw.value(fromNormalized: .nan), 1)
    XCTAssertEqual(ClockRateNames.fallback.count, 6)
  }

  func testOctaveScale() {
    let s = ParamScale.octave
    XCTAssertEqual(s.value(fromNormalized: 0), -4)
    XCTAssertEqual(s.value(fromNormalized: 1), 4)
    XCTAssertEqual(s.value(fromNormalized: 0.5), 0)   // the default
    XCTAssertEqual(s.normalized(-4), 0)
    XCTAssertEqual(s.normalized(4), 1)
    XCTAssertEqual(s.normalized(0), 0.5, accuracy: 1e-12)
    XCTAssertEqual(s.value(fromNormalized: s.normalized(3)), 3)
    XCTAssertEqual(s.constrain(2.4), 2)
    XCTAssertEqual(s.constrain(9), 4)
  }

  func testFineScale() {
    let s = ParamScale.fine
    XCTAssertEqual(s.value(fromNormalized: 0), -100)
    XCTAssertEqual(s.value(fromNormalized: 1), 100)
    XCTAssertEqual(s.value(fromNormalized: 0.5), 0)   // the default
    XCTAssertEqual(s.normalized(-100), 0)
    XCTAssertEqual(s.normalized(100), 1)
    XCTAssertEqual(s.normalized(0), 0.5, accuracy: 1e-12)
    XCTAssertEqual(s.value(fromNormalized: s.normalized(-37)), -37, accuracy: 1e-9)
    XCTAssertEqual(s.constrain(12.6), 13)
  }

  func testBendRangeScale() {
    let s = ParamScale.bendRange
    XCTAssertEqual(s.value(fromNormalized: 0), 0)
    XCTAssertEqual(s.value(fromNormalized: 1), 24)
    XCTAssertEqual(s.value(fromNormalized: 2.0 / 24.0), 2, accuracy: 1e-9)   // the default
    XCTAssertEqual(s.normalized(0), 0)
    XCTAssertEqual(s.normalized(24), 1)
    XCTAssertEqual(s.normalized(2), 2.0 / 24.0, accuracy: 1e-12)
    XCTAssertEqual(s.value(fromNormalized: s.normalized(12)), 12, accuracy: 1e-9)
    XCTAssertEqual(s.constrain(-3), 0)
  }

  func testCvPercentScale() {
    let s = ParamScale.cvPercent
    XCTAssertEqual(s.value(fromNormalized: 0), 0)   // the default
    XCTAssertEqual(s.value(fromNormalized: 1), 100)
    XCTAssertEqual(s.normalized(0), 0)
    XCTAssertEqual(s.normalized(100), 1)
    XCTAssertEqual(s.value(fromNormalized: s.normalized(37.5)), 37.5, accuracy: 1e-9)
    XCTAssertEqual(s.value(fromNormalized: 0.375), 37.5, accuracy: 1e-9)
    XCTAssertEqual(s.constrain(37.54), 37.5, accuracy: 1e-9)
    XCTAssertEqual(s.constrain(101), 100)
    XCTAssertEqual(s.value(fromNormalized: .nan), 0)
  }

  func testDeviceChoiceMatchesLikeTheBridge() {
    let devices = ["MacBook Pro Speakers", "Clarett 8Pre"]
    let (opts, sel) = DeviceChoice.options(devices: devices, configured: "clarett")
    XCTAssertEqual(sel, "Clarett 8Pre")
    XCTAssertEqual(opts.map(\.name), devices)
    let (missing, msel) = DeviceChoice.options(devices: devices, configured: "ES-8")
    XCTAssertEqual(msel, "ES-8")
    XCTAssertEqual(missing.first, DeviceChoice.Option(name: "ES-8", title: "ES-8 (not found)", found: false))
    XCTAssertEqual(missing.count, 3)
    let (none, nsel) = DeviceChoice.options(devices: [], configured: "Clarett")
    XCTAssertEqual(none.map(\.title), ["Clarett (not found)"])
    XCTAssertEqual(nsel, "Clarett")
  }

  /// Like `findDevice`: a whole-name match wins over an earlier substring match.
  func testDeviceChoicePrefersAnExactName() {
    let devices = ["X USB", "X", "Y"]
    XCTAssertEqual(DeviceChoice.match("X", in: devices), "X")
    XCTAssertEqual(DeviceChoice.match("x", in: devices), "X")
    XCTAssertEqual(DeviceChoice.match("X USB", in: devices), "X USB")
    XCTAssertEqual(DeviceChoice.match("usb", in: devices), "X USB")
    XCTAssertEqual(DeviceChoice.options(devices: devices, configured: "X").selected, "X")
    XCTAssertNil(DeviceChoice.match("Z", in: devices))
  }
}
