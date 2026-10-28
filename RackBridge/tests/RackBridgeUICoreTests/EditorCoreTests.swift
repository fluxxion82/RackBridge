import XCTest
@testable import RackBridgeUICore

final class EditorCoreTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 1_000)

  private func at(_ seconds: TimeInterval) -> Date { t0.addingTimeInterval(seconds) }

  private func payload(label: String = "Clock", follows: Bool = true, clockPort: String? = "es5.gate1",
                       trimMs: Double = -0.4) -> Data {
    var s = Snapshot()
    s.instanceId = 1
    s.instance.label = label
    s.instance.labelFollowsTrack = follows
    s.instance.clock.clockPort = clockPort
    s.config.trimMs = trimMs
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
    XCTAssertEqual(c.send(.setPort(.run, "es5.gate2"), now: t0), [.send(.setPort(.run, "es5.gate2"))])
    XCTAssertNil(c.busy)
    _ = c.send(.restart, now: t0)
    XCTAssertEqual(c.send(.setPort(.run, "es5.gate3"), now: t0), [])
    XCTAssertEqual(c.send(.restart, now: t0), [])
    XCTAssertEqual(c.busy?.serial, 1)
  }

  // MARK: - Decode errors

  func testAnUnreadableSnapshotDisablesTheEditorAndIsLoggedOnce() {
    var c = ready(label: "Kept")
    let first = c.receive(Data(#"{"schema":2}"#.utf8))
    XCTAssertEqual(first, [.log("RackBridge editor: the plug-in sent snapshot schema 2; this editor reads schema 1")])
    XCTAssertEqual(c.decodeError, "the plug-in sent snapshot schema 2; this editor reads schema 1")
    XCTAssertFalse(c.editable)
    XCTAssertEqual(c.snapshot?.instance.label, "Kept", "the last good snapshot stays (shown disabled)")
    XCTAssertEqual(c.receive(Data(#"{"schema":2}"#.utf8)), [], "the same error is not logged every 250 ms")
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
    // The field of a following label is empty (the track name is its placeholder): clicking in and out, or
    // typing and deleting again, re-claims nothing.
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
    XCTAssertEqual(none.setPort(.clock, "es5.gate1", now: t0), [], "no snapshot yet")
    var c = ready()
    XCTAssertEqual(c.setPort(.clock, "es5.gate1", now: t0), [])
    XCTAssertEqual(c.setPort(.run, nil, now: t0), [])
    XCTAssertEqual(c.setPort(.clock, nil, now: t0), [.send(.setPort(.clock, nil))])
    XCTAssertEqual(c.setPort(.run, "es5.gate2", now: t0), [.send(.setPort(.run, "es5.gate2"))])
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
