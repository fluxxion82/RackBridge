import XCTest
@testable import RackBridgeUICore

/// `EditorCore`'s calibration rules: which panel commands go out, which are no-ops, and the silence timer.
final class EditorCoreCalibrationTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 1_000)

  private func core(_ edit: (inout Snapshot) -> Void) -> EditorCore {
    var s = Snapshot()
    s.instanceId = 4
    s.instance.role = "voice"
    s.instance.voice.voices = 2
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.bridge.state = .running
    s.calibrations = ["Old"]
    edit(&s)
    var c = EditorCore()
    _ = c.receive(try! JSONEncoder().encode(s), now: t0)
    return c
  }

  private func open(_ phase: CalibrationPhase, listen: String? = "steady") -> (inout Snapshot) -> Void {
    { s in
      s.calibration.voice = 1
      s.calibration.phase = phase
      s.calibration.inputs = [InputDevice(device: "ES-8", uid: "es8", channels: ["In 1", "In 2"])]
      if let state = listen {
        s.calibration.listen = ListenStatus(uid: "es8", channel: 1, level: 0.3, peaks: [], hz: 261.6, clarity: 0.97, state: state)
      }
      if phase == .result { s.calibration.result = CalibrationResultStatus() }
    }
  }

  func testOpenCalibration() {
    var c = core { _ in }
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [.send(.openCalibration(voice: 1))])
    XCTAssertEqual(c.openCalibration(voice: 2, now: t0), [], "voice 2 has no pitch port")
    XCTAssertEqual(c.openCalibration(voice: 3, now: t0), [], "only two voices")
    c = core { $0.instance.role = "cv" }
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [], "not a Voice")
    c = core(open(.listen))
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [], "already open for voice 1")
    c = core { s in self.open(.aborted, listen: nil)(&s); s.calibration.error = "cancelled" }
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [.send(.openCalibration(voice: 1))], "start over")
    var empty = EditorCore()
    XCTAssertEqual(empty.openCalibration(voice: 1, now: t0), [], "no snapshot")
  }

  func testSetListenInput() {
    var c = core(open(.idle, listen: nil))
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 1), now: t0),
                   [.send(.setListenInput(uid: "es8", channel: 1))])
    c = core(open(.listen))
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 1), now: t0), [], "already there")
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 2), now: t0),
                   [.send(.setListenInput(uid: "es8", channel: 2))])
    c = core { s in self.open(.listen)(&s); s.calibration.error = "captureFailed" }
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 1), now: t0),
                   [.send(.setListenInput(uid: "es8", channel: 1))], "Retry after an error")
    c = core { s in self.open(.idle, listen: nil)(&s); s.calibration.asking = true }
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 1), now: t0), [], "the prompt is up")
    for phase in [CalibrationPhase.scout, .fine, .result] {
      c = core(open(phase))
      XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 2), now: t0), [], "\(phase)")
    }
    c = core { s in self.open(.aborted, listen: nil)(&s); s.calibration.error = "cancelled" }
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 1), now: t0),
                   [.send(.setListenInput(uid: "es8", channel: 1))], "after Cancel: listening again re-takes the voice")
    c = core { _ in }
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 1), now: t0), [], "closed")
  }

  func testStartCancelSaveClose() {
    var c = core(open(.listen))
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -12, hi: 7.5, now: t0),
                   [.send(.startCalibration(name: "VCO", a4: 440, lo: -9, hi: 7.5))], "the range is clamped to ±9 V")
    XCTAssertEqual(c.startCalibration(name: "Old", a4: 440, lo: -4, hi: 7.5, now: t0), [], "the name exists")
    XCTAssertEqual(c.startCalibration(name: "Old ", a4: 440, lo: -4, hi: 7.5, now: t0), [], "the name exists, trimmed")
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 500, lo: -4, hi: 7.5, now: t0), [], "A4 out of range")
    c = core(open(.listen))
    XCTAssertEqual(c.startCalibration(name: " VCO 2 ", a4: 440, lo: -4, hi: 7.5, now: t0),
                   [.send(.startCalibration(name: "VCO 2", a4: 440, lo: -4, hi: 7.5))], "the name goes out trimmed")
    c = core(open(.listen, listen: "clipping"))
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0).count, 1, "clipping may start")
    for state in ["silent", "unsteady"] {
      c = core(open(.listen, listen: state))
      XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0), [], state)
    }
    XCTAssertEqual(c.cancelCalibration(now: t0), [], "nothing to cancel while listening")
    c = core(open(.fine))
    XCTAssertEqual(c.cancelCalibration(now: t0), [.send(.cancelCalibration)])
    XCTAssertEqual(c.saveCalibration(use: true, now: t0), [], "no result yet")
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0), [], "a sweep runs")
    c = core(open(.result, listen: nil))
    XCTAssertEqual(c.saveCalibration(use: true, now: t0), [.send(.saveCalibration(use: true))])
    XCTAssertEqual(c.saveCalibration(use: false, now: t0), [.send(.saveCalibration(use: false))])
    // A Save refused with "name in use" is retried under another name; the library's rules still apply.
    XCTAssertEqual(c.saveCalibration(use: true, name: "VCO 2", now: t0), [.send(.saveCalibration(use: true, name: "VCO 2"))])
    XCTAssertEqual(c.saveCalibration(use: true, name: "Old", now: t0), [], "the name exists")
    XCTAssertEqual(c.saveCalibration(use: true, name: ".hidden", now: t0), [], "not a valid name")
    XCTAssertEqual(c.saveCalibration(use: false, name: " VCO 3  ", now: t0),
                   [.send(.saveCalibration(use: false, name: "VCO 3"))], "saved under the trimmed name")
    XCTAssertEqual(c.saveCalibration(use: true, name: "Old ", now: t0), [], "the trimmed name exists")
    XCTAssertEqual(c.closeCalibration(now: t0), [.send(.closeCalibration)])
    c = core { _ in }
    XCTAssertEqual(c.closeCalibration(now: t0), [], "closed already")
  }

  func testSelectCalibration() {
    var c = core { _ in }
    XCTAssertEqual(c.selectCalibration(nil, now: t0), [], "nothing shown already")
    XCTAssertEqual(c.selectCalibration("Old", now: t0), [.send(.selectCalibration("Old"))])
    c = core { $0.calibration.library = LibraryTableStatus(name: "Old") }
    XCTAssertEqual(c.selectCalibration("Old", now: t0), [])
    XCTAssertEqual(c.selectCalibration(nil, now: t0), [.send(.selectCalibration(nil))])
  }

  func testTheSilenceTimer() {
    var s = Snapshot()
    open(.listen, listen: "silent")(&s)
    var c = EditorCore()
    let silent = try! JSONEncoder().encode(s)
    _ = c.receive(silent, now: t0)
    XCTAssertEqual(c.silentSince, t0)
    _ = c.receive(silent, now: t0.addingTimeInterval(0.25))
    XCTAssertEqual(c.silentSince, t0, "still the first silent snapshot's time")
    s.calibration.listen?.state = "steady"
    _ = c.receive(try! JSONEncoder().encode(s), now: t0.addingTimeInterval(0.5))
    XCTAssertNil(c.silentSince)
    s.calibration.listen?.state = "silent"
    s.calibration.phase = .fine
    _ = c.receive(try! JSONEncoder().encode(s), now: t0.addingTimeInterval(0.75))
    XCTAssertNil(c.silentSince, "only while listening")
  }

  func testOpenFollowsTheVoiceButton() {
    var c = core { $0.bridge.state = .stopped }
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [], "bridge stopped (openRefusal)")
    c = core(open(.fine))
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [], "the swept voice is refused too (openRefusal)")
    c = core { s in self.open(.scout)(&s); s.calibration.voice = 2 }
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [], "another voice sweeping")
    c = core { $0.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Bass") }
    XCTAssertEqual(c.openCalibration(voice: 1, now: t0), [], "another instance holds the run")
  }

  /// The plug-in reports an accepted Start as scout while its calibrator still listens (the listen block stays, no
  /// sweep yet): the editor treats it as a sweep at once, as the plug-in's Cancel and openRefusal do.
  func testAnAcceptedStartBeforeItsFirstStepIsASweep() throws {
    var c = core { s in self.open(.scout)(&s); s.instance.voice.slots[1].pitchPort = "es8.out2" }
    XCTAssertNil(c.snapshot?.calibration.sweep)
    XCTAssertEqual(c.cancelCalibration(now: t0), [.send(.cancelCalibration)])
    XCTAssertEqual(c.openCalibration(voice: 2, now: t0), [], "voice 1 is calibrating")
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 2), now: t0), [])
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0), [])
    let s = try XCTUnwrap(c.snapshot)
    XCTAssertEqual(VoiceCalibration.button(s, voice: 2).caption, "voice 1 is calibrating")
    let model = CalibrationPanelModel(snapshot: s, lastUsed: nil, silentFor: 0)
    XCTAssertEqual(model.stage, .sweeping)
    XCTAssertTrue(model.canCancel)
    XCTAssertNil(model.progressLine, "no step yet")
  }

  func testSetListenInputRefusesWhatListenRefusalRefuses() {
    var c = core(open(.listen))
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "nope", channel: 1), now: t0), [], "no such device")
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 3), now: t0), [], "the device has two channels")
    c = core { s in self.open(.aborted, listen: nil)(&s); s.calibration.error = "cancelled" }
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 3), now: t0).count, 1,
                   "an aborted panel's inputs are listed again at the plug-in")
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "", channel: 1), now: t0), [])
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 257), now: t0), [])
  }

  /// On an aborted panel HandleCommand's re-listen runs TakeCalibration, which applies openRefusal (the voice button's
  /// checks), and the calibrator's own abort shows as "aborted" without a reason until the plug-in's hop has run.
  func testAnAbortedPanelListensAgainOnlyWhereTheVoiceButtonAllows() {
    let es8 = ListenInput(uid: "es8", channel: 1)
    func aborted(_ edit: @escaping (inout Snapshot) -> Void) -> EditorCore {
      core { s in self.open(.aborted, listen: nil)(&s); s.calibration.error = "bridgeStopped"; edit(&s) }
    }
    var c = aborted { _ in }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [.send(.setListenInput(uid: "es8", channel: 1))])
    c = aborted { $0.bridge.state = .stopped }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [], "bridge stopped")
    c = aborted { $0.instance.role = "cv" }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [], "not a Voice")
    c = aborted { $0.instance.voice.slots[0].pitchPort = nil }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [], "no pitch port")
    c = aborted { $0.calibration.holder = CalibrationHolder(instanceId: 9, voice: 2, label: "Lead") }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [], "another instance holds the run")
    c = aborted { $0.calibration.holder = CalibrationHolder(instanceId: 4, voice: 1, label: "Bass") }
    XCTAssertEqual(c.setListenInput(es8, now: t0).count, 1, "our own hold")
    c = aborted { $0.calibration.error = nil }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [], "the calibrator's abort, before the plug-in's hop")
    c = core { s in self.open(.unknown, listen: nil)(&s) }
    XCTAssertEqual(c.setListenInput(es8, now: t0), [], "an unknown phase")
  }

  /// The silence is the listened input's: moving to another input starts the second again.
  func testTheSilenceTimerRestartsWithTheInput() throws {
    var s = Snapshot()
    open(.listen)(&s)
    s.calibration.listen?.state = "silent"
    var c = EditorCore()
    _ = c.receive(try JSONEncoder().encode(s), now: t0)
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(2))
    XCTAssertEqual(c.silentSince, t0)
    s.calibration.listen?.channel = 2
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(2.2))
    XCTAssertEqual(c.silentSince, t0.addingTimeInterval(2.2), "another channel: silent for 0 s")
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(2.4))
    XCTAssertEqual(c.silentSince, t0.addingTimeInterval(2.2))
  }

  /// HandleCommand refuses setListenInput on a held panel with an accepted sweep, whose phase still reads listen.
  func testListenWaitsForAnAcceptedSweep() throws {
    var s = Snapshot()
    s.instanceId = 4
    s.instance.role = "voice"
    s.instance.voice.slots[0].pitchPort = "es8.out1"
    s.bridge.state = .running
    open(.listen)(&s)
    let listening = try JSONEncoder().encode(s)
    var c = EditorCore()
    _ = c.receive(listening, now: t0)
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0).count, 1)
    XCTAssertTrue(c.startPending)
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 2), now: t0), [], "the sweep is accepted")
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0), [], "once")
    let model = CalibrationPanelModel(snapshot: try XCTUnwrap(c.snapshot), lastUsed: nil, silentFor: 0,
                                      startPending: c.startPending)
    XCTAssertFalse(model.listenEnabled(for: ListenInput(uid: "es8", channel: 2)))
    XCTAssertFalse(model.canStart)
    _ = c.receive(listening, now: t0.addingTimeInterval(1))
    XCTAssertTrue(c.startPending, "still listening inside the window")
    s.calibration.phase = .scout
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(1.2))
    XCTAssertFalse(c.startPending, "the sweep shows")
    // A refused Start leaves the panel listening: the window lapses.
    s.calibration.phase = .listen
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(2))
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0.addingTimeInterval(2)).count, 1)
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(4.5))
    XCTAssertFalse(c.startPending)
    XCTAssertEqual(c.setListenInput(ListenInput(uid: "es8", channel: 2), now: t0.addingTimeInterval(4.5)).count, 1)
  }

  /// The plug-in refuses Start while the microphone prompt is up (RackBridge.mm startCalibration): the
  /// snapshot-listen fixture's listen + steady + asking state.
  func testStartWaitsForThePermissionPrompt() throws {
    var s = try Fixture.snapshot(Fixture.listen)
    XCTAssertTrue(s.calibration.asking)
    XCTAssertEqual(s.calibration.listen?.state, "steady")
    var c = EditorCore()
    _ = c.receive(try JSONEncoder().encode(s), now: t0)
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0), [], "the prompt is up")
    XCTAssertFalse(c.startPending)
    s.calibration.asking = false
    _ = c.receive(try JSONEncoder().encode(s), now: t0.addingTimeInterval(0.1))
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0.addingTimeInterval(0.1)).count, 1)
  }

  /// Leaving the Calibrate page during a restart's send delay still closes the panel: closeCalibration is cleanup,
  /// not a restart, and passes the busy state; other panel commands stay refused.
  func testCloseGoesOutWhileBusy() {
    var c = core(open(.listen))
    XCTAssertEqual(c.send(.restart, now: t0), [.schedule(serial: 1, after: EditorCore.sendDelay)])
    XCTAssertNotNil(c.busy)
    XCTAssertEqual(c.startCalibration(name: "VCO", a4: 440, lo: -4, hi: 7.5, now: t0), [], "refused while busy")
    XCTAssertEqual(c.closeCalibration(now: t0), [.send(.closeCalibration)])
    XCTAssertNotNil(c.busy, "the restart still goes out")
    XCTAssertEqual(c.tick(serial: 1, now: t0.addingTimeInterval(EditorCore.sendDelay)).first, .send(.restart))
  }
}
