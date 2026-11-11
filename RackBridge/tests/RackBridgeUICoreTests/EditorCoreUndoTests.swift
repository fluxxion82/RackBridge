import XCTest
@testable import RackBridgeUICore

/// M6 (design §10.2, round 3): EditorCore records the modulation state before every modulator and route edit it sends;
/// ⌘Z / ⇧⌘Z restore it whole (`restoreModulation`, stamped); a drag is one step; the history ends at another instance,
/// role or state load; with nothing to undo the key is the host's.
final class EditorCoreUndoTests: XCTestCase {
  private let t0 = Date(timeIntervalSinceReferenceDate: 11_000)

  private func snapshot(_ routes: [RouteSettings], role: String = "voice", stateLoads: Int = 0) -> Snapshot {
    var s = Snapshot()
    s.instanceId = 3
    s.instance.role = role
    s.bridge.state = .running
    s.stateLoads = stateLoads
    if role == "voice" { s.instance.voice.routes = routes } else { s.instance.cv.routes = routes }
    return s
  }

  private func receive(_ c: inout EditorCore, _ s: Snapshot, at t: TimeInterval) {
    _ = c.receive(try! JSONEncoder().encode(s), now: t0.addingTimeInterval(t))
  }

  private let lfo4 = RouteSettings(id: 4, source: "lfo1", dest: "aux", index: 1, amount: 0.5)

  func testAModulatorEditUndoesAndRedoesAndADragIsOneStep() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    let start = ModulationState(s)
    XCTAssertTrue(c.undo(now: t0).isEmpty, "nothing to undo: the key is the host's")
    c.beginGesture()   // a knob drag (Codex plan round 1 #8)
    _ = c.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 20), now: t0)
    s.instance.voice.mod.env[0].attackMs = 20
    receive(&c, s, at: 0.1)
    _ = c.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 30), now: t0.addingTimeInterval(1.5))
    c.endGesture()
    XCTAssertEqual(c.history.done.count, 1, "a drag of one field is one step, however long it pauses")
    s.instance.voice.mod.env[0].attackMs = 30
    receive(&c, s, at: 1.6)
    let afterDrag = ModulationState(s)
    _ = c.setModulator(kind: .lfo, index: 2, ModulatorFields(shape: "square"), now: t0.addingTimeInterval(2))
    s.instance.voice.mod.lfo[1].shape = "square"
    receive(&c, s, at: 2.1)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(3)), [.send(.restoreModulation(afterDrag, serial: 1))])
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(3)), [.send(.restoreModulation(start, serial: 2))],
                   "right after the first, unacknowledged: the state it asked for stands for the snapshot")
    XCTAssertTrue(c.undo(now: t0.addingTimeInterval(3)).isEmpty)
    XCTAssertEqual(c.redo(now: t0.addingTimeInterval(3)), [.send(.restoreModulation(afterDrag, serial: 3))])
    XCTAssertEqual(c.history.done.count, 1, "an undo or redo is not recorded as an edit")
    _ = c.send(.setLabel("Bass"), now: t0)   // not an edit the history knows
    XCTAssertEqual(c.history.undone.count, 1)
    _ = c.send(.restart, now: t0)
    XCTAssertTrue(c.undo(now: t0).isEmpty, "not while busy")
    XCTAssertEqual(c.history.done.count, 1, "kept for later")
  }

  /// A route added, edited and removed is undone by restoring the state: no inverse, no id to wait for.
  func testRouteEditsUndoByState() {
    var c = EditorCore()
    receive(&c, snapshot([lfo4]), at: 0)
    let f = RouteFields(source: "lfo2", dest: "pitch", index: 0)
    XCTAssertEqual(c.addRoute(f, now: t0), [.send(.addRoute(f))])
    XCTAssertTrue(c.history.canUndo, "recorded at once: the state before it")
    let added = RouteSettings(id: 7, source: "lfo2", dest: "pitch", index: 0, on: false, amount: 0)
    receive(&c, snapshot([lfo4, added]), at: 0.25)
    XCTAssertEqual(c.removeRoute(id: 4, now: t0.addingTimeInterval(1)), [.send(.removeRoute(id: 4))])
    receive(&c, snapshot([added]), at: 1.25)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(2)), [.send(.restoreModulation(ModulationState(snapshot([lfo4, added])), serial: 1))],
                   "the removed route back with its id and fields")
    var ack = snapshot([lfo4, added])
    ack.restoreSerial = 1
    receive(&c, ack, at: 2.25)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(3)), [.send(.restoreModulation(ModulationState(snapshot([lfo4])), serial: 2))],
                   "the add undone")
  }

  func testAnotherInstanceRoleOrStateLoadEndsTheHistory() {
    var c = EditorCore()
    receive(&c, snapshot([lfo4]), at: 0)
    _ = c.editRoute(id: 4, RouteFields(on: false), now: t0)
    receive(&c, snapshot([lfo4]), at: 0.25)
    XCTAssertTrue(c.history.canUndo, "the same scope keeps it")
    receive(&c, snapshot([lfo4], stateLoads: 1), at: 0.5)
    XCTAssertFalse(c.history.canUndo, "a state load (or a preset) ends it")
    _ = c.editRoute(id: 4, RouteFields(on: false), now: t0)
    receive(&c, snapshot([], role: "cv", stateLoads: 1), at: 1)
    XCTAssertFalse(c.history.canUndo, "a role change ends it")
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    var other = snapshot([], role: "cv", stateLoads: 1)
    other.instanceId = 4
    receive(&c, other, at: 1.5)
    XCTAssertFalse(c.history.canUndo, "another instance ends it")
    XCTAssertEqual(c.editStamp, EditStamp(role: "cv", stateLoads: 1), "edits go out stamped with the snapshot's state")
  }

  /// Codex plan round 1 #3: an edit from a row drawn before a state load (a draft committed after it, a drag's last
  /// value) carries the old load count and is discarded: it would overwrite the loaded value and become an entry.
  func testAnEditDrawnBeforeAStateLoadIsDiscarded() {
    var c = EditorCore()
    receive(&c, snapshot([lfo4]), at: 0)
    let before = ModulatorOrigin(instanceId: 3, role: "voice", stateLoads: 0)
    XCTAssertEqual(ModulatorsSection(snapshot([lfo4])).origin, before, "the rows carry the count")
    receive(&c, snapshot([lfo4], stateLoads: 1), at: 0.25)
    XCTAssertTrue(c.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 50), origin: before, now: t0).isEmpty)
    XCTAssertTrue(c.editRoute(id: 4, RouteFields(amount: 0.1), origin: before, now: t0).isEmpty, "a route's draft too")
    XCTAssertFalse(c.history.canUndo)
    let after = ModulatorOrigin(snapshot([lfo4], stateLoads: 1))
    XCTAssertEqual(c.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 50), origin: after, now: t0),
                   [.send(.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: 50)))])
    XCTAssertEqual(c.editRoute(id: 4, RouteFields(amount: 0.1), origin: after, now: t0),
                   [.send(.editRoute(id: 4, RouteFields(amount: 0.1)))])
  }

  /// Codex plan round 3 #1: the snapshot that acknowledges a restore's serial is what was applied, whatever was left out
  /// (a released Mixer output's route) or renumbered; edits after it go by that state, not the one asked for.
  func testTheAcknowledgedStateIsTheRestoresResult() {
    var c = EditorCore()
    var s = snapshot([], role: "mixer")
    s.instance.mixer.outputs = [2]
    let r6 = RouteSettings(id: 6, source: "lfo1", dest: "mixer", index: 2, amount: 0.5)
    s.instance.mixer.routes = [r6]
    receive(&c, s, at: 0)
    let asked = ModulationState(s)   // rate 1, route 6
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 2), now: t0)
    s.instance.mixer.mod.lfo[0].rateHz = 2
    s.instance.mixer.outputs = []    // out 2 released: route 6 went with it
    s.instance.mixer.routes = []
    receive(&c, s, at: 0.5)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(1)), [.send(.restoreModulation(asked, serial: 1))])
    var applied = s                  // the plug-in restored rate 1 and left route 6 out
    applied.instance.mixer.mod.lfo[0].rateHz = 1
    applied.restoreSerial = 1
    receive(&c, applied, at: 1.01)
    XCTAssertNil(c.restoring, "acknowledged: its state is the result")
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0.addingTimeInterval(1.1))
    var three = applied
    three.instance.mixer.mod.lfo[0].rateHz = 3
    receive(&c, three, at: 1.15)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 4), now: t0.addingTimeInterval(1.2))
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(1.3)), [.send(.restoreModulation(ModulationState(three), serial: 2))],
                   "back to 3, as applied, not to the state the first undo asked for")
    // Renumbered: asked for route 4, the plug-in gave it id 9 (4 was fading); later edits name 9.
    var d = EditorCore()
    var v = snapshot([lfo4])
    receive(&d, v, at: 0)
    _ = d.removeRoute(id: 4, now: t0)
    v.instance.voice.routes = []
    receive(&d, v, at: 0.1)
    _ = d.undo(now: t0.addingTimeInterval(0.2))
    var back = lfo4
    back.id = 9
    v.instance.voice.routes = [back]
    v.restoreSerial = 1
    receive(&d, v, at: 0.21)
    XCTAssertNil(d.restoring)
    XCTAssertEqual(d.editRoute(id: 9, RouteFields(amount: 0.25), now: t0.addingTimeInterval(0.3)),
                   [.send(.editRoute(id: 9, RouteFields(amount: 0.25)))])
    XCTAssertEqual(d.undo(now: t0.addingTimeInterval(0.4)), [.send(.restoreModulation(ModulationState(v), serial: 2))],
                   "the edit of route 9 undone onto the state with 9")
  }

  /// Without an acknowledgement (a dropped message) the state asked for gives way after the window; a reopened editor's
  /// serials start past the plug-in's.
  func testARestoreGivesWayAfterTheWindow() {
    var c = EditorCore()
    var s = snapshot([])
    s.restoreSerial = 40   // a previous editor's restores
    receive(&c, s, at: 0)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.1)
    var first = s
    first.instance.voice.mod.lfo[0].rateHz = 1
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(1)), [.send(.restoreModulation(ModulationState(first), serial: 41))])
    receive(&c, s, at: 1.05)   // a snapshot from before the restore: serial 40
    XCTAssertNotNil(c.restoring, "not acknowledged yet")
    receive(&c, s, at: 3.5)
    XCTAssertNil(c.restoring, "the window passed")
  }

  /// Fix E (Codex gate 5 #1): a snapshot the editor cannot read disables it; ⌘Z and ⇧⌘Z then send nothing (the stale
  /// snapshot's state is no base for a restore) and keep the history for when a good one comes.
  func testUndoAndRedoWaitWhileTheSnapshotCannotBeRead() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.1)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 4), now: t0.addingTimeInterval(0.2))
    s.instance.voice.mod.lfo[0].rateHz = 4
    receive(&c, s, at: 0.3)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(0.4)).count, 1)   // one undone: redo has a step too
    s.restoreSerial = 1
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.45)
    _ = c.receive(Data("{not json".utf8), now: t0.addingTimeInterval(0.5))
    XCTAssertFalse(c.editable)
    XCTAssertTrue(c.undo(now: t0.addingTimeInterval(0.6)).isEmpty, "no restore from a snapshot the editor could not read")
    XCTAssertTrue(c.redo(now: t0.addingTimeInterval(0.6)).isEmpty)
    XCTAssertEqual(c.history.done.count, 1, "kept")
    XCTAssertEqual(c.history.undone.count, 1, "kept")
    XCTAssertTrue(c.historyTakesKeys, "the keys stay the editor's meanwhile (they beep)")
    receive(&c, s, at: 0.7)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(0.8)).count, 1, "a good snapshot again: undo works")
  }

  /// Fix E (review 17-18 #5): the keys are the host's only with nothing done and nothing undone.
  func testTheKeysAreTheHostsOnlyWithAnEmptyHistory() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    XCTAssertFalse(c.historyTakesKeys)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.1)
    XCTAssertTrue(c.historyTakesKeys, "something to undo; ⇧⌘Z with nothing to redo beeps")
    _ = c.undo(now: t0.addingTimeInterval(0.2))
    XCTAssertFalse(c.history.canUndo)
    XCTAssertTrue(c.historyTakesKeys, "everything undone: one ⌘Z too many beeps, Live's set stays as it is")
  }

  /// Fix H4 (E14 step 3): a drag that came back to its start leaves an entry that undo skips; with only such entries
  /// left the stacks drain (nothing sent) and the keys are the host's again. Re-picking the current shape sends nothing
  /// and records nothing.
  func testUndoSkipsAndDrainsStepsThatChangeNothing() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    XCTAssertTrue(c.setModulator(kind: .lfo, index: 1, ModulatorFields(shape: s.instance.voice.mod.lfo[0].shape), now: t0).isEmpty)
    XCTAssertFalse(c.historyTakesKeys, "the current shape again: nothing to undo")
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.1)
    let edited = ModulationState(s)
    let start = s.instance.voice.mod.env[0].attackMs
    c.beginGesture()   // a drag out and back to where it started
    _ = c.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: start + 40), now: t0.addingTimeInterval(0.2))
    s.instance.voice.mod.env[0].attackMs = start + 40
    receive(&c, s, at: 0.3)
    _ = c.setModulator(kind: .env, index: 1, ModulatorFields(attackMs: start), now: t0.addingTimeInterval(0.4))
    s.instance.voice.mod.env[0].attackMs = start
    receive(&c, s, at: 0.5)
    c.endGesture()
    XCTAssertEqual(c.history.done.count, 2, "the drag is recorded (no pruning at gesture end)")
    XCTAssertEqual(ModulationState(s), edited)
    let undo = c.undo(now: t0.addingTimeInterval(1))
    XCTAssertEqual(undo.count, 1, "one ⌘Z skips the drag and undoes the rate")
    guard case .send(.restoreModulation(let target, _)) = undo.first else { return XCTFail("no restore") }
    XCTAssertEqual(target.mod.lfo[0].rateHz, 1)
    XCTAssertFalse(c.history.canUndo)
    // An all-no-op stack: a drag out and back only.
    var d = EditorCore()
    var t = snapshot([])
    receive(&d, t, at: 0)
    d.beginGesture()
    _ = d.setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 4), now: t0)
    t.instance.voice.mod.lfo[1].rateHz = 4
    receive(&d, t, at: 0.1)
    _ = d.setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 1), now: t0.addingTimeInterval(0.2))
    t.instance.voice.mod.lfo[1].rateHz = 1
    receive(&d, t, at: 0.3)
    d.endGesture()
    XCTAssertTrue(d.historyTakesKeys)
    XCTAssertTrue(d.undo(now: t0.addingTimeInterval(1)).isEmpty, "nothing that changes anything: nothing sent")
    XCTAssertFalse(d.history.canUndo)
    XCTAssertFalse(d.history.canRedo)
    XCTAssertFalse(d.historyTakesKeys, "drained: the next ⌘Z is the host's")
    // The same for redo: an undone step whose state came back by other means.
    var r = EditorCore()
    var u = snapshot([])
    receive(&r, u, at: 0)
    _ = r.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    u.instance.voice.mod.lfo[0].rateHz = 3
    receive(&r, u, at: 0.1)
    XCTAssertEqual(r.undo(now: t0.addingTimeInterval(0.2)).count, 1)
    u.restoreSerial = 1   // acknowledged; then the rate is set to 3 again by a host automation, not the editor
    receive(&r, u, at: 0.3)
    XCTAssertTrue(r.redo(now: t0.addingTimeInterval(0.4)).isEmpty, "redo would change nothing")
    XCTAssertFalse(r.historyTakesKeys, "drained")
  }

  /// H4: a refused restore after skipped no-ops puts the stacks back as they were (no-op entries included).
  func testARefusedRestoreAfterSkippingKeepsTheStacks() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.1)
    c.beginGesture()
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(phase: 90), now: t0.addingTimeInterval(0.2))
    s.instance.voice.mod.lfo[0].phase = 90
    receive(&c, s, at: 0.3)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(phase: 0), now: t0.addingTimeInterval(0.4))
    s.instance.voice.mod.lfo[0].phase = 0
    receive(&c, s, at: 0.5)
    c.endGesture()
    let before = c.history
    XCTAssertEqual(before.done.count, 2)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(1)).count, 1)
    var refused = s
    refused.restoreSerial = 1
    refused.commandError = "restoreModulation: Gate trigger is for Voice roles only"
    receive(&c, refused, at: 1.1)
    XCTAssertEqual(c.history, before, "both stacks as they were")
    var loaded = refused   // a state load in between: the scope change clears the history, and that wins
    loaded.stateLoads = 1
    receive(&c, loaded, at: 1.2)
    XCTAssertFalse(c.historyTakesKeys)
  }

  /// Fix H round 2 (Codex gate H1, review m2): two edits with no snapshot between them, then a refused undo: the stacks go
  /// back as they were, though the acknowledging snapshot settles the entries.
  func testARefusedRestoreOfUnsettledEditsPutsTheStacksBack() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(phase: 90), now: t0.addingTimeInterval(0.01))
    XCTAssertEqual(c.history.done.count, 2)
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(0.02)).count, 1, "unsettled: not skipped")
    s.instance.voice.mod.lfo[0].rateHz = 3
    s.instance.voice.mod.lfo[0].phase = 90
    s.restoreSerial = 1
    s.commandError = "restoreModulation: Gate trigger is for Voice roles only"
    receive(&c, s, at: 0.1)
    XCTAssertEqual(c.history.done.count, 2, "the refused step is back on the undo stack")
    XCTAssertFalse(c.history.canRedo)
    XCTAssertTrue(c.history.done.allSatisfy(\.settled), "and settled by that snapshot")
  }

  /// Review m3: the key's verdict. A ⌘Z that only drains no-op entries is taken (a beep, nothing sent); the next, with the
  /// history empty, is the host's.
  func testTheKeyAfterADrainIsTheHosts() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    XCTAssertFalse(c.historyKey(redo: false, now: t0).taken, "an empty history: the host's")
    c.beginGesture()
    _ = c.setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 4), now: t0)
    s.instance.voice.mod.lfo[1].rateHz = 4
    receive(&c, s, at: 0.1)
    _ = c.setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 1), now: t0.addingTimeInterval(0.2))
    s.instance.voice.mod.lfo[1].rateHz = 1
    receive(&c, s, at: 0.3)
    c.endGesture()
    let drain = c.historyKey(redo: false, now: t0.addingTimeInterval(1))
    XCTAssertTrue(drain.effects.isEmpty)
    XCTAssertTrue(drain.taken, "the key that drained is taken (it beeps)")
    XCTAssertFalse(c.historyKey(redo: false, now: t0.addingTimeInterval(1.1)).taken, "the next is the host's")
    XCTAssertFalse(c.historyKey(redo: true, now: t0.addingTimeInterval(1.2)).taken)
    _ = c.setModulator(kind: .lfo, index: 2, ModulatorFields(rateHz: 2), now: t0.addingTimeInterval(2))
    s.instance.voice.mod.lfo[1].rateHz = 2
    receive(&c, s, at: 2.1)
    let real = c.historyKey(redo: false, now: t0.addingTimeInterval(3))
    XCTAssertEqual(real.effects.count, 1)
    XCTAssertTrue(real.taken)
    XCTAssertTrue(c.historyKey(redo: false, now: t0.addingTimeInterval(3.1)).taken, "nothing left to undo, redo held: beeps")
  }

  /// Fix E (review 17-18 #8): a restore the plug-in refused (not stale, not a partial apply) undid nothing: its step goes
  /// back, so the next ⌘Z tries it again instead of skipping it. A partial apply keeps the move.
  func testARefusedRestorePutsItsStepBack() {
    var c = EditorCore()
    var s = snapshot([])
    receive(&c, s, at: 0)
    _ = c.setModulator(kind: .lfo, index: 1, ModulatorFields(rateHz: 3), now: t0)
    s.instance.voice.mod.lfo[0].rateHz = 3
    receive(&c, s, at: 0.1)
    let edited = c.history
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(0.2)).count, 1)
    var refused = s
    refused.restoreSerial = 1
    refused.commandError = "restoreModulation: Gate trigger is for Voice roles only"
    receive(&c, refused, at: 0.21)
    XCTAssertNil(c.restoring)
    XCTAssertEqual(c.history, edited, "the step is back on the undo stack")
    XCTAssertEqual(c.undo(now: t0.addingTimeInterval(0.3)).count, 1, "and ⌘Z tries it again")
    var partial = s
    partial.restoreSerial = 2
    partial.instance.voice.mod.lfo[0].rateHz = 1
    partial.commandError = "restoreModulation: route 4 left out: Out 2 is not claimed"
    receive(&c, partial, at: 0.31)
    XCTAssertFalse(c.history.canUndo, "applied with a route left out: the undo stands")
    XCTAssertTrue(c.history.canRedo)
    XCTAssertTrue(EditorCore.restoreRefused("restoreModulation: " + "the instance state was loaded since this edit was made: discarded"))
    XCTAssertFalse(EditorCore.restoreRefused("setModulator: shape: unknown"))
  }
}
