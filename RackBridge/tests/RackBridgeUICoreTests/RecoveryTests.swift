import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase E: what leads to the fix besides the header's notice, from the same predicate
/// (`RackProblem`): the overview's recovery line and button (design §2.2), Edit setup's three numbered lines while the
/// setup's interface is not connected (design §2.4).
final class RecoveryTests: XCTestCase {
  /// snapshot-running (instance 7, the ES-8 behind the Clarett, "dev1", playing), changed by `edit`.
  private func running(_ edit: (inout Snapshot) -> Void = { _ in }) throws -> Snapshot {
    var s = try Fixture.snapshot(Fixture.running)
    edit(&s)
    return s
  }

  private let offline: (inout Snapshot) -> Void = { s in
    s.bridge.state = .stopped
    s.bridge.error = "'Clarett' is not connected"
    s.studio.devices[0].status = "offline"
  }

  func testTheOverviewsRecoveryFollowsTheNotice() throws {
    XCTAssertNil(RackOverview(try running()).recovery, "playing")
    let off = try running(offline)
    let name = off.studio.devices[0].name
    XCTAssertEqual(RackOverview(off).recovery,
                   RackOverview.Recovery(text: "The saved setup plays on \(name), which is not connected. Plug it in, or choose another interface.",
                                         level: .warning, button: "Edit setup", action: .show(.setup(focus: .audioInterface)),
                                         startsRecovery: false))
    let stopped = try running { $0.bridge.state = .error; $0.bridge.error = "could not read the sample rate of 'Clarett'" }
    XCTAssertEqual(RackOverview(stopped).recovery,
                   RackOverview.Recovery(text: "The audio interface is not running: could not read the sample rate of 'Clarett'",
                                         level: .error, button: "Audio and timing", action: .show(.audio(focus: .playing)),
                                         startsRecovery: false))
    let lost = try running { $0.bridge.state = .lost }
    XCTAssertEqual(RackOverview(lost).recovery?.button, "Restart audio")
    XCTAssertEqual(RackOverview(lost).recovery?.action, .restartAudio)
    var none = try running { $0.bridge.state = .stopped; $0.bridge.error = "config: the studio has no device" }
    none.studio.devices = []
    XCTAssertEqual(RackOverview(none).recovery?.button, "Edit setup", "no interface record: Edit setup's Add rows")
    XCTAssertEqual(RackOverview(none).recovery?.action, .show(.setup(focus: .audioInterface)))
    for s in [off, stopped, lost, none, try Fixture.snapshot(Fixture.studioRefused)] {
      let notice = try XCTUnwrap(RackProblem(s)?.notice(rack: true))
      XCTAssertEqual(RackOverview(s).recovery?.action, notice.action, "the notice's own place: \(notice.id)")
    }
  }

  func testEditSetupsNumberedLinesWhileTheInterfaceIsNotConnected() throws {
    let off = try running(offline)
    let draft = HardwareDraft.decode(off.studio.json)
    XCTAssertEqual(SetupSteps.lines(off, draft: draft), [
      "1. Press Change… and choose the interface RackBridge plays on.",
      "2. Under Modules, remove what you do not have and add what you do.",
      "3. Under Live plays on, choose the interface Live plays on. Then press Apply setup.",
    ])
    var empty = draft
    empty.devices = []
    let noInterface = [   // Phase G: a new install's lines
      "1. Below, add the interface RackBridge plays on: an ES-8 or ES-9 with its module in one step, any other as an interface.",
      "2. After adding the interface, add its modules under Modules. Each opens with what it is connected to and the channels it uses: change them if yours differ.",
      "3. Under Live plays on, choose the interface Live plays on. Then press Apply setup.",
    ]
    XCTAssertFalse(HardwarePage.detected(off).isEmpty)
    var nothingConnected = off
    nothingConnected.devices = []
    XCTAssertEqual(SetupSteps.lines(nothingConnected, draft: empty),
                   ["1. Connect the audio interface RackBridge plays on. It is listed below once connected."] + noInterface.dropFirst(),
                   "no interface detected: nothing to press Add on yet")
    XCTAssertEqual(SetupSteps.lines(off, draft: empty), noInterface,
                   "no record in the draft: no Change… to press, and no Modules section yet")
    XCTAssertEqual(SetupSteps.lines(try running(), draft: draft), [], "playing")
    XCTAssertEqual(SetupSteps.lines(try running { offline(&$0); $0.bridge.state = .lost }, draft: draft), [], "lost takes precedence")
    let refused = try Fixture.snapshot(Fixture.studioRefused)
    XCTAssertEqual(SetupSteps.lines(refused, draft: HardwareDraft.decode(refused.studio.json)), [], "refused takes precedence")
    XCTAssertEqual(SetupSteps.lines(try running { $0.bridge.state = .stopped }, draft: draft), [], "stopped, the interface here")
    var none = try running { $0.bridge.state = .stopped }
    none.studio.devices = []
    XCTAssertEqual(SetupSteps.lines(none, draft: empty), noInterface, "no interface in the setup: each line true as it is read (the lines stand inside Audio interface; Modules is not on the page yet)")
  }

  /// Review round 1 of phase E: a recovery asked for from a snapshot that no longer shows the setup refused is not sent;
  /// one sent and refused by the plug-in (another editor repaired the setup first), or a snapshot showing the setup no
  /// longer refused, ends the wait, so another editor's setup puts a held draft in `moved` again.
  func testAStaleRecoveryNeitherGoesOutNorHidesMoved() throws {
    let refused = try Fixture.snapshot(Fixture.studioRefused)
    var repaired = refused
    repaired.studio.refused = nil
    repaired.studio.recovery = nil
    repaired.studio.json = try Fixture.snapshot(Fixture.running).studio.json
    var p = HardwarePage()
    _ = p.follow(refused, busy: false)
    XCTAssertNil(p.askRecovery(repaired), "the setup is not refused: nothing to ask")
    XCTAssertFalse(p.awaitingRecovery)
    // Asked while refused; the plug-in refuses it (the setup was repaired meanwhile) and its snapshot says so.
    XCTAssertEqual(p.askRecovery(refused), .draftFromMigrated)
    var answer = refused
    answer.studio.recovery = nil
    answer.commandError = "draftFromMigrated: the studio is not refused"
    _ = p.follow(answer, busy: false)
    XCTAssertFalse(p.awaitingRecovery, "refused by the plug-in: the wait ends")
    // Asked while refused, a draft of this editor's own held; another editor's repair arrives: moved shows.
    var q = HardwarePage()
    _ = q.follow(refused, busy: false)
    q.edit { $0.liveDevice = DraftLiveDevice() }
    _ = q.askRecovery(refused)
    _ = q.follow(repaired, busy: false)
    XCTAssertFalse(q.awaitingRecovery, "the setup is no longer refused")
    XCTAssertTrue(q.moved(repaired), "another editor's setup under a held draft")
    XCTAssertEqual(q.state(repaired), .moved)
  }
}
