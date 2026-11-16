import Foundation

/// The rack's first page (instance-and-rack §2.2, §4.2), from one snapshot: a line per interface and the interface Live
/// plays on; the refused setup's reason; one card per module that has jacks in the setup in use (`studio.ports`), in the
/// setup's order (`HardwareDraft.tree`), under "On <interface>" only when the setup has several interfaces. A card has
/// the module's title and the Hardware page's connection line (`HardwareDraft.moduleLine`), its jacks in rows of eight
/// led by their kind, and the In-use lines: one per held or reserved output and gate, one per input a route reads, then
/// the count of free outputs and gates. Colour is never the only carrier: each jack's accessibility text and the In-use
/// lines say who holds what.
struct RackOverview: Equatable {
  /// The kind word that leads a jack row and names a jack in an In-use line.
  enum Kind: String, Equatable {
    case output = "out", gate = "gate", input = "in"

    init(_ port: StudioPort) {
      switch port.kind {
      case StudioPort.input: self = .input
      case StudioPort.gate: self = .gate
      default: self = .output   // level and Cv12
      }
    }
  }

  struct Jack: Equatable, Identifiable {
    let port: String
    var id: String { port }
    /// The number on the button: the jack's own ("es3.out2" → 2).
    let number: Int
    let kind: Kind
    /// What holds an output or gate (`PortTable.tint`); an input is `.reserved` when it cannot be read, else `.none`.
    let tint: PortTable.Tint
    /// Held by this instance (the button is ringed).
    let mine: Bool
    /// An input at least one route reads (inputs are read, not held).
    let read: Bool
    /// "ES-8 out 1, Lead, Pitch 1", "ES-8 out 2, free", "ES-8 in 1, read by Bass, Lead".
    let accessibility: String
  }

  struct JackRow: Equatable, Identifiable {
    let id: String
    let kind: Kind
    /// The row's kind word ("out"); "" on a kind's second row (a sixteen-output module's jacks 9-16).
    let lead: String
    let jacks: [Jack]
  }

  /// An In-use line; pressing it opens `port`'s detail.
  struct Line: Equatable, Identifiable {
    let port: String
    var id: String { port }
    let text: String
  }

  struct Card: Equatable, Identifiable {
    /// The module id ("es3").
    let module: String
    var id: String { module }
    /// "On <interface>" above the first card of an interface, with several interfaces; nil otherwise.
    let heading: String?
    let title: String
    /// "8 outputs, 4 inputs · USB"; nil for a module the setup's text does not list (a refused or unreadable one).
    let line: String?
    let rows: [JackRow]
    let inUse: [Line]
    /// "5 outputs free"; nil for a module with no output or gate.
    let free: String?
  }

  /// "ES-8 · playing", "UltraLite-mk5 · not connected".
  let interfaces: [String]
  /// Phase E (design §2.2): while the rack does not play (`RackProblem`, the header's notice's own predicate), the line
  /// and the button at the top of the overview that lead to the fix, to the same place as the notice's.
  struct Recovery: Equatable {
    /// The refused setup's reason in Edit setup's words; otherwise the notice's text.
    let text: String
    let level: Notice.Level
    /// "Start from a working setup", "Restart audio", or the page it opens ("Edit setup", "Audio and timing").
    let button: String
    let action: Notice.Action
    /// Start from a working setup: it also asks for the recovery draft, unless this editor holds a draft of its own
    /// (`RackBridgeState.startRecovery`).
    let startsRecovery: Bool
  }

  /// "Live plays on Clarett 8Pre"; nil without an interface record.
  let live: String?
  /// While the rack does not play: what leads to the fix; nil while it plays.
  let recovery: Recovery?
  let cards: [Card]
  /// Shown instead of the cards when the setup in use has no jack.
  let empty: String?

  /// Jacks per row: a sixteen-jack module takes two rows, so a row never needs less than a clickable button's width.
  static let rowLength = 8
  static let emptyText = "No modules yet. Edit setup adds your audio interface and its modules."

  init(_ s: Snapshot) {
    // Each device once, the first record winning: a refused setup may repeat one, and the snapshot keeps both records.
    var seenDevices = Set<String>()
    let devices = s.studio.devices.filter { seenDevices.insert($0.id).inserted }
    interfaces = devices.map { d in "\(d.name.isEmpty ? d.id : d.name) · \(RackOverview.stateWord(d))" }
    let draft = HardwareDraft.decode(s.studio.json)
    if devices.isEmpty {
      live = nil
    } else if s.liveDevice.uid.isEmpty && s.liveDevice.name.isEmpty {
      live = "Live plays on the same interface"
    } else {
      live = "Live plays on \(s.liveDevice.name.isEmpty ? s.liveDevice.uid : s.liveDevice.name)"
    }
    recovery = RackProblem(s).map(RackOverview.recovery)

    // The setup in use: every port once, in the table's order.
    var seen = Set<String>()
    let ports = s.studio.ports.filter { seen.insert($0.name).inserted }
    let listing = Dictionary(PortTable.listing(ports: ports, thisInstance: s.instanceId).map { ($0.id, $0) },
                             uniquingKeysWith: { a, _ in a })
    // Devices: the setup's records first, then any a port names; several of them: "On <interface>" headings.
    var ids = devices.map(\.id)
    for p in ports where !ids.contains(p.device) { ids.append(p.device) }
    let several = ids.count > 1
    var cards: [Card] = []
    let titles = PortTable.moduleTitles(ports)   // modules that would share a title under one interface
    for id in ids {
      let onDevice = ports.filter { $0.device == id }
      guard !onDevice.isEmpty else { continue }
      // Modules in the setup's order (each base module, then what it hosts), then any module only the ports name; each
      // id once (a refused setup's text may repeat one).
      var order: [String] = []
      for m in draft.tree(device: id).map(\.module.id) where !order.contains(m) && onDevice.contains(where: { $0.module == m }) {
        order.append(m)
      }
      for p in onDevice where !order.contains(p.module) { order.append(p.module) }
      let name = devices.first { $0.id == id }.map { $0.name.isEmpty ? id : $0.name } ?? id
      for (k, module) in order.enumerated() {
        let mine = onDevice.filter { $0.module == module }
        let m = draft.modules.first { $0.id == module }
        cards.append(RackOverview.card(module: module, ports: mine, draft: draft, title: titles[module] ?? m?.label, s: s, listing: listing,
                                       heading: several && k == 0 ? "On \(name)" : nil))
      }
    }
    self.cards = cards
    empty = cards.isEmpty ? RackOverview.emptyText : nil
  }

  /// The overview's recovery for `p`: the notice's place and text; for a refused setup its reason and Start from a
  /// working setup (design §2.2), for a lost interface Restart audio (as the notice).
  static func recovery(_ p: RackProblem) -> Recovery {
    let n = p.notice(rack: true)
    let action = p.place.map(Notice.Action.show) ?? .restartAudio
    switch p {
    case .refused(let reason):
      return Recovery(text: HardwareText.refused(reason), level: .error, button: HardwareText.recover, action: action,
                      startsRecovery: true)
    case .lost, .reconnected:
      return Recovery(text: n.text, level: n.level, button: "Restart audio", action: action, startsRecovery: false)
    case .offline, .noInterface, .stopped:
      return Recovery(text: n.text, level: n.level, button: p.place?.title ?? "", action: action, startsRecovery: false)
    }
  }

  /// A studio device's state in plain words.
  static func stateWord(_ d: StudioDeviceStatus) -> String {
    switch d.status {
    case "running": return "playing"
    case "offline": return "not connected"
    case "error": return d.error.isEmpty ? "error" : "error: \(StatusText.plain(d.error))"
    default: return "stopped"
    }
  }

  /// The jack's own number: the digits its name ends with ("es3.out12" → 12); `fallback` when it has none.
  static func number(_ name: String, fallback: Int) -> Int {
    let digits = String(name.reversed().prefix { $0.isNumber }.reversed())
    return Int(digits) ?? fallback
  }

  private static func card(module: String, ports: [StudioPort], draft: HardwareDraft, title: String?, s: Snapshot,
                           listing: [String: PortTable.Listing], heading: String?) -> Card {
    var jacks: [Jack] = []
    var inUse: [Line] = []
    var counts: [(kind: Kind, free: Int)] = []
    var ordinals: [Kind: Int] = [:]   // the fallback number: the jack's place among the module's jacks of its kind
    for p in ports {
      let kind = Kind(p)
      ordinals[kind, default: 0] += 1
      let n = number(p.name, fallback: ordinals[kind]!)
      let jackWord = "\(kind.rawValue) \(n)"
      if kind == .input {
        let why = PortTable.reserved(p.name, in: s.studio.ports)
        let readers = s.inputs.port(named: p.name)?.meter.readers ?? []
        let known = p.device == s.instanceDevice   // the snapshot meters the instance's interface's inputs only
        let text = why.map { "\(p.label), \($0)" }
          ?? (!readers.isEmpty ? "\(p.label), read by \(readers.joined(separator: ", "))" : known ? "\(p.label), not read" : p.label)
        jacks.append(Jack(port: p.name, number: n, kind: kind, tint: why == nil ? .none : .reserved, mine: false,
                          read: !readers.isEmpty, accessibility: text))
        if why == nil, !readers.isEmpty {
          inUse.append(Line(port: p.name, text: "\(jackWord) · read by \(readers.joined(separator: ", "))"))
        }
        continue
      }
      let l = listing[p.name]
      let tint = l.map(PortTable.tint(for:)) ?? .none
      let mine = l?.mine ?? false
      let text: String
      if let why = l?.note {
        text = "\(p.label), reserved: \(why)"
        inUse.append(Line(port: p.name, text: "\(jackWord) · \(why)"))
      } else if let l, !l.holder.isEmpty {
        let who = mine ? "\(l.holder) (this instance)" : l.holder
        text = "\(p.label), \(who), \(l.signal)"
        inUse.append(Line(port: p.name, text: "\(jackWord) · \(who) · \(l.signal)"))
      } else {
        text = "\(p.label), free"
      }
      let free = l?.note == nil && (l?.holder.isEmpty ?? true)
      if let i = counts.firstIndex(where: { $0.kind == kind }) { counts[i].free += free ? 1 : 0 } else { counts.append((kind, free ? 1 : 0)) }
      jacks.append(Jack(port: p.name, number: n, kind: kind, tint: tint, mine: mine, read: false, accessibility: text))
    }
    // Rows of eight per kind, in the order the kinds first appear.
    var rows: [JackRow] = []
    var kinds: [Kind] = []
    for j in jacks where !kinds.contains(j.kind) { kinds.append(j.kind) }
    for kind in kinds {
      let all = jacks.filter { $0.kind == kind }
      for (r, start) in stride(from: 0, to: all.count, by: rowLength).enumerated() {
        rows.append(JackRow(id: "\(module).\(kind.rawValue).\(r)", kind: kind, lead: r == 0 ? kind.rawValue : "",
                            jacks: Array(all[start..<min(start + rowLength, all.count)])))
      }
    }
    let free = counts.isEmpty ? nil : counts.map { c in
      let word = c.kind == .gate ? "gate" : "output"
      return "\(c.free) \(word)\(c.free == 1 ? "" : "s")"
    }.joined(separator: ", ") + " free"
    let m = draft.modules.first { $0.id == module }
    return Card(module: module, heading: heading, title: title ?? ports.first.map(PortTable.moduleLabel) ?? module,
                line: m.map { HardwareDraft.moduleLine($0, in: draft) }, rows: rows, inUse: inUse, free: free)
  }
}
