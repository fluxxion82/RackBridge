import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase B (design §4.1): the calibration page of one voice (`Place.calibrate(voice:)`) with its
/// request (requested, open, refused), the forced exits that end it, and the tables (`Place.tables`). Scripted snapshot
/// sequences, as in EditorCorePlaceTests (which covers the rules every calibration place shares: Back's closes, a
/// declined open, the role changes, an undo, two cores on one rig, busy).
final class EditorCoreCalibratePageTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 30_000)
  private func at(_ s: TimeInterval) -> Date { t0.addingTimeInterval(s) }

  /// A Voice instance (3, "Lead") on the migrated ES-8 studio with two voices: voice 1 on ES-8 out 1, voice 2 on ES-8
  /// out 3; both can calibrate.
  private func base(_ edit: (inout Snapshot) -> Void = { _ in }) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.label = "Lead"
    s.instance.role = "voice"
    s.instance.voice.voices = 2
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.instance.voice.slots[1].pitchPort = "es8.out3"
    s.bridge.state = .running
    s.useMigratedStudio()
    edit(&s)
    return s
  }

  /// This instance's panel for `voice`, holding the process's run (an aborted panel holds nothing: AbortCalibration
  /// gives the hold back and keeps the panel).
  private func panel(_ voice: Int = 1, _ phase: CalibrationPhase = .idle) -> (inout Snapshot) -> Void {
    { s in
      s.calibration.voice = voice
      s.calibration.phase = phase
      s.calibration.holder = phase == .aborted ? nil
        : CalibrationHolder(instanceId: s.instanceId, voice: voice, label: s.instance.label)
    }
  }

  private let bass = CalibrationHolder(instanceId: 4, voice: 2, label: "Bass")
  /// The plug-in's answer to an open while "Bass" holds the run (RackBridge.mm: "openCalibration: " + openRefusal).
  private var refused: (inout Snapshot) -> Void {
    { [bass] s in
      s.commandError = "openCalibration: voice 2 of 'Bass' is calibrating"
      s.calibration.holder = bass
    }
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

  /// Leaving a calibration place with no level armed: the two closes, sent whatever the snapshot shows (idempotent).
  private let closes: [EditorCore.Effect] = [.send(.closeCalibration), .send(.closeInputTrim)]

  // MARK: - The request

  func testCalibrateRequestsThePanelAndItsSnapshotOpensThePage() {
    var c = core(base())
    XCTAssertEqual(c.go(.calibrate(voice: 2), now: t0), [.send(.openCalibration(voice: 2))])
    XCTAssertEqual(c.place, .calibrate(voice: 2))
    XCTAssertEqual(c.calibrationRequest, .requested)
    XCTAssertEqual(receive(&c, base(), at: 0.05), [], "neither the panel nor a refusal: still opening")
    XCTAssertEqual(c.calibrationRequest, .requested)
    XCTAssertEqual(receive(&c, base(panel(2)), at: 0.1), [])
    XCTAssertEqual(c.calibrationRequest, .open)
    XCTAssertEqual(c.place, .calibrate(voice: 2))
  }

  func testAPanelOpenForTheVoiceAlreadyIsOpenAtOnce() {
    var c = core(base(panel(1)))
    XCTAssertEqual(c.go(.calibrate(voice: 1), now: t0), [], "nothing to send")
    XCTAssertEqual(c.calibrationRequest, .open)
  }

  func testTheRefusalIsLatchedUntilThePageIsLeft() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    XCTAssertEqual(receive(&c, base(refused), at: 0.1), [])
    XCTAssertEqual(c.calibrationRequest, .refused("voice 2 of 'Bass' is calibrating"))
    XCTAssertEqual(c.place, .calibrate(voice: 1), "the page stays and says why")
    // Another command succeeds: its snapshot has no commandError; the page keeps the refusal.
    XCTAssertEqual(c.selectCalibration("VCO-6", now: at(1)), [.send(.selectCalibration("VCO-6"))])
    XCTAssertEqual(receive(&c, base { $0.calibration.holder = self.bass }, at: 1.1), [])
    XCTAssertEqual(c.calibrationRequest, .refused("voice 2 of 'Bass' is calibrating"))
    XCTAssertEqual(c.go(.role, now: at(2)), closes, "no panel, no run: the closes are no-ops at the plug-in")
    XCTAssertNil(c.calibrationRequest)
    XCTAssertEqual(c.place, .role)
  }

  /// A refused re-open of an aborted panel leaves that panel showing beside the refusal: the refusal wins, and Back
  /// closes the panel.
  func testARefusedReopenOfAnAbortedPanelIsRefused() {
    let aborted = base { s in
      self.panel(1, .aborted)(&s)
      s.calibration.error = "deviceRestarted"
    }
    var c = core(aborted)
    XCTAssertEqual(c.go(.calibrate(voice: 1), now: t0), [.send(.openCalibration(voice: 1))], "an aborted panel opens again")
    var answer = aborted
    answer.commandError = "openCalibration: the ports are being updated; try again"
    XCTAssertEqual(receive(&c, answer, at: 0.1), [])
    XCTAssertEqual(c.calibrationRequest, .refused("the ports are being updated; try again"))
    XCTAssertEqual(c.go(.role, now: at(1)), closes)
  }

  /// A refusal left in the plug-in by an earlier editor (`mCommandError` outlives the editor window) is in the snapshot
  /// held when the page is requested. It decides nothing: only snapshots received after the request do, and the plug-in
  /// overwrites `commandError` with the new command's answer before it pushes that command's snapshot, inside the send
  /// (no other snapshot can come between: `go` and the send run in one turn of the main thread). A fresh refusal with
  /// the same text is still a refusal.
  func testAStaleRefusalInTheHeldSnapshotDecidesNothing() {
    let stale = base { $0.commandError = "openCalibration: voice 2 of 'Bass' is calibrating" }
    var c = core(stale)
    XCTAssertEqual(c.go(.calibrate(voice: 1), now: t0), [.send(.openCalibration(voice: 1))])
    XCTAssertEqual(c.calibrationRequest, .requested, "the held snapshot's refusal is not this request's")
    XCTAssertEqual(receive(&c, base(panel(1)), at: 0.1), [])
    XCTAssertEqual(c.calibrationRequest, .open)

    var d = core(stale)
    _ = d.go(.calibrate(voice: 1), now: t0)
    XCTAssertEqual(receive(&d, base(refused), at: 0.1), [])
    XCTAssertEqual(d.calibrationRequest, .refused("voice 2 of 'Bass' is calibrating"), "the same text, refused again")
  }

  func testNoDirectMoveBetweenTwoVoicesPages() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.go(.calibrate(voice: 2), now: at(1)), [])
    XCTAssertEqual(c.place, .calibrate(voice: 1))
    XCTAssertEqual(c.calibrationRequest, .open)
  }

  // MARK: - Forced exits

  /// Save (the plug-in closes the panel once the table is written), Discard and Close end the panel: the page has
  /// nothing left to show and goes back to the Voice page, with the closes like any exit (no-ops by then).
  func testAPanelThatEndsTakesThePageBackToTheVoicePage() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(panel(1, .result)), at: 0.1)
    XCTAssertEqual(receive(&c, base(), at: 1), closes, "the saved panel closed")
    XCTAssertEqual(c.place, .role)
    XCTAssertNil(c.calibrationRequest)
  }

  /// A Save the plug-in refuses (RackBridge.mm saveCalibration: a name taken, a write failure) keeps the result and the
  /// panel and answers with a commandError: the page stays; the next Save that goes through ends the panel.
  func testARefusedSaveKeepsTheResultAndThePage() {
    let onResult: (inout Snapshot) -> Void = { s in
      self.panel(1, .result)(&s)
      s.calibration.result = CalibrationResultStatus()
    }
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(onResult), at: 0.1)
    XCTAssertEqual(c.calibrationRequest, .open)
    XCTAssertEqual(c.saveCalibration(use: false, now: at(1)), [.send(.saveCalibration(use: false, name: nil))])
    let refusedSave = base { s in
      onResult(&s)
      s.commandError = "saveCalibration: a table named \"Lead\" exists"
    }
    XCTAssertEqual(receive(&c, refusedSave, at: 1.1), [])
    XCTAssertEqual(c.calibrationRequest, .open)
    XCTAssertEqual(c.place, .calibrate(voice: 1))
    XCTAssertEqual(CalibratePage.of(voice: 1, request: c.calibrationRequest, snapshot: refusedSave), .panel)
    _ = c.saveCalibration(use: false, now: at(2))
    XCTAssertEqual(receive(&c, base(), at: 2.1), closes)
    XCTAssertEqual(c.place, .role)
  }

  func testThePanelsCloseReturnsToTheVoicePageWithItsSnapshot() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.closeCalibration(now: at(1)), [.send(.closeCalibration)], "the panel's Close")
    XCTAssertEqual(c.place, .calibrate(voice: 1), "the place follows the snapshot, not the button")
    XCTAssertEqual(receive(&c, base(), at: 1.1), closes)
    XCTAssertEqual(c.place, .role)
  }

  func testAnotherVoicesPanelEndsThePage() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(panel(1)), at: 0.1)
    XCTAssertEqual(receive(&c, base(panel(2)), at: 1), closes)
    XCTAssertEqual(c.place, .role)
  }

  /// The voices change under an open page (a state load of the same role with fewer voices): the plug-in ends the run
  /// ("voicesChanged") and keeps the aborted panel, which stays with its message until Back.
  func testAnAbortedPanelOfARemovedVoiceStaysUntilBack() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 2), now: t0)
    receive(&c, base(panel(2)), at: 0.1)
    let fewer = base { s in
      self.panel(2, .aborted)(&s)
      s.calibration.error = "voicesChanged"
      s.instance.voice.voices = 1
      s.stateLoads = 1
    }
    XCTAssertEqual(receive(&c, fewer, at: 1), [])
    XCTAssertEqual(c.place, .calibrate(voice: 2))
    XCTAssertEqual(c.go(.role, now: at(2)), closes)
  }

  /// A page still opening, or refused, whose voice is no longer active and shows no panel has nothing to show: back to
  /// the Voice page, with the closes.
  func testAPageOfAVoiceNoLongerActiveWithoutAPanelGoesBack() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 2), now: t0)
    receive(&c, base(refused), at: 0.1)
    XCTAssertEqual(c.calibrationRequest, .refused("voice 2 of 'Bass' is calibrating"))
    XCTAssertEqual(receive(&c, base { $0.instance.voice.voices = 1; $0.stateLoads = 1 }, at: 1), closes)
    XCTAssertEqual(c.place, .role)
    c = core(base())
    _ = c.go(.calibrate(voice: 2), now: t0)
    XCTAssertEqual(receive(&c, base { $0.instance.voice.voices = 1 }, at: 0.1), closes, "still opening, the voice gone")
    XCTAssertEqual(c.place, .role)
  }

  /// A restart sent from the page (a notice's Restart audio) is preceded by the page's cleanups as busy is raised; the
  /// close's snapshot shows no panel, so the page goes back to the Voice page while busy stays raised for the restart.
  func testARestartFromThePageClosesThePanelAndReturns() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.send(.restart, now: at(1)), closes + [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertEqual(c.place, .calibrate(voice: 1), "a restart moves no place by itself")
    XCTAssertEqual(receive(&c, base(), at: 1.01), closes, "the close's answer: a forced exit, the closes again (no-ops)")
    XCTAssertEqual(c.place, .role)
    XCTAssertNotNil(c.busy)
    XCTAssertNil(c.busy?.sentAt, "a cleanup's snapshot is not the restart's answer")
    XCTAssertEqual(c.tick(serial: 1, now: at(1.05)), [.send(.restart), .schedule(serial: 1, after: EditorCore.busyTimeout)])
  }

  func testARoleChangeByTheUserLeavesThePageAndItsRequest() {
    var c = core(base())
    _ = c.go(.calibrate(voice: 1), now: t0)
    receive(&c, base(panel()), at: 0.1)
    XCTAssertEqual(c.setRole("cv", now: at(1)), closes + [.send(.setRole("cv"))])
    XCTAssertEqual(c.place, .role)
    XCTAssertNil(c.calibrationRequest)
  }

  // MARK: - The tables

  /// Manage calibration tables… and Back: an instance place that holds no session: nothing sent either way, no request.
  func testTheTablesSendNothingOnTheWayInOrOut() {
    var c = core(base())
    XCTAssertEqual(c.go(.tables, now: t0), [])
    XCTAssertEqual(c.place, .tables)
    XCTAssertNil(c.calibrationRequest)
    XCTAssertEqual(c.depart(from: .tables), [])
    XCTAssertEqual(c.go(.role, now: t0), [])
    XCTAssertEqual(c.place, .role)
  }

  func testTheTablesLeaveOnARoleChange() {
    var c = core(base())
    _ = c.go(.tables, now: t0)
    XCTAssertEqual(c.setRole("cv", now: at(1)), [.send(.setRole("cv"))], "no cleanups: the tables hold nothing")
    XCTAssertEqual(c.place, .role)
    c = core(base())
    _ = c.go(.tables, now: t0)
    XCTAssertEqual(receive(&c, base { $0.stateLoads = 1 }, at: 1), [])
    XCTAssertEqual(c.place, .tables, "a same-role load changes no place")
    XCTAssertEqual(receive(&c, base { $0.stateLoads = 2; $0.instance.role = "cv" }, at: 2), [])
    XCTAssertEqual(c.place, .role)
  }

  /// A rescan, a delete (refused here) or an import on the tables page is an ordinary command: it moves no place.
  func testTableCommandsMoveNoPlace() {
    var c = core(base())
    _ = c.go(.tables, now: t0)
    XCTAssertEqual(c.send(.rescanCalibrations, now: at(1)), [.send(.rescanCalibrations)])
    XCTAssertEqual(c.send(.deleteCalibration("VCO-6"), now: at(1)), [.send(.deleteCalibration("VCO-6"))])
    XCTAssertEqual(receive(&c, base { $0.commandError = "deleteCalibration: no table \"VCO-6\"" }, at: 1.1), [])
    XCTAssertEqual(c.place, .tables)
  }
}
