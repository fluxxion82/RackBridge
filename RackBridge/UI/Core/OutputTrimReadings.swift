import Foundation

/// The Calibrate page's DMM readings per output (M4 fixes, studio-todo "keep each output's V+ / V− readings"; Task 17b:
/// by port name): what was typed into an Output trim row's V+ and V− fields and the level the pair was read at, kept in
/// the host's `UserDefaults` (per user, like the listen input: the output trims are studio-wide too), so the readings a
/// trim was fitted from stay in the fields after Apply's restart, across page visits and editor sessions. One key per
/// port and field (`RackBridge.outputTrim.<port>.vPlus`, `.vMinus`, `.level`), read and written directly (no copy is
/// cached): two open editors (two `RackBridgeState`s in Live's process) never overwrite each other's readings, whatever
/// the order of their edits. An empty field removes its key. Text as typed. An older per-index key
/// (`RackBridge.outputTrim.out<n>.vPlus`) reads as es8.out<n>'s until that field is written. Main thread.
struct OutputTrimReadings {
  static let keyPrefix = "RackBridge.outputTrim"
  /// The level of a pair stored without one: every reading before Task 17b was taken at ±5 V.
  static let olderLevel = 5.0
  enum Field: String { case vPlus, vMinus }
  struct Pair: Equatable {
    var vPlus = ""
    var vMinus = ""
    /// The test level the pair was read at (absent: 5).
    var level = OutputTrimReadings.olderLevel
  }
  let defaults: UserDefaults

  init(defaults: UserDefaults = .standard) { self.defaults = defaults }

  static func key(port: String, _ field: Field) -> String { "\(keyPrefix).\(port).\(field.rawValue)" }
  static func levelKey(port: String) -> String { "\(keyPrefix).\(port).level" }
  /// The per-index key of an older editor (ES-8 out 1-8).
  static func olderKey(out: Int, _ field: Field) -> String { "\(keyPrefix).out\(out).\(field.rawValue)" }

  private func text(_ port: String, _ field: Field) -> String {
    if let t = defaults.string(forKey: Self.key(port: port, field)) { return t }
    if let n = PortTable.es8OutNumber(port) { return defaults.string(forKey: Self.olderKey(out: n, field)) ?? "" }
    return ""
  }

  func pair(port: String) -> Pair {
    let level = defaults.object(forKey: Self.levelKey(port: port)) as? Double
    return Pair(vPlus: text(port, .vPlus), vMinus: text(port, .vMinus), level: level.flatMap { $0.isFinite ? $0 : nil } ?? Self.olderLevel)
  }

  /// The readings of `ports`, in order: what an editor compares to see another editor's edit.
  func all(ports: [String]) -> [Pair] { ports.map { pair(port: $0) } }

  /// Writes one field of one port, read at `level` (a pair is read at one level: a level other than the stored one
  /// clears the other field and stores `level`); false when nothing changed. An older per-index key of that field is
  /// removed (the new key replaces it).
  @discardableResult
  func set(port: String, _ field: Field, _ text: String, level: Double = OutputTrimReadings.olderLevel) -> Bool {
    guard !port.isEmpty else { return false }
    var changed = false
    let current = pair(port: port)
    if current.level != level, level.isFinite {
      let other: Field = field == .vPlus ? .vMinus : .vPlus
      if !(other == .vPlus ? current.vPlus : current.vMinus).isEmpty { changed = true }
      write(port, other, "")
      defaults.set(level, forKey: Self.levelKey(port: port))
      changed = changed || !(field == .vPlus ? current.vPlus : current.vMinus).isEmpty || !text.isEmpty
    }
    if (field == .vPlus ? current.vPlus : current.vMinus) != text { changed = true }
    write(port, field, text)
    return changed
  }

  private func write(_ port: String, _ field: Field, _ text: String) {
    let k = Self.key(port: port, field)
    if let n = PortTable.es8OutNumber(port) { defaults.removeObject(forKey: Self.olderKey(out: n, field)) }
    if text.isEmpty { defaults.removeObject(forKey: k) } else { defaults.set(text, forKey: k) }
  }
}

/// One editor's last view of the stored readings (M4 fixes, Codex): `RackBridgeState.applySnapshot` (main thread)
/// asks it on every snapshot push and publishes when the readings changed, whether or not the snapshot did (a stopped
/// bridge sends identical snapshots, and `RackBridgeState.update` publishes only a changed core), so another editor's
/// edit reaches this one within one push without a `UserDefaults` observer. The state's own edits publish at once and
/// refresh the view here too.
struct TrimReadingsView {
  private var last: [OutputTrimReadings.Pair]?

  /// True when the stored readings of `ports` (the Calibrate page's rows) differ from the last call's (the first call
  /// only records them).
  mutating func changed(_ memory: OutputTrimReadings, ports: [String]) -> Bool {
    let now = memory.all(ports: ports)
    defer { last = now }
    guard let l = last else { return false }
    return l != now
  }
}
