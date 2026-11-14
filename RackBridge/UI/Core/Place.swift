import Foundation

/// Where the editor is (docs/plans/2026-11-13-instance-and-rack.md §4.1). Two levels: the instance (its role page, and
/// for a Voice the calibration page of one voice and the calibration tables) and the rack (shared by every instance in
/// the process: the overview, one jack's detail, and the legacy pages opened from the overview). `EditorCore` owns the
/// place; only `go`, `setRole` and `settle` change it. Each phase declares the cases it uses (phase D adds `setup`,
/// `audio` and `diagnostics`, and removes `legacy`).
enum Place: Hashable {
  /// The instance's role page (Clock, Voice, CV, Mixer). Where the editor opens.
  case role
  /// Instance level: the calibration page of voice `voice` (1...4), opened by Calibrate… on its voice row.
  case calibrate(voice: Int)
  /// Instance level: the calibration tables, opened by "Manage tables…" in a voice row's table menu.
  case tables
  /// The rack's first page: the overview (phase C), one card per module with its jacks.
  case rack
  /// Phase C: one jack of the rack (by port name, "es8.out3"), opened from its button or its In-use line on the overview,
  /// or by Previous / Next from another jack of its module.
  case jack(port: String)
  /// A 0.2.1 page shown until phase D replaces it, opened from the overview; `from` is where Back returns.
  case legacy(LegacyPage, from: Origin)

  enum LegacyPage: String, CaseIterable, Hashable {
    case hardware, device

    /// Phase C: the names the overview's rows give them (design §2.2), until phase D builds those pages.
    var title: String {
      switch self {
      case .hardware: return "Edit setup"
      case .device: return "Audio and timing"
      }
    }
  }

  enum Origin: Hashable {
    /// A row of the rack's overview (the only origin).
    case rack
  }

  /// Shown under the rack's header (shared by every instance) rather than the instance's.
  var isRack: Bool {
    switch self {
    case .role, .calibrate, .tables: return false
    case .rack, .jack, .legacy: return true
    }
  }

  /// Where Back goes; nil on the role page (it has no Back).
  var back: Place? {
    switch self {
    case .role: return nil
    case .calibrate, .tables, .rack: return .role
    case .jack, .legacy: return .rack
    }
  }

  /// The calibration page: entering it opens a calibration panel, so `go` never enters it straight from a maintenance
  /// place (a close followed at once by an open is refused by the plug-in while the ports settle).
  var isCalibration: Bool {
    if case .calibrate = self { return true }
    return false
  }

  /// A maintenance place: one that shows a calibration panel, a test level or an input trim run (the calibration page,
  /// a jack). Leaving it ends them (`EditorCore.depart`).
  var isMaintenance: Bool {
    switch self {
    case .calibrate, .jack: return true
    default: return false
    }
  }

  /// A place the editor can show: a calibration page names a voice in 1...4, a jack a port name.
  var isValid: Bool {
    switch self {
    case .calibrate(let n): return (1...VoiceSettings.maxVoices).contains(n)
    case .jack(let p): return !p.isEmpty
    default: return true
    }
  }

  /// The title beside Back: "Rack" on the overview, the page's name on a legacy page, "Voice 2 calibration" and
  /// "Calibration tables" on the instance's pages, a jack's port name (the header shows its label: `title(ports:)`); nil
  /// on the role page (its header shows the label and the role).
  var title: String? {
    switch self {
    case .role: return nil
    case .calibrate(let v): return "Voice \(v) calibration"
    case .tables: return "Calibration tables"
    case .rack: return "Rack"
    case .jack(let p): return p
    case .legacy(let page, _): return page.title
    }
  }

  /// The header's title: `title`, with a jack's label from `ports` ("ES-8 out 3"; its name when the setup lacks it).
  func title(ports: [StudioPort]) -> String? {
    if case .jack(let p) = self { return ports.first { $0.name == p }.map { PortTable.jackTitle($0, in: ports) } ?? p }
    return title
  }

  /// The Back button's text: `Back to "Lead"` on the overview (the instance's label, shortened in the middle to
  /// `labelWidth` points as `width` measures it: the view passes its button font's measure, so a wide label, CJK for one,
  /// keeps the fixed-size button inside 396 pt; "Back" when the label is empty), "Rack" on a jack and on a page opened
  /// from the overview, "Voice" on the calibration page and the tables; nil on the role page.
  func backTitle(label: String, width: (String) -> Double) -> String? {
    switch self {
    case .role: return nil
    case .calibrate, .tables: return "Voice"
    case .rack:
      let l = label.trimmingCharacters(in: .whitespacesAndNewlines)
      if l.isEmpty { return "Back" }
      return "Back to \"\(MiddleTruncation.fit(l, maxWidth: Self.labelWidth, width: width))\""
    case .jack, .legacy: return "Rack"
    }
  }

  /// The most the label takes of the overview's Back button, in points: with "‹ Back to """ (about 80 pt at the system
  /// font) and the button's insets the button stays under 260 pt, leaving the title room in the 372 pt a 396 pt header
  /// gives.
  static let labelWidth: Double = 150
}

/// The calibration page's request (instance-and-rack §4.1), kept by `EditorCore` while the place is
/// `.calibrate(voice:)`: set by `go`, followed by `receive`, cleared when the place changes.
enum CalibrationRequest: Equatable {
  /// `openCalibration` went out; no snapshot has shown the panel or the plug-in's refusal yet.
  case requested
  /// A snapshot showed this voice's panel (or it was open when the page was entered). From then on a snapshot without
  /// it ends the page (Save, Discard, Close, another voice's panel).
  case open
  /// The plug-in refused the open: its reason (the `commandError` after "openCalibration: "), kept after a later
  /// command clears `commandError`.
  case refused(String)

  /// The plug-in's prefix on an `openCalibration` refusal (RackBridge.mm HandleCommand).
  static let refusalPrefix = "openCalibration: "
}

/// What the calibration page of `voice` shows (instance-and-rack §4.1). Derived each time from the request and the
/// snapshot: the plug-in's refusal once one was latched; the panel while the snapshot shows this voice's (whatever its
/// stage: an aborted run stays with its message until the user leaves); "Opening…" otherwise.
enum CalibratePage: Equatable {
  case opening(String)
  case panel
  case refused(String)

  static func of(voice: Int, request: CalibrationRequest?, snapshot s: Snapshot) -> CalibratePage {
    if case .refused(let reason)? = request {
      return .refused("The calibration panel did not open: \(StatusText.plain(reason)).")
    }
    if s.calibration.voice == voice { return .panel }
    return .opening("Opening the calibration panel for voice \(voice)…")
  }
}
