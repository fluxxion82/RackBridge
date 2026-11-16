import Foundation

/// Where the editor is (docs/plans/2026-11-13-instance-and-rack.md §4.1). Two levels: the instance (its role page, and
/// for a Voice the calibration page of one voice and the calibration tables) and the rack (shared by every instance in
/// the process: the overview, one jack's detail, Edit setup, Audio and timing, Diagnostics). `EditorCore` owns the place;
/// only `go`, `setRole` and `settle` change it.
enum Place: Hashable {
  /// The instance's role page (Clock, Voice, CV, Mixer). Where the editor opens.
  case role
  /// Instance level: the calibration page of voice `voice` (1...4), opened by Calibrate… on its voice row.
  case calibrate(voice: Int)
  /// Instance level: the calibration tables, opened by "Manage tables…" in a voice row's table menu.
  case tables
  /// The rack's first page: the overview, one card per module with its jacks.
  case rack
  /// One jack of the rack (by port name, "es8.out3"), opened from its button or its In-use line on the overview, or by
  /// Previous / Next from another jack of its module.
  case jack(port: String)
  /// Edit setup: the audio interface, Live plays on, the modules and Advanced (the setup draft's page). `focus`: a row
  /// the page brings into view and marks when it opens.
  case setup(focus: SetupFocus?)
  /// Audio and timing: Playing now (the applied setup) and Part of the setup (the draft's buffers and timing trims).
  case audio(focus: AudioFocus?)
  /// Diagnostics: the bridge's status, counters and timing lines.
  case diagnostics

  /// Shown under the rack's header (shared by every instance) rather than the instance's.
  var isRack: Bool {
    switch self {
    case .role, .calibrate, .tables: return false
    case .rack, .jack, .setup, .audio, .diagnostics: return true
    }
  }

  /// Where Back goes; nil on the role page (it has no Back).
  var back: Place? {
    switch self {
    case .role: return nil
    case .calibrate, .tables, .rack: return .role
    case .jack, .setup, .audio, .diagnostics: return .rack
    }
  }

  /// The calibration page: entering it opens a calibration panel, so `go` never enters it straight from a maintenance
  /// place (a close followed at once by an open is refused by the plug-in while the ports settle).
  var isCalibration: Bool {
    if case .calibrate = self { return true }
    return false
  }

  /// A maintenance place: one that shows a calibration panel, a test level or an input trim run (the calibration page,
  /// a jack). Leaving it ends them (`EditorCore.depart`). Edit setup, Audio and timing and Diagnostics hold none: their
  /// restarting commands (Apply setup, Apply timing trim, Restart audio) find no cleanup there.
  var isMaintenance: Bool {
    switch self {
    case .calibrate, .jack: return true
    default: return false
    }
  }

  /// Edit setup, whatever its focus: Return applies the setup only there (design §2.3).
  var isSetup: Bool {
    if case .setup = self { return true }
    return false
  }

  /// A place the editor can show: a calibration page names a voice in 1...4, a jack a port name.
  var isValid: Bool {
    switch self {
    case .calibrate(let n): return (1...VoiceSettings.maxVoices).contains(n)
    case .jack(let p): return !p.isEmpty
    default: return true
    }
  }

  /// The title beside Back: "Rack" on the overview, the page's name on a rack page, "Voice 2 calibration" and
  /// "Calibration tables" on the instance's pages, a jack's port name (the header shows its label: `title(ports:)`); nil
  /// on the role page (its header shows the label and the role).
  var title: String? {
    switch self {
    case .role: return nil
    case .calibrate(let v): return "Voice \(v) calibration"
    case .tables: return "Calibration tables"
    case .rack: return "Rack"
    case .jack(let p): return p
    case .setup: return "Edit setup"
    case .audio: return "Audio and timing"
    case .diagnostics: return "Diagnostics"
    }
  }

  /// The header's title: `title`, with a jack's label from `ports` ("ES-8 out 3"; its name when the setup lacks it).
  func title(ports: [StudioPort]) -> String? {
    if case .jack(let p) = self { return ports.first { $0.name == p }.map { PortTable.jackTitle($0, in: ports) } ?? p }
    return title
  }

  /// The Back button's text: `Back to "Lead"` on the overview (the instance's label, shortened in the middle to
  /// `labelWidth` points as `width` measures it: the view passes its button font's measure, so a wide label, CJK for one,
  /// keeps the fixed-size button inside 396 pt; "Back" when the label is empty), "Rack" on every other rack page,
  /// "Voice" on the calibration page and the tables; nil on the role page.
  func backTitle(label: String, width: (String) -> Double) -> String? {
    switch self {
    case .role: return nil
    case .calibrate, .tables: return "Voice"
    case .rack:
      let l = label.trimmingCharacters(in: .whitespacesAndNewlines)
      if l.isEmpty { return "Back" }
      return "Back to \"\(MiddleTruncation.fit(l, maxWidth: Self.labelWidth, width: width))\""
    case .jack, .setup, .audio, .diagnostics: return "Rack"
    }
  }

  /// The most the label takes of the overview's Back button, in points: with "‹ Back to """ (about 80 pt at the system
  /// font) and the button's insets the button stays under 260 pt, leaving the title room in the 372 pt a 396 pt header
  /// gives.
  static let labelWidth: Double = 150

  /// Phase E: the place by its path ("Rack › Edit setup › Audio interface"), as texts name places (design §2.3): a
  /// notice's Show says where it leads in its tooltip and its accessibility label.
  var path: String {
    switch self {
    case .role: return "this instance's page"
    case .calibrate, .tables: return title ?? ""
    case .rack: return "Rack"
    case .jack(let p): return "Rack › \(p)"
    case .setup(let f): return "Rack › Edit setup" + (f.map { " › \($0.title)" } ?? "")
    case .audio(let f): return "Rack › Audio and timing" + (f.map { " › \($0.title)" } ?? "")
    case .diagnostics: return "Rack › Diagnostics"
    }
  }

  /// Whether `other` is this place or the same page at another focus (Edit setup, Audio and timing): a Show to it would
  /// show nothing new.
  func isSamePage(as other: Place) -> Bool {
    switch (self, other) {
    case (.setup, .setup), (.audio, .audio): return true
    default: return self == other
    }
  }

  /// Phase E (design §4.2: "Pressing Show on the page it points to scrolls to the row"): the row a Show for `to` brings
  /// into view without leaving this place, when `to` is this same page (Edit setup or Audio and timing, whatever either
  /// focus) with a focus; nil when Show goes through `go`. Scrolling in place keeps the page (no flush, no rebuild).
  func rowInPlace(for to: Place) -> String? {
    switch (self, to) {
    case (.setup, .setup(let f?)): return f.row
    case (.audio, .audio(let f?)): return f.row
    default: return nil
    }
  }
}

/// A row of Edit setup a place brings into view and marks (instance-and-rack §4.2; phase E's notices' Show: the offline
/// notice at the Audio interface, the sample-rate notice at Live plays on, the refused notice at the refused setup's
/// reason, over Start from a working setup).
enum SetupFocus: Hashable {
  case audioInterface
  case livePlaysOn
  case refused

  /// The id of the page's row (`HardwareView`).
  var row: String {
    switch self {
    case .audioInterface: return "setup.audioInterface"
    case .livePlaysOn: return "setup.livePlaysOn"
    case .refused: return "setup.refused"
    }
  }

  /// The section it is in, as the page titles it (`Place.path`).
  var title: String {
    switch self {
    case .audioInterface: return HardwareTitle.audioInterface
    case .livePlaysOn: return HardwareTitle.livePlaysOn
    case .refused: return HardwareText.refusedTitle
    }
  }
}

/// A row of Audio and timing a place brings into view and marks: Playing now's interfaces (phase E: the stopped notice),
/// its timing trim, the inputs; an interface's block under Part of the setup (Edit setup's "custom: timing trim, buffer"
/// mark).
enum AudioFocus: Hashable {
  case playing
  case timingTrim
  case inputs
  case interface(String)

  /// The id of the page's row (`AudioTimingView`).
  var row: String {
    switch self {
    case .playing: return "audio.playing"
    case .timingTrim: return "audio.timingTrim"
    case .inputs: return "audio.inputs"
    case .interface(let id): return "audio.interface.\(id)"
    }
  }

  /// The section it is in, as the page titles it (`Place.path`).
  var title: String {
    switch self {
    case .playing, .timingTrim: return "Playing now"
    case .inputs: return "Inputs"
    case .interface: return "Part of the setup"
    }
  }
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
