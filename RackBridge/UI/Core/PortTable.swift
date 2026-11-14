import Foundation

/// One entry of a port picker: one port of the studio (schema 7's `studio.ports`).
struct PortRow: Identifiable, Equatable {
  /// The port's name (`es5.gate1`), the picker's tag.
  let id: String
  /// The port's kind: "level", "gate", "cv12" or "input" (a gate row is the only output a continuous signal cannot take).
  let kind: String
  /// The port's label, "ES-5 gate 1".
  let name: String
  /// Task 17b: `name`, then " · ±<volts> V" on a level port (" · slow" on an ESX-8CV output in a gate picker), then
  /// " — <note>" when there is one: "ES-8 out 1 · ±10 V", "MOTU out 1 · ±8.5 V — taken by Bass (Pitch 1)".
  let title: String
  /// Why the port is unavailable, or which of this instance's signals holds it ("Clock"); nil when it is simply
  /// free, or already the picker's own signal.
  let note: String?
  /// This instance may claim it: not reserved, and free or already held for the picker's own signal. A port this
  /// instance holds for another signal is not selectable in a picker (with no picker context it is).
  let selectable: Bool
  /// Task 17b: the port's module id ("es3") and its label as a picker section names it ("ES-3"; `PortTable.grouped`).
  var module: String = ""
  var group: String = ""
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
    // 0.2.1: the engine's reason in the editor's words before the port's label is put in (a label is never translated):
    // the claim "<port> — not in this studio" (wants.h) recognised with its own port, any other reason by its frame.
    var why = StatusText.plain(reason)
    if let p = port, reason == "\(p) — not in this studio" { why = "\(p) — not in this setup" }
    return rawErrorLine(port: port, reason: why, in: ports)
  }

  private static func rawErrorLine(port: String?, reason: String, in ports: [StudioPort]?) -> String {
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
    if reason == "ES-5 disabled" { return "\(name) needs the ES-5, which is off (Rack › Hardware)" }
    if reason == "ES-5 data" { return "\(name) carries the ES-5's data" }
    return "\(name): \(reason)"
  }

  /// Task 17b: "±10 V", "±8.5 V": one decimal only when the volts are not whole.
  static func voltsText(_ v: Double) -> String {
    let r = (v * 10).rounded() / 10
    return r == r.rounded() ? String(format: "±%.0f V", r) : String(format: "±%.1f V", r)
  }

  /// Task 17b: a port's module as a picker section names it: its label without the jack ("ES-3 out 2" → "ES-3", "MOTU
  /// UltraLite in 1" → "MOTU UltraLite"); the module id when the label has no jack word and number.
  static func moduleLabel(_ port: StudioPort) -> String {
    var words = port.label.split(separator: " ", omittingEmptySubsequences: true)
    if words.count >= 3, let last = words.last, Int(last) != nil {
      words.removeLast(2)
      return words.joined(separator: " ")
    }
    return port.module.isEmpty ? port.label : port.module
  }

  /// Task 17b (design §7.3, review F9): an ESX-8CV output (a multiplexed DAC: it updates every 24 samples).
  static func isSlow(_ port: StudioPort) -> Bool { port.module == "esx8cv" || port.module.hasPrefix("esx8cv-") }

  /// Task 17b: what a row adds after the label: the range on a level port ("±10 V"), "slow" on an ESX-8CV output in a
  /// gate picker; nil for anything else (gates, Cv12 outputs, inputs).
  static func detail(_ port: StudioPort, signal: String? = nil) -> String? {
    if let s = signal, Signal.gateLike(s), isSlow(port), port.kind != StudioPort.input { return "slow" }
    if port.kind == "level", let v = port.voltsFs, v.isFinite, v > 0 { return voltsText(v) }
    return nil
  }

  /// "<label>[ · <detail>][ — <note>]".
  static func title(_ port: StudioPort, signal: String? = nil, note: String?) -> String {
    var t = port.label
    if let d = detail(port, signal: signal) { t += " · \(d)" }
    if let n = note { t += " — \(n)" }
    return t
  }

  /// Task 17b: `rows` in sections by module, in the order the modules first appear (the table's ordinal order is
  /// module order): [("ES-8", [...]), ("ES-3", [...]), ("ES-5", [...])]. A row with no module label (a picker's
  /// current choice the studio does not know) is a section of its own, "Other". T17b-3: keyed by module id, titled by
  /// label (`sections`).
  static func grouped(_ rows: [PortRow]) -> [(module: String, rows: [PortRow])] {
    sections(rows) { r in r.group.isEmpty ? ("", "Other") : (r.module, r.group) }
  }

  /// T17b-3: `items` in sections by module id, in first-appearance order, each titled by its module's label. Labels are
  /// not unique (the catalogue names every ESX-8CV "ESX-8CV" until renamed): a title two sections share gets each
  /// section's module id, "ESX-8CV (esx8cv-2)", so the titles (the views' identities) stay unique.
  static func sections<T>(_ items: [T], key: (T) -> (module: String, label: String)) -> [(module: String, rows: [T])] {
    var order: [(module: String, label: String, rows: [T])] = []
    for item in items {
      let k = key(item)
      if let i = order.firstIndex(where: { $0.module == k.module }) { order[i].rows.append(item) } else { order.append((k.module, k.label, [item])) }
    }
    let labels = order.map(\.label)
    return order.map { g in
      let shared = labels.filter { $0 == g.label }.count > 1 && !g.module.isEmpty
      return (shared ? "\(g.label) (\(g.module))" : g.label, g.rows)
    }
  }

  /// T17b-1: `label` shortened to `maxWidth` (`width` measures a string): the module part loses its middle and the jack
  /// ("in 12") stays, "MOTU\u{2026}ck1 in 12"; with no room for the module the jack alone; with no room for that, or a
  /// label without a jack, `MiddleTruncation` of the whole. A label that fits is kept.
  static func fitLabel(_ label: String, maxWidth: Double, width: (String) -> Double) -> String {
    guard width(label) > maxWidth else { return label }
    var words = label.split(separator: " ", omittingEmptySubsequences: true)
    guard words.count >= 3, let last = words.last, Int(last) != nil else {
      return MiddleTruncation.fit(label, maxWidth: maxWidth, width: width)
    }
    let jack = words.suffix(2).joined(separator: " ")
    words.removeLast(2)
    let module = MiddleTruncation.fit(words.joined(separator: " "), maxWidth: maxWidth - width(" " + jack), width: width)
    if module != MiddleTruncation.ellipsis, maxWidth - width(" " + jack) > 0 { return "\(module) \(jack)" }
    return width(jack) <= maxWidth ? jack : MiddleTruncation.fit(label, maxWidth: maxWidth, width: width)
  }

  /// The AC-coupling reservation the table gives an input (engine `kAcCoupledReason`).
  static let acCoupled = "AC-coupled: cannot carry CV"

  /// Task 17b: the input ports of `device` (nil: every device) in table order, for the input pickers (route sources, the
  /// envelope input, the input trim's input). A port the table cannot deliver (AC-coupled, not mapped) is listed with
  /// its reason ("ES-8 in 2 — not mapped", "MOTU in 1 — AC-coupled: cannot carry CV") and is not selectable;
  /// `thisInstance` 0 (no slot) makes nothing selectable.
  static func inputRows(ports: [StudioPort], device: String? = nil, thisInstance: Int = 1) -> [PortRow] {
    var seen = Set<String>()
    return ports.filter { p in
      p.kind == StudioPort.input && (device == nil || p.device == device) && seen.insert(p.name).inserted
    }.map { p in
      let note = reservation(p)
      return PortRow(id: p.name, kind: p.kind, name: p.label, title: title(p, note: note), note: note,
                     selectable: note == nil && thisInstance != 0, module: p.module, group: moduleLabel(p))
    }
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
  /// - Task 17b: a gate row is not offered to a continuous `signal` (`Signal.continuous`: it needs a level); each row's
  ///   title carries its range or "slow" (`detail`).
  static func rows(ports: [StudioPort], thisInstance: Int, device: String? = nil, signal: String? = nil) -> [PortRow] {
    let continuous = signal.map(Signal.continuous) ?? false
    return outputs(ports, device: device).filter { !continuous || $0.kind != StudioPort.gate }.map { port in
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
      return PortRow(id: port.name, kind: port.kind, name: port.label, title: title(port, signal: signal, note: note),
                     note: note, selectable: selectable, module: port.module, group: moduleLabel(port))
    }
  }

  /// One line of the Ports page.
  struct Listing: Equatable, Identifiable {
    let id: String
    /// "ES-8 out 1", with its range on a level port (Task 17b): "ES-8 out 1 · ±10 V".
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
    /// Task 17b: the studio device id ("dev1") and the module section ("ES-3") the page groups it under (T17b-3: by
    /// module id).
    var device: String = ""
    var group: String = ""
    var module: String = ""
  }

  /// The output ports of `device` in ordinal order with their holders, for the Ports page (the reservation wins over a
  /// holder, as in `rows`). `thisInstance` 0 (no slot) holds nothing.
  static func listing(ports: [StudioPort], thisInstance: Int, device: String? = nil) -> [Listing] {
    outputs(ports, device: device).map { port in
      let reserved = reservation(port)
      let owner = reserved == nil ? port.owner : nil
      return Listing(id: port.name, name: title(port, note: nil), holder: owner?.label ?? "", role: owner?.role ?? "",
                     signal: owner.map { signalTitle($0.signal) } ?? "", note: reserved,
                     mine: owner.map { $0.instanceId == thisInstance && thisInstance != 0 } ?? false,
                     device: port.device, group: moduleLabel(port), module: port.module)
    }
  }

  /// Task 17b: the Ports page by device, then module: each studio device (`devices`, in the studio's order; a device the
  /// list lacks is named by its id) with its outputs' lines in sections by module. Owner's review (0.2.1): `heading` is
  /// nil with one interface record (its name above a module of the same name read as a module), "On <interface>" with
  /// several records, whether or not each holds outputs (shown in the secondary style, so it cannot be read as a module).
  static func pages(ports: [StudioPort], devices: [StudioDeviceStatus], thisInstance: Int)
    -> [(device: String, heading: String?, modules: [(module: String, rows: [Listing])])] {
    let lines = listing(ports: ports, thisInstance: thisInstance)
    var ids = devices.map(\.id)
    for l in lines where !ids.contains(l.device) { ids.append(l.device) }
    let found = ids.compactMap { id -> (device: String, modules: [(module: String, rows: [Listing])])? in
      let mine = lines.filter { $0.device == id }
      guard !mine.isEmpty else { return nil }
      let modules = sections(mine) { l in (l.module, l.group) }
      let name = devices.first { $0.id == id }?.name ?? ""
      return (name.isEmpty ? id : name, modules)
    }
    // From the setup's interface records (before groups without outputs are dropped): a second record with only inputs
    // or no module still makes the headings needed.
    let several = ids.count > 1
    return found.map { ($0.device, several ? "On \($0.device)" : nil, $0.modules) }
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
      let note = StatusText.plain(unresolved[sel] ?? "unknown port")
      out.append(PortRow(id: sel, kind: rows.first?.kind ?? "level", name: sel, title: "\(sel) — \(note)", note: note,
                         selectable: false))
    }
    return out
  }
}
