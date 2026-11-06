import XCTest
@testable import RackBridgeUICore

/// M6 (owner decision 9; fable round 1 #3): the editor's own undo: each entry is the role's modulation state (generators
/// and routes) before an edit, and after it once undone; a gesture is one entry.
final class EditHistoryTests: XCTestCase {
  private func state(attack: Double, routes: [RouteSettings] = []) -> ModulationState {
    var m = ModulatorSettings()
    m.env[0].attackMs = attack
    return ModulationState(mod: m, routes: routes)
  }

  func testAStateComesFromTheSnapshotsRole() throws {
    let s = try Fixture.snapshot(Fixture.modulators)   // Voice: Env 1 Gate, A 2 ms; route 1 lfo1 -> fine
    let m = ModulationState(s)
    XCTAssertEqual(m.mod, RouteText.modulators(s))
    XCTAssertEqual(m.routes, RouteText.routes(s))
    XCTAssertEqual(m.mod.env[0].attackMs, 2)
    XCTAssertEqual(EditKey.of(.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 50))), "env1.attackMs")
    XCTAssertNil(EditKey.of(.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 50, sustain: 1))))
    XCTAssertEqual(EditKey.of(.editRoute(id: 3, RouteFields(amount: 0.1))), "route3.amount")
    XCTAssertNil(EditKey.of(.removeRoute(id: 3)))
  }

  /// A gesture (one drag of one knob) is one entry, however long it pauses; two gestures are two, however close; a key,
  /// a scroll or a typed value is an entry of its own. Undo restores the state before; redo the state undo replaced.
  func testUndoRedoAndOneGestureIsOneEntry() {
    var h = EditHistory()
    XCTAssertFalse(h.canUndo)
    XCTAssertNil(h.undo(current: state(attack: 10)))
    h.record(before: state(attack: 10), key: "env1.attackMs", gesture: 1)
    h.record(before: state(attack: 20), key: "env1.attackMs", gesture: 1)
    h.record(before: state(attack: 30), key: "env1.attackMs", gesture: 1)
    XCTAssertEqual(h.done.count, 1, "one drag, however long it pauses")
    h.record(before: state(attack: 40), key: "env1.attackMs", gesture: 2)
    XCTAssertEqual(h.done.count, 2, "the next drag is another entry, however soon it starts")
    h.record(before: state(attack: 50), key: "env1.attackMs", gesture: nil)
    h.record(before: state(attack: 51), key: "env1.attackMs", gesture: nil)
    XCTAssertEqual(h.done.count, 4, "a key, a scroll or a typed value is an entry each")
    XCTAssertEqual(h.undo(current: state(attack: 52)), state(attack: 51))
    XCTAssertEqual(h.undo(current: state(attack: 51)), state(attack: 50))
    XCTAssertEqual(h.undo(current: state(attack: 50)), state(attack: 40))
    XCTAssertEqual(h.undo(current: state(attack: 40)), state(attack: 10), "the drag's state before it began")
    XCTAssertNil(h.undo(current: state(attack: 10)))
    XCTAssertEqual(h.redo(current: state(attack: 10)), state(attack: 40), "the state the undo replaced")
    XCTAssertTrue(h.canRedo)
    h.record(before: state(attack: 40), key: "env1.attackMs", gesture: 1)
    XCTAssertFalse(h.canRedo, "a new edit clears the redo stack")
    XCTAssertEqual(h.done.count, 2, "a redone entry never coalesces with the next edit")
    for i in 0..<150 { h.record(before: state(attack: Double(i)), key: nil, gesture: nil) }
    XCTAssertEqual(h.done.count, EditHistory.limit)
    h.clear()
    XCTAssertFalse(h.canUndo)
  }

  /// A route added and removed is just a state: undo brings the routes back as they were, ids included; no id to wait
  /// for, no inverse to build.
  func testRoutesComeBackWithTheState() {
    var h = EditHistory()
    let r = RouteSettings(id: 4, source: "lfo1", dest: "aux", index: 1, amount: 0.5)
    h.record(before: state(attack: 10, routes: [r]), key: nil, gesture: nil)   // a removal
    XCTAssertEqual(h.undo(current: state(attack: 10)), state(attack: 10, routes: [r]))
    XCTAssertEqual(h.redo(current: state(attack: 10, routes: [r])), state(attack: 10))
  }
}
