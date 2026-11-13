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
    s.useMigratedStudio()   // Task 17b: route sources and envelope inputs by the device's input ports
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
    XCTAssertFalse(l1.free, "synced: the division menu in the rate knob's place")
    XCTAssertFalse(l1.resetOnPlayEnabled, "synced: the song position sets the phase (part 1 decision 5)")
    XCTAssertFalse(l1.resetOnNoteEnabled)
    XCTAssertTrue(l1.resetOnNoteShown, "a Voice has gates")
    XCTAssertFalse(l1.widthShown, "a triangle has no width")
    XCTAssertTrue(l2.free)
    XCTAssertTrue(l2.resetOnNoteEnabled)
    // M6: the values ride with the rows for the panels (M5's bars are gone, review B2).
    XCTAssertEqual(l2.volts, 7.25)
    let e1 = m.envs[0], e2 = m.envs[1]
    XCTAssertEqual(e1.volts, 6)
    XCTAssertEqual(e2.volts, 9.25)
    XCTAssertTrue(e1.held, "a Gate envelope holds")
    XCTAssertEqual(e1.extra, .gate, "a Gate envelope's line: the Trigger button")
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
    XCTAssertEqual(m.collapsedLine, "LFO 1, LFO 2, Env 1, Env 2 · 4 routed")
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
    XCTAssertEqual(ModulatorChoices.polarities.map { ModulatorChoices.polarityLabels[$0.id] }, ["±5 V", "0–10 V"],
                   "fix E: the menu's label is the range alone, for every polarity")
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
    XCTAssertTrue(m.lfos[0].widthShown)
    XCTAssertTrue(m.lfos[0].free)
    XCTAssertTrue(m.lfos[0].resetOnPlayEnabled)
    XCTAssertFalse(m.lfos[0].resetOnNoteShown, "no gates outside a Voice")
    XCTAssertFalse(m.envs[0].held, "Loop falls to 0 V: no sustain, no release")
    XCTAssertEqual(m.envs[0].extra, .loop)
    XCTAssertEqual(m.envs[1].extra, .grid)
    XCTAssertFalse(m.envs[1].held)
    XCTAssertEqual(m.envs[0].triggers.map(\.enabled), [true, false, true, true], "Gate is offered in a Voice only")
    XCTAssertNil(m.lfos[0].volts, "no values")
    XCTAssertEqual(m.collapsedLine, "LFO 1, LFO 2, Env 1, Env 2 · none routed")
    s.instance.cv.mod.env[1].trigger = "gate"   // a hand-edited state
    m = ModulatorsSection(s)
    XCTAssertEqual(m.envs[1].note, "A Gate envelope reads 0 V outside a Voice: pick another trigger.")
    XCTAssertEqual(m.envs[1].extra, .none)
    s.instanceId = 0
    XCTAssertFalse(ModulatorsSection(s).editable)
    XCTAssertTrue(ModulatorsSection.footerText.contains("4/4"), "the help says bars count four beats")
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
                                                                              inputPort: "es8.in2"), now: now)),
                   .setModulator(kind: .env, index: 2, ModulatorFields(trigger: "gate", attackMs: 0.5, inputPort: "es8.in2")))
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es8.in5"), now: now).isEmpty, "not a port of the device")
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
    XCTAssertEqual(sent(c.addRoute(RouteFields(source: "env1", dest: "aux", index: 2), now: now)),
                   .addRoute(RouteFields(source: "env1", dest: "aux", index: 2)))
    XCTAssertTrue(c.addRoute(RouteFields(source: "env1", dest: "aux", index: 3), now: now).isEmpty, "voice 3 is not active")
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(source: "lfo1"), now: now).isEmpty, "LFO 1 already")
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(source: "es8.in1"), now: now)), .editRoute(id: 4, RouteFields(source: "es8.in1")))
    // Vibrato (design §3): amounts of 0.01-0.05 go out as typed and compare at the float the plug-in keeps.
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(amount: 0.015), now: now)), .editRoute(id: 4, RouteFields(amount: 0.015)))
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(amount: 0.02), now: now).isEmpty)
    XCTAssertEqual(sent(c.setPort(Signal.aux(1), "es8.out5", now: now)), .setPort("aux1", "es8.out5"))
    c = core { s in
      s.instance.role = "cv"
      s.instance.cv.mod.env[1].trigger = "gate"   // hand-edited
      s.instance.cv.routes = [RouteSettings(id: 2, source: "lfo1", dest: "cvLevel", index: 1)]
    }
    XCTAssertTrue(c.addRoute(RouteFields(source: "env2", dest: "cvLevel", index: 1), now: now).isEmpty,
                  "a Gate envelope outside a Voice (route_commands.h admit)")
    XCTAssertTrue(c.editRoute(id: 2, RouteFields(source: "env2"), now: now).isEmpty)
    XCTAssertEqual(sent(c.addRoute(RouteFields(source: "env1", dest: "cvLevel", index: 1), now: now)),
                   .addRoute(RouteFields(source: "env1", dest: "cvLevel", index: 1)))
  }

  /// T17b-5: an Input envelope's menu model: the instance device's inputs in table order, an unmapped or AC-coupled one
  /// greyed (its reason in the title), the current input appended disabled with the studio's reason when the menu lacks
  /// it, `inputUnresolved` set only then.
  func testTheEnvelopesInputMenu() {
    var s = snapshot("cv")
    s.useMigratedStudio(channels: [13, 14, 15, 0])   // es8.in4 not mapped
    s.instance.cv.mod.env[0].trigger = "input"
    s.instance.cv.mod.env[0].inputPort = "es8.in2"
    var row = ModulatorsSection(s).envs[0]
    XCTAssertEqual(row.inputs.map(\.choice.id), ["es8.in1", "es8.in2", "es8.in3", "es8.in4"])
    XCTAssertEqual(row.inputs.map(\.enabled), [true, true, true, false])
    XCTAssertEqual(row.inputs[3].choice.title, "ES-8 in 4 — not mapped")
    XCTAssertNil(row.inputUnresolved)
    s.instance.cv.mod.env[0].inputPort = "es9.in3"
    s.studio.unresolved["es9.in3"] = "not in this studio"
    row = ModulatorsSection(s).envs[0]
    XCTAssertEqual(row.inputs.count, 5)
    XCTAssertEqual(row.inputs.last?.choice.id, "es9.in3")
    XCTAssertEqual(row.inputs.last?.choice.title, "es9.in3 — not in this studio")
    XCTAssertEqual(row.inputs.last?.enabled, false)
    XCTAssertEqual(row.inputUnresolved, "not in this studio")
    // A name the menu lacks that the studio does not call unresolved (an input of another device of the snapshot).
    s.studio.unresolved = [:]
    row = ModulatorsSection(s).envs[0]
    XCTAssertEqual(row.inputs.last?.choice.title, "es9.in3 — unknown port")
    XCTAssertNil(row.inputUnresolved)
  }

  /// T17b-5: a route whose source the studio cannot resolve is marked (red in the row) with its reason as the note.
  func testARouteRowsUnresolvedSource() {
    var s = snapshot("cv")
    s.instance.cv.routes = [RouteSettings(id: 1, source: "es9.in3", dest: "cvLevel", index: 1, on: true, amount: 1)]
    var row = RouteRow(s.instance.cv.routes[0], s)
    XCTAssertFalse(row.unresolved)
    s.studio.unresolved["es9.in3"] = "not in this studio"
    row = RouteRow(s.instance.cv.routes[0], s)
    XCTAssertTrue(row.unresolved)
    XCTAssertEqual(row.note, "es9.in3: not in this studio")
    XCTAssertFalse(RouteRow(RouteSettings(id: 2, source: "es8.in1", dest: "cvLevel", index: 1, on: true, amount: 1), s).unresolved)
    // T17b-2: the row's menu names the studio's reason for a current source it lacks.
    XCTAssertEqual(ModSection.rowSources([], current: "es9.in3", s).map(\.choice.title), ["es9.in3 — not in this studio"])
  }
}
