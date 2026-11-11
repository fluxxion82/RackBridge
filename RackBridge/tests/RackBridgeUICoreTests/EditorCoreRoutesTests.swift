import XCTest
@testable import RackBridgeUICore

/// M4: EditorCore's no-op rules for the route, Mixer, inputs and trim commands.
final class EditorCoreRoutesTests: XCTestCase {
  private let now = Date(timeIntervalSinceReferenceDate: 5_000)

  private func core(_ edit: (inout Snapshot) -> Void) -> EditorCore {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.role = "voice"
    s.instance.voice.voices = 2
    s.instance.voice.routes = [RouteSettings(id: 4, source: "es8.in1", dest: "pitch", index: 0, mode: "calibrated",
                                             quantize: false, on: true, amount: 0.1, offset: 0, slewMs: 0)]
    s.bridge.state = .running
    s.inputs.enabled = true
    s.inputs.on = true
    s.useMigratedStudio()   // schema 7: the ports (out 7 reserved for the ES-5's data) and the inputs' channels
    s.config.outputTrims["es8.out2"] = OutputTrim(scale: 0.987, offset: 0)   // ES-8 out 2 has its DMM trim (a trim run's reference)
    edit(&s)
    var c = EditorCore()
    _ = c.receive(try! JSONEncoder().encode(s), now: now)
    return c
  }

  private func sent(_ e: [EditorCore.Effect]) -> EditorCommand? {
    if case .send(let c)? = e.first { return c }
    return nil
  }

  func testAddRoute() {
    var c = core { _ in }
    XCTAssertEqual(sent(c.addRoute(RouteFields(source: "es8.in2", dest: "fine", index: 1), now: now)),
                   .addRoute(RouteFields(source: "es8.in2", dest: "fine", index: 1)))
    XCTAssertTrue(c.addRoute(RouteFields(source: "es8.in2", dest: "fine", index: 3), now: now).isEmpty, "voice 3 is not active")
    XCTAssertTrue(c.addRoute(RouteFields(source: "es8.in2", dest: "cvLevel", index: 1), now: now).isEmpty, "not the Voice role's")
    XCTAssertTrue(c.addRoute(RouteFields(source: "es9.in1", dest: "pitch", index: 0), now: now).isEmpty, "not an input of the device")
    XCTAssertTrue(c.addRoute(RouteFields(dest: "pitch", index: 0), now: now).isEmpty)
    c = core { s in s.instance.voice.routes = (1...8).map { RouteSettings(id: $0) } }
    XCTAssertTrue(c.addRoute(RouteFields(source: "es8.in1", dest: "pitch", index: 0), now: now).isEmpty, "eight at most")
    c = core { s in
      s.instance.role = "mixer"
      s.instance.mixer.outputs = [3]
      s.instance.mixer.routes = (1...4).map { RouteSettings(id: $0, dest: "mixer", index: 3) }
    }
    XCTAssertTrue(c.addRoute(RouteFields(source: "es8.in1", dest: "mixer", index: 3), now: now).isEmpty, "four per output")
  }

  func testAddRouteNeedsAnInstanceSlot() {
    var c = core { s in s.instanceId = 0 }
    XCTAssertTrue(c.addRoute(RouteFields(source: "es8.in2", dest: "fine", index: 1), now: now).isEmpty)
  }

  func testEditRouteSendsOnlyWhatChanges() {
    var c = core { _ in }
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(source: "es8.in1", dest: "pitch", index: 0, on: true, amount: 0.1), now: now).isEmpty,
                  "0.1 is the float the plug-in keeps: no change")
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(on: false), now: now)), .editRoute(id: 4, RouteFields(on: false)))
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(offset: 500), now: now)), .editRoute(id: 4, RouteFields(offset: 120)))
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(mode: "raw", offset: 500), now: now)),
                   .editRoute(id: 4, RouteFields(mode: "raw", offset: 10)), "clamped in the new mode's unit")
    XCTAssertEqual(sent(c.editRoute(id: 4, RouteFields(index: 2), now: now)), .editRoute(id: 4, RouteFields(index: 2)))
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(index: 3), now: now).isEmpty, "voice 3 is not active")
    XCTAssertTrue(c.editRoute(id: 9, RouteFields(on: false), now: now).isEmpty, "unknown id")
    XCTAssertEqual(sent(c.removeRoute(id: 4, now: now)), .removeRoute(id: 4))
    XCTAssertTrue(c.removeRoute(id: 9, now: now).isEmpty)
  }

  func testMixerAndInputs() {
    var c = core { s in
      s.instance.role = "mixer"
      s.instance.mixer.outputs = [3]
    }
    XCTAssertTrue(c.setMixerOutput(slot: 3, port: "es8.out3", now: now).isEmpty, "the slot holds it already")
    XCTAssertEqual(sent(c.setMixerOutput(slot: 3, port: nil, now: now)), .setMixerOutput(slot: 3, port: nil))
    XCTAssertTrue(c.setMixerOutput(slot: 4, port: "es8.out7", now: now).isEmpty, "the ES-5's data")
    XCTAssertTrue(c.setMixerOutput(slot: 4, port: "es5.gate1", now: now).isEmpty, "a gate carries no level")
    XCTAssertEqual(sent(c.setMixerOutput(slot: 3, port: "es8.out5", now: now)), .setMixerOutput(slot: 3, port: "es8.out5"),
                   "another port in a slot (its routes stay)")
    XCTAssertTrue(c.setInputsAllowed(true, now: now).isEmpty)
    XCTAssertTrue(c.requestInputs(now: now).isEmpty, "on and nothing refused")
    let effects = c.setInputsAllowed(false, now: now)
    if case .schedule? = effects.first {} else { XCTFail("setInputs raises the busy state") }
    c = core { s in s.inputs.enabled = false; s.inputs.on = false }
    XCTAssertEqual(sent(c.requestInputs(now: now)), .requestInputs)
    c = core { s in s.inputs.notice = "Inputs need microphone access" }
    XCTAssertEqual(sent(c.requestInputs(now: now)), .requestInputs, "Retry")
    c = core { s in s.inputs.enabled = false; s.inputs.asking = true }
    XCTAssertTrue(c.requestInputs(now: now).isEmpty, "the prompt is up")
    c = core { s in s.inputs.enabled = false; s.inputs.allowed = false }
    XCTAssertTrue(c.requestInputs(now: now).isEmpty, "switched off")
  }

  /// Codex round 2 #2: requested but not active (the latch on, nothing read, a reason, no microphone notice): the
  /// Retry the Inputs section shows goes out; once the inputs are read, or while there is no reason yet, nothing does.
  func testRetryAFailedStart() {
    var c = core { s in s.inputs.enabled = true; s.inputs.on = false; s.inputs.error = "the ES-8 inputs are not float32" }
    XCTAssertNil(c.snapshot?.inputs.notice)
    XCTAssertTrue(InputsModel(c.snapshot!).retry, "the button shows")
    // The plug-in restarts the audio once for this press (Bridge::retryInputs): the busy state, then the send.
    let retry = c.requestInputs(now: now)
    if case .schedule? = retry.first {} else { XCTFail("a failed-start Retry raises the busy state: \(retry)") }
    XCTAssertEqual(c.busy?.command, .requestInputs)
    c = core { s in s.inputs.enabled = true; s.inputs.on = false; s.inputs.error = nil }
    XCTAssertFalse(InputsModel(c.snapshot!).retry)
    XCTAssertTrue(c.requestInputs(now: now).isEmpty, "starting: no reason yet")
    c = core { s in s.inputs.enabled = true; s.inputs.on = false; s.inputs.error = "x"; s.inputs.allowed = false }
    XCTAssertTrue(c.requestInputs(now: now).isEmpty, "switched off")
  }

  /// The other requestInputs cases ask only (no restart): sent at once, no busy state.
  func testAskingRequestInputsDoesNotBlock() {
    var c = core { s in s.inputs.enabled = false; s.inputs.on = false }
    XCTAssertEqual(sent(c.requestInputs(now: now)), .requestInputs)
    XCTAssertNil(c.busy)
  }

  /// Switching the inputs on only saves the config (Bridge::setInputsAllowed): no restart, so no busy state.
  func testSetInputsOnDoesNotBlock() {
    var c = core { s in s.inputs.allowed = false }
    XCTAssertEqual(sent(c.setInputsAllowed(true, now: now)), .setInputs(true))
    XCTAssertNil(c.busy)
    XCTAssertFalse(EditorCommand.setInputs(true).restartsAudio)
    XCTAssertTrue(EditorCommand.setInputs(false).restartsAudio)
  }

  /// route_commands.h admit(): an edit onto a Mixer output already holding four other routes is refused.
  func testEditRouteOntoAFullMixerOutput() {
    var c = core { s in
      s.instance.role = "mixer"
      s.instance.mixer.outputs = [2, 3]
      s.instance.mixer.routes = (1...4).map { RouteSettings(id: $0, dest: "mixer", index: 3) }
        + [RouteSettings(id: 5, dest: "mixer", index: 2)]
    }
    XCTAssertTrue(c.editRoute(id: 5, RouteFields(index: 3), now: now).isEmpty, "out 3 already has four")
    XCTAssertEqual(sent(c.editRoute(id: 1, RouteFields(on: false), now: now)), .editRoute(id: 1, RouteFields(on: false)),
                   "a route already on the full output may still change")
    c = core { s in
      s.instance.role = "mixer"
      s.instance.mixer.outputs = [2, 3]
      s.instance.mixer.routes = (1...3).map { RouteSettings(id: $0, dest: "mixer", index: 3) }
        + [RouteSettings(id: 5, dest: "mixer", index: 2)]
    }
    XCTAssertEqual(sent(c.editRoute(id: 5, RouteFields(index: 3), now: now)), .editRoute(id: 5, RouteFields(index: 3)))
  }

  /// The Retry after a notice shows only where requestInputs would be sent (the shared predicate).
  func testRetryAfterNoticeFollowsTheGuard() {
    var c = core { s in s.inputs.notice = "Inputs need microphone access" }
    XCTAssertTrue(InputsModel(c.snapshot!).retry)
    c = core { s in s.inputs.notice = "Inputs need microphone access"; s.inputs.allowed = false }
    XCTAssertFalse(InputsModel(c.snapshot!).retry, "switched off")
    c = core { s in s.inputs.notice = "Inputs need microphone access"; s.instanceId = 0 }
    XCTAssertFalse(InputsModel(c.snapshot!).retry, "no instance slot")
  }

  func testTrimCommands() {
    var c = core { _ in }
    XCTAssertEqual(sent(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: now)),
                   .startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2"))
    XCTAssertTrue(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out7", now: now).isEmpty, "the ES-5's data")
    XCTAssertTrue(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out4", now: now).isEmpty, "no DMM trim on out 4")
    XCTAssertTrue(c.startInputTrim(inputPort: "es8.in1", referencePort: "es5.gate1", now: now).isEmpty, "not a level output")
    XCTAssertTrue(c.startInputTrim(inputPort: "es9.in1", referencePort: "es8.out2", now: now).isEmpty, "not an input of the device")
    XCTAssertTrue(c.cancelInputTrim(now: now).isEmpty)
    XCTAssertTrue(c.closeInputTrim(now: now).isEmpty, "nothing shown")
    c = core { s in s.trim = TrimRunStatus(inputPort: "es8.in1", referencePort: "es8.out2", phase: .measuring) }
    XCTAssertTrue(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: now).isEmpty)
    XCTAssertEqual(sent(c.cancelInputTrim(now: now)), .cancelInputTrim)
    _ = c.send(.restart, now: now)   // busy
    XCTAssertEqual(c.closeInputTrim(now: now), [.send(.closeInputTrim)], "cleanup goes out while busy")
    c = core { s in s.inputs.on = false }
    XCTAssertTrue(c.startInputTrim(inputPort: "es8.in1", referencePort: "es8.out2", now: now).isEmpty, "the inputs are off")
  }
}
