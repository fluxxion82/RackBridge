import XCTest
@testable import RackBridgeUICore

/// M6 Phase C: the modulator rows' pure parts (UI/Core/ModulatorPanels.swift): the roles' defaults, Live's division
/// notation, the shape panels' drawings and dots, the motion between snapshots, the disclosure, and the Trigger button's
/// rules in EditorCore.
final class ModulatorPanelsTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 9_000)

  func testTheRolesDefaultsMirrorThePlugIns() {
    let voice = ModulatorDefaults.settings(role: "voice")
    XCTAssertEqual(voice.lfo[0], LfoSettings(), "LFO 1: sine 1 Hz")
    XCTAssertEqual(voice.lfo[1].shape, "triangle")
    XCTAssertEqual(voice.lfo[1].rateHz, 0.25)
    XCTAssertEqual(voice.env[0].trigger, "gate")
    XCTAssertEqual([voice.env[0].attackMs, voice.env[0].decayMs, voice.env[0].sustain, voice.env[0].releaseMs], [10, 300, 70, 300])
    XCTAssertEqual([voice.env[1].trigger], ["loop"])
    XCTAssertEqual([voice.env[1].attackMs, voice.env[1].decayMs], [200, 800])
    for role in ["cv", "mixer"] {
      let m = ModulatorDefaults.settings(role: role)
      XCTAssertEqual(m.lfo[1].shape, "triangle")
      XCTAssertEqual([m.env[0].trigger, m.env[1].trigger], ["loop", "loop"])
      XCTAssertEqual([m.env[0].attackMs, m.env[0].decayMs, m.env[1].attackMs, m.env[1].decayMs], [200, 800, 500, 2000])
    }
    XCTAssertEqual(ModulatorDefaults.settings(role: "clock"), ModulatorSettings())
  }

  func testOneDivisionMenuInLivesNotation() {
    XCTAssertEqual(DivisionChoice.all.count, 27)
    XCTAssertEqual(DivisionChoice.all.first?.title, "8 bars")
    XCTAssertEqual(DivisionChoice.all.map(\.title).filter { $0.hasPrefix("1/8") }, ["1/8", "1/8.", "1/8T"])
    XCTAssertEqual(DivisionChoice.title(division: "1/16", kind: "triplet"), "1/16T")
    XCTAssertEqual(DivisionChoice.title(division: "1bar", kind: "dotted"), "1 bar.")
    XCTAssertEqual(DivisionChoice.title(division: "2bars", kind: "triplet"), "2 bars T")
    XCTAssertEqual(DivisionChoice.title(division: "1/7", kind: "swing"), "1/7 swing", "shown as sent")
    XCTAssertEqual(DivisionChoice(division: "1/8", kind: "dotted").id, "1/8|dotted")
  }

  func testTheEnvelopesDrawingAndDot() {
    var e = EnvSettings()   // Loop by the settings' defaults; made a Gate envelope at 10 / 300 / 70 % / 300 ms
    e.trigger = "gate"
    let g = EnvShape(e)
    let total = log10(11.0) + log10(301.0) + EnvShape.sustainWidth + log10(301.0)
    XCTAssertEqual(g.attack.upperBound, log10(11.0) / total, accuracy: 1e-9)
    XCTAssertEqual(g.release?.upperBound, 1)
    XCTAssertEqual(g.end, 0.7, accuracy: 1e-12, "curve 0: the sustain position is the level")
    let p = g.points(perStage: 4)
    XCTAssertEqual(p.count, 20)
    XCTAssertEqual(p.first, ShapePoint(x: 0, y: 0))
    XCTAssertEqual(p[4].y, 1, "the attack's top")
    XCTAssertEqual(p[9].y, 0.7, accuracy: 1e-12, "the decay ends at the sustain level")
    XCTAssertEqual(p.last!.y, 0, accuracy: 1e-12)
    XCTAssertEqual(g.dot(stage: "attack", u: 0.5), ShapePoint(x: g.attack.upperBound / 2, y: 0.5))
    XCTAssertEqual(g.dot(stage: "decay", u: 0.85).x, (g.decay.lowerBound + g.decay.upperBound) / 2, accuracy: 1e-9)
    XCTAssertEqual(g.dot(stage: "sustain", u: 0.7).x, (g.sustain!.lowerBound + g.sustain!.upperBound) / 2, accuracy: 1e-9)
    XCTAssertEqual(g.dot(stage: "release", u: 0.35).x, (g.release!.lowerBound + 1) / 2, accuracy: 1e-9)
    XCTAssertEqual(g.dot(stage: "idle", u: 0), ShapePoint(x: 1, y: 0))
    // Loop: attack and decay to 0 V, no sustain; 0.5 ms and 30 s both drawn.
    e.trigger = "loop"
    e.attackMs = 0.5
    e.decayMs = 30_000
    let l = EnvShape(e)
    XCTAssertNil(l.sustain)
    XCTAssertEqual(l.end, 0)
    XCTAssertGreaterThan(l.attack.upperBound, 0.03, "the shortest attack still shows")
    XCTAssertEqual(l.points(perStage: 4).last, ShapePoint(x: 1, y: 0))
    XCTAssertEqual(l.dot(stage: "decay", u: 0.25).x, l.decay.lowerBound + 0.75 * (1 - l.decay.lowerBound), accuracy: 1e-9)
    // The curve as the plug-in applies it (modulators.cpp envCurve), and its inverse.
    XCTAssertEqual(EnvShape.level(0.5, curve: 1), expm1(2.5) / expm1(5), accuracy: 1e-12)
    XCTAssertEqual(EnvShape.position(EnvShape.level(0.3, curve: -0.6), curve: -0.6), 0.3, accuracy: 1e-9)
    e.trigger = "input"
    e.sustain = 50
    e.curve = 1
    XCTAssertEqual(EnvShape.level(EnvShape(e).end, curve: 1), 0.5, accuracy: 1e-9, "sustain 50 %: 5 V whatever the curve")
  }

  func testTheLfosDrawingAndCursor() {
    var l = LfoSettings()
    l.phase = 90
    let sine = LfoWave.points(l, n: 4)!
    XCTAssertEqual(sine.count, 5)
    XCTAssertEqual(sine[0].y, 1, accuracy: 1e-12, "a reset starts at the offset: a sine from its top")
    XCTAssertEqual(LfoWave.cursor(l, phase: 0.25)!.x, 0, accuracy: 1e-12)
    XCTAssertEqual(LfoWave.cursor(l, phase: 0.0)!.x, 0.75, accuracy: 1e-12)
    l.shape = "square"
    l.width = 25
    XCTAssertEqual(LfoWave.value(shape: "square", phase: 0.2, width: 25), 1)
    XCTAssertEqual(LfoWave.value(shape: "square", phase: 0.3, width: 25), -1)
    XCTAssertEqual(LfoWave.value(shape: "triangle", phase: 0.25, width: 50), 1)
    XCTAssertEqual(LfoWave.value(shape: "sawDown", phase: 0, width: 50), 1)
    l.shape = "random"
    XCTAssertNil(LfoWave.points(l))
    XCTAssertNil(LfoWave.cursor(l, phase: 0.5))
    l.phase = 360
    XCTAssertEqual(LfoWave.offset(l), 0, "360° reads as 0")
    XCTAssertEqual(LfoWave.spanFraction(volts: -2.5, polarity: "bipolar"), 0.25)
    XCTAssertEqual(LfoWave.spanFraction(volts: 7.25, polarity: "unipolar"), 0.725)
    XCTAssertEqual(LfoWave.spanFraction(volts: 12, polarity: "unipolar"), 1)
  }

  private func mod(_ phases: [Double], stages: [String] = ["attack", "release"], values: [Double] = [0, 0, 0, 0]) -> ModStatus {
    var m = ModStatus()
    m.values = values
    m.phases = phases
    m.stages = stages
    return m
  }

  func testThePositionsMoveOnBetweenSnapshots() {
    var m = ModulatorMotion()
    var free = LfoSettings()
    free.rateHz = 1
    var synced = LfoSettings()
    synced.rateMode = "sync"
    XCTAssertNil(m.lfoPhase(1, free, now: t0), "nothing before a snapshot with values")
    m.observe(mod([0.1, 0.5, 0.2, 0.8], values: [1, 2, 3, 4]), now: t0)
    XCTAssertEqual(m.lfoPhase(1, free, now: t0.addingTimeInterval(0.1))!, 0.2, accuracy: 1e-9, "free: on at its rate")
    XCTAssertEqual(m.lfoPhase(1, free, now: t0.addingTimeInterval(10))!, 0.6, accuracy: 1e-9, "never past the horizon")
    XCTAssertEqual(m.lfoPhase(2, synced, now: t0.addingTimeInterval(0.1))!, 0.5, accuracy: 1e-9, "synced: one snapshot, no speed")
    m.observe(mod([0.35, 0.9, 0.2, 0.8], values: [5, 6, 3, 4]), now: t0.addingTimeInterval(0.25))
    XCTAssertEqual(m.lfoPhase(2, synced, now: t0.addingTimeInterval(0.35))!, 0.9 + 0.4 / 0.25 * 0.1 - 1, accuracy: 1e-9,
                   "synced: the speed of the last two snapshots, wrapped")
    XCTAssertEqual(m.tracks[0], [1, 5])
    m.observe(mod([0.35, 0.9, 0.2, 0.8], values: [5, 6, 3, 4]), now: t0.addingTimeInterval(0.5))
    XCTAssertEqual(m.tracks[0], [1, 5], "a repeated position adds nothing")
    XCTAssertEqual(m.lfo[0]?.at, t0.addingTimeInterval(0.25), "and keeps its time")
    // Envelopes: Env 1 in its attack at u 0.2 (A 10 ms), Env 2 releasing from u 0.8 (R 300 ms, sustain 70 %).
    var gate = EnvSettings()
    gate.trigger = "gate"
    // (The second snapshot repeated their positions: they keep t0.)
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.005))!.u, 0.7, accuracy: 1e-9)
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.4))!.u, 1, "stopped at the attack's end")
    XCTAssertEqual(m.envPosition(2, gate, now: t0.addingTimeInterval(0.15))!.u, 0.8 - 0.15 * 0.8 / 0.3, accuracy: 1e-9)
    XCTAssertEqual(m.envPosition(2, gate, now: t0.addingTimeInterval(0.4))!.u, 0, "stopped at 0")
    XCTAssertEqual(m.envPosition(2, gate, now: t0.addingTimeInterval(0.4))!.stage, "release")
    m.observe(mod([0.35, 0.9, 0.85, 0.7], stages: ["decay", "sustain"]), now: t0)
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.045))!.u, 0.85 - 0.045 * 0.3 / 0.3, accuracy: 1e-9,
                   "decay: from 1 to the sustain level in the decay time")
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.4))!.u, 0.7, accuracy: 1e-12, "held at the sustain level")
    XCTAssertEqual(m.envPosition(2, gate, now: t0.addingTimeInterval(0.4))!.u, 0.7, "sustain holds")
    m.observe(ModStatus(), now: t0)
    XCTAssertEqual(m, ModulatorMotion(), "no values: forgotten")
  }

  /// Codex plan round 1 #6: a synced LFO faster than the snapshots (1/16 at 120 BPM: 8 Hz, two cycles between two 4 Hz
  /// snapshots) moves at the rate the snapshot gives, and the same phase from another cycle is a fresh sample.
  func testAFastSyncedLfoMovesAtThePublishedRate() {
    var m = ModulatorMotion()
    var synced = LfoSettings()
    synced.rateMode = "sync"
    var s = mod([0.3, 0.3, 0, 0], values: [1, 2, 0, 0])
    s.rates = [8, 8]
    m.observe(s, now: t0)
    XCTAssertEqual(m.lfoPhase(2, synced, now: t0.addingTimeInterval(0.05))!, 0.7, accuracy: 1e-9, "8 Hz from the first snapshot")
    s.values = [3, 4, 0, 0]   // the same phase two cycles later, another random value
    m.observe(s, now: t0.addingTimeInterval(0.25))
    XCTAssertEqual(m.lfo[1]?.at, t0.addingTimeInterval(0.25), "a fresh sample")
    XCTAssertEqual(m.tracks[1], [2, 4], "Random's history gets the new cycle's value")
    XCTAssertEqual(m.lfoPhase(2, synced, now: t0.addingTimeInterval(0.3))!, 0.7, accuracy: 1e-9, "0.4 cycles in 50 ms")
    m.observe(s, now: t0.addingTimeInterval(0.26))   // the same publication a moment later (a command's snapshot)
    XCTAssertEqual(m.lfo[1]?.at, t0.addingTimeInterval(0.25), "not a new sample: under half a cycle passed")
    XCTAssertEqual(m.tracks[1], [2, 4])
    s.rates = [0, 0]
    m.observe(s, now: t0.addingTimeInterval(1))
    XCTAssertEqual(m.lfoPhase(2, synced, now: t0.addingTimeInterval(1.1))!, 0.3, accuracy: 1e-9, "rate 0: it stands")
  }

  /// Codex plan round 2 #5: a stalled io thread: the editor keeps getting the same publication (the same `seq`). Elapsed
  /// time does not make it fresh, so the cursor stops at the horizon; a new publication with the same phase is fresh.
  func testTheSamePublicationAgainIsNotANewSample() {
    var m = ModulatorMotion()
    var synced = LfoSettings()
    synced.rateMode = "sync"
    var s = mod([0.3, 0.3, 0, 0], values: [1, 2, 0, 0])
    s.rates = [6, 6]
    s.seq = 100
    m.observe(s, now: t0)
    for k in 1...4 { m.observe(s, now: t0.addingTimeInterval(0.25 * Double(k))) }   // a second of the same frame
    XCTAssertEqual(m.lfo[1]?.at, t0, "the same publication keeps its time")
    XCTAssertEqual(m.tracks[1], [2])
    XCTAssertEqual(m.lfoPhase(2, synced, now: t0.addingTimeInterval(1.2))!, 0.3, accuracy: 1e-9,
                   "stopped at the horizon (0.5 s at 6 Hz: three whole cycles), not moving on and on")
    s.seq = 164
    m.observe(s, now: t0.addingTimeInterval(1.25))
    XCTAssertEqual(m.lfo[1]?.at, t0.addingTimeInterval(1.25), "a new publication, the same phase: fresh")
    XCTAssertEqual(m.tracks[1], [2, 2])
  }

  /// Codex gate 3 #2: a looping or retriggered envelope can publish the same stage and position on successive
  /// publications. A new publication (`mod.seq`) is a fresh sample even where its position repeats; the same publication
  /// again keeps its time.
  func testAnEnvelopesNewPublicationIsFreshWhereItsPositionRepeats() {
    var m = ModulatorMotion()
    var loop = EnvSettings()
    loop.trigger = "loop"
    loop.attackMs = 1000
    var s = mod([0, 0, 0.2, 0], stages: ["attack", "idle"])
    s.seq = 10
    m.observe(s, now: t0)
    s.seq = 11
    m.observe(s, now: t0.addingTimeInterval(0.25))
    XCTAssertEqual(m.env[0]?.at, t0.addingTimeInterval(0.25), "a new publication, the same position: fresh")
    XCTAssertEqual(m.envPosition(1, loop, now: t0.addingTimeInterval(0.3))!.u, 0.25, accuracy: 1e-9,
                   "on from the new sample, not held at the horizon of the first")
    m.observe(s, now: t0.addingTimeInterval(0.5))
    XCTAssertEqual(m.env[0]?.at, t0.addingTimeInterval(0.25), "the same publication again keeps its time")
    s.seq = nil
    m.observe(s, now: t0.addingTimeInterval(0.75))
    XCTAssertEqual(m.env[0]?.at, t0.addingTimeInterval(0.25), "no publication id: a repeated position keeps its time")
  }

  /// Codex gate 3 #3: a held Gate envelope at 70 % whose sustain is raised to 100 %: the engine enters Decay and rises from
  /// where it is to the new level in the decay time (modulators.cpp: `settleStep = (end - u) / decayFrames`). The panel
  /// moves it up at that rate from the first sample, then at the slope two samples measure, and stops at the level.
  func testDecaySettlesUpwardsToARaisedSustain() {
    var m = ModulatorMotion()
    var gate = EnvSettings()
    gate.trigger = "gate"
    gate.sustain = 100
    gate.decayMs = 300
    XCTAssertEqual(EnvShape(gate).end, 1, accuracy: 1e-12)
    var s = mod([0, 0, 0.6, 0], stages: ["decay", "idle"])
    s.seq = 1
    m.observe(s, now: t0)
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.1))!.u, 0.6 + 0.4 / 0.3 * 0.1, accuracy: 1e-9,
                   "up from 0.6 to 1 in the decay time")
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.4))!.u, 1, accuracy: 1e-12, "stopped at the level")
    s.seq = 2
    s.phases = [0, 0, 0.7, 0]
    m.observe(s, now: t0.addingTimeInterval(0.25))   // the engine is slower than the first estimate: 0.4 per second
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(0.35))!.u, 0.7 + 0.4 * 0.1, accuracy: 1e-9,
                   "the slope the two samples show")
    // Downwards, the decay's own rate (1 - level) / decay, to a lowered level.
    gate.sustain = 25
    let end = EnvShape(gate).end
    s.seq = 3
    s.phases = [0, 0, 0.9, 0]
    m.observe(s, now: t0.addingTimeInterval(1))
    XCTAssertEqual(m.envPosition(1, gate, now: t0.addingTimeInterval(1.05))!.u, 0.9 - (1 - end) / 0.3 * 0.05, accuracy: 1e-9)
  }

  /// Review 13-14 #1: a panel's dot moves only until its sample's horizon, and not at all where it stands (no sample, a
  /// rate of 0, a held stage): the open panel's timer stops there.
  func testThePanelsMoveOnlyUntilTheHorizon() {
    var m = ModulatorMotion()
    var free = LfoSettings()
    free.rateHz = 1
    var gate = EnvSettings()
    gate.trigger = "gate"
    XCTAssertNil(m.lfoMovesUntil(1, free), "no sample")
    XCTAssertNil(m.envMovesUntil(1, gate))
    var s = mod([0.1, 0.5, 0.2, 0.7], stages: ["attack", "sustain"])
    s.rates = [1, 0]
    s.seq = 1
    m.observe(s, now: t0)
    XCTAssertEqual(m.lfoMovesUntil(1, free), t0.addingTimeInterval(ModulatorMotion.horizon))
    XCTAssertNil(m.lfoMovesUntil(2, free), "a published rate of 0 stands")
    XCTAssertEqual(m.envMovesUntil(1, gate), t0.addingTimeInterval(ModulatorMotion.horizon), "an attack moves")
    XCTAssertNil(m.envMovesUntil(2, gate), "a sustain stands")
    s.stages = ["attack", "idle"]
    s.phases = [0.1, 0.5, 1, 0]
    s.seq = 2
    m.observe(s, now: t0.addingTimeInterval(1))
    XCTAssertNil(m.envMovesUntil(1, gate), "an attack at its end stands (its decay comes with the next sample)")
    XCTAssertNil(m.envMovesUntil(2, gate), "idle stands")
  }

  /// Codex gate 3 #1, review 13-14 #3: one press, whoever presses it. VoiceOver's half-second pulse released early (the
  /// row collapsed) leaves its timer nothing to do; a timer never releases a newer press; a VoiceOver press while the
  /// mouse holds the button changes nothing (the mouse lets go).
  func testOneTriggerPressWhoeverPressesIt() {
    var p = TriggerPress()
    XCTAssertTrue(p.press(.accessibility), "VoiceOver: on")
    let pulse = p.generation
    XCTAssertTrue(p.release(), "the row collapses during the pulse: off at once")
    XCTAssertFalse(p.timerFired(pulse), "the pulse's timer then sends nothing")
    XCTAssertTrue(p.press(.accessibility))
    let first = p.generation
    XCTAssertTrue(p.release())
    XCTAssertTrue(p.press(.pointer), "a new press before the old timer fires")
    XCTAssertFalse(p.timerFired(first), "the old timer leaves the new press held")
    XCTAssertEqual(p.held, .pointer)
    XCTAssertFalse(p.press(.accessibility), "VoiceOver while the mouse holds it: nothing")
    XCTAssertEqual(p.held, .pointer, "still the mouse's: no pulse timer takes it")
    XCTAssertTrue(p.release())
    XCTAssertFalse(p.release(), "released once")
    XCTAssertTrue(p.press(.accessibility))
    let a = p.generation
    XCTAssertFalse(p.press(.accessibility), "a second VoiceOver press during the pulse: still on")
    XCTAssertFalse(p.timerFired(a), "and the pulse runs from the second press")
    XCTAssertTrue(p.timerFired(p.generation))
    XCTAssertNil(p.held)
  }

  func testOneRowOpenAtATimeAndTheSectionsRule() {
    var d = ModulatorDisclosure()
    XCTAssertFalse(d.sectionOpen(routed: false), "closed while no route reads a modulator")
    XCTAssertTrue(d.sectionOpen(routed: true), "open once one does")
    d.toggleSection(routed: true)
    XCTAssertFalse(d.sectionOpen(routed: true), "the user's choice holds")
    XCTAssertFalse(d.sectionOpen(routed: false))
    d.toggle("lfo1")
    XCTAssertEqual(d.expanded, "lfo1")
    d.toggle("env2")
    XCTAssertEqual(d.expanded, "env2", "opening one closes the other")
    d.toggle("env2")
    XCTAssertNil(d.expanded)
    d.reveal("lfo2")
    XCTAssertEqual(d.expanded, "lfo2")
    XCTAssertTrue(d.sectionOpen(routed: false), "a route's source opens the section")
  }

  private func core(role: String, env1: String) -> EditorCore {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.role = role
    s.bridge.state = .running
    switch role {
    case "voice": s.instance.voice.mod.env[0].trigger = env1
    case "cv": s.instance.cv.mod.env[0].trigger = env1
    default: s.instance.mixer.mod.env[0].trigger = env1
    }
    var c = EditorCore()
    _ = c.receive(try! JSONEncoder().encode(s), now: t0)
    return c
  }

  func testTheTriggerButtonPressesWhereItAppliesAndAlwaysReleases() {
    var c = core(role: "voice", env1: "gate")
    XCTAssertEqual(c.triggerEnvelope(index: 1, on: true, now: t0), [.send(.triggerEnvelope(index: 1, on: true))])
    XCTAssertEqual(c.triggerEnvelope(index: 1, on: false, now: t0), [.send(.triggerEnvelope(index: 1, on: false))])
    XCTAssertTrue(c.triggerEnvelope(index: 3, on: false, now: t0).isEmpty, "index 1-2")
    c = core(role: "voice", env1: "loop")
    XCTAssertTrue(c.triggerEnvelope(index: 1, on: true, now: t0).isEmpty, "a Loop envelope has no button")
    XCTAssertEqual(c.triggerEnvelope(index: 1, on: false, now: t0), [.send(.triggerEnvelope(index: 1, on: false))],
                   "a release goes out whatever the trigger is now")
    c = core(role: "cv", env1: "gate")
    XCTAssertTrue(c.triggerEnvelope(index: 1, on: true, now: t0).isEmpty, "no gates outside a Voice")
    c = core(role: "mixer", env1: "input")
    XCTAssertEqual(c.triggerEnvelope(index: 1, on: true, now: t0), [.send(.triggerEnvelope(index: 1, on: true))])
    _ = c.send(.restart, now: t0)   // busy
    XCTAssertTrue(c.triggerEnvelope(index: 1, on: true, now: t0).isEmpty, "no press while busy")
    XCTAssertEqual(c.triggerEnvelope(index: 1, on: false, now: t0), [.send(.triggerEnvelope(index: 1, on: false))],
                   "a release goes out while busy")
  }

  func testTheCoreKeepsThePositionsOfEachSnapshot() throws {
    var c = EditorCore()
    _ = c.receive(try Fixture.data(Fixture.modulators), now: t0)
    XCTAssertEqual(c.motion.lfo[0], ModulatorMotion.LfoSample(phase: 0.875, at: t0, rate: 2, seq: 4242))
    XCTAssertEqual(c.motion.env[1], ModulatorMotion.EnvSample(stage: "decay", u: 0.25, at: t0, seq: 4242))
    XCTAssertEqual(c.motion.tracks[1], [7.25])
  }
}
