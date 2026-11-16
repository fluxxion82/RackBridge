import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase C (design §2.2, §4.1): a jack's page (`Place.jack(port:)`) is a maintenance place. Entering
/// it opens and arms nothing; leaving it (Back, Previous, Next, a forced exit) releases a test level shown or armed since
/// the last snapshot and sends the two idempotent closes; a restart sent from it is preceded by them; a jack whose port
/// the setup no longer has goes back to the overview. Scripted snapshot sequences, as in EditorCorePlaceTests.
final class EditorCoreJackTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 40_000)
  private func at(_ s: TimeInterval) -> Date { t0.addingTimeInterval(s) }

  /// A Voice instance (3, "Lead") on the migrated ES-8 studio, the inputs on and ES-8 out 2 DMM-trimmed (an input trim
  /// on ES-8 in 1 against out 2 can start).
  private func base(_ edit: (inout Snapshot) -> Void = { _ in }) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.label = "Lead"
    s.instance.role = "voice"
    s.bridge.state = .running
    s.inputs.enabled = true
    s.inputs.on = true
    s.useMigratedStudio()
    s.config.outputTrims["es8.out2"] = OutputTrim(scale: 0.987, offset: 0)
    edit(&s)
    return s
  }

  @discardableResult
  private func receive(_ c: inout EditorCore, _ s: Snapshot, at t: TimeInterval = 0) -> [EditorCore.Effect] {
    c.receive(try! JSONEncoder().encode(s), now: at(t))
  }

  /// A core on `s`, on the jack `port` (through the overview, as the buttons go).
  private func core(_ s: Snapshot, on port: String? = nil) -> EditorCore {
    var c = EditorCore()
    receive(&c, s)
    if let port {
      _ = c.go(.rack, now: t0)
      _ = c.go(.jack(port: port), now: t0)
    }
    return c
  }

  private let closes: [EditorCore.Effect] = [.send(.closeCalibration), .send(.closeInputTrim)]
  private func release(_ port: String) -> EditorCore.Effect { .send(.testLevel(port: port, volts: nil)) }
  private func jack(_ port: String) -> Place { .jack(port: port) }

  func testAJackOpensNothingAndBackSendsTheCloses() {
    var c = core(base())
    XCTAssertEqual(c.go(.rack, now: t0), [])
    XCTAssertEqual(c.go(jack("es8.out2"), now: t0), [], "entering a jack arms and opens nothing")
    XCTAssertEqual(c.place, jack("es8.out2"))
    XCTAssertEqual(c.go(.rack, now: at(1)), closes, "Back: the idempotent closes")
    XCTAssertEqual(c.place, .rack)
  }

  func testAJackTheSetupLacksIsRefused() {
    var c = core(base())
    _ = c.go(.rack, now: t0)
    XCTAssertEqual(c.go(jack("es9.out1"), now: t0), [])
    XCTAssertEqual(c.go(jack(""), now: t0), [])
    XCTAssertEqual(c.place, .rack)
  }

  /// Design §2.2: moving to another jack releases the level of the jack left and never arms one on the jack entered.
  /// The release goes out for a level armed since the last snapshot too; Previous back to the first jack arms nothing.
  func testNextReleasesTheLevelAndArmsNothing() {
    var c = core(base(), on: "es8.out2")
    XCTAssertEqual(c.setTestLevel(port: "es8.out2", volts: 5, now: at(1)), [.send(.testLevel(port: "es8.out2", volts: 5))])
    XCTAssertEqual(c.go(jack("es8.out3"), now: at(1)), [release("es8.out2")] + closes, "Next before the arm's snapshot")
    XCTAssertEqual(c.place, jack("es8.out3"))
    XCTAssertEqual(receive(&c, base(), at: 1.1), [], "the release's snapshot: no level")
    XCTAssertEqual(c.go(jack("es8.out2"), now: at(2)), closes, "Previous: nothing to release, nothing armed")
    XCTAssertEqual(c.place, jack("es8.out2"))
    XCTAssertNil(c.snapshot?.test)
  }

  /// A level the snapshot shows (armed by this editor before it was reopened, say) is released by Next as well.
  func testNextReleasesALevelTheSnapshotShows() {
    var c = core(base { $0.test = TestLevel(port: "es8.out2", volts: -5) }, on: "es8.out2")
    XCTAssertEqual(c.go(jack("es8.out3"), now: at(1)), [release("es8.out2")] + closes)
  }

  /// Jack to jack to Back before any snapshot arrives: one release, for the level armed on the first jack; the later
  /// moves send the closes only (the stale snapshot shows no level and nothing was armed since).
  func testJackToJackToBackBeforeASnapshot() {
    var c = core(base(), on: "es8.out2")
    _ = c.setTestLevel(port: "es8.out2", volts: 5, now: at(1))
    XCTAssertEqual(c.go(jack("es8.out3"), now: at(1)), [release("es8.out2")] + closes)
    XCTAssertEqual(c.go(jack("es8.out4"), now: at(1)), closes)
    XCTAssertEqual(c.go(.rack, now: at(1)), closes)
    XCTAssertEqual(c.place, .rack)
  }

  /// Next during an input trim run ends the run (closeInputTrim: nothing stored) and starts nothing on the next input.
  func testNextEndsARunningInputTrim() {
    var c = core(base(), on: "es8.in1")
    XCTAssertEqual(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: at(1)),
                   [.send(.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2"))])
    let running = base {
      $0.trim = TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .measuring, step: 2)
      $0.studio.ports[1].owner = PortOwner(instanceId: 3, label: "Lead", role: "calibrate", signal: "reference")
    }
    XCTAssertEqual(receive(&c, running, at: 1.1), [])
    XCTAssertEqual(c.go(jack("es8.in2"), now: at(2)), closes, "the run's reference is not a test level: no release")
    XCTAssertEqual(c.place, jack("es8.in2"))
  }

  /// Apply output trim on a jack restarts the audio: the jack's cleanups go out as busy is raised (sentAt nil), the
  /// cleanup's answer leaves busy alone, the trim goes out at the tick and its answer clears busy. The place stays.
  func testApplyOutputTrimFromAJackCleansUpBeforeTheRestart() {
    var c = core(base { $0.test = TestLevel(port: "es8.out3", volts: 5) }, on: "es8.out3")
    let trim = EditorCommand.setOutputTrim(port: "es8.out3", scale: 1.01, offset: 0.001)
    XCTAssertEqual(c.applyOutputTrim(port: "es8.out3", scale: 1.01, offset: 0.001, now: at(1)),
                   [release("es8.out3")] + closes + [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertNil(c.busy?.sentAt)
    XCTAssertEqual(receive(&c, base(), at: 1.01), [], "the release's answer")
    XCTAssertNotNil(c.busy, "a cleanup's snapshot is not the restart's answer")
    XCTAssertEqual(c.tick(serial: 1, now: at(1.05)), [.send(trim), .schedule(serial: 1, after: EditorCore.busyTimeout)])
    XCTAssertEqual(receive(&c, base { $0.config.outputTrims["es8.out3"] = OutputTrim(scale: 1.01, offset: 0.001) }, at: 1.6), [])
    XCTAssertNil(c.busy)
    XCTAssertEqual(c.place, jack("es8.out3"))
  }

  /// Another editor applied a setup without the jack's module: a forced exit to the overview, with the closes (and the
  /// release while the snapshot still shows a level); no flush (the adapter does not flush on snapshots).
  func testAJackWhosePortDisappearsSettlesToTheOverview() {
    var c = core(base(), on: "es5.gate3")
    let withoutEs5 = base { s in s.studio.ports.removeAll { $0.module == "es5" } }
    XCTAssertEqual(receive(&c, withoutEs5, at: 1), closes)
    XCTAssertEqual(c.place, .rack)

    var d = core(base { $0.test = TestLevel(port: "es8.out3", volts: 5) }, on: "es8.out3")
    let renamed = base { s in
      s.test = TestLevel(port: "es8.out3", volts: 5)
      s.studio.ports.removeAll { $0.name == "es8.out3" }
    }
    XCTAssertEqual(receive(&d, renamed, at: 1), [release("es8.out3")] + closes)
    XCTAssertEqual(d.place, .rack)
  }

  /// The rack does not depend on the role: a state load that changes the role keeps the jack and sends nothing (the
  /// plug-in releases the test level and ends a trim run itself on a role change). The role picker is on the instance
  /// level only, so this is the one way the role changes under a jack.
  func testARoleChangingStateLoadKeepsTheJack() {
    var c = core(base { $0.test = TestLevel(port: "es8.out2", volts: 5) }, on: "es8.out2")
    XCTAssertEqual(receive(&c, base { $0.instance.role = "cv"; $0.stateLoads = 1 }, at: 1), [])
    XCTAssertEqual(c.place, jack("es8.out2"))
    XCTAssertEqual(c.go(.rack, now: at(2)), closes)
  }

  /// Turn inputs on from an input's page while the inputs are switched off sends what the Device page's switch sends,
  /// `setInputs(true)`: it saves the switch and restarts nothing (Commands.swift `restartsAudio`), so it goes out at once
  /// with no cleanups and the place stays. `requestInputs` is declined while the switch is off.
  func testTurnInputsOnFromAJackSendsTheSwitchsCommand() {
    var c = core(base { $0.inputs.allowed = false; $0.inputs.enabled = false; $0.inputs.on = false }, on: "es8.in1")
    XCTAssertEqual(c.requestInputs(now: at(1)), [], "declined while the switch is off")
    XCTAssertEqual(c.setInputsAllowed(true, now: at(1)), [.send(.setInputs(true))])
    XCTAssertNil(c.busy)
    XCTAssertEqual(c.place, jack("es8.in1"))
    receive(&c, base { $0.inputs.enabled = false; $0.inputs.on = false }, at: 1.1)
    XCTAssertEqual(c.requestInputs(now: at(2)), [.send(.requestInputs)], "then Turn on asks for them, as on the Device page")
  }

  /// No view offers a move from a jack straight into a calibration page; `go` refuses it (the closes followed at once by
  /// an open would be refused by the plug-in while the ports settle).
  func testNoMoveFromAJackIntoACalibrationPage() {
    var c = core(base { $0.instance.voice.slots[0].pitchPort = "es8.out1" }, on: "es8.out2")
    XCTAssertEqual(c.go(.calibrate(voice: 1), now: at(1)), [])
    XCTAssertEqual(c.place, jack("es8.out2"))
  }

  /// A move from an open calibration page to a jack (the Rack's overview is not in between): the two closes, no
  /// calibration request left, and the snapshot without the panel that follows changes nothing.
  func testAMoveFromAnOpenCalibrationPageToAJack() {
    let panel: (inout Snapshot) -> Void = { s in
      s.calibration.voice = 1
      s.calibration.phase = .idle
      s.calibration.holder = CalibrationHolder(instanceId: s.instanceId, voice: 1, label: s.instance.label)
    }
    let withPanel = base { $0.instance.voice.slots[0].pitchPort = "es8.out1"; panel(&$0) }
    var c = core(withPanel)
    XCTAssertEqual(c.go(.calibrate(voice: 1), now: t0), [], "the panel is open already: shown, not opened again")
    XCTAssertEqual(c.place, .calibrate(voice: 1))
    XCTAssertEqual(c.go(jack("es8.out2"), now: at(1)), closes)
    XCTAssertNil(c.calibrationRequest)
    XCTAssertEqual(c.place, jack("es8.out2"))
    XCTAssertEqual(receive(&c, base { $0.instance.voice.slots[0].pitchPort = "es8.out1" }, at: 1.1), [], "the panel closed: nothing moves")
    XCTAssertEqual(c.place, jack("es8.out2"))
    XCTAssertNil(c.calibrationRequest)
  }
}
