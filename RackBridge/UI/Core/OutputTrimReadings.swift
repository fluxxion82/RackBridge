import Foundation

/// The Calibrate page's DMM readings per ES-8 output (M4 fixes, studio-todo "keep each output's V+ / V− readings"):
/// what was typed into an Output trim row's V+ and V− fields, kept in the host's `UserDefaults` (per user, like the
/// listen input: the output trims are studio-wide too), so the readings a trim was fitted from stay in the fields after
/// Apply's restart, across page visits and editor sessions. One key per output and field, read and written directly
/// (no copy is cached): two open editors (two `RackBridgeState`s in Live's process) never overwrite each other's
/// readings, whatever the order of their edits. An empty field removes its key. Text as typed. Main thread.
struct OutputTrimReadings {
  static let keyPrefix = "RackBridge.outputTrim"
  enum Field: String { case vPlus, vMinus }
  struct Pair: Equatable {
    var vPlus = ""
    var vMinus = ""
  }
  let defaults: UserDefaults

  init(defaults: UserDefaults = .standard) { self.defaults = defaults }

  static func key(out: Int, _ field: Field) -> String { "\(keyPrefix).out\(out).\(field.rawValue)" }

  /// ES-8 out 1–8; another output reads empty.
  func pair(out: Int) -> Pair {
    guard (1...8).contains(out) else { return Pair() }
    return Pair(vPlus: defaults.string(forKey: Self.key(out: out, .vPlus)) ?? "",
                vMinus: defaults.string(forKey: Self.key(out: out, .vMinus)) ?? "")
  }

  /// Every output's readings (ES-8 out 1–8, in order): what an editor compares to see another editor's edit.
  func all() -> [Pair] { (1...8).map { pair(out: $0) } }

  /// Writes one field of one output (nothing else); false when the stored text is already `text` or `out` is not 1–8.
  @discardableResult
  func set(out: Int, _ field: Field, _ text: String) -> Bool {
    guard (1...8).contains(out) else { return false }
    let k = Self.key(out: out, field)
    guard (defaults.string(forKey: k) ?? "") != text else { return false }
    if text.isEmpty { defaults.removeObject(forKey: k) } else { defaults.set(text, forKey: k) }
    return true
  }
}

/// One editor's last view of the stored readings (M4 fixes, Codex): `RackBridgeState.applySnapshot` (main thread)
/// asks it on every snapshot push and publishes when the readings changed, whether or not the snapshot did (a stopped
/// bridge sends identical snapshots, and `RackBridgeState.update` publishes only a changed core), so another editor's
/// edit reaches this one within one push without a `UserDefaults` observer. The state's own edits publish at once and
/// refresh the view here too.
struct TrimReadingsView {
  private var last: [OutputTrimReadings.Pair]?

  /// True when the stored readings differ from the last call's (the first call only records them).
  mutating func changed(_ memory: OutputTrimReadings) -> Bool {
    let now = memory.all()
    defer { last = now }
    guard let l = last else { return false }
    return l != now
  }
}
