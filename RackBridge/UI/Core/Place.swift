import Foundation

/// Where the editor is (docs/plans/2026-11-13-instance-and-rack.md §4.1). Two levels: the instance (its role page, and
/// in phase A the legacy Calibrate page opened by Calibrate… on a voice row) and the rack (shared by every instance in
/// the process: the hub and the legacy pages opened from it). `EditorCore` owns the place; only `go`, `setRole` and
/// `settle` change it. Phase A declares the cases it uses; later phases add theirs (§4.1's `calibrate`, `tables`,
/// `jack`, `setup`, `audio`, `diagnostics`) and phase D removes `legacy`.
enum Place: Hashable {
  /// The instance's role page (Clock, Voice, CV, Mixer). Where the editor opens.
  case role
  /// The rack's first page. Phase A: a hub of four rows, one per legacy page.
  case rack
  /// A 0.2.1 page shown unchanged until its phase removes it; `from` is where Back returns.
  case legacy(LegacyPage, from: Origin)

  enum LegacyPage: String, CaseIterable, Hashable {
    case ports, hardware, device, calibrate

    var title: String {
      switch self {
      case .ports: return "Ports"
      case .hardware: return "Hardware"
      case .device: return "Device"
      case .calibrate: return "Calibrate"
      }
    }
  }

  enum Origin: Hashable {
    /// A row of the rack's hub.
    case rack
    /// Calibrate… on voice row `n` of the Voice page (the voice the page opens the panel for).
    case voice(Int)
  }

  /// Shown under the rack's header (shared by every instance) rather than the instance's.
  var isRack: Bool {
    switch self {
    case .role: return false
    case .rack: return true
    case .legacy(_, let from): return from == .rack
    }
  }

  /// Where Back goes; nil on the role page (it has no Back).
  var back: Place? {
    switch self {
    case .role: return nil
    case .rack: return .role
    case .legacy(_, .rack): return .rack
    case .legacy(_, .voice): return .role
    }
  }

  /// A maintenance place: one that shows a calibration panel, a test level or an input trim run (phase A: the legacy
  /// Calibrate page, from either origin). Leaving it ends them (`EditorCore.depart`); `go` never moves from one straight
  /// to another.
  var isCalibration: Bool {
    if case .legacy(.calibrate, _) = self { return true }
    return false
  }

  /// A place phase A can show: a page opened from a voice row is the Calibrate page, for a voice in 1...4.
  var isValid: Bool {
    guard case .legacy(let page, .voice(let n)) = self else { return true }
    return page == .calibrate && (1...VoiceSettings.maxVoices).contains(n)
  }

  /// The header's title: "Rack" on the hub, the page's name on a legacy page; nil on the role page (its header shows
  /// the label and the role).
  var title: String? {
    switch self {
    case .role: return nil
    case .rack: return "Rack"
    case .legacy(let page, _): return page.title
    }
  }

  /// The Back button's text: `Back to "Lead"` on the hub (the instance's label, shortened in the middle to `labelWidth`
  /// points as `width` measures it: the view passes its button font's measure, so a wide label, CJK for one, keeps the
  /// fixed-size button inside 396 pt; "Back" when the label is empty), "Rack" on a page opened from the hub, "Voice" on
  /// one opened from a voice row; nil on the role page.
  func backTitle(label: String, width: (String) -> Double) -> String? {
    switch self {
    case .role: return nil
    case .rack:
      let l = label.trimmingCharacters(in: .whitespacesAndNewlines)
      if l.isEmpty { return "Back" }
      return "Back to \"\(MiddleTruncation.fit(l, maxWidth: Self.labelWidth, width: width))\""
    case .legacy(_, .rack): return "Rack"
    case .legacy(_, .voice): return "Voice"
    }
  }

  /// The most the label takes of the hub's Back button, in points: with "‹ Back to """ (about 80 pt at the system font)
  /// and the button's insets the button stays under 260 pt, leaving the title room in the 372 pt a 396 pt header gives.
  static let labelWidth: Double = 150
}
