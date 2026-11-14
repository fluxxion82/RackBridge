import Foundation

/// Where the editor is (docs/plans/2026-11-13-instance-and-rack.md §4.1). Two levels: the instance (its role page, and
/// for a Voice the calibration page of one voice and the calibration tables) and the rack (shared by every instance in
/// the process: the hub and the legacy pages opened from it). `EditorCore` owns the place; only `go`, `setRole` and
/// `settle` change it. Each phase declares the cases it uses (phase C adds `jack`, phase D `setup`, `audio` and
/// `diagnostics`, and removes `legacy`).
enum Place: Hashable {
  /// The instance's role page (Clock, Voice, CV, Mixer). Where the editor opens.
  case role
  /// Instance level: the calibration page of voice `voice` (1...4), opened by Calibrate… on its voice row.
  case calibrate(voice: Int)
  /// Instance level: the calibration tables, opened by "Manage tables…" in a voice row's table menu.
  case tables
  /// The rack's first page. Phases A and B: a hub of four rows, one per legacy page.
  case rack
  /// A 0.2.1 page shown until its phase removes it, opened from the hub; `from` is where Back returns.
  case legacy(LegacyPage, from: Origin)

  enum LegacyPage: String, CaseIterable, Hashable {
    case ports, hardware, device, calibrate

    var title: String {
      switch self {
      case .ports: return "Ports"
      case .hardware: return "Hardware"
      case .device: return "Device"
      case .calibrate: return "Output and input trim"   // phase B: calibration and tables went to the Voice page
      }
    }
  }

  enum Origin: Hashable {
    /// A row of the rack's hub (phase B: the only origin; Calibrate… on a voice row opens `calibrate(voice:)`).
    case rack
  }

  /// Shown under the rack's header (shared by every instance) rather than the instance's.
  var isRack: Bool {
    switch self {
    case .role, .calibrate, .tables: return false
    case .rack, .legacy: return true
    }
  }

  /// Where Back goes; nil on the role page (it has no Back).
  var back: Place? {
    switch self {
    case .role: return nil
    case .calibrate, .tables, .rack: return .role
    case .legacy: return .rack
    }
  }

  /// A maintenance place: one that shows a calibration panel, a test level or an input trim run (the calibration page,
  /// and the legacy Calibrate page with its output and input trim). Leaving it ends them (`EditorCore.depart`); `go`
  /// never moves from one straight to another.
  var isCalibration: Bool {
    switch self {
    case .calibrate, .legacy(.calibrate, _): return true
    default: return false
    }
  }

  /// A place the editor can show: a calibration page names a voice in 1...4.
  var isValid: Bool {
    guard case .calibrate(let n) = self else { return true }
    return (1...VoiceSettings.maxVoices).contains(n)
  }

  /// The title beside Back: "Rack" on the hub, the page's name on a legacy page, "Voice 2 calibration" and
  /// "Calibration tables" on the instance's pages; nil on the role page (its header shows the label and the role).
  var title: String? {
    switch self {
    case .role: return nil
    case .calibrate(let v): return "Voice \(v) calibration"
    case .tables: return "Calibration tables"
    case .rack: return "Rack"
    case .legacy(let page, _): return page.title
    }
  }

  /// The Back button's text: `Back to "Lead"` on the hub (the instance's label, shortened in the middle to `labelWidth`
  /// points as `width` measures it: the view passes its button font's measure, so a wide label, CJK for one, keeps the
  /// fixed-size button inside 396 pt; "Back" when the label is empty), "Rack" on a page opened from the hub, "Voice" on
  /// the calibration page and the tables; nil on the role page.
  func backTitle(label: String, width: (String) -> Double) -> String? {
    switch self {
    case .role: return nil
    case .calibrate, .tables: return "Voice"
    case .rack:
      let l = label.trimmingCharacters(in: .whitespacesAndNewlines)
      if l.isEmpty { return "Back" }
      return "Back to \"\(MiddleTruncation.fit(l, maxWidth: Self.labelWidth, width: width))\""
    case .legacy: return "Rack"
    }
  }

  /// The most the label takes of the hub's Back button, in points: with "‹ Back to """ (about 80 pt at the system font)
  /// and the button's insets the button stays under 260 pt, leaving the title room in the 372 pt a 396 pt header gives.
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
