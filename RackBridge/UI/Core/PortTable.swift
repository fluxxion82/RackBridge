import Foundation

/// A logical output port: one of the ES-8's eight outputs or one of the ES-5's eight gates, named as the plug-in
/// names it (`es8.out1`, `es5.gate3`).
struct PortRef: Hashable {
  enum Kind: Hashable { case es8Out, es5Gate }
  let kind: Kind
  let index: Int

  static let es8Outs = 8
  static let es5Gates = 8
  /// ES-8 out 7 carries the ES-5's data while the ES-5 is enabled.
  static let es5DataPort = PortRef(kind: .es8Out, index: 7)

  init(kind: Kind, index: Int) {
    self.kind = kind
    self.index = index
  }

  /// Parses `es8.out1`..`es8.out8` and `es5.gate1`..`es5.gate8` (no leading zeros), as the engine's `parsePort`.
  init?(id: String) {
    let (kind, digits): (Kind, Substring)
    if id.hasPrefix("es8.out") {
      (kind, digits) = (.es8Out, id.dropFirst(7))
    } else if id.hasPrefix("es5.gate") {
      (kind, digits) = (.es5Gate, id.dropFirst(8))
    } else {
      return nil
    }
    guard !digits.isEmpty, digits.count <= 2, digits.first != "0", digits.allSatisfy({ ("0"..."9").contains($0) }),
          let n = Int(digits), (1...(kind == .es8Out ? PortRef.es8Outs : PortRef.es5Gates)).contains(n)
    else { return nil }
    self.init(kind: kind, index: n)
  }

  var id: String { kind == .es8Out ? "es8.out\(index)" : "es5.gate\(index)" }
  /// "ES-8 out 3", "ES-5 gate 1".
  var name: String { kind == .es8Out ? "ES-8 out \(index)" : "ES-5 gate \(index)" }

  /// The 16 logical ports in the registry's order: ES-8 outs 1–8, then ES-5 gates 1–8.
  static let all: [PortRef] =
    (1...es8Outs).map { PortRef(kind: .es8Out, index: $0) } + (1...es5Gates).map { PortRef(kind: .es5Gate, index: $0) }
}

/// One entry of a port picker.
struct PortRow: Identifiable, Equatable {
  /// The port id (`es5.gate1`), the picker's tag.
  let id: String
  let kind: PortRef.Kind
  /// "ES-5 gate 1".
  let name: String
  /// `name`, plus " — <note>" when there is one.
  let title: String
  /// Why the port is unavailable, or which of this instance's signals holds it ("Clock"); nil when it is simply
  /// free, or already the picker's own signal.
  let note: String?
  /// This instance may claim it: not reserved, and free or already held for the picker's own signal. A port this
  /// instance holds for another signal is not selectable in a picker (with no picker context it is).
  let selectable: Bool
  /// Not offered at all (an ES-5 gate while the ES-5 is disabled); a picker still shows its current choice.
  let hidden: Bool
}

enum PortTable {
  /// Display name of a port id: "ES-8 out 7"; an id the editor does not know is shown as is.
  static func displayName(_ id: String) -> String {
    PortRef(id: id)?.name ?? id
  }

  /// A signal's display title ("Clock", "Pitch 1", "CV 3"); an id the editor does not know ("gate 1") stays as is.
  static func signalTitle(_ raw: String) -> String {
    Signal.title(raw)
  }

  /// One line for a claim error of the chosen `port` (nil: none chosen), saying who holds it.
  static func errorLine(port: String?, reason: String) -> String {
    let name = port.map(displayName) ?? "Port"
    let takenBy = "taken by "
    let samePort = "same port as "
    if reason.hasPrefix(takenBy) {
      let rest = String(reason.dropFirst(takenBy.count))
      if rest.hasSuffix(")"), let open = rest.lastIndex(of: "(") {
        let label = rest[..<open].trimmingCharacters(in: .whitespaces)
        let signal = String(rest[rest.index(after: open)..<rest.index(before: rest.endIndex)])
        return "\(name) is taken by \(label) (\(signalTitle(signal)))"
      }
      return "\(name) is taken by \(rest)"
    }
    if reason.hasPrefix(samePort) {
      return "\(name) is already used for \(signalTitle(String(reason.dropFirst(samePort.count))))"
    }
    if reason == "ES-5 disabled" { return "\(name) needs the ES-5, which is off (Device page)" }
    if reason == "ES-5 data" { return "\(name) carries the ES-5's data" }
    return "\(name): \(reason)"
  }

  /// The 16 ports for this instance's pickers, in registry order, built from the snapshot's `ports` table.
  ///
  /// - A port another instance holds is not selectable: " — taken by <label> (<signal>)".
  /// - A reserved port is not selectable: " — <reason>" ("ES-5 data", "ES-5 disabled").
  /// - A port this instance holds for `signal` (or, with no `signal`, for any) is selectable; held for another
  ///   signal it reads " — <that signal's title>" ("Clock") and, when `signal` is given, is not selectable.
  /// - With `es5Enabled` known: ES-5 gates are hidden while it is false, and ES-8 out 7 is reserved for the ES-5's
  ///   data while it is true, also when the snapshot's table does not say so (yet).
  /// - A port missing from `ports` counts as free.
  /// - `thisInstance` 0 (no slot) makes nothing selectable.
  static func rows(ports: [PortStatus], thisInstance: Int, es5Enabled: Bool? = nil,
                   signal: String? = nil) -> [PortRow] {
    var byId: [String: PortStatus] = [:]
    for p in ports where byId[p.id] == nil { byId[p.id] = p }
    return PortRef.all.map { ref in
      let status = byId[ref.id] ?? PortStatus(id: ref.id)
      let reserved = reservation(for: ref, status: status, es5Enabled: es5Enabled)
      let hidden = es5Enabled == false && ref.kind == .es5Gate
      var note: String?
      var selectable = thisInstance != 0
      if let reason = reserved {
        note = reason
        selectable = false
      } else if let owner = status.owner {
        if owner.instanceId == thisInstance && thisInstance != 0 {
          if let s = signal, owner.signal == s {
            note = nil
          } else {
            note = signalTitle(owner.signal)
            if signal != nil { selectable = false }
          }
        } else {
          note = "taken by \(owner.label) (\(signalTitle(owner.signal)))"
          selectable = false
        }
      }
      let title = note.map { "\(ref.name) — \($0)" } ?? ref.name
      return PortRow(id: ref.id, kind: ref.kind, name: ref.name, title: title, note: note,
                     selectable: selectable, hidden: hidden)
    }
  }

  /// One line of the Ports page.
  struct Listing: Equatable, Identifiable {
    let id: String
    /// "ES-8 out 1".
    let name: String
    /// The holder's label; "" when free or reserved.
    let holder: String
    /// The holder's role ("clock", "voice", "cv"; "calibrate" for a test level held on the Calibrate page); "".
    let role: String
    /// The holder's signal, titled ("Pitch 1", "Test"); "".
    let signal: String
    /// Why nobody can hold it ("ES-5 data", "ES-5 disabled"); nil otherwise.
    let note: String?
    /// Held by this instance.
    let mine: Bool
  }

  /// The 16 ports in registry order with their holders, for the Ports page. The ES-5 rules are applied as in
  /// `rows` (out 7 reserved while the ES-5 is on, whoever the table names as its owner; the gates marked disabled
  /// while it is off). A port missing from `ports` is free; `thisInstance` 0 (no slot) holds nothing.
  static func listing(ports: [PortStatus], thisInstance: Int, es5Enabled: Bool?) -> [Listing] {
    var byId: [String: PortStatus] = [:]
    for p in ports where byId[p.id] == nil { byId[p.id] = p }
    return PortRef.all.map { ref in
      let status = byId[ref.id] ?? PortStatus(id: ref.id)
      let reserved = reservation(for: ref, status: status, es5Enabled: es5Enabled)
      let owner = reserved == nil ? status.owner : nil
      return Listing(id: ref.id, name: ref.name, holder: owner?.label ?? "", role: owner?.role ?? "",
                     signal: owner.map { signalTitle($0.signal) } ?? "", note: reserved,
                     mine: owner.map { $0.instanceId == thisInstance && thisInstance != 0 } ?? false)
    }
  }

  /// The background a Ports row gets, by what holds the port; the view maps each case to a colour.
  enum Tint: Equatable {
    case none, voice, clock, cv, test, reserved, other

    /// The tints the legend names, in its order (every case but `none`).
    static let legend: [Tint] = [.voice, .clock, .cv, .test, .reserved, .other]

    var title: String {
      switch self {
      case .none: return "Free"
      case .voice: return "Voice"
      case .clock: return "Clock"
      case .cv: return "CV"
      case .test: return "Test level"
      case .reserved: return "Reserved"
      case .other: return "Other"
      }
    }
  }

  /// A Ports row's tint: reserved when it has a note, else by the holder's role (a role the editor does not
  /// know is `other`), `none` when free. Whether the row is this instance's does not change it.
  static func tint(for row: Listing) -> Tint {
    if row.note != nil { return .reserved }
    switch row.role {
    case "": return row.holder.isEmpty ? .none : .other
    case "voice": return .voice
    case "clock": return .clock
    case "cv": return .cv
    case "calibrate": return .test
    default: return .other
    }
  }

  /// Why `ref` cannot be held: the table's reason, else, with `es5Enabled` known, "ES-5 data" for ES-8 out 7
  /// while the ES-5 is on and "ES-5 disabled" for a gate while it is off; nil when it can.
  private static func reservation(for ref: PortRef, status: PortStatus, es5Enabled: Bool?) -> String? {
    if let reason = status.reserved { return reason }
    guard let enabled = es5Enabled else { return nil }
    if enabled && ref == PortRef.es5DataPort { return "ES-5 data" }
    if !enabled && ref.kind == .es5Gate { return "ES-5 disabled" }
    return nil
  }

  /// The rows a picker lists: every row that is not hidden, plus the current choice even when it is hidden (an
  /// ES-5 gate chosen before the ES-5 was disabled), so the picker can show what is chosen. A chosen id that is
  /// not a known port gets a row of its own, not selectable.
  static func pickerRows(_ rows: [PortRow], selected: String?) -> [PortRow] {
    var out = rows.filter { !$0.hidden || $0.id == selected }
    if let sel = selected, !rows.contains(where: { $0.id == sel }) {
      out.append(PortRow(id: sel, kind: .es8Out, name: sel, title: "\(sel) — unknown port", note: "unknown port",
                         selectable: false, hidden: false))
    }
    return out
  }
}
