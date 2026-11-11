import Foundation

/// One entry of a port picker: one output port of the studio (schema 7's `studio.ports`).
struct PortRow: Identifiable, Equatable {
  /// The port's name (`es5.gate1`), the picker's tag.
  let id: String
  /// The port's kind: "level", "gate" or "cv12" (a gate row is the only one a continuous signal cannot take).
  let kind: String
  /// The port's label, "ES-5 gate 1".
  let name: String
  /// `name`, plus " — <note>" when there is one.
  let title: String
  /// Why the port is unavailable, or which of this instance's signals holds it ("Clock"); nil when it is simply
  /// free, or already the picker's own signal.
  let note: String?
  /// This instance may claim it: not reserved, and free or already held for the picker's own signal. A port this
  /// instance holds for another signal is not selectable in a picker (with no picker context it is).
  let selectable: Bool
}

enum PortTable {
  /// The last snapshot's ports (EditorCore sets them as each snapshot arrives): `displayName`'s labels where the caller
  /// has no snapshot at hand.
  static var knownPorts: [StudioPort] = []

  /// Display name of a port name: its label in `ports` (else the last snapshot's), "ES-8 out 7"; a name the studio does
  /// not know is shown as is.
  static func displayName(_ id: String, in ports: [StudioPort]? = nil) -> String {
    (ports ?? knownPorts).first { $0.name == id }?.label ?? id
  }

  /// The v0.1 wire numbers the commands still send (Task 17a sends names): `es8.out1`...`es8.out8` → 1...8 and
  /// `es8.in1`...`es8.in<n>` → n (no leading zeros); nil for any other name.
  static func es8OutNumber(_ name: String) -> Int? { number(name, prefix: "es8.out").flatMap { (1...8).contains($0) ? $0 : nil } }
  static func es8InNumber(_ name: String) -> Int? { number(name, prefix: "es8.in") }

  private static func number(_ name: String, prefix: String) -> Int? {
    guard name.hasPrefix(prefix) else { return nil }
    let digits = name.dropFirst(prefix.count)
    guard !digits.isEmpty, digits.count <= 2, digits.first != "0", digits.allSatisfy({ ("0"..."9").contains($0) }),
          let n = Int(digits), n >= 1 else { return nil }
    return n
  }

  /// A signal's display title ("Clock", "Pitch 1", "CV 3"); an id the editor does not know ("gate 1") stays as is.
  static func signalTitle(_ raw: String) -> String {
    Signal.title(raw)
  }

  /// One line for a claim error of the chosen `port` (nil: none chosen), saying who holds it.
  static func errorLine(port: String?, reason: String, in ports: [StudioPort]? = nil) -> String {
    let name = port.map { displayName($0, in: ports) } ?? "Port"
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

  /// The output ports of `device` (nil: every device) in ordinal order, the studio's inputs left out.
  private static func outputs(_ ports: [StudioPort], device: String?) -> [StudioPort] {
    var seen = Set<String>()
    return ports.filter { p in
      p.kind != StudioPort.input && (device == nil || p.device == device) && seen.insert(p.name).inserted
    }
  }

  /// Why the port `name` cannot be held, by `ports` (the snapshot's `studio.ports`); nil when it can or is not there.
  static func reserved(_ name: String, in ports: [StudioPort]) -> String? {
    ports.first { $0.name == name }.flatMap(reservation)
  }

  /// Why `port` cannot be held: the table's or the registry's reservation ("ES-5 data", "not mapped"), "not mapped" for
  /// an unavailable port the snapshot gives no reason for; nil when it can.
  private static func reservation(_ port: StudioPort) -> String? {
    port.reserved ?? (port.available ? nil : "not mapped")
  }

  /// This instance's pickers: the output ports of `device` (the instance's: `Snapshot.instanceDevice`) in ordinal order,
  /// from the snapshot's `studio.ports`; each row's name is the port's label.
  ///
  /// - A port another instance holds is not selectable: " — taken by <label> (<signal>)".
  /// - A reserved or unavailable port is not selectable: " — <reason>" ("ES-5 data", "not mapped").
  /// - A port this instance holds for `signal` (or, with no `signal`, for any) is selectable; held for another
  ///   signal it reads " — <that signal's title>" ("Clock") and, when `signal` is given, is not selectable.
  /// - `thisInstance` 0 (no slot) makes nothing selectable.
  static func rows(ports: [StudioPort], thisInstance: Int, device: String? = nil, signal: String? = nil) -> [PortRow] {
    outputs(ports, device: device).map { port in
      var note: String?
      var selectable = thisInstance != 0
      if let reason = reservation(port) {
        note = reason
        selectable = false
      } else if let owner = port.owner {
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
      let title = note.map { "\(port.label) — \($0)" } ?? port.label
      return PortRow(id: port.name, kind: port.kind, name: port.label, title: title, note: note, selectable: selectable)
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
    /// Why nobody can hold it ("ES-5 data", "not mapped"); nil otherwise.
    let note: String?
    /// Held by this instance.
    let mine: Bool
  }

  /// The output ports of `device` in ordinal order with their holders, for the Ports page (the reservation wins over a
  /// holder, as in `rows`). `thisInstance` 0 (no slot) holds nothing.
  static func listing(ports: [StudioPort], thisInstance: Int, device: String? = nil) -> [Listing] {
    outputs(ports, device: device).map { port in
      let reserved = reservation(port)
      let owner = reserved == nil ? port.owner : nil
      return Listing(id: port.name, name: port.label, holder: owner?.label ?? "", role: owner?.role ?? "",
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

  /// The rows a picker lists, plus the current choice when it is not among them (a port of another device, an unknown
  /// name), so the picker can show what is chosen: a row of its own, not selectable, with the studio's reason when the
  /// snapshot names one (`studio.unresolved`), else "unknown port".
  static func pickerRows(_ rows: [PortRow], selected: String?, unresolved: [String: String] = [:]) -> [PortRow] {
    var out = rows
    if let sel = selected, !rows.contains(where: { $0.id == sel }) {
      let note = unresolved[sel] ?? "unknown port"
      out.append(PortRow(id: sel, kind: "level", name: sel, title: "\(sel) — \(note)", note: note, selectable: false))
    }
    return out
  }
}
