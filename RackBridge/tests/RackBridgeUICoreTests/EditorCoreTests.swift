import XCTest
@testable import RackBridgeUICore

final class EditorCoreTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 1_000)

  private func at(_ seconds: TimeInterval) -> Date { t0.addingTimeInterval(seconds) }

  private func payload(label: String = "Clock", follows: Bool = true, clockPort: String? = "es5.gate1",
                       trimMs: Double = -0.4, role: String = "clock", voice: VoiceSettings = VoiceSettings(),
                       cv: CvSettings = CvSettings(), test: TestLevel? = nil) -> Data {
    var s = Snapshot()
    s.instanceId = 1
    s.instance.role = role
    s.instance.voice = voice
    s.instance.cv = cv
    s.test = test
    s.instance.label = label
    s.instance.labelFollowsTrack = follows
    s.instance.clock.clockPort = clockPort
    s.config.trimMs = trimMs
    s.useMigratedStudio()   // Task 17b: the test level and the trims go by the studio's ports
    // A generic interface's 8.5 V output on the instance's device (Decision 56): its test level clamps at ±8.5 V.
    s.studio.ports.append(StudioPort(name: "generic.out1", label: "MOTU out 1", kind: "level", module: "generic", device: "dev1",
                                     channel: 21, voltsFs: 8.5))
    s.bridge.state = .running
    return try! JSONEncoder().encode(s)
  }

  /// A core holding a snapshot.
  private func ready(label: String = "Clock", follows: Bool = true) -> EditorCore {
    var c = EditorCore()
    XCTAssertEqual(c.receive(payload(label: label, follows: follows)), [])
    XCTAssertTrue(c.editable)
    return c
  }

  private func delay(_ effect: EditorCore.Effect?) -> TimeInterval? {
    if case .schedule(_, let after)? = effect { return after }
    return nil
  }

  // MARK: - Busy

  func testARestartingCommandWaitsOneTickThenSends() {
    var c = ready()
    XCTAssertEqual(c.send(.restart, now: t0), [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertEqual(c.busy?.text, "Restarting audio…")
    XCTAssertNil(c.busy?.sentAt)
    XCTAssertFalse(c.editable)
    XCTAssertEqual(c.tick(serial: 1, now: at(0.05)),
                   [.send(.restart), .schedule(serial: 1, after: EditorCore.busyTimeout)])
    XCTAssertEqual(c.busy?.sentAt, at(0.05))
  }

  func testAPeriodicSnapshotInsideTheWindowLeavesBusyAlone() {
    var c = ready()
    _ = c.send(.setEs5(false), now: t0)
    XCTAssertEqual(c.receive(payload(label: "Renamed")), [])
    XCTAssertNotNil(c.busy, "a snapshot before the send is not the answer")
    XCTAssertEqual(c.snapshot?.instance.label, "Renamed", "but it is shown")
  }

  func testTheAnsweringSnapshotClearsBusy() {
    var c = ready()
    _ = c.send(.setDevice("Clarett 8Pre"), now: t0)
    _ = c.tick(serial: 1, now: at(0.05))
    XCTAssertEqual(c.receive(payload()), [])
    XCTAssertNil(c.busy)
    XCTAssertTrue(c.editable)
    XCTAssertEqual(c.tick(serial: 1, now: at(3.05)), [], "the timeout tick of a cleared busy state does nothing")
  }

  func testAnUnreadableAnswerClearsBusyToo() {
    var c = ready()
    _ = c.send(.restart, now: t0)
    _ = c.tick(serial: 1, now: at(0.05))
    _ = c.receive(Data("{}".utf8))
    XCTAssertNil(c.busy)
    XCTAssertNotNil(c.decodeError)
  }

  func testWithoutAnAnswerBusyEndsAfterTheTimeoutAndAsksForASnapshot() {
    var c = ready()
    _ = c.send(.restart, now: t0)
    _ = c.tick(serial: 1, now: at(0.05))
    let early = c.tick(serial: 1, now: at(2.05))
    XCTAssertEqual(early.count, 1)
    XCTAssertEqual(delay(early.first) ?? 0, 1, accuracy: 1e-6, "an early tick asks again for the rest")
    XCTAssertNotNil(c.busy)
    XCTAssertEqual(c.tick(serial: 1, now: at(3.05)), [.requestSnapshot])
    XCTAssertNil(c.busy)
  }

  func testAnEarlyTickDoesNotSendYet() {
    var c = ready()
    _ = c.send(.restart, now: t0)
    let e = c.tick(serial: 1, now: at(0.01))
    XCTAssertEqual(e.count, 1)
    XCTAssertEqual(delay(e.first) ?? 0, 0.04, accuracy: 1e-6)
    XCTAssertNil(c.busy?.sentAt)
  }

  func testAStaleTickDoesNotTouchALaterBusyState() {
    var c = ready()
    _ = c.send(.restart, now: t0)
    _ = c.tick(serial: 1, now: at(0.05))
    _ = c.receive(payload())
    XCTAssertEqual(c.send(.setEs5(true), now: at(1)), [.schedule(serial: 2, after: EditorCore.sendDelay)])
    XCTAssertEqual(c.tick(serial: 1, now: at(3.05)), [])
    XCTAssertNil(c.busy?.sentAt)
    XCTAssertEqual(c.tick(serial: 2, now: at(1.05)).first, .send(.setEs5(true)))
  }

  func testCommandsAreRefusedWhileBusyAndPlainOnesGoOutAtOnce() {
    var c = ready()
    XCTAssertEqual(c.send(.setPort("run", "es5.gate2"), now: t0), [.send(.setPort("run", "es5.gate2"))])
    XCTAssertNil(c.busy)
    _ = c.send(.restart, now: t0)
    XCTAssertEqual(c.send(.setPort("run", "es5.gate3"), now: t0), [])
    XCTAssertEqual(c.send(.restart, now: t0), [])
    XCTAssertEqual(c.busy?.serial, 1)
  }

  // MARK: - Decode errors

  func testAnUnreadableSnapshotDisablesTheEditorAndIsLoggedOnce() {
    var c = ready(label: "Kept")
    let first = c.receive(Data(#"{"schema":8}"#.utf8))
    XCTAssertEqual(first, [.log("RackBridge editor: the plug-in sent snapshot schema 8; this editor reads schema 7")])
    XCTAssertEqual(c.decodeError, "the plug-in sent snapshot schema 8; this editor reads schema 7")
    XCTAssertFalse(c.editable)
    XCTAssertEqual(c.snapshot?.instance.label, "Kept", "the last good snapshot stays (shown disabled)")
    XCTAssertEqual(c.receive(Data(#"{"schema":8}"#.utf8)), [], "the same error is not logged every 250 ms")
    XCTAssertEqual(c.receive(Data("nope".utf8)).count, 1, "a different one is")
    XCTAssertEqual(c.receive(payload()), [])
    XCTAssertNil(c.decodeError)
    XCTAssertTrue(c.editable)
  }

  func testNothingIsEditableBeforeTheFirstSnapshot() {
    XCTAssertFalse(EditorCore().editable)
  }

  // MARK: - Label

  func testCommitLabelRules() {
    var c = ready(label: "Clock", follows: true)
    XCTAssertEqual(c.commitLabel(), [], "no draft")
    c.labelDraft = "  Clock "
    XCTAssertEqual(c.commitLabel(), [], "unchanged text")
    XCTAssertNil(c.labelDraft)
    c.labelDraft = "Bass"
    XCTAssertEqual(c.commitLabel(), [.send(.setLabel("Bass"))])
    XCTAssertNil(c.labelDraft)
    c.labelDraft = " "
    XCTAssertEqual(c.commitLabel(), [], "empty while following the track")
    XCTAssertNil(c.labelDraft)

    var pinned = ready(label: "Bass", follows: false)
    pinned.labelDraft = ""
    XCTAssertEqual(pinned.commitLabel(), [.send(.setLabel(""))], "empty while pinned hands the label back")
  }

  func testCommitLabelKeepsTheDraftWhileBusy() {
    var c = ready()
    _ = c.send(.restart, now: t0)
    c.labelDraft = "Bass"
    XCTAssertEqual(c.commitLabel(), [])
    XCTAssertEqual(c.labelDraft, "Bass")
    _ = c.tick(serial: 1, now: at(0.05))
    _ = c.receive(payload())
    XCTAssertEqual(c.commitLabel(), [.send(.setLabel("Bass"))])
  }

  func testARestartingCommandSendsAPendingLabelFirst() {
    var c = ready()
    c.labelDraft = "Bass"
    XCTAssertEqual(c.send(.setTrimMs(1), now: t0),
                   [.send(.setLabel("Bass")), .schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertNil(c.labelDraft)
    XCTAssertNotNil(c.busy)
    // The label's own answering snapshot arrives inside its send, before the restarting command went out.
    _ = c.receive(payload(label: "Bass", follows: false))
    XCTAssertNotNil(c.busy)
  }

  func testEmptyFieldWhileFollowingSendsNothing() {
    // The field of a following label shows the track name as its text; selecting all and deleting it, or
    // clicking in and out, re-claims nothing.
    var c = ready(label: "Bass", follows: true)
    XCTAssertEqual(c.commitLabel(), [], "clicked in and out: no draft")
    c.labelDraft = "B"
    c.labelDraft = ""
    XCTAssertEqual(c.commitLabel(), [], "typed and deleted again")
    XCTAssertNil(c.labelDraft)
    // Pinned: clearing the field and committing hands the label back to the track name.
    var pinned = ready(label: "Clock A", follows: false)
    pinned.labelDraft = ""
    XCTAssertEqual(pinned.commitLabel(), [.send(.setLabel(""))])
    XCTAssertNil(pinned.labelDraft)
  }

  // MARK: - No-ops

  func testSetPortIsANoOpForTheChosenPort() {
    var none = EditorCore()
    XCTAssertEqual(none.setPort("clock", "es5.gate1", now: t0), [], "no snapshot yet")
    var c = ready()
    XCTAssertEqual(c.setPort("clock", "es5.gate1", now: t0), [])
    XCTAssertEqual(c.setPort("run", nil, now: t0), [])
    XCTAssertEqual(c.setPort("clock", nil, now: t0), [.send(.setPort("clock", nil))])
    XCTAssertEqual(c.setPort("run", "es5.gate2", now: t0), [.send(.setPort("run", "es5.gate2"))])
  }

  func testSetPortKnowsEveryRolesPorts() {
    var v = VoiceSettings()
    v.slots[1].gatePort = "es5.gate4"
    var cv = CvSettings()
    cv.slots[7].port = "es8.out8"
    var c = EditorCore()
    _ = c.receive(payload(voice: v, cv: cv))
    XCTAssertEqual(c.setPort("gate2", "es5.gate4", now: t0), [], "already chosen")
    XCTAssertEqual(c.setPort("cv8", "es8.out8", now: t0), [])
    XCTAssertEqual(c.setPort("cv8", nil, now: t0), [.send(.setPort("cv8", nil))])
    XCTAssertEqual(c.setPort("pitch1", "es8.out1", now: t0), [.send(.setPort("pitch1", "es8.out1"))])
    XCTAssertEqual(c.setPort("bogus", "es8.out1", now: t0), [], "an unknown signal sends nothing")
  }

  func testSetRoleIsANoOpForTheActiveRole() {
    var c = ready()
    XCTAssertEqual(c.setRole("clock", now: t0), [])
    XCTAssertEqual(c.setRole("voice", now: t0), [.send(.setRole("voice"))])
    XCTAssertEqual(c.setRole("bogus", now: t0), [])
  }

  func testSetVoiceSendsOnlyWhatChanges() {
    var v = VoiceSettings()
    v.mode = "poly"
    v.voices = 2
    var c = EditorCore()
    _ = c.receive(payload(voice: v))
    XCTAssertEqual(c.setVoice(mode: "poly", legato: false, voices: 2, velocityRange: "5v", modSource: "modwheel", now: t0), [])
    XCTAssertEqual(c.setVoice(mode: "mono", legato: nil, voices: 2, velocityRange: nil, modSource: nil, now: t0),
                   [.send(.setVoice(mode: "mono", legato: nil, voices: nil, velocityRange: nil, modSource: nil))])
    XCTAssertEqual(c.setVoice(mode: nil, legato: true, voices: 4, velocityRange: "8v", modSource: "aftertouch", now: t0),
                   [.send(.setVoice(mode: nil, legato: true, voices: 4, velocityRange: "8v", modSource: "aftertouch"))])
    XCTAssertEqual(c.setVoice(mode: nil, legato: nil, voices: 7, velocityRange: nil, modSource: nil, now: t0), [], "out of 1...4")
  }

  func testSetTableAndCvSlotRules() {
    var v = VoiceSettings()
    v.slots[0].table = "A"
    var cv = CvSettings()
    cv.slots[2].range = "pm10"
    cv.slots[2].slewMs = 250
    var c = EditorCore()
    _ = c.receive(payload(voice: v, cv: cv))
    XCTAssertEqual(c.setTable(voice: 1, name: "A", now: t0), [])
    XCTAssertEqual(c.setTable(voice: 1, name: "", now: t0), [.send(.setTable(voice: 1, name: ""))])
    XCTAssertEqual(c.setTable(voice: 5, name: "", now: t0), [])
    XCTAssertEqual(c.setCvSlot(slot: 3, range: "pm10", slewMs: 250, now: t0), [])
    XCTAssertEqual(c.setCvSlot(slot: 3, range: "pm10", slewMs: 10, now: t0), [.send(.setCvSlot(slot: 3, range: nil, slewMs: 10))])
    XCTAssertEqual(c.setCvSlot(slot: 3, range: "0to5", slewMs: nil, now: t0), [.send(.setCvSlot(slot: 3, range: "0to5", slewMs: nil))])
    XCTAssertEqual(c.setCvSlot(slot: 9, range: "0to5", slewMs: nil, now: t0), [])
  }

  func testTestLevelRules() {
    var c = ready()
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: 5, now: t0), [.send(.testLevel(port: "es8.out2", volts: 5))])
    _ = c.receive(payload(test: TestLevel(port: "es8.out2", volts: 5)))
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: 5, now: t0), [], "already armed")
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: -5, now: t0), [.send(.testLevel(port: "es8.out2", volts: -5))])
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: 5, now: t0), [.send(.testLevel(port: "es8.out3", volts: 5))],
                   "another output re-arms")
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: nil, now: t0), [.send(.testLevel(port: "es8.out2", volts: nil))])
    XCTAssertEqual(c.setTestLevel(port: "es8.out5", volts: nil, now: t0), [.send(.testLevel(port: "es8.out2", volts: nil))],
                   "off names the armed port (the plug-in disarms whatever is armed)")
    _ = c.receive(payload())
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: nil, now: t0), [], "already off")
    _ = c.receive(payload(test: TestLevel(port: "es8.out2", volts: 5, pending: true)))
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: nil, now: t0), [.send(.testLevel(port: "es8.out2", volts: nil))],
                   "a pending level is armed: leaving the page releases it")
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: 5, now: t0), [], "the plug-in retries a pending level itself")
  }

  func testApplyOutputTrimIsRestartingAndSkipsTheConfigsValues() {
    var c = ready()
    XCTAssertEqual(c.applyOutputTrim(port: "es8.out1", scale: 1, offset: 0, now: t0), [], "the config's values")
    XCTAssertEqual(c.applyOutputTrim(port: "es8.out1", scale: 1.02, offset: 0, now: t0), [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertEqual(c.busy?.text, "Applying the output trim…")
    XCTAssertEqual(c.tick(serial: 1, now: at(0.05)).first, .send(.setOutputTrim(port: "es8.out1", scale: 1.02, offset: 0)))
  }

  /// Task 17b: the plug-in clamps a test level to the port's ±voltsFs (10 V on Expert Sleepers outputs, 8.5 V here).
  func testTestLevelIsClampedToThePortsVoltsAndNonFiniteIsRefused() {
    var c = ready()
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: 20, now: t0), [.send(.testLevel(port: "es8.out3", volts: 10))],
                   "clamped as the plug-in does")
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: -20, now: t0), [.send(.testLevel(port: "es8.out3", volts: -10))])
    XCTAssertEqual(c.setTestLevel(port: "generic.out1", volts: 10, now: t0), [.send(.testLevel(port: "generic.out1", volts: 8.5))])
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: .nan, now: t0), [], "the plug-in refuses a non-finite level")
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: .infinity, now: t0), [])
    _ = c.receive(payload(test: TestLevel(port: "es8.out3", volts: 10)))
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: 20, now: t0), [], "20 V is the 10 V already armed")
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: .nan, now: t0), [], "and NaN neither re-arms nor disarms")
    XCTAssertEqual(TestVolts.clamped(5, voltsFs: nil), 5, "a gate or Cv12 port: 10 V")
    XCTAssertEqual(TestVolts.clamped(12, voltsFs: 20), 10, "never beyond ±10 V")
  }

  func testOutputTrimAndTestLevelBounds() {
    // Each on a fresh core: a busy one refuses everything, which would hide a missing bound.
    for port in ["es8.out9", "es5.gate1", "es8.in1", "es9.out1"] {
      var c = ready()
      XCTAssertEqual(c.setTestLevel(port: port, volts: 5, now: t0), [], port)
      XCTAssertNil(c.busy)
      var d = ready()
      XCTAssertEqual(d.applyOutputTrim(port: port, scale: 1.02, offset: 0, now: t0), [], port)
      XCTAssertNil(d.busy)
    }
    var c = ready()
    XCTAssertEqual(c.applyOutputTrim(port: "es8.out1", scale: 1, offset: 0.001, now: t0), [.schedule(serial: 1, after: EditorCore.sendDelay)], "the offset half differs")
    var d = ready()
    XCTAssertEqual(d.applyOutputTrim(port: "generic.out1", scale: 1.5, offset: 0, now: t0), [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertEqual(d.tick(serial: 1, now: at(0.05)).first, .send(.setOutputTrim(port: "generic.out1", scale: 1.1, offset: 0)), "clamped to the bounds")
  }

  /// Task 17b (Codex item 89): the envelope input by name: an input port of the instance's device in `studio.ports`,
  /// available; else nothing is sent. Copied only when it differs from the snapshot's `EnvSettings.inputPort`.
  func testTheEnvelopeInputByName() throws {
    var s = try Snapshot.decode(payload(role: "cv"))
    s.instance.cv.mod.env[0].trigger = "input"
    s.instance.cv.mod.env[0].input = 0
    s.instance.cv.mod.env[0].inputPort = "es8.in1"
    s.studio.ports.append(StudioPort(name: "es9.in3", label: "ES-9 in 3", kind: "input", module: "es9", device: "dev1",
                                     channel: 3, voltsFs: 10))
    s.studio.ports.append(StudioPort(name: "generic.in1", label: "MOTU in 1", kind: "input", module: "generic", device: "dev1",
                                     channel: 1, voltsFs: 10, available: false, reserved: PortTable.acCoupled))
    s.studio.ports.append(StudioPort(name: "es9.in4", label: "ES-9 in 4", kind: "input", module: "es9", device: "dev2",
                                     channel: 4, voltsFs: 10))
    var c = EditorCore()
    _ = c.receive(try JSONEncoder().encode(s))
    let pick = c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es9.in3"), now: t0)
    XCTAssertEqual(pick, [.send(.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es9.in3")))])
    guard case .send(let cmd)? = pick.first else { return XCTFail("nothing sent") }
    XCTAssertEqual(String(decoding: cmd.payload, as: UTF8.self),
                   #"{"cmd":"setModulator","index":1,"inputPort":"es9.in3","kind":"env","schema":1}"#)
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es9.in7"), now: t0).isEmpty, "an unknown port")
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "generic.in1"), now: t0).isEmpty, "AC-coupled")
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es9.in4"), now: t0).isEmpty, "another device's")
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es8.out1"), now: t0).isEmpty, "an output")
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(inputPort: "es8.in1"), now: t0).isEmpty, "the snapshot's already")
  }

  /// T16-2: ⌘Z restores an envelope's input by name and never as v0.1's number: an unresolved input (input 0) stays.
  func testUndoNeverRebindsAnUnresolvedEnvelopeInput() throws {
    var s = try Snapshot.decode(payload(role: "cv"))
    s.instance.cv.mod.env[0].trigger = "input"
    s.instance.cv.mod.env[0].input = 0
    s.instance.cv.mod.env[0].inputPort = "es9.in3"
    s.studio.unresolved["es9.in3"] = "not in this studio"
    s.instance.cv.mod.env[1].input = 0   // neither a name nor an ES-8 jack
    let generators = ModulationState(s).generatorObjects
    XCTAssertEqual(generators[2]["inputPort"] as? String, "es9.in3")
    XCTAssertNil(generators[2]["input"], "no ES-8 number: it would rebind the envelope to es8.in1")
    XCTAssertNil(generators[3]["inputPort"], "an envelope without an input leaves it out")
    s.instance.cv.mod.env[1].input = 2   // an older state's ES-8 jack, no name: restored by its name (config.cpp envInputName)
    XCTAssertEqual(ModulationState(s).generatorObjects[3]["inputPort"] as? String, "es8.in2")
    let back = try Snapshot.decode(JSONEncoder().encode(s))
    XCTAssertEqual(back.instance.cv.mod.env[0].input, 0, "an input of 0 stays 0")
  }

  func testCvSlewIsClampedToThePlugInsRange() {
    var cv = CvSettings()
    cv.slots[0].slewMs = 20_000
    var c = EditorCore()
    _ = c.receive(payload(cv: cv))
    XCTAssertEqual(c.setCvSlot(slot: 1, range: nil, slewMs: 10_000, now: t0), [], "equal to the snapshot's clamped value")
    XCTAssertEqual(c.setCvSlot(slot: 2, range: nil, slewMs: 20_000, now: t0), [.send(.setCvSlot(slot: 2, range: nil, slewMs: 10_000))])
  }

  func testApplyTrimRules() {
    var c = ready()   // config trim -0.4
    XCTAssertEqual(c.applyTrim(now: t0), [], "no draft")
    c.trimDraft = -0.41
    XCTAssertEqual(c.trimDraft, -0.4, "drafts are clamped to 0.1 ms steps")
    XCTAssertEqual(c.applyTrim(now: t0), [], "equal to the config's trim")
    XCTAssertNil(c.trimDraft)
    c.trimDraft = 99
    XCTAssertEqual(c.trimShown, 50)
    XCTAssertEqual(c.applyTrim(now: t0), [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertEqual(c.busy?.command, .setTrimMs(50))
    XCTAssertNil(c.trimDraft)
    c.trimDraft = 1
    XCTAssertEqual(c.applyTrim(now: t0), [], "refused while busy")
    XCTAssertEqual(c.trimDraft, 1, "and the draft is kept")
    XCTAssertEqual(c.trimShown, 1)
  }
}
