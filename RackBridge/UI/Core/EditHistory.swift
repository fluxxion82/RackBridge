import Foundation

/// M6 (owner decision 9, review C1; fable round 1 #3): what the editor's undo puts back: the active role's generators and
/// routes as the snapshot showed them (a few hundred bytes). An entry holds the state before an edit, and once undone the
/// state the undo replaced; undo and redo send it whole (`EditorCommand.restoreModulation`), so no inverse command, route
/// id or normalisation has to be known in the editor.
struct ModulationState: Equatable {
  var mod: ModulatorSettings
  var routes: [RouteSettings]

  init(mod: ModulatorSettings, routes: [RouteSettings]) {
    self.mod = mod
    self.routes = routes
  }

  /// The active role's, from a snapshot.
  init(_ s: Snapshot) { self.init(mod: RouteText.modulators(s), routes: RouteText.routes(s)) }

  /// The four generators as `restoreModulation` carries them: `kind`, `index` and every field, as setModulator names them.
  /// An envelope's input goes by name (`EnvSettings.inputName`, left out when it has none): v0.1's `input` number would
  /// rebind a port that is not an ES-8 jack, or an unresolved one, to es8.in1 (T16-2).
  var generatorObjects: [[String: Any]] {
    var out: [[String: Any]] = []
    for (n, l) in mod.lfo.enumerated() {
      var o: [String: Any] = ["kind": ModulatorKind.lfo.rawValue, "index": n + 1]
      ModulatorFields(shape: l.shape, rateMode: l.rateMode, rateHz: l.rateHz, division: l.division, divisionKind: l.divisionKind,
                      phase: l.phase, polarity: l.polarity, width: l.width, resetOnTransport: l.resetOnTransport,
                      resetOnNote: l.resetOnNote).write(into: &o)
      out.append(o)
    }
    for (n, e) in mod.env.enumerated() {
      var o: [String: Any] = ["kind": ModulatorKind.env.rawValue, "index": n + 1]
      ModulatorFields(division: e.division, divisionKind: e.divisionKind, resetOnTransport: e.resetOnTransport, trigger: e.trigger,
                      attackMs: e.attackMs, decayMs: e.decayMs, releaseMs: e.releaseMs, sustain: e.sustain, curve: e.curve,
                      inputPort: e.inputName, thresholdV: e.thresholdV).write(into: &o)   // T16-2: by name, never input
      out.append(o)
    }
    return out
  }

  /// The routes as `restoreModulation` carries them: `id` and every field, as addRoute names them.
  var routeObjects: [[String: Any]] {
    routes.map { r in
      var o: [String: Any] = ["id": r.id]
      RouteFields(source: r.source, dest: r.dest, index: r.index, mode: r.mode, quantize: r.quantize, on: r.on, amount: r.amount,
                  offset: r.offset, slewMs: r.slewMs).write(into: &o)
      return o
    }
  }
}

/// The editor's own undo for what Live's Undo cannot see (modulator and route edits are editor commands, not host
/// parameters). `record` keeps the state before each edit that went out; ⌘Z hands back the newest entry's state before
/// (which the caller restores) and keeps the state it replaces for ⇧⌘Z. One gesture's edits of one field (a knob's drag,
/// press to release: its `gesture` id) are one entry (its first state), however long it pauses; a discrete edit (a key,
/// a scroll, a typed value, a menu, an add or a removal) is an entry of its own. A new edit clears the redo stack. A
/// state load, a role change or another instance clears the history (`EditorCore`). Main thread only.
struct EditHistory: Equatable {
  struct Entry: Equatable {
    var before: ModulationState
    /// The state an undo replaced (what redo restores); nil until undone.
    var after: ModulationState?
    /// Edits with the same key in the same gesture are one entry (a knob's field: "env1.attackMs").
    let key: String?
    /// The gesture the edit came from (`EditorCore.beginGesture`: one knob drag); nil for a discrete edit.
    var gesture: Int?
    /// Fix H4: a snapshot arrived since the entry's last edit went out (`settle`), so the current state includes it; an
    /// entry whose edit is still in flight is never taken for a no-op.
    var settled = false
  }

  static let limit = 100

  private(set) var done: [Entry] = []
  private(set) var undone: [Entry] = []

  var canUndo: Bool { !done.isEmpty }
  var canRedo: Bool { !undone.isEmpty }

  /// An edit went out from state `before`.
  mutating func record(before: ModulationState, key: String?, gesture: Int?) {
    undone.removeAll()
    if let key, let gesture, let last = done.last, last.key == key, last.gesture == gesture {   // the drag goes on
      done[done.count - 1].settled = false
      return
    }
    done.append(Entry(before: before, after: nil, key: key, gesture: gesture))
    if done.count > EditHistory.limit { done.removeFirst(done.count - EditHistory.limit) }
  }

  /// The same steps, done and undone, whatever their `settled` marks (fix H round 2: the refused-restore check).
  func sameSteps(as other: EditHistory) -> Bool {
    func plain(_ e: [Entry]) -> [Entry] { e.map { var x = $0; x.settled = false; return x } }
    return plain(done) == plain(other.done) && plain(undone) == plain(other.undone)
  }

  /// A snapshot arrived: every recorded edit has reached the state the editor reads (fix H4).
  mutating func settle() {
    for i in done.indices where !done[i].settled { done[i].settled = true }
  }

  /// ⌘Z with the state now `current`: the state to restore (nil: nothing to undo). Fix H4 (the Live checklist, E14
  /// step 3): a settled entry whose state before equals `current` would change nothing (a drag that came back to where
  /// it started); it is dropped and the next one tried, so ⌘Z never seems to do nothing while a real step is left. An
  /// all-no-op stack is drained and nil returned.
  mutating func undo(current: ModulationState) -> ModulationState? {
    while var e = done.popLast() {
      if e.settled && e.before == current { continue }
      e.after = current
      undone.append(e)
      return e.before
    }
    return nil
  }

  /// ⇧⌘Z with the state now `current`: the state the undo replaced (nil: nothing to redo). Fix H4: entries that would
  /// change nothing are dropped, as for undo.
  mutating func redo(current: ModulationState) -> ModulationState? {
    while var e = undone.popLast() {
      guard let after = e.after, after != current else { continue }
      e.before = current
      e.gesture = nil   // never coalesces with the next edit
      done.append(e)
      return after
    }
    return nil
  }

  mutating func clear() {
    done.removeAll()
    undone.removeAll()
  }
}

/// The coalescing key of an edit: one field of one generator or route ("env1.attackMs", "route3.amount"); nil for an edit
/// of several fields, or one that is never coalesced.
enum EditKey {
  static func of(_ c: EditorCommand) -> String? {
    switch c {
    case .setModulator(let kind, let index, let f):
      var o: [String: Any] = [:]
      f.write(into: &o)
      return o.count == 1 ? "\(kind.rawValue)\(index).\(o.keys.first!)" : nil
    case .editRoute(let id, let f):
      var o: [String: Any] = [:]
      f.write(into: &o)
      return o.count == 1 ? "route\(id).\(o.keys.first!)" : nil
    default:
      return nil
    }
  }
}
