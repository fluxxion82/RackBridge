import XCTest
@testable import RackBridgeUICore

/// M4's pure editor logic (UI/Core/RouteModels.swift) against the plug-in's rules.
final class RouteModelsTests: XCTestCase {
  private func route(_ id: Int, _ dest: String, _ index: Int, source: String = "es8.in1", mode: String = "calibrated",
                     on: Bool = true) -> RouteSettings {
    RouteSettings(id: id, source: source, dest: dest, index: index, mode: mode, quantize: false, on: on,
                  amount: 1, offset: 0, slewMs: 0)
  }

  private func voice(voices: Int = 2) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.role = "voice"
    s.instance.voice.voices = voices
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.bridge.state = .running
    s.useMigratedStudio()   // schema 7: the Clarett's inputs 13-16 carry ES-8 in 1-4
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
    var studio = voice()
    XCTAssertEqual(RouteText.source("es8.in1", studio), "ES-8 in 1 (Clarett 13)")
    studio.useMigratedStudio(channels: [13, 14, 15, 0])
    XCTAssertEqual(RouteText.source("es8.in4", studio), "ES-8 in 4 (not mapped)")
    studio.inputs.ports[0].label = "ES-9 in 11"   // schema 7: the port's label and the instance device's name
    studio.studio.devices[0].name = "ES-9"
    XCTAssertEqual(RouteText.source("es8.in1", studio), "ES-9 in 11 (ES-9 13)")
    XCTAssertEqual(RouteText.source("es8.in5", studio), "es8.in5 (not mapped)", "no such input on the device")
    studio.studio.unresolved["es9.in3"] = "not in this studio"
    XCTAssertEqual(RouteText.source("es9.in3", studio), "es9.in3 (not in this setup)", "Task 17b: the studio's reason")
    // T17b-4: a long CoreAudio name is shortened in the middle so the title stays within RouteText.sourceTitleLimit
    // characters; with no room left it reads the channel alone.
    studio.studio.devices[0].name = "Expert Sleepers ES-8 USB Audio Dev"
    XCTAssertEqual(RouteText.source("es8.in1", studio), "ES-9 in 11 (Expert Sle\u{2026}Audio Dev 13)")
    XCTAssertEqual(RouteText.sourceTitleLimit, 36)
    studio.inputs.ports[0].label = "MOTU UltraLite-mk5 Rack1 in 12"
    XCTAssertEqual(RouteText.source("es8.in1", studio), "MOTU UltraLite-mk5 Rack1 in 12 (ch 13)")
    XCTAssertEqual(RouteText.destination(dest: "pitch", index: 0), "Pitch · all voices")
    XCTAssertEqual(RouteText.destination(dest: "fine", index: 2), "Fine · voice 2")
    XCTAssertEqual(RouteText.destination(dest: "cvLevel", index: 3), "CV 3 level")
    XCTAssertEqual(RouteText.destination(dest: "mixer", index: 2), "Out 2")
  }

  /// Gate F fixes (M2, Note 3): the Inputs footer's channels are the instance device's input ports'; on a device that is
  /// not Live's it says so and names RackBridge Input.
  func testInputsHintFollowsTheStudiosInputsAndLivesDevice() throws {
    var s = voice()   // the migrated studio: the Clarett, Live's device unset (the same device), inputs 13-16
    XCTAssertEqual(RouteText.inputsHint(s),
                   "To hear or map an input in Live: audio track, input 13-16 (enable them as mono inputs in Live's Input Config)")
    s.useMigratedStudio(channels: [13, 14, 0, 9])
    XCTAssertEqual(RouteText.inputsHint(s),
                   "To hear or map an input in Live: audio track, input 13, 14, 9 (enable them as mono inputs in Live's Input Config)")
    s.useMigratedStudio(channels: [0, 0, 0, 0])
    XCTAssertNil(RouteText.inputsHint(s), "no input mapped: no footer")
    s.useMigratedStudio()
    s.liveDevice = LiveDeviceRef(uid: "", name: "clarett", channel: 1)   // the same record name, neither side placed
    XCTAssertTrue(RouteText.inputsHint(s)?.hasPrefix("To hear or map an input in Live: audio track, input 13-16") == true)
    // Topology A: the ES-8 on USB (inputs 1-4), Live on the Clarett 8Pre.
    let a = try Fixture.snapshot(Fixture.studioA)
    XCTAssertEqual(RouteText.inputsHint(a),
                   "These inputs are ES-8 channels 1-4, not on Live's device: a Live audio track cannot hear them. RackBridge Input reads them directly (CV and gates; 0 V in a bounce).")
    var same = a   // M2's case before step 8: Live's device recorded as the ES-8 itself
    same.liveDevice = LiveDeviceRef(uid: "ES8-UID", name: "ES-8", channel: 1)
    XCTAssertEqual(RouteText.inputsHint(same),
                   "To hear or map an input in Live: audio track, input 1-4 (enable them as mono inputs in Live's Input Config)")
    var byName = a   // Live's record without a UID: resolved by name among the connected devices
    byName.liveDevice = LiveDeviceRef(uid: "", name: "Clarett", channel: 1)
    XCTAssertTrue(RouteText.inputsHint(byName)?.hasPrefix("These inputs are ES-8 channels 1-4") == true)
    // Review #5: AC-coupled inputs (a generic interface's, inDc false) cannot be read for CV: RackBridge Input is named
    // for the DC-coupled ones only.
    var mixed = a
    for n in 1...2 {
      mixed.studio.ports.append(StudioPort(name: "generic.in\(n)", label: "MOTU in \(n)", kind: StudioPort.input, module: "generic",
                                           device: a.instanceDevice, channel: 4 + n, voltsFs: 10, available: false,
                                           reserved: PortTable.acCoupled))
      mixed.inputs.ports.append(InputPortStatus(name: "generic.in\(n)", label: "MOTU in \(n)", channel: 4 + n))
    }
    XCTAssertEqual(RouteText.inputsHint(mixed),
                   "These inputs are ES-8 channels 1-6, not on Live's device: a Live audio track cannot hear them. RackBridge Input "
                   + "reads channels 1-4 directly (CV and gates; 0 V in a bounce); channels 5-6 are AC-coupled and cannot carry CV.")
    var acOnly = mixed
    acOnly.inputs.ports = acOnly.inputs.ports.filter { $0.name.hasPrefix("generic.") }
    XCTAssertEqual(RouteText.inputsHint(acOnly),
                   "These inputs are ES-8 channels 5-6, not on Live's device: a Live audio track cannot hear them, and being "
                   + "AC-coupled they cannot carry CV (RackBridge Input does not read them).")
  }

  func testDestinationsPerRole() {
    var s = voice(voices: 2)
    XCTAssertEqual(RouteText.destinations(s).map(\.id),
                   ["pitch.0", "pitch.1", "pitch.2", "fine.0", "fine.1", "fine.2", "aux.0", "aux.1", "aux.2"])
    s.instance.role = "cv"
    XCTAssertEqual(RouteText.destinations(s).map(\.id), (1...8).map { "cvLevel.\($0)" })
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [2, 6]
    XCTAssertEqual(RouteText.destinations(s).map(\.title), ["ES-8 out 2", "ES-8 out 6"], "Task 17b: a slot by its port")
    XCTAssertEqual(RouteText.destinations(s).map(\.id), ["mixer.2", "mixer.6"])
    s.instance.mixer.outputPorts[1] = "es8.out5"   // slot 2 holds another port: the slot (the routes' index) stays 2
    XCTAssertEqual(RouteText.destinations(s).first, RouteDestination(dest: "mixer", index: 2), "equal by dest and index")
    XCTAssertEqual(RouteText.destinations(s).first?.title, "ES-8 out 5")
    s.instance.role = "clock"
    XCTAssertTrue(RouteText.destinations(s).isEmpty)
    XCTAssertNil(ModSection.newRoute(s, source: "es8.in1"))
  }

  func testModSectionRowsLimitsAndDefaults() {
    var s = voice(voices: 2)
    s.instance.voice.routes = [route(1, "pitch", 1, source: "es8.in2"), route(2, "fine", 2), route(3, "pitch", 3),
                               route(4, "pitch", 0, source: "es8.in4")]
    s.mod.routeClips = [2]
    s.useMigratedStudio(channels: [13, 14, 15, 0])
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
    XCTAssertEqual(m.sources.map(\.id), ["es8.in1", "es8.in2", "es8.in3", "es8.in4", "lfo1", "lfo2", "env1", "env2"])
    XCTAssertEqual(ModSection.newRoute(s, source: "es8.in1"), RouteFields(source: "es8.in1", dest: "pitch", index: 0))
    XCTAssertNil(ModSection.newRoute(s, source: "es8.in4"), "Task 17b: an input the table cannot deliver is not offered")
    XCTAssertNil(ModSection.newRoute(s, source: "es9.in3"), "not an input of the device")
    s.instance.voice.routes = (1...8).map { route($0, "pitch", 0) }
    m = ModSection(s)
    XCTAssertFalse(m.canAdd)
    XCTAssertNil(m.addCaption, "M6: the count says it")
    XCTAssertEqual(m.countText, "8 of 8")
    s.instance.role = "cv"
    s.instance.cv.slots[3].port = "es8.out4"
    XCTAssertEqual(ModSection.newRoute(s, source: "es8.in1"), RouteFields(source: "es8.in1", dest: "cvLevel", index: 4))
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [5]
    XCTAssertEqual(ModSection.newRoute(s, source: "lfo1", mixerSlot: 5), RouteFields(source: "lfo1", dest: "mixer", index: 5))
    XCTAssertNil(ModSection.newRoute(s, source: "lfo1", mixerSlot: 4), "an empty slot")
    s.instanceId = 0
    XCTAssertEqual(ModSection(s).addCaption, "no instance slot")
  }

  /// M6 (design §8, review A2, A4, A8): depth in the destination's unit, the source's summary, Add route's menu of
  /// sources, the count, the section's name.
  func testDepthInTheDestinationsUnitAndTheSourcesSummary() throws {
    let s = try Fixture.snapshot(Fixture.modulators)   // Voice; LFO 1 bipolar triangle, LFO 2 unipolar smooth random
    let m = ModSection(s)
    XCTAssertEqual(ModSection.title, "Routes")
    XCTAssertEqual(m.countText, "8 of 8")
    let fine = m.rows[0].depth   // LFO 1 -> Fine · all voices, amount 0.25
    XCTAssertEqual(fine.depth(amount: 0.25), 125)
    XCTAssertEqual(fine.format.text(125), "±125 ct")
    XCTAssertEqual(fine.format.text(-125), "∓125 ct", "a bipolar source inverted")
    // Round 3 (planner direction 1, fable round 1 #1): the knob spans a musical range per unit; the type-in reaches the
    // amount's clamp (±2), past the ring (drawn pinned, read true).
    XCTAssertEqual(fine.typedLimit, 1000)
    XCTAssertEqual(fine.knobLimit, 200)
    XCTAssertEqual(fine.scale, KnobScale.bipolar(limit: 200, resolution: 1, typedLimit: 1000, taper: .bipolarFine))
    XCTAssertEqual(fine.scale.typed(750), 750, "typed: up to the amount's clamp")
    XCTAssertEqual(fine.scale.typed(5000), 1000)
    XCTAssertEqual(fine.scale.rounded(750), 200, "dragged: within the ring")
    XCTAssertEqual(m.rows[1].depth.format.text(m.rows[1].depth.depth(amount: 0.02)), "+2.40 st", "unipolar LFO 2 onto pitch")
    XCTAssertEqual(m.rows[3].depth.format.text(m.rows[3].depth.depth(amount: -0.5)), "−5.00 V", "Env 2 onto Aux")
    XCTAssertEqual(m.rows[4].depth.depth(amount: 1), 120, "an input: 10 V × 12 st")
    // Design §8.2's example: LFO 1 bipolar onto calibrated pitch at amount 0.02 is ±1.20 st, and back.
    let vibrato = RouteDepth(dest: "pitch", mode: "calibrated", source: "lfo1", s)
    XCTAssertEqual(vibrato.depth(amount: 0.02), 1.2, accuracy: 1e-12)
    XCTAssertEqual(vibrato.format.text(1.2), "±1.20 st")
    XCTAssertEqual(vibrato.amount(depth: 1.2), 0.02, accuracy: 1e-12)
    XCTAssertEqual(vibrato.amount(depth: 500), 2, "within ±2")
    XCTAssertEqual(vibrato.format.parse("±1.2"), 1.2)
    XCTAssertEqual(vibrato.format.parse("∓1.2 st"), -1.2)
    XCTAssertEqual(vibrato.format.parse("-0.5"), -0.5)
    XCTAssertEqual(vibrato.format.parse("0,75 st"), 0.75)
    XCTAssertEqual(vibrato.offsetScale, KnobScale.bipolar(limit: 120, resolution: 0.01))
    XCTAssertEqual(vibrato.knobLimit, 24)
    XCTAssertEqual(vibrato.typedLimit, 120)
    // A vibrato (±0.5 … 2 st) takes a usable share of the travel: the fine taper near the centre.
    let travel = { (d: Double) in (vibrato.scale.position(d) - 0.5) * KnobScale.travel }
    XCTAssertGreaterThan(travel(0.5), 20, "±0.5 st: over 20 pt of drag from the centre")
    XCTAssertGreaterThan(travel(2), 40)
    XCTAssertEqual(vibrato.scale.dragged(from: 0, dy: travel(1.2), fine: false), 1.2, accuracy: 0.011)
    XCTAssertEqual(vibrato.scale.position(24), 1, accuracy: 1e-12)
    XCTAssertEqual(vibrato.scale.value(atPosition: 0.25), -3, accuracy: 1e-9, "cubic: a quarter of the travel is 1/8 of the range")
    XCTAssertEqual(vibrato.format.text(12.34), "±12.3 st", "one decimal from 10 (fable round 1 #14)")
    // Round 4 (Codex plan round 3 #3): a saved or typed depth past the ring (an M5 route at amount 1 is ±60 st) steps from
    // itself, in its own direction, a hundredth of the ring's span, within the type-in's limit; never back to the ring.
    let sc = vibrato.scale
    XCTAssertEqual(sc.stepped(60, by: 1), 60.48, "↑ adds")
    XCTAssertEqual(sc.stepped(60, by: -1), 59.52, "↓ takes away, a step")
    XCTAssertEqual(sc.stepped(-60, by: 1), -59.52)
    XCTAssertEqual(sc.stepped(-60, by: -10), -64.8)
    XCTAssertEqual(sc.stepped(120, by: 1), 120, "the type-in's limit")
    XCTAssertEqual(sc.scrolled(60, lines: 1, fine: false), 60.48)
    XCTAssertEqual(sc.scrolled(-60, lines: 1, fine: true), -59.95)
    var wheel = ScrollTravel()
    XCTAssertEqual(wheel.scroll(-60, lines: -1, fine: false, scale: sc), -60.48)
    XCTAssertEqual(sc.stepped(10, by: 1), sc.rounded(sc.value(atPosition: sc.position(10) + 0.01, detent: false)), "inside: as before")
    // Round 5 (fable round 2 #4): a drag from past the ring continues from the value (the ring's span per travel), then on
    // the ring's taper once inside it; it never jumps to the ring's end.
    XCTAssertEqual(sc.dragged(from: 60, dy: -10, fine: false), 57.6, accuracy: 1e-9, "not 24")
    XCTAssertEqual(sc.dragged(from: 60, dy: 10, fine: false), 62.4, accuracy: 1e-9)
    XCTAssertEqual(sc.dragged(from: -60, dy: 10, fine: true), -59.76, accuracy: 1e-9)
    XCTAssertEqual(sc.dragged(from: 30, dy: -35, fine: false), 17.5, accuracy: 0.011, "25 pt to the ring's end, then 10 on its taper")
    XCTAssertEqual(sc.dragged(from: 119, dy: 100, fine: false), 120, "the type-in's limit")
    // Codex plan round 4 #1: past the ring, small outward wheel deltas add up too (0.1 fine lines: 0.0048 st each), and
    // only the type-in's limit drops the travel.
    let outward = { (from: Double, lines: Double) -> [Double?] in
      var t = ScrollTravel()
      var v = from
      return (0..<3).map { _ in
        let n = t.scroll(v, lines: lines, fine: true, scale: sc)
        if let n { v = n }
        return n
      }
    }
    XCTAssertEqual(outward(60, 0.1), [nil, 60.01, nil], "60 st: up, after two events")
    XCTAssertEqual(outward(-60, -0.1), [nil, -60.01, nil], "−60 st: down, after two events")
    var top = ScrollTravel()
    XCTAssertNil(top.scroll(120, lines: 0.1, fine: true, scale: sc))
    XCTAssertEqual(top.carry, 0, "at the type-in's limit the travel does not pile up")
    var bottom = ScrollTravel()
    XCTAssertNil(bottom.scroll(-120, lines: -0.1, fine: true, scale: sc))
    XCTAssertEqual(bottom.carry, 0)
    XCTAssertEqual(vibrato.offsetFormat.text(1.5), "+1.50 st")
    let raw = RouteDepth(dest: "pitch", mode: "raw", source: "es8.in1", s)
    XCTAssertEqual(raw.format.text(raw.depth(amount: 0.25)), "+2.50 V")
    XCTAssertEqual(raw.knobLimit, 2.4)
    XCTAssertEqual(raw.scale.taper, .bipolarFine)
    XCTAssertEqual(m.rows[3].depth.knobLimit, 10, "Aux: ±10 V")
    XCTAssertEqual(m.rows[3].depth.scale.taper, .bipolar, "linear")
    let level = RouteDepth(dest: "cvLevel", mode: "calibrated", source: "env1", s)
    XCTAssertEqual(level.knobLimit, 100)
    XCTAssertEqual(level.format.text(level.depth(amount: 0.5)), "+50.0 %")
    XCTAssertEqual(level.resolution, 0.1)
    // The summaries (design §8.3) and the row the source is.
    XCTAssertEqual(m.rows[0].sourceSummary, "LFO 1 · Triangle 1/8.")
    XCTAssertEqual(m.rows[0].sourceRow, "lfo1")
    XCTAssertEqual(m.rows[2].sourceSummary, "Env 1 · Gate")
    XCTAssertEqual(m.rows[2].sourceRow, "env1")
    XCTAssertNil(m.rows[4].sourceRow, "an input has no modulator row")
    var t = s
    t.inputs.ports[0].meter.delivered = true
    t.inputs.ports[0].meter.volts = 1.25
    t.inputs.ports[1].meter.delivered = false
    // Task 17b: an input by its port's label (was "In 1").
    XCTAssertEqual(RouteText.sourceSummary("es8.in1", t), "ES-8 in 1 · +1.25 V")
    XCTAssertEqual(RouteText.sourceSummary("es8.in2", t), "ES-8 in 2 · not read")
    XCTAssertEqual(RouteText.sourceSummary("es9.in3", t), "es9.in3 · not read", "a name the studio does not know")
    // Add route's menu (the generators first, then the inputs: planner decision, round 1) and the route it sends.
    XCTAssertEqual(ModSection.addSources(t).map(\.choice.title),
                   ["LFO 1 · Triangle 1/8.", "LFO 2 · Smooth random 0.25 Hz", "Env 1 · Gate", "Env 2 · Input",
                    "ES-8 in 1 · +1.25 V", "ES-8 in 2 · not read", "ES-8 in 3 · not read", "ES-8 in 4 · not read"])
    XCTAssertEqual(ModSection.addSources(t).map(\.choice.id), ["lfo1", "lfo2", "env1", "env2", "es8.in1", "es8.in2", "es8.in3", "es8.in4"])
    XCTAssertEqual(ModSection.addSources(t).map(\.enabled), Array(repeating: true, count: 8))
    XCTAssertEqual(ModSection.newRoute(t, source: "lfo1"), RouteFields(source: "lfo1", dest: "pitch", index: 0))
    XCTAssertNil(ModSection.newRoute(t, source: "lfo9"))
    t.instance.role = "cv"
    t.instance.cv.mod.env[0].trigger = "gate"   // hand-edited
    XCTAssertEqual(ModSection.addSources(t).map(\.enabled), [true, true, false, true, true, true, true, true])
    var mixer = Snapshot()
    mixer.instance.role = "mixer"
    mixer.instance.mixer.outputs = [2]
    mixer.instance.mixer.routes = [route(1, "mixer", 2), route(2, "mixer", 2), route(3, "mixer", 2)]
    XCTAssertEqual(MixerModel.outputs(mixer)[0].countText, "3 of 4")
  }

  /// M6 fix A carry-forward: a drag that starts past the ring (a depth of 30 st on the ±24 st ring) and switches fine
  /// mode midway stays continuous: `KnobDrag` rebases at the value reached, which `dragged(from:)` takes past the ring.
  func testFineSwitchWhileDraggingPastTheRingKeepsTheValue() throws {
    let s = try Fixture.snapshot(Fixture.modulators)
    let sc = RouteDepth(dest: "pitch", mode: "calibrated", source: "lfo1", s).scale   // ±24 st ring, typed to ±120
    var d = KnobDrag(from: 30)
    XCTAssertEqual(d.moved(dy: -5, fine: false, scale: sc), 28.8, accuracy: 1e-9, "the ring's span per travel: 0.24 st a point")
    XCTAssertEqual(d.moved(dy: -5, fine: true, scale: sc), 28.8, accuracy: 1e-9, "Shift pressed: no jump to the ring's end")
    XCTAssertEqual(d.moved(dy: -15, fine: true, scale: sc), 28.56, accuracy: 1e-9, "ten fine points: 0.24 st")
    XCTAssertEqual(d.moved(dy: -15, fine: false, scale: sc), 28.56, accuracy: 1e-9, "Shift released: still no jump")
    let inside = d.moved(dy: -40, fine: false, scale: sc)
    XCTAssertEqual(inside, 19.93, accuracy: 1e-9, "19 points to the ring's end, then 6 on its cubic taper")
    XCTAssertEqual(d.moved(dy: -40, fine: true, scale: sc), inside, "a switch inside the ring keeps the value too")
  }

  /// M6 (design §11, review B1): the outputs' volts beside the ports a page owns.
  func testTheOutputsVoltsBesideTheirPorts() throws {
    let s = try Fixture.snapshot(Fixture.modulators)   // outputVolts 0.5, -1.25, 3, 4.625, 0, 2.5, null, 0
    XCTAssertEqual(OutputVolts.text(port: "es8.out1", s), "+0.50 V")
    XCTAssertEqual(OutputVolts.text(port: "es8.out2", s), "-1.25 V")
    XCTAssertNil(OutputVolts.text(port: "es8.out7", s), "the ES-5 word")
    XCTAssertNil(OutputVolts.text(port: "es5.gate1", s))
    XCTAssertNil(OutputVolts.text(port: nil, s))
    XCTAssertNil(OutputVolts.text(port: "es8.out9", s))
    XCTAssertEqual(OutputVolts.voiceLine(1, s), "pitch +0.50 V · aux +3.00 V")
    XCTAssertEqual(OutputVolts.voiceLine(2, s), "pitch -1.25 V", "fix E: aux 2's claim was refused (out 4 is Drums'): no reading")
    XCTAssertNil(OutputVolts.voiceLine(3, s), "no ports")
    XCTAssertNil(OutputVolts.text(port: "es8.out4", signal: Signal.aux(2), s))
    XCTAssertEqual(OutputVolts.text(port: "es8.out4", signal: Signal.aux(1), s), "+4.63 V")
    var m = s   // a Mixer whose claim of out 2 was refused shows the error, not the other instance's volts
    m.instance.role = "mixer"
    m.instance.mixer.outputs = [1, 2]
    m.portErrors["mix2"] = "taken by Drums (cv1)"
    let outs = MixerModel.outputs(m)
    XCTAssertEqual(outs[0].volts, "+0.50 V")
    XCTAssertNil(outs[1].volts)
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
    XCTAssertEqual(ModSection(s).inputsLine?.text, "Inputs need microphone access: Retry in Rack › Audio and timing.")
    s.instance.voice.routes[0].on = false
    XCTAssertNil(ModSection(s).inputsLine, "no route on: nothing to say")
  }

  // MARK: - M5

  func testGeneratorSourcesAndTheAuxDestination() {
    var s = voice(voices: 2)
    s.useMigratedStudio(channels: [13, 14, 15, 0])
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
    s.instance.voice.mod.env[1].inputPort = "es8.in4"
    let m = ModSection(s)
    XCTAssertEqual(m.sources.map(\.title), ["ES-8 in 1 (Clarett 13)", "ES-8 in 2 (Clarett 14)", "ES-8 in 3 (Clarett 15)",
                                            "ES-8 in 4 (not mapped)", "LFO 1", "LFO 2", "Env 1", "Env 2"])
    XCTAssertEqual(m.rows.map(\.source), ["LFO 2", "Env 1", "Env 2", "LFO 1"])
    XCTAssertEqual(m.rows.map(\.destination), ["Pitch · all voices", "Aux · voice 2", "Aux · voice 1", "Aux · voice 3"])
    XCTAssertEqual(m.rows.map(\.unit), [.semitones, .volts, .volts, .volts])
    XCTAssertEqual(m.rows.map(\.note), [nil, nil, "Env 2's ES-8 in 4 has no device input", "voice 3 is not active"])
    XCTAssertEqual(RouteText.shortSource("lfo1"), "LFO 1")
    XCTAssertEqual(RouteText.shortSource("env2"), "Env 2")
    XCTAssertEqual(RouteText.shortSource("es8.in2", s), "ES-8 in 2")
    XCTAssertEqual(RouteSourceId.env("env2"), 2)
    XCTAssertEqual(RouteSourceId.lfo("lfo1"), 1)
    XCTAssertNil(RouteSourceId.lfo("lfo9"))
    XCTAssertFalse(RouteSourceId.isGenerator("es8.in3"))
    XCTAssertEqual(RouteText.inputsRead(s), ["es8.in4"], "Env 2 reads ES-8 in 4 for the route that reads it")
    var t = s
    t.instance.voice.routes[2].index = 1
    t.instance.voice.slots[1].auxPort = nil
    t.instance.voice.routes = [RouteSettings(id: 5, source: "env1", dest: "aux", index: 0)]
    XCTAssertEqual(ModSection(t).rows[0].note, "no voice has an Aux port")
    t.instance.voice.routes = [RouteSettings(id: 5, source: "env1", dest: "aux", index: 1)]
    XCTAssertEqual(ModSection(t).rows[0].note, "voice 1 has no Aux port")
    XCTAssertEqual(TrimPanelModel(s).inputs.map(\.id), ["es8.in1", "es8.in2", "es8.in3", "es8.in4"], "the trim reads inputs only")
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
    XCTAssertEqual(ModSection(s).disabledSources, ["env1"])
    XCTAssertEqual(ModSection.disabledSources(s), ["env1"])
    s.instance.role = "voice"
    s.instance.voice.mod.env[0].trigger = "gate"
    XCTAssertEqual(ModSection.disabledSources(s), [], "a Voice has gates")
  }

  /// Fix H2 (E8): a route row's source menu is Add route's (generators first, with their summaries, the same greying),
  /// with the row's own source enabled.
  func testARouteRowsSourceMenuIsAddRoutesWithItsCurrentSourceEnabled() throws {
    var s = try Fixture.snapshot(Fixture.modulators)
    for role in ["voice", "cv", "mixer"] {
      s.instance.role = role
      s.instance.cv.mod.env[0].trigger = "gate"     // hand-edited: Env 1 greyed outside a Voice
      s.instance.mixer.mod.env[0].trigger = "gate"
      s.instance.voice.mod.env[0].trigger = "gate"
      let add = ModSection.addSources(s)
      let row = ModSection.rowSources(add, current: "lfo1")
      XCTAssertEqual(row.map(\.choice.title), add.map(\.choice.title), role)
      XCTAssertEqual(row.map(\.choice.id), ["lfo1", "lfo2", "env1", "env2", "es8.in1", "es8.in2", "es8.in3", "es8.in4"], role)
      XCTAssertEqual(row.map(\.enabled), add.map(\.enabled), "\(role): LFO 1 is current and enabled anyway")
      XCTAssertEqual(row[2].enabled, role == "voice", "\(role): Env 1 (a Gate envelope) greyed outside a Voice")
      let onEnv1 = ModSection.rowSources(add, current: "env1")
      XCTAssertTrue(onEnv1[2].enabled, "\(role): the current source stays selectable")
      XCTAssertEqual(onEnv1.filter { !$0.enabled }.count, 0, role)
    }
    XCTAssertTrue(ModSection.addSources(s)[0].choice.title.hasPrefix("LFO 1 · "), "with its summary")
    // Task 17b: a current source the menu lacks is appended (shown, with the studio's reason).
    s.studio.unresolved["es9.in3"] = "not in this studio"
    XCTAssertEqual(ModSection.rowSources(ModSection.addSources(s), current: "es9.in3", s).last?.choice.title,
                   "es9.in3 — not in this setup")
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
    s.useMigratedStudio()   // ES-8 out 7 reserved for the ES-5's data by the table (schema 7)
    s.instanceId = 2
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [2, 7]
    s.instance.mixer.routes = [route(1, "mixer", 2), route(2, "mixer", 2), route(3, "mixer", 2), route(4, "mixer", 2),
                               route(5, "mixer", 7)]
    s.portErrors["mix7"] = "ES-5 data"
    s.mod.outputClips = ["es8.out2"]
    let rows = MixerModel.outputs(s)
    XCTAssertEqual(rows.map(\.slot), [2, 7], "Task 17b: the slots that hold a port")
    XCTAssertEqual(rows[0].title, "ES-8 out 2 · ±10 V")
    XCTAssertTrue(rows[0].clip)
    XCTAssertEqual(rows[0].routes.count, 4)
    XCTAssertFalse(rows[0].canAdd, "four per output")
    XCTAssertNil(rows[1].caption, "M6: the error says it once")
    XCTAssertNotNil(rows[1].error)
    s.portErrors = [:]
    XCTAssertEqual(MixerModel.outputs(s)[1].caption, "ES-8 out 7 carries the ES-5's data.", "no error: the caption")
    s.mod.outputVolts["es8.out2"] = 2.375
    XCTAssertEqual(MixerModel.outputs(s)[0].volts, "+2.38 V", "M6: what a held output carries")
  }

  /// Task 17b: Mixer slots: up to eight, "Add output" offers the instance device's free level ports, removing a slot keeps
  /// the other slots' routes.
  func testMixerSlots() throws {
    var s = try Fixture.snapshot(Fixture.studioA)   // topology A: the ES-8, ES-3 and ES-5 on dev1, the MOTU on dev2
    s.instance.role = "mixer"
    s.instance.mixer.outputPorts = ["es3.out3", nil, "es8.out4", nil, nil, nil, nil, nil]
    s.instance.mixer.routes = [route(1, "mixer", 1), route(2, "mixer", 3), route(3, "mixer", 3)]
    let free = MixerModel.addChoices(s)
    XCTAssertFalse(free.contains { $0.id.hasPrefix("es5.") }, "no gate")
    XCTAssertFalse(free.contains { $0.id.hasPrefix("generic.") }, "the instance's device only")
    XCTAssertFalse(free.contains { $0.id == "es3.out3" || $0.id == "es8.out4" }, "not a slot's already")
    XCTAssertFalse(free.contains { $0.id == "es3.out1" || $0.id == "es3.out2" }, "held by other signals")
    XCTAssertEqual(free.first { $0.id == "es3.out4" }?.title, "ES-3 out 4 · ±10 V")
    XCTAssertEqual(PortTable.grouped(free).map(\.module), ["ES-8", "ES-3"])
    XCTAssertEqual(MixerModel.nextSlot(s), 2)
    var c = EditorCore()
    _ = c.receive(try JSONEncoder().encode(s))
    let now = Date()
    XCTAssertEqual(c.addMixerOutput(port: "es3.out4", now: now), [.send(.setMixerOutput(slot: 2, port: "es3.out4"))])
    XCTAssertTrue(c.addMixerOutput(port: "es5.gate1", now: now).isEmpty, "a gate is not offered")
    XCTAssertTrue(c.addMixerOutput(port: "es3.out3", now: now).isEmpty, "already a slot's")
    XCTAssertEqual(c.setMixerOutput(slot: 3, port: nil, now: now), [.send(.setMixerOutput(slot: 3, port: nil))])
    XCTAssertTrue(c.setMixerOutput(slot: 2, port: nil, now: now).isEmpty, "an empty slot")
    XCTAssertTrue(c.setMixerOutput(slot: 9, port: "es3.out4", now: now).isEmpty)
    // Removing slot 3 (as the plug-in then shows it: the slot and its routes gone) keeps slot 1 and its route.
    var removed = s
    removed.instance.mixer.outputPorts[2] = nil
    removed.instance.mixer.routes.removeAll { $0.index == 3 }
    XCTAssertEqual(MixerModel.outputs(removed).map(\.slot), [1])
    XCTAssertEqual(MixerModel.outputs(removed)[0].routes.map(\.id), [1])
    // Eight slots: the ninth is refused.
    var full = s
    full.instance.mixer.outputPorts = ["es8.out1", "es8.out2", "es8.out3", "es8.out4", "es8.out5", "es8.out6", "es3.out3", "es3.out4"]
    XCTAssertNil(MixerModel.nextSlot(full))
    XCTAssertFalse(MixerModel.canAddOutput(full))
    var f = EditorCore()
    _ = f.receive(try JSONEncoder().encode(full))
    XCTAssertTrue(f.addMixerOutput(port: "es3.out5", now: now).isEmpty, "a ninth output is refused")
  }

  func testMixerRefusedOutputKeepsItsSlotButAddsNoRoute() {
    var s = Snapshot()
    s.instanceId = 2
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [1]
    s.portErrors["mix1"] = "taken by Voice (Pitch 1)"
    let row = MixerModel.outputs(s)[0]
    XCTAssertEqual(row.slot, 1, "the slot stays: the plug-in claims the output once it is free")
    XCTAssertNotNil(row.error)
    XCTAssertFalse(row.canAdd, "no route while the claim is refused")
    s.portErrors = [:]
    XCTAssertTrue(MixerModel.outputs(s)[0].canAdd)
  }

  /// Fix H1 (E17 step 4a): the count and Add route only beside an output the Mixer holds without an error.
  func testMixerRouteControlsOnlyBesideAnUnrefusedClaim() {
    var s = Snapshot()
    s.instanceId = 2
    s.instance.role = "mixer"
    s.instance.mixer.outputs = [1, 2, 3]
    s.instance.mixer.routes = [route(1, "mixer", 2), route(2, "mixer", 3), route(3, "mixer", 3), route(4, "mixer", 3),
                               route(5, "mixer", 3)]
    s.portErrors["mix2"] = "taken by Voice (Pitch 1)"
    let rows = MixerModel.outputs(s)
    XCTAssertTrue(MixerModel.showsRouteControls(for: rows[0]), "held, no error: count and Add route")
    XCTAssertTrue(rows[0].canAdd)
    XCTAssertFalse(MixerModel.showsRouteControls(for: rows[1]), "refused: neither, only the error line")
    XCTAssertNotNil(rows[1].error)
    XCTAssertEqual(rows[1].routes.count, 1, "the refused output's existing route keeps its row (and remove)")
    XCTAssertTrue(MixerModel.showsRouteControls(for: rows[2]), "full: the count shows")
    XCTAssertEqual(rows[2].countText, "4 of 4")
    XCTAssertFalse(rows[2].canAdd, "full: Add route greyed")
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

  /// A setup with no input port (no module with inputs): the Inputs section is the one grey line, with no switch state to
  /// act on and no Turn on or Retry, whatever the latch says; with input ports it is as before.
  func testInputsModelWithNoInputPorts() throws {
    var s = try Fixture.snapshot(Fixture.noDevice)
    XCTAssertTrue(InputsModel(s).hasInputPorts)
    XCTAssertTrue(InputsModel(s).turnOn, "with input ports: as before")
    s.studio.ports.removeAll { $0.kind == StudioPort.input }
    s.inputs.ports = []
    let m = InputsModel(s)
    XCTAssertFalse(m.hasInputPorts)
    XCTAssertEqual(m.lines, [PanelLine(text: "No module in the setup has inputs.", tone: .secondary)])
    XCTAssertFalse(m.turnOn)
    XCTAssertFalse(m.retry)
    s.inputs.notice = "Microphone access is denied"
    s.inputs.enabled = true
    s.inputs.on = false
    s.inputs.error = "no input is mapped"
    XCTAssertEqual(InputsModel(s).lines.map(\.text), ["No module in the setup has inputs."], "no refusal or error lines either")
    XCTAssertFalse(InputsModel(s).retry)
  }

  /// Gate F #10: an input's meter and its untrimmed caption follow the port's own volts at full scale (a generic 5 V
  /// input at full scale fills the meter and says 5 V), not the ES-8's 10 V.
  func testInputMetersAndCaptionsUseThePortsVolts() throws {
    var s = try Fixture.snapshot(Fixture.running)
    let name = s.inputs.ports[1].name
    let k = try XCTUnwrap(s.studio.ports.firstIndex { $0.name == name }, "the input is a studio port")
    XCTAssertNil(s.inputs.ports[1].trim)
    s.studio.ports[k].voltsFs = 5
    s.inputs.ports[1].meter.peak = 5
    var m = InputsModel(s)
    XCTAssertEqual(m.rows[1].meter, 1.0, "full scale of a 5 V input")
    XCTAssertEqual(m.rows[1].trim, "not trimmed (5 V per full scale)")
    s.inputs.ports[1].meter.peak = 2.5
    s.studio.ports[k].voltsFs = 8.5
    m = InputsModel(s)
    XCTAssertEqual(m.rows[1].meter, 2.5 / 8.5, accuracy: 1e-12)
    XCTAssertEqual(m.rows[1].trim, "not trimmed (8.5 V per full scale)")
    // A port the studio does not list (or one without volts) keeps the ES-8's 10 V.
    s.studio.ports.remove(at: k)
    m = InputsModel(s)
    XCTAssertEqual(m.rows[1].meter, 0.25)
    XCTAssertEqual(m.rows[1].trim, "not trimmed (10 V per full scale)")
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
    XCTAssertEqual(TrimPanelModel.lines(s.trim, ports: s.studio.ports),
                   [PanelLine(text: "ES-8 out 3 is taken by Drums é (CV 1).", tone: .error)])
    XCTAssertEqual(RouteText.source("es8.in1", Snapshot()), "es8.in1 (not mapped)")
  }

  func testTrimPanelRefusalsInThePlugInsOrder() {
    var s = voice()
    s.inputs.enabled = true
    s.inputs.on = true
    s.config.outputTrims["es8.out2"] = OutputTrim(scale: 0.987, offset: 0)   // out 2 has its DMM trim; out 4 has none
    XCTAssertNil(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"))
    var t = TrimPanelModel(s, inputPort: "es8.in1", referencePort: "es8.out2")
    XCTAssertTrue(t.startEnabled)
    XCTAssertEqual(t.patchLine,
                   "Patch ES-8 out 2 (trimmed with the DMM) into ES-8 in 1 (Clarett 13), loaded exactly as when it was trimmed.")
    XCTAssertEqual(TrimPanelModel(s).reference, "es8.out2", "Task 17b: by default the first DMM-trimmed output")
    XCTAssertEqual(TrimPanelModel(s).input, "es8.in1")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out4"),
                   "ES-8 out 4 has no DMM trim yet. Trim it first on its jack page, under Test level and output trim.")
    t = TrimPanelModel(s, inputPort: "es8.in1", referencePort: "es8.out4")
    XCTAssertFalse(t.startEnabled)
    XCTAssertEqual(t.patchLine, "Patch ES-8 out 4 into ES-8 in 1 (Clarett 13), loaded exactly as when it is trimmed.")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out7"), "ES-8 out 7 carries the ES-5's data",
                   "before the trim")
    XCTAssertEqual(t.references.first { $0.id == "es8.out7" }?.selectable, false, "out 7 while the ES-5 is on")
    XCTAssertEqual(t.references.first { $0.id == "es8.out7" }?.title, "ES-8 out 7 · ±10 V — ES-5 data")
    XCTAssertFalse(t.references.contains { $0.kind == "gate" }, "levels only")
    s.calibration.holder = CalibrationHolder(instanceId: 9, voice: 0, label: "Bass")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "'Bass' is trimming an input")
    s.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "voice 2 of 'Bass' is calibrating")
    s.trim.phase = .measuring
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "an input trim is running")
    s.trim.inputPort = "es8.in1"
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "an input trim is running",
                   "this input's own run")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in2", referencePort: "es8.out2"), "an input trim is running on ES-8 in 1",
                   "another input's run: which one")
    s.trim.inputPort = nil
    s.calibration.voice = 1
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "close the calibration panel first")
    s.useMigratedStudio(channels: [0, 14, 15, 16])
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "the input has no device channel")
    s.inputs.on = false
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "the inputs are off")
    s.inputs.enabled = false
    t = TrimPanelModel(s, inputPort: "es8.in1", referencePort: "es8.out2")
    XCTAssertTrue(t.turnOn)
    s.inputs.asking = true   // the prompt is up: requestInputs is refused, so the button is not offered
    t = TrimPanelModel(s, inputPort: "es8.in1", referencePort: "es8.out2")
    XCTAssertFalse(t.turnOn)
    s.inputs.asking = false
    s.bridge.state = .stopped
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "bridge stopped")
    s.instanceId = 0
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "no instance slot")
  }

  /// Task 17b (Task 17a's trimPortFacts): an AC-coupled input is refused first, and an input past the trimmer's four by
  /// its position in `inputs.ports` (T16-3: the device-local index, never an ES-8 number).
  func testTrimPanelInputsByPort() {
    var s = voice()
    s.inputs.enabled = true
    s.inputs.on = true
    s.config.outputTrims["es8.out2"] = OutputTrim(scale: 0.987, offset: 0)
    // A generic interface's inputs on the instance's device: one AC-coupled, one DC past the first four.
    s.studio.ports += [StudioPort(name: "generic.in1", label: "MOTU in 1", kind: "input", module: "generic", device: "dev1",
                                  channel: 1, voltsFs: 10, available: false, reserved: PortTable.acCoupled),
                       StudioPort(name: "generic.in2", label: "MOTU in 2", kind: "input", module: "generic", device: "dev1",
                                  channel: 2, voltsFs: 10)]
    s.inputs.ports += [InputPortStatus(name: "generic.in1", label: "MOTU in 1", channel: 1),
                       InputPortStatus(name: "generic.in2", label: "MOTU in 2", channel: 2)]
    let m = TrimPanelModel(s)
    XCTAssertEqual(m.inputs.map(\.id), ["es8.in1", "es8.in2", "es8.in3", "es8.in4", "generic.in1", "generic.in2"])
    XCTAssertEqual(m.inputs[4].selectable, false)
    XCTAssertEqual(m.inputs[4].title, "MOTU in 1 — AC-coupled: cannot carry CV")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "generic.in1", referencePort: "es8.out2"),
                   "MOTU in 1 is AC-coupled: it cannot carry CV")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "generic.in2", referencePort: "es8.out2"),
                   "MOTU in 2: the input trim measures inputs 1-4 only")
    var c = EditorCore()
    _ = c.receive(try! JSONEncoder().encode(s))
    XCTAssertTrue(c.startInputTrim(inputPort: "generic.in1", referencePort: "es8.out2", now: Date()).isEmpty)
    XCTAssertEqual(c.startInputTrim(inputPort: "es8.in3", referencePort: "es8.out2", now: Date()),
                   [.send(.startInputTrim(inputPort: "es8.in3", referencePort: "es8.out2"))])
  }

  /// T17a-2 (route_commands.h trimPortFacts' referenceWhy): the reference resolves on the instance's device and carries
  /// a level, whatever trim entry it has; the plug-in's texts.
  func testTrimPanelReferenceMustResolve() {
    var s = voice()
    s.inputs.enabled = true
    s.inputs.on = true
    s.studio.devices.append(StudioDeviceStatus(id: "dev2", uid: "M-UID", name: "MOTU", status: "offline"))
    s.studio.ports += [StudioPort(name: "generic.out1", label: "MOTU out 1", kind: "level", module: "generic", device: "dev2",
                                  channel: 1, voltsFs: 10, available: true)]
    for name in ["generic.out1", "es9.out1", "es5.gate1", "es8.out2"] { s.config.outputTrims[name] = OutputTrim(scale: 1.01, offset: 0) }
    let device = s.studio.devices.first { $0.id == s.instanceDevice }?.name ?? ""
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "generic.out1"),
                   "MOTU out 1: on MOTU; this instance plays on \(device)")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es9.out1"), "es9.out1: not in this setup")
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es5.gate1"), "ES-5 gate 1 cannot carry a level")
    if let i = s.studio.ports.firstIndex(where: { $0.name == "es8.out2" }) { s.studio.ports[i].available = false }
    XCTAssertEqual(TrimPanelModel.refusal(s, inputPort: "es8.in1", referencePort: "es8.out2"), "ES-8 out 2: not mapped")
  }

  func testTrimPanelProgressResultAndErrors() throws {
    var s = voice()
    s.trim = TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .waiting)
    XCTAssertEqual(TrimPanelModel(s).progress, "Waiting for ES-8 out 2…")
    XCTAssertTrue(TrimPanelModel(s).running)
    s.trim.phase = .measuring
    s.trim.step = 3
    s.trim.volts = 2
    XCTAssertEqual(TrimPanelModel(s).progress, "Step 3 of 7 · +2.00 V")
    let running = try Fixture.snapshot(Fixture.running)
    let r = running.trim
    XCTAssertEqual(TrimPanelModel.lines(r, ports: running.studio.ports).map(\.text), [
      "ES-8 in 1 trimmed: 10.420 V per full scale, offset \u{2212}12.0 mV (saved).",
      "Checks: \u{2212}3 V off by +0.8 mV, +3 V off by \u{2212}1.1 mV.",
    ])
    let f = try Fixture.snapshot(Fixture.routes).trim
    XCTAssertEqual(TrimPanelModel.lines(f), [PanelLine(text: "The check at +3.00 V was off by +7.2 mV (more than 5 mV): nothing stored.",
                                                       tone: .error)])
    func text(_ code: String, detail: String? = nil, at: Double = 0) -> String {
      TrimPanelModel.error(TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .aborted, error: code,
                                         errorDetail: detail, atVolts: at),
                           input: "ES-8 in 1", reference: "ES-8 out 2", ports: s.studio.ports)
    }
    XCTAssertEqual(text("clipping", at: 4), "Refused at +4.00 V: the input clipped (is a gain before it, or the wrong output patched?).")
    XCTAssertEqual(text("noSignal"), "No signal: is ES-8 out 2 patched into ES-8 in 1?")
    XCTAssertEqual(text("referenceLost", detail: "taken by Lead (cv1)"), "ES-8 out 2 is taken by Lead (CV 1).")
    XCTAssertEqual(text("referenceLost"), "ES-8 out 2 could not be held for the run.")
    XCTAssertEqual(text("saveFailed", detail: "could not save config.json"),
                   "Measured, but not saved: could not save config.json; it applies until Live quits.")
    // Gate F #4: the file system refused the save: nothing was stored or applied.
    XCTAssertEqual(text("saveFailed", detail: "could not save config.json: nothing changed"),
                   "Measured, but not saved: could not save config.json: nothing changed.")
    XCTAssertEqual(text("cancelled"), "Cancelled; nothing stored.")
    for code in ["unstable", "inputLost", "sinkFailed", "deviceRestarted", "bridgeStopped", "suspended", "renderedOffline",
                 "timelineLost", "stateLoaded", "roleChanged", "voicesChanged", "portLost"] {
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
