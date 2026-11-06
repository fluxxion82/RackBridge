import XCTest
@testable import RackBridgeUICore

/// M5: the Modulators section's model (UI/Core/ModulatorModels.swift) and EditorCore's setModulator against the
/// plug-in's rules (route_commands.h setModulator, modulators.h).
final class ModulatorModelsTests: XCTestCase {
  private let now = Date(timeIntervalSinceReferenceDate: 7_000)

  private func snapshot(_ role: String = "voice") -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.role = role
    s.bridge.state = .running
    return s
  }

  private func core(_ edit: (inout Snapshot) -> Void) -> EditorCore {
    var s = snapshot()
    edit(&s)
    var c = EditorCore()
    _ = c.receive(try! JSONEncoder().encode(s), now: now)
    return c
  }

  private func sent(_ e: [EditorCore.Effect]) -> EditorCommand? {
    if case .send(let c)? = e.first { return c }
    return nil
  }

  func testTheFourRowsOfThePlugInsModulatorsSnapshot() throws {
    let m = ModulatorsSection(try Fixture.snapshot(Fixture.modulators))
    XCTAssertEqual(m.lfos.map(\.title), ["LFO 1", "LFO 2"])
    XCTAssertEqual(m.envs.map(\.title), ["Env 1", "Env 2"])
    XCTAssertTrue(m.editable)
    let l1 = m.lfos[0], l2 = m.lfos[1]
    XCTAssertFalse(l1.rateEnabled, "synced: the rate is greyed")
    XCTAssertTrue(l1.divisionEnabled)
    XCTAssertFalse(l1.resetOnTransportEnabled, "synced: the song position sets the phase (part 1 decision 5)")
    XCTAssertFalse(l1.resetOnNoteEnabled)
    XCTAssertTrue(l1.resetOnNoteShown, "a Voice has gates")
    XCTAssertFalse(l1.widthEnabled, "a triangle has no width")
    XCTAssertTrue(l2.rateEnabled)
    XCTAssertFalse(l2.divisionEnabled)
    XCTAssertTrue(l2.resetOnNoteEnabled)
    // The bars: LFO 1 bipolar at -2.5 V sits at a quarter, LFO 2 unipolar at 7.25 V; Env 1 at 6 V, Env 2 at 9.25 V.
    XCTAssertEqual(l1.bar, ModulatorValueBar(volts: -2.5, low: -5, high: 5))
    XCTAssertEqual(l1.bar.fraction, 0.25)
    XCTAssertEqual(l1.bar.zero, 0.5)
    XCTAssertEqual(l1.bar.text, "-2.50 V")
    XCTAssertEqual(l2.bar.fraction, 0.725)
    XCTAssertEqual(l2.bar.zero, 0)
    let e1 = m.envs[0], e2 = m.envs[1]
    XCTAssertEqual(e1.bar.fraction, 0.6)
    XCTAssertEqual(e2.bar.text, "+9.25 V")
    XCTAssertTrue(e1.sustainEnabled, "a Gate envelope holds")
    XCTAssertTrue(e1.releaseEnabled)
    XCTAssertEqual(e1.extra, .none)
    XCTAssertEqual(e2.extra, .input)
    XCTAssertEqual(e1.triggers.map(\.choice.id), ["loop", "gate", "input", "grid"])
    XCTAssertEqual(e1.triggers.map(\.enabled), [true, true, true, true])
    XCTAssertNil(e1.note)
  }

  /// M6 (design §7, §9, review A2, C2): the collapsed line's summary, where each generator goes, the role's title, the
  /// section's rule, the Trigger button and the role's default ticks.
  func testTheCollapsedLinesAndTheSectionsRule() throws {
    let m = ModulatorsSection(try Fixture.snapshot(Fixture.modulators))
    XCTAssertEqual(m.title, "Voice modulators")
    XCTAssertTrue(m.routed)
    XCTAssertEqual(m.lfos.map(\.summary), ["Triangle 1/8.", "Smooth random 0.25 Hz"])
    XCTAssertEqual(m.envs.map(\.summary), ["Gate · A 2.00 ms · D 450 ms · S 60 % · R 1.20 s",
                                           "Input 2 · A 0.50 ms · D 30.0 s · S 70 % · R 300 ms"])
    XCTAssertEqual(m.lfos.map(\.routedTo), ["→ Fine · all voices +1", "→ Pitch · all voices"])
    XCTAssertEqual(m.envs.map(\.routedTo), ["→ Aux · all voices +1", "→ Aux · voice 2"])
    XCTAssertEqual(m.envs.map(\.triggerButton), [true, true], "Gate in a Voice, Input")
    XCTAssertEqual(m.lfos[0].volts, -2.5)
    XCTAssertEqual(m.envs[0].defaults.trigger, "gate", "a Voice's Env 1 defaults to Gate")
    XCTAssertEqual(m.lfos[1].defaults.rateHz, 0.25)
    XCTAssertEqual(m.envs[0].sustainHelp, "60 % of the peak (6.0 V).")
    XCTAssertEqual(ModulatorChoices.polarities.map(\.title), ["Bipolar ±5 V", "Unipolar 0–10 V"])
    var s = snapshot("cv")
    s.instance.cv.mod.env[0].trigger = "grid"
    s.instance.cv.mod.env[0].division = "1/16"
    s.instance.cv.mod.env[0].divisionKind = "triplet"
    s.instance.cv.mod.env[1].trigger = "gate"   // hand-edited: no button outside a Voice
    var c = ModulatorsSection(s)
    XCTAssertEqual(c.title, "CV modulators")
    XCTAssertFalse(c.routed, "no route reads a modulator: the section starts collapsed")
    XCTAssertEqual(c.lfos.map(\.routedTo), ["not routed", "not routed"])
    XCTAssertEqual(c.envs[0].summary, "Grid 1/16T · A 10.0 ms · D 300 ms")
    XCTAssertEqual(c.envs.map(\.triggerButton), [false, false])
    XCTAssertEqual(c.envs[0].defaults.attackMs, 200, "elsewhere Env 1 loops at 200 / 800 ms")
    s.instance.cv.routes = [RouteSettings(id: 2, source: "lfo2", dest: "cvLevel", index: 3, on: false),
                            RouteSettings(id: 5, source: "es8.in1", dest: "cvLevel", index: 1)]
    c = ModulatorsSection(s)
    XCTAssertTrue(c.routed, "a route that is off still reads it")
    XCTAssertEqual(c.lfos[1].routedTo, "→ CV 3 level (off)")
    XCTAssertEqual(ModulatorsSection(s, page: "mixer").title, "Mixer modulators")
  }

  func testGreyedFieldsPerModeAndTrigger() {
    var s = snapshot("cv")
    s.instance.cv.mod.lfo[0].shape = "square"
    s.instance.cv.mod.env[0].trigger = "loop"
    s.instance.cv.mod.env[1].trigger = "grid"
    var m = ModulatorsSection(s)
    XCTAssertTrue(m.lfos[0].widthEnabled)
    XCTAssertTrue(m.lfos[0].rateEnabled)
    XCTAssertTrue(m.lfos[0].resetOnTransportEnabled)
    XCTAssertFalse(m.lfos[0].resetOnNoteShown, "no gates outside a Voice")
    XCTAssertFalse(m.envs[0].sustainEnabled, "Loop decays to 0 V")
    XCTAssertFalse(m.envs[0].releaseEnabled)
    XCTAssertEqual(m.envs[0].extra, .loop)
    XCTAssertEqual(m.envs[1].extra, .grid)
    XCTAssertFalse(m.envs[1].sustainEnabled)
    XCTAssertEqual(m.envs[0].triggers.map(\.enabled), [true, false, true, true], "Gate is offered in a Voice only")
    XCTAssertNil(m.lfos[0].bar.fraction, "no values: no bar")
    XCTAssertEqual(m.lfos[0].bar.text, "—")
    s.instance.cv.mod.env[1].trigger = "gate"   // a hand-edited state
    m = ModulatorsSection(s)
    XCTAssertEqual(m.envs[1].note, "A Gate envelope reads 0 V outside a Voice: pick another trigger.")
    XCTAssertEqual(m.envs[1].extra, .none)
    s.instanceId = 0
    XCTAssertFalse(ModulatorsSection(s).editable)
    XCTAssertTrue(ModulatorsSection.footerText.contains("4/4"), "the help says bars count four beats")
  }

  func testValueBarsClampAndCentre() {
    XCTAssertEqual(ModulatorValueBar(volts: 7, low: -5, high: 5).fraction, 1)
    XCTAssertEqual(ModulatorValueBar(volts: -12, low: 0, high: 10).fraction, 0)
    XCTAssertNil(ModulatorValueBar(volts: .nan, low: 0, high: 10).fraction)
    XCTAssertEqual(ModulatorValueBar(volts: 5, low: 0, high: 10).text, "+5.00 V")
  }

  /// Codex gate D 4: a field's typed draft commits when its view goes (onDisappear), possibly after a state load has
  /// changed the role or the instance under it. The row's origin (the role and instance it was drawn for) rides with
  /// the edit, and a commit whose origin is no longer the snapshot's is discarded instead of editing the new role's
  /// generator of the same index.
  func testAnEditFromARowOfAnotherRoleOrInstanceIsDiscarded() {
    var c = core { _ in }   // Voice, instance 3
    let voice = ModulatorsSection(c.snapshot!).origin
    XCTAssertEqual(voice, ModulatorOrigin(instanceId: 3, role: "voice"))
    XCTAssertEqual(ModulatorsSection(c.snapshot!).lfos[1].origin, voice)
    XCTAssertEqual(ModulatorsSection(c.snapshot!).envs[0].origin, voice)
    XCTAssertEqual(sent(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), origin: voice, now: now)),
                   .setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3)))
    // A state load switches the role to CV while a Voice LFO's rate draft is open: the draft's commit is stale.
    _ = c.receive(try! JSONEncoder().encode(snapshot("cv")), now: now)
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), origin: voice, now: now).isEmpty)
    XCTAssertTrue(c.setModulator(kind: .env, index: 2, ModulatorFields(attackMs: 40), origin: voice, now: now).isEmpty)
    // The outgoing Voice page drawn once more with the CV snapshot keeps its own role.
    let redrawn = ModulatorsSection(c.snapshot!, page: "voice").lfos[0].origin
    XCTAssertEqual(redrawn, voice)
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), origin: redrawn, now: now).isEmpty)
    let cv = ModulatorsSection(c.snapshot!, page: "cv").origin
    XCTAssertEqual(sent(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), origin: cv, now: now)),
                   .setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3)), "the CV row's own edit goes out")
    // The same role in another instance slot is another instance's generator.
    var other = snapshot("cv")
    other.instanceId = 4
    _ = c.receive(try! JSONEncoder().encode(other), now: now)
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), origin: cv, now: now).isEmpty)
  }

  func testSetModulatorSendsOnlyWhatChanges() {
    var c = core { _ in }
    XCTAssertEqual(sent(c.setModulator(kind: .lfo, index: 1, ModulatorFields(shape: "square", rateHz: 1), now: now)),
                   .setModulator(kind: .lfo, index: 1, ModulatorFields(shape: "square")), "1 Hz is the rate already")
    XCTAssertEqual(sent(c.setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 1000, phase: 400, width: 99), now: now)),
                   .setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 100, phase: 360, width: 95)), "clamped as the plug-in clamps")
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 2, ModulatorFields(phase: -5), now: now).isEmpty, "clamped to 0: the phase it has")
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(phase: 0, width: 50.000001), now: now).isEmpty,
                  "the float the plug-in keeps: no change")
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(shape: "saw"), now: now).isEmpty, "an unknown name")
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: .nan), now: now).isEmpty, "non-finite")
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 3, ModulatorFields(shape: "square"), now: now).isEmpty, "index 1-2")
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(trigger: "grid"), now: now).isEmpty,
                  "an envelope field is no LFO's")
    XCTAssertEqual(sent(c.setModulator(kind: .env, index: 2, ModulatorFields(trigger: "gate", attackMs: 0, sustain: 70,
                                                                              input: 2), now: now)),
                   .setModulator(kind: .env, index: 2, ModulatorFields(trigger: "gate", attackMs: 0.5, input: 2)))
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(input: 5), now: now).isEmpty)
    XCTAssertEqual(sent(c.setModulator(kind: .env, index: 1, ModulatorFields(division: "1/16", divisionKind: "triplet",
                                                                              resetOnTransport: true), now: now)),
                   .setModulator(kind: .env, index: 1, ModulatorFields(division: "1/16", divisionKind: "triplet",
                                                                       resetOnTransport: true)))
    c = core { s in s.instance.role = "mixer" }
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(trigger: "gate"), now: now).isEmpty,
                  "the Gate trigger needs a Voice")
    XCTAssertEqual(sent(c.setModulator(kind: .env, index: 1, ModulatorFields(trigger: "input", thresholdV: 20), now: now)),
                   .setModulator(kind: .env, index: 1, ModulatorFields(trigger: "input", thresholdV: 10)))
    c = core { s in s.instance.role = "clock" }
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(shape: "square"), now: now).isEmpty)
    c = core { s in s.instanceId = 0 }
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(shape: "square"), now: now).isEmpty)
  }

  func testRoutesFromGeneratorsAndOntoTheAuxOutput() {
    var c = core { s in
      s.instance.voice.voices = 2
      s.instance.voice.routes = [RouteSettings(id: 4, source: "lfo1", dest: "pitch", index: 0, mode: "calibrated",
                                               quantize: false, on: true, amount: 0.02, offset: 0, slewMs: 0)]
    }
    XCTAssertEqual(sent(c.addRoute(RouteFields(source: 7, dest: "aux", index: 2), now: now)),
                   .addRoute(RouteFields(source: 7, dest: "aux", index: 2)))
    XCTAssertTrue(c.addRoute(RouteFields(source: 7, dest: "aux", index: 3), now: now).isEmpty, "voice 3 is not active")
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(source: 5), now: now).isEmpty, "LFO 1 already")
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(source: 1), now: now)), .editRoute(id: 4, RouteFields(source: 1)))
    // Vibrato (design §3): amounts of 0.01-0.05 go out as typed and compare at the float the plug-in keeps.
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(amount: 0.015), now: now)), .editRoute(id: 4, RouteFields(amount: 0.015)))
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(amount: 0.02), now: now).isEmpty)
    XCTAssertEqual(sent(c.setPort(Signal.aux(1), "es8.out5", now: now)), .setPort("aux1", "es8.out5"))
    c = core { s in
      s.instance.role = "cv"
      s.instance.cv.mod.env[1].trigger = "gate"   // hand-edited
      s.instance.cv.routes = [RouteSettings(id: 2, source: "lfo1", dest: "cvLevel", index: 1)]
    }
    XCTAssertTrue(c.addRoute(RouteFields(source: 8, dest: "cvLevel", index: 1), now: now).isEmpty,
                  "a Gate envelope outside a Voice (route_commands.h admit)")
    XCTAssertTrue(c.editRoute(id: 2, RouteFields(source: 8), now: now).isEmpty)
    XCTAssertEqual(sent(c.addRoute(RouteFields(source: 7, dest: "cvLevel", index: 1), now: now)),
                   .addRoute(RouteFields(source: 7, dest: "cvLevel", index: 1)))
  }
}
