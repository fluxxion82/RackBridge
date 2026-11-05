import XCTest
@testable import RackBridgeUICore

/// M4's pure editor logic (UI/Core/RouteModels.swift) against the plug-in's rules.
final class RouteModelsTests: XCTestCase {
  private func route(_ id: Int, _ dest: String, _ index: Int, source: Int = 1, mode: String = "calibrated",
                     on: Bool = true) -> RouteSettings {
    RouteSettings(id: id, source: "es8.in\(source)", dest: dest, index: index, mode: mode, quantize: false, on: on,
                  amount: 1, offset: 0, slewMs: 0)
  }

  private func voice(voices: Int = 2) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.role = "voice"
    s.instance.voice.voices = voices
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.bridge.state = .running
    s.config.deviceName = "Clarett"
    return s
  }

  func testUnitsAndTexts() {
    XCTAssertEqual(RouteUnit.of(dest: "pitch", mode: "calibrated"), .semitones)
    XCTAssertEqual(RouteUnit.of(dest: "pitch", mode: "raw"), .volts)
    XCTAssertEqual(RouteUnit.of(dest: "fine", mode: "raw"), .cents)
    XCTAssertEqual(RouteUnit.of(dest: "cvLevel", mode: "calibrated"), .percent)
    XCTAssertEqual(RouteUnit.of(dest: "mixer", mode: "calibrated"), .volts)
    XCTAssertEqual(RouteUnit.semitones.clampedOffset(500), 120)
    XCTAssertEqual(RouteUnit.volts.clampedOffset(-11), -10)
    XCTAssertEqual(RouteUnit.cents.clampedOffset(.nan), 0)
    XCTAssertEqual(RouteUnit.percent.maxOffset, 100)
    XCTAssertEqual(RouteUnit.clampedAmount(3), 2)
    XCTAssertEqual(RouteUnit.clampedAmount(.infinity), 1)
    XCTAssertEqual(RouteUnit.clampedSlew(-5), 0)
    XCTAssertEqual(RouteUnit.clampedSlew(20_000), 10_000)
    XCTAssertEqual(RouteUnit.semitones.text(1.25), "+1.25 st")
    XCTAssertEqual(RouteUnit.volts.text(-0.5), "\u{2212}0.50 V")
    XCTAssertEqual(RouteUnit.cents.text(12), "+12 ct")
    XCTAssertEqual(RouteUnit.percent.text(25), "+25.0 %")
    XCTAssertEqual(RouteUnit.semitones.text(-0.001), "0 st")
    XCTAssertEqual(RouteUnit.amountText(-0.5), "×\u{2212}0.50")
    XCTAssertEqual(RouteText.source(1, channels: [13, 14, 15, 16], deviceName: "Clarett"), "ES-8 in 1 (Clarett 13)")
    XCTAssertEqual(RouteText.source(4, channels: [13, 14, 15, 0], deviceName: "Clarett"), "ES-8 in 4 (not mapped)")
    XCTAssertEqual(RouteText.destination(dest: "pitch", index: 0), "Pitch · all voices")
    XCTAssertEqual(RouteText.destination(dest: "fine", index: 2), "Fine · voice 2")
    XCTAssertEqual(RouteText.destination(dest: "cvLevel", index: 3), "CV 3 level")
    XCTAssertEqual(RouteText.destination(dest: "mixer", index: 2), "Out 2")
    XCTAssertEqual(RouteText.inputsHint,
                   "To hear or map an input in Live: audio track, input 13-16 (enable them as mono inputs in Live's Input Config)")
  }

  func testDestinationsPerRole() {
    var s = voice(voices: 2)
    XCTAssertEqual(RouteText.destinations(s).map(\.id),
                   ["pitch.0", "pitch.1", "pitch.2", "fine.0", "fine.1", "fine.2", "aux.0", "aux.1", "aux.2"])
    s.instance.role = "cv"
    XCTAssertEqual(RouteText.destinations(s).map(\.id), (1...8).map { "cvLevel.\($0)" })
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [2, 6]
    XCTAssertEqual(RouteText.destinations(s).map(\.title), ["Out 2", "Out 6"])
    s.instance.role = "clock"
    XCTAssertTrue(RouteText.destinations(s).isEmpty)
    XCTAssertNil(ModSection.newRoute(s))
  }

  func testModSectionRowsLimitsAndDefaults() {
    var s = voice(voices: 2)
    s.instance.voice.routes = [route(1, "pitch", 1, source: 2), route(2, "fine", 2), route(3, "pitch", 3),
                               route(4, "pitch", 0, source: 4)]
    s.mod.routeClips = [2]
    s.inputs.channels = [13, 14, 15, 0]
    var m = ModSection(s)
    XCTAssertEqual(m.rows.map(\.id), [1, 2, 3, 4])
    XCTAssertEqual(m.rows[0].source, "ES-8 in 2 (Clarett 14)")
    XCTAssertTrue(m.rows[0].pitch)
    XCTAssertNil(m.rows[0].note)
    XCTAssertTrue(m.rows[1].clip)
    XCTAssertEqual(m.rows[1].note, "voice 2 has no pitch port")
    XCTAssertEqual(m.rows[2].note, "voice 3 is not active")
    XCTAssertEqual(m.rows[3].note, "ES-8 in 4 has no device input")
    XCTAssertTrue(m.canAdd)
    XCTAssertEqual(m.sources.map(\.id), ["1", "2", "3", "4", "5", "6", "7", "8"])
    XCTAssertEqual(ModSection.newRoute(s), RouteFields(source: 1, dest: "pitch", index: 0))
    s.instance.voice.routes = (1...8).map { route($0, "pitch", 0) }
    m = ModSection(s)
    XCTAssertFalse(m.canAdd)
    XCTAssertEqual(m.addCaption, "at most 8 routes")
    s.instance.role = "cv"
    s.instance.cv.slots[3].port = "es8.out4"
    XCTAssertEqual(ModSection.newRoute(s), RouteFields(source: 1, dest: "cvLevel", index: 4))
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [5]
    XCTAssertEqual(ModSection.newRoute(s, mixerOut: 5), RouteFields(source: 1, dest: "mixer", index: 5))
    XCTAssertNil(ModSection.newRoute(s, mixerOut: 4))
    s.instanceId = 0
    XCTAssertEqual(ModSection(s).addCaption, "no instance slot")
  }

  func testModSectionInputsLine() {
    var s = voice()
    s.instance.voice.routes = [route(1, "pitch", 0)]
    s.inputs.enabled = true
    s.inputs.on = true
    XCTAssertNil(ModSection(s).inputsLine)
    s.inputs.on = false
    s.inputs.error = "the ES-8 inputs are not float32"
    XCTAssertEqual(ModSection(s).inputsLine?.text, "The inputs are not read: the ES-8 inputs are not float32")
    s.inputs.enabled = false
    XCTAssertEqual(ModSection(s).inputsLine?.tone, .secondary)
    s.inputs.allowed = false
    XCTAssertEqual(ModSection(s).inputsLine?.tone, .warning)
    s.inputs.notice = "Inputs need microphone access"
    XCTAssertEqual(ModSection(s).inputsLine?.text, "Inputs need microphone access: Retry on the Device page.")
    s.instance.voice.routes[0].on = false
    XCTAssertNil(ModSection(s).inputsLine, "no route on: nothing to say")
  }

  // MARK: - M5

  func testGeneratorSourcesAndTheAuxDestination() {
    var s = voice(voices: 2)
    s.inputs.channels = [13, 14, 15, 0]
    s.instance.voice.slots[1].auxPort = "es8.out4"
    s.instance.voice.routes = [
      RouteSettings(id: 1, source: "lfo2", dest: "pitch", index: 0, mode: "calibrated", quantize: false, on: true,
                    amount: 0.02, offset: 0, slewMs: 0),
      RouteSettings(id: 2, source: "env1", dest: "aux", index: 2, mode: "calibrated", quantize: false, on: true,
                    amount: 1, offset: 0, slewMs: 0),
      RouteSettings(id: 3, source: "env2", dest: "aux", index: 1, mode: "calibrated", quantize: false, on: true,
                    amount: 1, offset: 0, slewMs: 0),
      RouteSettings(id: 4, source: "lfo1", dest: "aux", index: 3, mode: "calibrated", quantize: false, on: true,
                    amount: 1, offset: 0, slewMs: 0),
    ]
    s.instance.voice.mod.env[1].trigger = "input"
    s.instance.voice.mod.env[1].input = 4
    let m = ModSection(s)
    XCTAssertEqual(m.sources.map(\.title), ["ES-8 in 1 (Clarett 13)", "ES-8 in 2 (Clarett 14)", "ES-8 in 3 (Clarett 15)",
                                            "ES-8 in 4 (not mapped)", "LFO 1", "LFO 2", "Env 1", "Env 2"])
    XCTAssertEqual(m.rows.map(\.source), ["LFO 2", "Env 1", "Env 2", "LFO 1"])
    XCTAssertEqual(m.rows.map(\.destination), ["Pitch · all voices", "Aux · voice 2", "Aux · voice 1", "Aux · voice 3"])
    XCTAssertEqual(m.rows.map(\.unit), [.semitones, .volts, .volts, .volts])
    XCTAssertEqual(m.rows.map(\.note), [nil, nil, "Env 2's ES-8 in 4 has no device input", "voice 3 is not active"])
    XCTAssertEqual(RouteText.shortSource(5), "LFO 1")
    XCTAssertEqual(RouteText.shortSource(8), "Env 2")
    XCTAssertEqual(RouteText.shortSource(2), "In 2")
    XCTAssertEqual(RouteText.sourceTitle(0, s), "?")
    XCTAssertEqual(RouteSettings(source: "env2").sourceId, 8)
    XCTAssertEqual(RouteSettings(source: "es8.in3").sourceId, 3)
    XCTAssertEqual(RouteSettings(source: "lfo9").sourceId, 0)
    XCTAssertEqual(RouteText.inputsRead(s), [4], "Env 2 reads ES-8 in 4 for the route that reads it")
    var t = s
    t.instance.voice.routes[2].index = 1
    t.instance.voice.slots[1].auxPort = nil
    t.instance.voice.routes = [RouteSettings(id: 5, source: "env1", dest: "aux", index: 0)]
    XCTAssertEqual(ModSection(t).rows[0].note, "no voice has an Aux port")
    t.instance.voice.routes = [RouteSettings(id: 5, source: "env1", dest: "aux", index: 1)]
    XCTAssertEqual(ModSection(t).rows[0].note, "voice 1 has no Aux port")
    XCTAssertEqual(TrimPanelModel(s, input: 1, reference: 2).inputs.map(\.id), ["1", "2", "3", "4"], "the trim reads inputs only")
  }

  func testTheInputsLineFollowsTheInputsRead() {
    var s = voice()
    s.inputs.enabled = false
    s.instance.voice.routes = [RouteSettings(id: 1, source: "lfo1", dest: "pitch", index: 0)]
    XCTAssertNil(ModSection(s).inputsLine, "an LFO reads no input: nothing to turn on")
    s.instance.voice.mod.env[0].trigger = "input"
    s.instance.voice.routes = [RouteSettings(id: 1, source: "env1", dest: "pitch", index: 0)]
    XCTAssertEqual(ModSection(s).inputsLine?.text, "Turning the inputs on (the audio restarts once)…")
  }

  func testAGateEnvelopeOutsideAVoiceReadsNothing() {
    var s = voice()
    s.instance.role = "cv"
    s.instance.cv.mod.env[0].trigger = "gate"   // only a hand-edited state holds one
    s.instance.cv.routes = [RouteSettings(id: 1, source: "env1", dest: "cvLevel", index: 1)]
    s.instance.cv.slots[0].port = "es8.out3"
    XCTAssertEqual(ModSection(s).rows[0].note, "Env 1 is a Gate envelope: 0 V outside a Voice")
    // Greyed in the source menus (route_commands.h admit: no new route or edit onto it), Env 2 (Loop) still offered.
    XCTAssertEqual(ModSection(s).disabledSources, [7])
    XCTAssertEqual(ModSection.disabledSources(s), [7])
    s.instance.role = "voice"
    s.instance.voice.mod.env[0].trigger = "gate"
    XCTAssertEqual(ModSection.disabledSources(s), [], "a Voice has gates")
  }

  /// Tasks 11-12 review nit 3: a Gate envelope routed onto a voice without a gate port reads 0 V there.
  func testAGateEnvelopeOntoAVoiceWithoutAGatePort() {
    var s = voice()
    s.instance.voice.slots[0].gatePort = "es8.out2"
    s.instance.voice.slots[1].pitchPort = "es8.out3"
    s.instance.voice.mod.env[1].trigger = "gate"
    s.instance.voice.routes = [RouteSettings(id: 1, source: "env2", dest: "pitch", index: 2),
                               RouteSettings(id: 2, source: "env2", dest: "pitch", index: 1),
                               RouteSettings(id: 3, source: "env1", dest: "pitch", index: 2)]
    let m = ModSection(s)
    XCTAssertEqual(m.rows.map(\.note), ["voice 2 has no gate port: Env 2 reads 0 V", nil, nil])
  }

  func testMixerOutputs() {
    var s = Snapshot()
    s.instanceId = 2
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [2, 7]
    s.instance.mixer.routes = [route(1, "mixer", 2), route(2, "mixer", 2), route(3, "mixer", 2), route(4, "mixer", 2),
                               route(5, "mixer", 7)]
    s.portErrors["mix7"] = "ES-5 data"
    s.mod.outputClips[1] = true
    s.config.es5Enabled = true
    let rows = MixerModel.outputs(s)
    XCTAssertEqual(rows.count, 8)
    XCTAssertTrue(rows[1].claimed)
    XCTAssertTrue(rows[1].clip)
    XCTAssertEqual(rows[1].routes.count, 4)
    XCTAssertFalse(rows[1].canAdd, "four per output")
    XCTAssertFalse(rows[0].canAdd, "not claimed")
    XCTAssertTrue(rows[6].enabled, "claimed (a loaded state): it can still be released")
    XCTAssertEqual(rows[6].caption, "Out 7 carries the ES-5's data while the ES-5 is on.")
    XCTAssertNotNil(rows[6].error)
    s.instance.mixer.outputs = [2]
    XCTAssertFalse(MixerModel.outputs(s)[6].enabled)
  }

  func testMixerRefusedOutputKeepsItsSwitchButAddsNoRoute() {
    var s = Snapshot()
    s.instanceId = 2
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [1]
    s.portErrors["mix1"] = "taken by Voice (Pitch 1)"
    let row = MixerModel.outputs(s)[0]
    XCTAssertTrue(row.claimed, "the switch stays on: the plug-in claims the output once it is free")
    XCTAssertNotNil(row.error)
    XCTAssertFalse(row.canAdd, "no route while the claim is refused")
    s.portErrors = [:]
    XCTAssertTrue(MixerModel.outputs(s)[0].canAdd)
  }

  func testInputsModel() throws {
    let s = try Fixture.snapshot(Fixture.running)
    let m = InputsModel(s)
    XCTAssertTrue(m.allowed)
    XCTAssertEqual(m.rows[0].label, "ES-8 in 1 (Clarett 13)")
    XCTAssertEqual(m.rows[0].meter, 0.25)
    XCTAssertEqual(m.rows[0].volts, "+2.25 V")
    XCTAssertEqual(m.rows[0].trim, "trimmed 2026-10-30 against ES-8 out 2")
    XCTAssertEqual(m.rows[0].readers, "read by Bass, Lead é")
    XCTAssertTrue(m.rows[1].clip)
    XCTAssertEqual(m.rows[1].trim, "not trimmed (10 V per full scale)")
    XCTAssertEqual(m.rows[2].readers, "no route reads it")
    XCTAssertEqual(m.rows[3].volts, "—")
    XCTAssertEqual(m.lines, [PanelLine(text: "Cycles without the inputs: 15 · samples replaced: 16", tone: .warning)])
    XCTAssertFalse(m.retry)
    XCTAssertFalse(m.turnOn)
    let d = InputsModel(try Fixture.snapshot(Fixture.routes))
    XCTAssertTrue(d.retry)
    XCTAssertEqual(d.lines.first?.tone, .error)
    XCTAssertEqual(d.rows[3].label, "ES-8 in 4 (not mapped)")
    let n = InputsModel(try Fixture.snapshot(Fixture.noDevice))
    XCTAssertEqual(n.rows[0].trim, "trim not shown while the audio is stopped")   // not "not trimmed": unknown while stopped
    XCTAssertTrue(n.turnOn)
    XCTAssertEqual(n.lines.first?.text, "Off until a route reads an input (turning them on restarts the audio once).")
    var off = try Fixture.snapshot(Fixture.noDevice)
    off.inputs.allowed = false
    XCTAssertFalse(InputsModel(off).turnOn)
    XCTAssertEqual(InputsModel(off).lines.first?.text, "The inputs are switched off: no route reads them.")
    // Requested but not active (Codex round 1 #8): the reason and Retry, one restart per press; once read, neither.
    var failed = try Fixture.snapshot(Fixture.running)
    failed.inputs.enabled = true
    failed.inputs.on = false
    failed.inputs.error = "the ES-8 inputs are not float32"
    let f = InputsModel(failed)
    XCTAssertTrue(f.retry)
    XCTAssertFalse(f.turnOn)
    XCTAssertEqual(f.lines.first, PanelLine(text: "On, but not read: the ES-8 inputs are not float32. Retry restarts the audio once.",
                                            tone: .error))
    failed.inputs.error = nil
    XCTAssertFalse(InputsModel(failed).retry)             // starting: nothing to retry yet
    failed.inputs.on = true
    XCTAssertFalse(InputsModel(failed).retry)
  }

  /// The plug-in's own failed start and reference loss (snapshot-inputs-failed.json, real producers: io_cycle.cpp's
  /// format refusal, the "reference" signal's port error).
  func testThePlugInsInputsFailedSnapshot() throws {
    let s = try Fixture.snapshot(Fixture.inputsFailed)
    let m = InputsModel(s)
    XCTAssertTrue(m.retry)
    XCTAssertFalse(m.turnOn)
    XCTAssertEqual(m.lines.first, PanelLine(text: "On, but not read: ES-8 in 4: input format is not float32. Retry restarts the audio once.",
                                            tone: .error))
    XCTAssertEqual(ModSection(s).inputsLine?.text, "The inputs are not read: ES-8 in 4: input format is not float32")
    XCTAssertEqual(TrimPanelModel.lines(s.trim), [PanelLine(text: "ES-8 out 3 is taken by Drums é (CV 1).", tone: .error)])
    XCTAssertEqual(RouteText.source(1, channels: [], deviceName: "Clarett"), "ES-8 in 1 (not mapped)")
  }

  func testTrimPanelRefusalsInThePlugInsOrder() {
    var s = voice()
    s.inputs.enabled = true
    s.inputs.on = true
    s.config.es8OutScale[1] = 0.987                 // out 2 has its DMM trim; out 4 has none
    XCTAssertNil(TrimPanelModel.refusal(s, input: 1, reference: 2))
    var t = TrimPanelModel(s, input: 1, reference: 2)
    XCTAssertTrue(t.startEnabled)
    XCTAssertEqual(t.patchLine,
                   "Patch ES-8 out 2 (trimmed with the DMM) into ES-8 in 1 (Clarett 13), loaded exactly as when it was trimmed.")
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 4), "ES-8 out 4 has no DMM trim (docs/testing/m2-output-trim.md)")
    t = TrimPanelModel(s, input: 1, reference: 4)
    XCTAssertFalse(t.startEnabled)
    XCTAssertEqual(t.patchLine, "Patch ES-8 out 4 into ES-8 in 1 (Clarett 13), loaded exactly as when it is trimmed.")
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 7), "ES-8 out 7 carries the ES-5's data", "before the trim")
    XCTAssertFalse(t.references[6].enabled, "out 7 while the ES-5 is on")
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 7), "ES-8 out 7 carries the ES-5's data")
    s.calibration.holder = CalibrationHolder(instanceId: 9, voice: 0, label: "Bass")
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "'Bass' is trimming an input")
    s.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass")
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "voice 2 of 'Bass' is calibrating")
    s.trim.phase = .measuring
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "an input trim is running")
    s.calibration.voice = 1
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "close the calibration panel first")
    s.inputs.channels[0] = 0
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "the input has no device channel")
    s.inputs.on = false
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "the inputs are off")
    s.inputs.enabled = false
    t = TrimPanelModel(s, input: 1, reference: 2)
    XCTAssertTrue(t.turnOn)
    s.inputs.asking = true   // the prompt is up: requestInputs is refused, so the button is not offered
    t = TrimPanelModel(s, input: 1, reference: 2)
    XCTAssertFalse(t.turnOn)
    s.inputs.asking = false
    s.bridge.state = .stopped
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "bridge stopped")
    s.instanceId = 0
    XCTAssertEqual(TrimPanelModel.refusal(s, input: 1, reference: 2), "no instance slot")
  }

  func testTrimPanelProgressResultAndErrors() throws {
    var s = voice()
    s.trim = TrimRunStatus(input: 1, reference: 2, phase: .waiting)
    XCTAssertEqual(TrimPanelModel(s, input: 1, reference: 2).progress, "Waiting for ES-8 out 2…")
    XCTAssertTrue(TrimPanelModel(s, input: 1, reference: 2).running)
    s.trim.phase = .measuring
    s.trim.step = 3
    s.trim.volts = 2
    XCTAssertEqual(TrimPanelModel(s, input: 1, reference: 2).progress, "Step 3 of 7 · +2.00 V")
    let r = try Fixture.snapshot(Fixture.running).trim
    XCTAssertEqual(TrimPanelModel.lines(r).map(\.text), [
      "ES-8 in 1 trimmed: 10.420 V per full scale, offset \u{2212}12.0 mV (saved).",
      "Checks: \u{2212}3 V off by +0.8 mV, +3 V off by \u{2212}1.1 mV.",
    ])
    let f = try Fixture.snapshot(Fixture.routes).trim
    XCTAssertEqual(TrimPanelModel.lines(f), [PanelLine(text: "The check at +3.00 V was off by +7.2 mV (more than 5 mV): nothing stored.",
                                                       tone: .error)])
    func text(_ code: String, detail: String? = nil, at: Double = 0) -> String {
      TrimPanelModel.error(TrimRunStatus(input: 1, reference: 2, phase: .aborted, error: code, errorDetail: detail, atVolts: at),
                           input: "ES-8 in 1", reference: "ES-8 out 2")
    }
    XCTAssertEqual(text("clipping", at: 4), "Refused at +4.00 V: the input clipped (is a gain before it, or the wrong output patched?).")
    XCTAssertEqual(text("noSignal"), "No signal: is ES-8 out 2 patched into ES-8 in 1?")
    XCTAssertEqual(text("referenceLost", detail: "taken by Lead (cv1)"), "ES-8 out 2 is taken by Lead (CV 1).")
    XCTAssertEqual(text("referenceLost"), "ES-8 out 2 could not be held for the run.")
    XCTAssertEqual(text("saveFailed", detail: "could not save config.json"),
                   "Measured, but not saved: could not save config.json; it applies until Live quits.")
    XCTAssertEqual(text("cancelled"), "Cancelled; nothing stored.")
    for code in ["unstable", "inputLost", "sinkFailed", "deviceRestarted", "bridgeStopped", "suspended", "renderedOffline",
                 "stateLoaded", "roleChanged", "voicesChanged", "portLost"] {
      XCTAssertFalse(text(code).hasPrefix("Stopped ("), code)   // every code the plug-in sends has its own text
    }
    XCTAssertEqual(text("future"), "Stopped (future); nothing stored.")
  }

  func testCalibrateButtonRefusesWhileThisInstanceTrims() {
    var s = voice()
    s.calibration.holder = CalibrationHolder(instanceId: 3, voice: 0, label: "Bass")
    XCTAssertEqual(VoiceCalibration.button(s, voice: 1), VoiceCalibration.Button(enabled: false, caption: "'Bass' is trimming an input"))
  }
}
