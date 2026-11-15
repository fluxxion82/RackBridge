import Foundation

/// The Rack bar (instance-and-rack §2.3, §4.2): under the rack header on every rack page while this editor's setup draft
/// differs from the applied setup or the applied setup changed under it (`HardwarePage.moved`). It carries what 0.2.1's
/// Setup section showed: the check's line (checking, valid, or the plug-in's error), a refused `setStudio`'s text, the
/// instances that would lose a port; Revert setup and Apply setup, or in `moved` the two choices that replace them. The
/// draft is one for the whole rack (`RackBridgeState.hardware`), so the bar is the same on every rack page. Derived from
/// `HardwarePage` and the snapshot each time; nil while there is nothing to apply (the instance header's Rack button
/// carries its mark on the same condition).
struct RackBar: Equatable {
  /// Top to bottom: the check's line, a refused `setStudio`, the losses.
  let lines: [PanelLine]
  /// Another editor applied a setup since this draft started: Continue with my changes and Use the applied setup stand in for
  /// Revert setup and Apply setup (no merge: design §2.3).
  let moved: Bool
  /// Revert setup (in `moved`: Use the applied setup, always offered).
  let canRevert: Bool
  /// Apply setup: the draft changed and the plug-in's latest check of it is valid.
  let canApply: Bool

  static let refusedPrefix = "setStudio:"
  static let revert = "Revert setup"
  static let apply = "Apply setup"
  static let keep = "Continue with my changes"
  static let useApplied = "Use the applied setup"
  static let checking = "Your unapplied setup changes: checking…"
  static let valid = "Your unapplied setup changes: valid. Apply setup restarts audio."
  static func error(_ e: String) -> String { "Your unapplied setup changes: \(StatusText.plain(e))" }

  /// Addition B: every module of the applied setup the draft no longer has, by name ("ES-3, ES-5"), so a module a move
  /// took out (`rewire`) or one going with another (`remove`) is named before Apply, whether or not an instance holds
  /// one of its ports; review h3: also one a move took out that was added in this draft (`HardwareDraft.autoRemoved`,
  /// not re-added since); nil when none goes.
  static func removedLine(_ page: HardwarePage) -> String? {
    let now = Set(page.draft.modules.map(\.id))
    let applied = HardwareDraft.decode(page.base).modules
    var gone = applied.filter { !now.contains($0.id) }.map(\.label)
    for r in page.draft.autoRemoved where !now.contains(r.id) && !applied.contains(where: { $0.id == r.id }) && !gone.contains(r.label) {
      gone.append(r.label)
    }
    return gone.isEmpty ? nil : "Apply setup removes \(gone.joined(separator: ", "))."
  }

  /// "Changes: modules, buffer." on the check's line.
  static func changesClause(_ kinds: [String]) -> String { "Changes: " + kinds.joined(separator: ", ") + "." }

  /// The kinds of thing the draft differs in from the setup it started from (what Apply setup would apply), in plain
  /// words: interfaces (added, removed, replaced), Live's interface, modules, timing trims, buffers, output trims of a
  /// recovered setup. Empty when only a typed trim not yet committed, or nothing the kinds name, differs.
  static func changes(_ page: HardwarePage, _ s: Snapshot) -> [String] {
    let was = HardwareDraft.decode(page.base), now = page.draft
    return [(now.devices != was.devices, "interfaces"), (now.liveDevice != was.liveDevice, "Live's interface"),
            (now.modules != was.modules, "modules"), (page.trimsMoved(s), "timing trim"),
            (page.buffersMoved(s), "buffer"), (page.recoveredTrims != nil, "output trims")]
      .compactMap { $0.0 ? $0.1 : nil }
  }

  init?(_ page: HardwarePage, _ s: Snapshot) {
    let check = page.state(s)
    let kinds = RackBar.changes(page, s)
    func with(_ text: String) -> String {
      kinds.isEmpty ? text : text + (text.last.map { ".…?!".contains($0) } == true ? " " : ". ") + RackBar.changesClause(kinds)
    }
    var lines: [PanelLine] = []
    switch check {
    case .unchanged: return nil
    case .pending: lines.append(PanelLine(text: with(RackBar.checking), tone: .secondary))
    case .valid: lines.append(PanelLine(text: with(RackBar.valid), tone: .normal))
    case .error(let e): lines.append(PanelLine(text: with(RackBar.error(e)), tone: .error))
    case .moved: lines.append(PanelLine(text: HardwareText.moved, tone: .warning))
    }
    if let e = s.commandError, e.hasPrefix(RackBar.refusedPrefix) {
      // The reason alone, in plain words (the command's name is the header notice's).
      let reason = e.dropFirst(RackBar.refusedPrefix.count).trimmingCharacters(in: .whitespaces)
      lines.append(PanelLine(text: StatusText.plain(reason), tone: .error))
    }
    if check != .moved {
      if let gone = RackBar.removedLine(page) { lines.append(PanelLine(text: gone, tone: .warning)) }
      // HardwarePage.applyCommand confirms the losses because the bar listed them (as 0.2.1's Setup section did).
      let losses = page.draft.losses(ports: s.studio.ports)
      if !losses.isEmpty { lines.append(PanelLine(text: "Apply: \(HardwareDraft.lossLine(losses)).", tone: .warning)) }
    }
    self.lines = lines
    moved = check == .moved
    canRevert = moved || page.changed(s)
    canApply = page.canApply(s)
  }
}
