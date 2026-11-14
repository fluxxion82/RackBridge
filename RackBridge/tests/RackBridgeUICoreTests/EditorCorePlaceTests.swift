import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase A (design §4.1): `EditorCore` owns the place. Scripted snapshot sequences: every transition,
/// the cleanups of the place left (`depart`), the opening of a voice's calibration page (phase B), the forced
/// exits (`settle`), the cleanups before a restart and the test level's release while busy.
final class EditorCorePlaceTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 20_000)
  private func at(_ s: TimeInterval) -> Date { t0.addingTimeInterval(s) }

  /// A Voice instance (3, "Lead") on the migrated ES-8 studio: voice 1 on ES-8 out 1, voice 2 without a pitch port, the
  /// inputs on and ES-8 out 2 DMM-trimmed, so an input trim on ES-8 in 1 against out 2 can start.
  private func base(_ edit: (inout Snapshot) -> Void = { _ in }) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.label = "Lead"
    s.instance.role = "voice"
    s.instance.voice.voices = 2
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.bridge.state = .running
    s.inputs.enabled = true
    s.inputs.on = true
    s.useMigratedStudio()
    s.config.outputTrims["es8.out2"] = OutputTrim(scale: 0.987, offset: 0)
    edit(&s)
    return s
  }

  /// This instance's panel for `voice`, holding the process's run.
  private func panel(_ voice: Int = 1, _ phase: CalibrationPhase = .idle) -> (inout Snapshot) -> Void {
    { s in
      s.calibration.voice = voice
      s.calibration.phase = phase
      s.calibration.holder = CalibrationHolder(instanceId: s.instanceId, voice: voice, label: s.instance.label)
    }
  }

  private let armed: (inout Snapshot) -> Void = { $0.test = TestLevel(port: "es8.out2", volts: 5) }
  private let trimShown: (inout Snapshot) -> Void = {
    $0.trim = TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .result)
  }

  @discardableResult
  private func receive(_ c: inout EditorCore, _ s: Snapshot, at t: TimeInterval = 0) -> [EditorCore.Effect] {
    c.receive(try! JSONEncoder().encode(s), now: at(t))
  }

  private func core(_ s: Snapshot) -> EditorCore {
    var c = EditorCore()
    receive(&c, s)
    return c
  }

  private let startTrim = EditorCommand.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2")
  /// Phase C: the rack's maintenance place (a test level, an input trim run), where phase A had the legacy Calibrate page.
  private let jackOut2 = Place.jack(port: "es8.out2")
  private let calibrateVoice1 = Place.calibrate(voice: 1)
  /// Phase D: the rack pages that hold no session (Edit setup, Audio and timing, Diagnostics).
  private let rackPages: [Place] = [.setup(focus: nil), .audio(focus: nil), .diagnostics]
  /// Leaving a Calibrate place with no level armed: the two closes, sent whatever the snapshot shows (idempotent).
  private let closes: [EditorCore.Effect] = [.send(.closeCalibration), .send(.closeInputTrim)]

  // MARK: - Transitions

  func testTheEditorOpensOnTheRolePage() {
    XCTAssertEqual(EditorCore().place, .role)
  }

  func testPagesWithoutASessionChangePlaceAndSendNothing() {
    var c = core(base())
    XCTAssertEqual(c.go(.rack, now: t0), [])
    XCTAssertEqual(c.place, .rack)
    for page in rackPages {
      XCTAssertEqual(c.go(page, now: t0), [], "\(page)")
      XCTAssertEqual(c.place, page)
      XCTAssertEqual(c.go(.rack, now: t0), [], "Back from \(page)")
    }
    XCTAssertEqual(c.go(jackOut2, now: t0), [], "a jack opens nothing")
    XCTAssertEqual(c.place, jackOut2)
    XCTAssertEqual(c.go(.rack, now: t0), closes, "the closes go out whatever the snapshot shows")
    XCTAssertEqual(c.go(.role, now: t0), [])
    XCTAssertEqual(c.place, .role)
  }

  /// Phase D: a focus is a place of its own; moving to it, between two foci, or from a jack to a rack page opens nothing
  /// (the jack left is ended as any maintenance place).
  func testFociAndTheNewRackPagesOpenNothing() {
    var c = core(base(armed))
    _ = c.go(.rack, now: t0)
    XCTAssertEqual(c.go(.setup(focus: .livePlaysOn), now: t0), [])
    XCTAssertEqual(c.place, .setup(focus: .livePlaysOn))
    XCTAssertEqual(c.go(.audio(focus: .interface("dev1")), now: t0), [], "Edit setup's custom mark")
    XCTAssertEqual(c.place, .audio(focus: .interface("dev1")))
    XCTAssertEqual(c.go(.audio(focus: .timingTrim), now: t0), [], "between two foci of the same page")
    XCTAssertEqual(c.place, .audio(focus: .timingTrim))
    XCTAssertEqual(c.go(.audio(focus: .interface("dev2")), now: t0), [], "and between two interface foci")
    XCTAssertEqual(c.place, .audio(focus: .interface("dev2")))
    XCTAssertEqual(c.go(.audio(focus: nil), now: t0), [], "the same page without its focus is another place")
    XCTAssertEqual(c.place, .audio(focus: nil))
    XCTAssertEqual(c.go(.audio(focus: nil), now: t0), [], "the place shown: nothing")
    XCTAssertEqual(c.place, .audio(focus: nil))
    _ = c.go(jackOut2, now: t0)
    XCTAssertEqual(c.go(.diagnostics, now: at(1)), [.send(.testLevel(port: "es8.out2", volts: nil))] + closes)
    XCTAssertEqual(c.place, .diagnostics)
  }

  /// Phase D: Apply setup, Apply timing trim and Restart audio from Edit setup, Audio and timing or Diagnostics raise busy
  /// with no cleanup before them (none of the three is a maintenance place); a label draft is still committed first.
  func testRestartingCommandsOnTheNewRackPagesSendNoCleanup() {
    let apply = EditorCommand.setStudio(studio: "{}", deviceTrimMs: nil, deviceBufferFrames: nil, outputTrims: nil, confirm: false)
    for (p, command) in [(Place.setup(focus: nil), apply), (.audio(focus: nil), EditorCommand.setTrimMs(0.5)),
                         (.audio(focus: .timingTrim), .restart), (.diagnostics, .restart)] {
      var c = core(base(armed))
      _ = c.go(.rack, now: t0)
      _ = c.go(p, now: t0)
      c.labelDraft = "Bass"
      XCTAssertEqual(c.send(command, now: at(1)), [.send(.setLabel("Bass")), .schedule(serial: 1, after: EditorCore.sendDelay)], "\(p)")
      XCTAssertNil(c.busy?.sentAt, "\(p)")
      XCTAssertEqual(c.place, p)
    }
  }

  func testGoIsRefusedWhileTheEditorTakesNoInput() {
    var none = EditorCore()
    XCTAssertEqual(none.go(.rack, now: t0), [], "no snapshot yet")
    XCTAssertEqual(none.place, .role)
    var busy = core(base())
    _ = busy.send(.restart, now: t0)
    XCTAssertEqual(busy.go(.rack, now: t0), [], "busy")
    XCTAssertEqual(busy.place, .role)
    var unreadable = core(base())
    _ = unreadable.receive(Data("{}".utf8), now: t0)
    XCTAssertEqual(unreadable.go(.rack, now: t0), [], "an unreadable snapshot")
    XCTAssertEqual(unreadable.place, .role)
  }

  func testTheShownPlaceAndInvalidPlacesDoNothing() {
    var c = core(base(panel()))
    XCTAssertEqual(c.go(.role, now: t0), [])
    XCTAssertEqual(c.go(.calibrate(voice: 9), now: t0), [])
    XCTAssertEqual(c.go(.calibrate(voice: 0), now: t0), [])
    XCTAssertEqual(c.place, .role)
  }

  // MARK: - Calibrate… on a voice row

  func testCalibrateOnAVoiceRowOpensThePanelAndBackClosesIt() {
    var c = core(base())
    XCTAssertEqual(c.go(calibrateVoice1, now: t0), [.send(.openCalibration(voice: 1))])
    XCTAssertEqual(c.place, calibrateVoice1)
    XCTAssertEqual(receive(&c, base(panel()), at: 0.1), [], "the panel opened: nothing moves")
    XCTAssertEqual(c.go(.role, now: at(1)), closes)
    XCTAssertEqual(c.place, .role)
    XCTAssertEqual(receive(&c, base(), at: 1.1), [])
    XCTAssertEqual(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: at(2)), [.send(startTrim)],
                   "no panel left to block the input trim")
  }

  func testAPanelAlreadyOpenForTheVoiceIsShownNotOpenedAgain() {
    var c = core(base(panel()))
    XCTAssertEqual(c.go(calibrateVoice1, now: t0), [])
    XCTAssertEqual(c.place, calibrateVoice1)
  }

  func testADeclinedOpenChangesNoPlace() {
    var c = core(base())
    XCTAssertEqual(c.go(.calibrate(voice: 2), now: t0), [], "voice 2 has no pitch port")
    XCTAssertEqual(c.place, .role)
    c = core(base { $0.calibration.holder = CalibrationHolder(instanceId: 4, voice: 1, label: "Bass") })
    XCTAssertEqual(c.go(calibrateVoice1, now: t0), [], "another instance calibrates")
    XCTAssertEqual(c.place, .role)
    c = core(base { $0.instance.role = "cv" })
    XCTAssertEqual(c.go(calibrateVoice1, now: t0), [], "not a Voice")
    XCTAssertEqual(c.place, .role)
  }

  func testARefusedOpenKeepsThePlaceAndBackSendsOnlyTheIdempotentCloses() {
    var c = core(base())
    XCTAssertEqual(c.go(calibrateVoice1, now: t0), [.send(.openCalibration(voice: 1))])
    // The plug-in refused (another instance took the run in between): no panel, the refusal in commandError.
    let refused = base {
      $0.commandError = "openCalibration: voice 2 of 'Bass' is calibrating"
      $0.calibration.holder = CalibrationHolder(instanceId: 4, voice: 2, label: "Bass")
    }
    XCTAssertEqual(receive(&c, refused, at: 0.1), [])
    XCTAssertEqual(c.place, calibrateVoice1, "the page stays; the refusal is the header's notice")
    // Another command succeeds: the next snapshot clears commandError; the place still stands.
    XCTAssertEqual(c.setVoice(mode: nil, legato: true, voices: nil, velocityRange: nil, modSource: nil, now: at(1)),
                   [.send(.setVoice(mode: nil, legato: true, voices: nil, velocityRange: nil, modSource: nil))])
    XCTAssertEqual(receive(&c, base { $0.calibration.holder = CalibrationHolder(instanceId: 4, voice: 2, label: "Bass") }, at: 1.1), [])
    XCTAssertEqual(c.place, calibrateVoice1)
    XCTAssertEqual(c.go(.role, now: at(2)), closes, "no panel and no run: the closes are no-ops at the plug-in; no release")
    XCTAssertEqual(c.place, .role)
  }

  func testACancelledRunKeepsItsAbortedPanelUntilBack() {
    var c = core(base())
    _ = c.go(calibrateVoice1, now: t0)
    receive(&c, base(panel(1, .scout)), at: 1)
    XCTAssertEqual(c.cancelCalibration(now: at(2)), [.send(.cancelCalibration)])
    let aborted = base { s in
      self.panel(1, .aborted)(&s)
      s.calibration.error = "cancelled"
    }
    XCTAssertEqual(receive(&c, aborted, at: 2.1), [])
    XCTAssertEqual(c.place, calibrateVoice1, "the aborted panel stays with its message")
    XCTAssertEqual(c.go(.role, now: at(3)), closes, "Back closes the aborted panel too")
  }

  /// Calibrate… then Back before any snapshot came: the open, then the closes, in that order (commands reach the
  /// plug-in in order, so the panel is closed after it opened). A late snapshot still showing the panel moves nothing
  /// and sends nothing: the close went out already.
  func testCalibrateThenBackBeforeAnySnapshot() {
    var c = core(base())
    XCTAssertEqual(c.go(calibrateVoice1, now: t0), [.send(.openCalibration(voice: 1))])
    XCTAssertEqual(c.go(.role, now: t0), closes, "no snapshot shows the panel yet: closed all the same")
    XCTAssertEqual(receive(&c, base(panel()), at: 0.1), [], "late: the open's snapshot")
    XCTAssertEqual(c.place, .role)
    XCTAssertEqual(receive(&c, base(), at: 0.2), [], "the close's snapshot")
    XCTAssertEqual(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: at(1)), [.send(startTrim)])
  }

  /// No view moves from a maintenance place straight into a calibration page, and a close followed at once by an open
  /// would be refused by the plug-in while the ports settle: refused, nothing sent, the place kept.
  func testNoDirectMoveIntoACalibrationPage() {
    var c = core(base(panel()))
    _ = c.go(.rack, now: t0)
    _ = c.go(jackOut2, now: t0)
    XCTAssertEqual(c.go(calibrateVoice1, now: at(1)), [])
    XCTAssertEqual(c.place, jackOut2)
    c = core(base())
    _ = c.go(calibrateVoice1, now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.go(.calibrate(voice: 2), now: at(1)), [])
    XCTAssertEqual(c.place, calibrateVoice1)
  }

  /// A level armed on the page and left before its snapshot came is released all the same (`testArmSent`); once a
  /// snapshot showed no level, leaving sends no release.
  func testALevelArmedButNotYetShownIsReleasedOnLeaving() {
    var c = core(base())
    _ = c.go(.rack, now: t0)
    _ = c.go(jackOut2, now: t0)
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: 5, now: at(1)), [.send(.testLevel(port: "es8.out2", volts: 5))])
    XCTAssertEqual(c.go(.rack, now: at(1)), [.send(.testLevel(port: "es8.out2", volts: nil))] + closes)
    receive(&c, base(), at: 1.1)
    XCTAssertEqual(c.go(jackOut2, now: at(2)), [])
    XCTAssertEqual(c.go(.rack, now: at(2)), closes, "no level shown, none armed since the snapshot: no release")
  }

  // MARK: - Leaving a jack

  func testLeavingAJackEndsAllThreeInOrder() {
    var c = core(base())
    _ = c.go(.rack, now: t0)
    _ = c.go(jackOut2, now: t0)
    receive(&c, base { s in self.armed(&s); self.panel()(&s); self.trimShown(&s) }, at: 0.5)
    XCTAssertEqual(c.go(.rack, now: at(1)),
                   [.send(.testLevel(port: "es8.out2", volts: nil)), .send(.closeCalibration), .send(.closeInputTrim)])
    XCTAssertEqual(c.place, .rack)
  }

  func testThereAndBackBeforeASnapshotNeverOpensOrArms() {
    var c = core(base(armed))
    _ = c.go(.rack, now: t0)
    _ = c.go(jackOut2, now: t0)
    let release = EditorCore.Effect.send(.testLevel(port: "es8.out2", volts: nil))
    XCTAssertEqual(c.go(.rack, now: at(1)), [release] + closes)
    XCTAssertEqual(c.go(jackOut2, now: at(1)), [], "entering arms nothing and opens nothing")
    // The release's snapshot has not come: the stale snapshot still shows the level, so leaving releases it again
    // (the plug-in disarms whatever is armed: a second release is harmless).
    XCTAssertEqual(c.go(.rack, now: at(1)), [release] + closes)
    receive(&c, base(), at: 1.1)
    XCTAssertEqual(c.go(jackOut2, now: at(2)), [])
    XCTAssertEqual(c.go(.rack, now: at(2)), closes, "released: the closes only")
  }

  // MARK: - Role changes

  func testARoleChangeByTheUserClosesThePanelThenAnInputTrimCanStart() {
    var c = core(base())
    _ = c.go(calibrateVoice1, now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.setRole("cv", now: at(1)), closes + [.send(.setRole("cv"))],
                   "the panel closes before the role changes")
    XCTAssertEqual(c.place, .role)
    XCTAssertEqual(receive(&c, base { $0.instance.role = "cv" }, at: 1.1), [], "already on the role page: nothing more")
    XCTAssertEqual(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: at(2)), [.send(startTrim)])
  }

  func testARoleChangeByAStateLoadClosesThePanelThenAnInputTrimCanStart() {
    var c = core(base())
    _ = c.go(calibrateVoice1, now: t0)
    receive(&c, base(panel()), at: 0.1)
    // The plug-in invalidates the run on a role change but leaves the panel.
    let loaded = base { s in
      self.panel(1, .aborted)(&s)
      s.calibration.error = "roleChanged"
      s.instance.role = "cv"
      s.stateLoads = 1
    }
    XCTAssertEqual(receive(&c, loaded, at: 1), closes, "a forced exit still cleans up")
    XCTAssertEqual(c.place, .role)
    XCTAssertEqual(receive(&c, base { $0.instance.role = "cv"; $0.stateLoads = 1 }, at: 1.1), [])
    XCTAssertEqual(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: at(2)), [.send(startTrim)])
  }

  /// An undo restores modulators and routes (`ModulationState`), never the role: the place and the panel stay; Back
  /// closes the panel as usual.
  func testAnUndoMovesNoPlace() {
    var c = core(base())
    _ = c.go(calibrateVoice1, now: t0)
    var s = base(panel())
    receive(&c, s, at: 0.1)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: at(1))
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 1.1)
    XCTAssertEqual(c.undo(now: at(2)).count, 1, "the undo goes out")
    var ack = base(panel())
    ack.restoreSerial = 1
    XCTAssertEqual(receive(&c, ack, at: 2.1), [])
    XCTAssertEqual(c.place, calibrateVoice1)
    XCTAssertEqual(c.go(.role, now: at(3)), closes)
  }

  func testAStateLoadOnEachPlace() {
    let places: [Place] = [.role, .rack] + rackPages + [calibrateVoice1, .tables, jackOut2]
    for p in places {
      var c = core(base())
      if p.isRack, p != .rack { _ = c.go(.rack, now: t0) }
      _ = c.go(p, now: t0)
      XCTAssertEqual(c.place, p)
      XCTAssertEqual(receive(&c, base { $0.stateLoads = 1 }, at: 1), [], "\(p): a same-role load")
      XCTAssertEqual(c.place, p, "\(p): a same-role load changes no place")
      receive(&c, base { $0.stateLoads = 2; $0.instance.role = "cv" }, at: 2)
      XCTAssertEqual(c.place, p.isRack ? p : .role, "\(p): a role-changing load")
    }
  }

  /// The rack does not depend on the role: on every rack place a role change, acknowledged, moves nothing.
  func testARackPlaceStaysAcrossAnAcknowledgedRoleChange() {
    let places: [Place] = [.rack] + rackPages + [jackOut2]
    for p in places {
      var c = core(base(panel()))
      _ = c.go(.rack, now: t0)
      if p != .rack { _ = c.go(p, now: t0) }
      XCTAssertEqual(c.setRole("cv", now: at(1)), [.send(.setRole("cv"))], "\(p)")
      XCTAssertEqual(receive(&c, base { s in self.panel()(&s); s.instance.role = "cv" }, at: 1.1), [], "\(p): acknowledged")
      XCTAssertEqual(c.place, p)
      XCTAssertEqual(c.setRole("voice", now: at(2)), [.send(.setRole("voice"))], "\(p)")
      XCTAssertEqual(receive(&c, base(panel()), at: 2.1), [], "\(p): back to Voice")
      XCTAssertEqual(c.place, p)
    }
  }

  /// ⌘Z and ⇧⌘Z on every rack place: the restores go out, their acknowledgements move no place, the history moves.
  func testUndoAndRedoOnEachRackPlace() {
    let places: [Place] = [.rack] + rackPages + [jackOut2]
    for p in places {
      var c = core(base())
      var s = base()
      let before = ModulationState(s)
      _ = c.go(.rack, now: t0)
      if p != .rack { _ = c.go(p, now: t0) }
      XCTAssertEqual(c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: at(1)).count, 1, "\(p)")
      s.instance.voice.mod.lfo[0].rateHz = 3
      receive(&c, s, at: 1.1)
      let after = ModulationState(s)
      XCTAssertEqual(c.undo(now: at(2)), [.send(.restoreModulation(before, serial: 1))], "\(p)")
      var ack = base()
      ack.restoreSerial = 1
      XCTAssertEqual(receive(&c, ack, at: 2.1), [], "\(p)")
      XCTAssertEqual(c.place, p)
      XCTAssertTrue(c.history.canRedo, "\(p)")
      XCTAssertEqual(c.redo(now: at(3)), [.send(.restoreModulation(after, serial: 2))], "\(p)")
      var ack2 = s
      ack2.restoreSerial = 2
      XCTAssertEqual(receive(&c, ack2, at: 3.1), [], "\(p)")
      XCTAssertEqual(c.place, p)
      XCTAssertTrue(c.history.canUndo, "\(p)")
    }
  }

  // MARK: - Busy

  /// The cleanups go out as busy is raised, while `sentAt` is nil: their answering snapshot leaves busy alone; only the
  /// first snapshot after the restart's own send clears it.
  func testARestartingCommandSendsThePlacesCleanupsBeforeTheDelay() {
    var c = core(base(armed))
    _ = c.go(.rack, now: t0)
    _ = c.go(jackOut2, now: t0)
    c.labelDraft = "Bass"
    XCTAssertEqual(c.send(.restart, now: at(1)), [
      .send(.setLabel("Bass")),
      .send(.testLevel(port: "es8.out2", volts: nil)),
      .send(.closeCalibration),
      .send(.closeInputTrim),
      .schedule(serial: 1, after: EditorCore.sendDelay),
    ])
    XCTAssertNotNil(c.busy)
    XCTAssertNil(c.busy?.sentAt)
    XCTAssertEqual(c.place, jackOut2, "a restart moves no place")
    // The release's answer re-enters inside the send: busy stays.
    XCTAssertEqual(receive(&c, base { $0.instance.label = "Bass" }, at: 1.01), [])
    XCTAssertNotNil(c.busy, "a cleanup's snapshot is not the restart's answer")
    XCTAssertNil(c.busy?.sentAt)
    XCTAssertEqual(c.tick(serial: 1, now: at(1.05)), [.send(.restart), .schedule(serial: 1, after: EditorCore.busyTimeout)])
    XCTAssertEqual(c.busy?.sentAt, at(1.05))
    XCTAssertEqual(receive(&c, base { $0.instance.label = "Bass" }, at: 1.5), [])
    XCTAssertNil(c.busy, "the restart's answer clears it")
  }

  /// Design §5 Phase F's checklist case, in Core: a test level armed, then an Apply setup the plug-in refuses. The
  /// level is released as busy is raised and never armed again.
  func testAnArmedTestLevelAcrossARefusedApplySetup() {
    var c = core(base(armed))
    _ = c.go(.rack, now: t0)
    _ = c.go(jackOut2, now: t0)
    let apply = EditorCommand.setStudio(studio: "{}", deviceTrimMs: nil, deviceBufferFrames: nil, outputTrims: nil, confirm: false)
    XCTAssertEqual(c.send(apply, now: at(1)),
                   [.send(.testLevel(port: "es8.out2", volts: nil))] + closes + [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertNil(c.busy?.sentAt)
    XCTAssertEqual(receive(&c, base(), at: 1.01), [], "the release's answer")
    XCTAssertNotNil(c.busy)
    XCTAssertEqual(c.tick(serial: 1, now: at(1.05)), [.send(apply), .schedule(serial: 1, after: EditorCore.busyTimeout)])
    XCTAssertNotNil(c.busy?.sentAt)
    XCTAssertEqual(receive(&c, base { $0.commandError = "setStudio: ES-9 is not connected" }, at: 1.6), [])
    XCTAssertNil(c.busy, "the refusal is the answer")
    XCTAssertNil(c.snapshot?.test, "the level stays released")
    XCTAssertEqual(c.place, jackOut2)
    XCTAssertEqual(c.go(.rack, now: at(2)), closes, "no level left to release")
  }

  func testATestLevelReleaseGoesOutWhileBusyAndArmingDoesNot() {
    var c = core(base(armed))
    _ = c.send(.restart, now: t0)   // from the role page: no cleanups
    let busy = c.busy
    XCTAssertEqual(c.setTestLevel(port: "es8.out5", volts: nil, now: t0), [.send(.testLevel(port: "es8.out2", volts: nil))],
                   "the release names the armed port")
    XCTAssertEqual(c.busy, busy, "a release leaves busy alone")
    XCTAssertEqual(c.setTestLevel(port: "es8.out3", volts: 5, now: t0), [], "arming waits for the restart")
  }

  func testAForcedExitWhileBusyCleansUpAndLeavesBusyAlone() {
    var c = core(base())
    _ = c.go(calibrateVoice1, now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.send(.restart, now: at(1)), closes + [.schedule(serial: 1, after: EditorCore.sendDelay)])
    // A state load to CV arrives in the send delay, before the close's answer (the panel still shows).
    let loaded = base { s in self.panel()(&s); s.instance.role = "cv"; s.stateLoads = 1 }
    XCTAssertEqual(receive(&c, loaded, at: 1.01), closes)
    XCTAssertEqual(c.place, .role)
    XCTAssertNotNil(c.busy)
    XCTAssertNil(c.busy?.sentAt)
  }


  // MARK: - Two editors on one rig

  /// Two instances' editors on a scripted plug-in pair sharing one calibration hold: while "Lead" has its panel open,
  /// "Bass"'s Calibrate… is declined locally (no place change); after Lead's Back it opens.
  func testTwoCoresOnOneScriptedRig() {
    var rig = ScriptedRig(base: base())
    var lead = EditorCore(), bass = EditorCore()
    func push(_ t: TimeInterval) {
      receive(&lead, rig.snapshot(instance: 3), at: t)
      receive(&bass, rig.snapshot(instance: 4), at: t)
    }
    func run(_ effects: [EditorCore.Effect], from id: Int, _ t: TimeInterval) {
      for case .send(let cmd) in effects { rig.handle(cmd, from: id) }
      push(t)
    }
    push(0)
    run(lead.go(calibrateVoice1, now: t0), from: 3, 0.1)
    XCTAssertEqual(lead.snapshot?.calibration.voice, 1)
    XCTAssertEqual(bass.go(calibrateVoice1, now: at(1)), [], "Lead holds the run")
    XCTAssertEqual(bass.place, .role)
    XCTAssertEqual(bass.go(.rack, now: at(1)), [], "Bass can still open the rack")
    XCTAssertEqual(bass.go(.role, now: at(1)), [])
    run(lead.go(.role, now: at(2)), from: 3, 2.1)
    XCTAssertNil(rig.holder)
    XCTAssertEqual(bass.go(calibrateVoice1, now: at(3)), [.send(.openCalibration(voice: 1))])
    XCTAssertEqual(bass.place, calibrateVoice1)
  }
}

/// Two instances (3 "Lead", 4 "Bass") of one process: the process-wide calibration hold and each instance's panel, as
/// RackBridge.mm's openCalibration (TakeCalibration) and closeCalibration (AbortCalibration) leave them.
private struct ScriptedRig {
  let base: Snapshot
  var holder: CalibrationHolder?
  var panels: [Int: Int] = [:]
  var errors: [Int: String] = [:]

  init(base: Snapshot) { self.base = base }

  func snapshot(instance id: Int) -> Snapshot {
    var s = base
    s.instanceId = id
    s.instance.label = id == 3 ? "Lead" : "Bass"
    s.calibration.voice = panels[id]
    s.calibration.holder = holder
    s.commandError = errors[id]
    return s
  }

  mutating func handle(_ c: EditorCommand, from id: Int) {
    errors[id] = nil
    switch c {
    case .openCalibration(let v):
      if let h = holder, h.instanceId != id {
        errors[id] = "openCalibration: \(CalibrationText.holder(h))"
        return
      }
      holder = CalibrationHolder(instanceId: id, voice: v, label: id == 3 ? "Lead" : "Bass")
      panels[id] = v
    case .closeCalibration:
      if holder?.instanceId == id { holder = nil }
      panels[id] = nil
    default:
      break
    }
  }
}
