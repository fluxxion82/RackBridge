import Foundation

/// A named choice of a picker: the id the plug-in reads (`config.cpp`'s name functions) and the title shown.
struct Choice: Equatable, Identifiable {
  let id: String
  let title: String
}

/// The fixed lists, in the plug-in's order.
enum Choices {
  static let roles = [Choice(id: "clock", title: "Clock"), Choice(id: "voice", title: "Voice"), Choice(id: "cv", title: "CV"),
                      Choice(id: "mixer", title: "Mixer")]
  /// M4: a pitch route's mode (config.cpp pitchModeName).
  static let pitchModes = [Choice(id: "calibrated", title: "Calibrated"), Choice(id: "raw", title: "Raw")]
  static let voiceModes = [Choice(id: "mono", title: "Mono"), Choice(id: "poly", title: "Poly")]
  static let velocityRanges = [Choice(id: "5v", title: "0–5 V"), Choice(id: "8v", title: "0–8 V")]
  static let modSources = [Choice(id: "modwheel", title: "Mod wheel"), Choice(id: "aftertouch", title: "Aftertouch")]
  static let cvRanges = [Choice(id: "pm5", title: "±5 V"), Choice(id: "0to5", title: "0–5 V"),
                         Choice(id: "0to10", title: "0–10 V"), Choice(id: "pm10", title: "±10 V")]

  /// The title of `id` in `list`; an unknown id is shown as is.
  static func title(of id: String, in list: [Choice]) -> String {
    list.first { $0.id == id }?.title ?? id
  }
}

/// The CV page's volts readout: the host parameter's percent through the slot's range mode, as the engine's
/// `cvFraction` (pitch.h) times the ES-8's 10 V full scale.
enum CvVolts {
  static func volts(percent: Double, range: String) -> Double {
    let p = percent.isFinite ? min(max(percent, 0), 100) / 100 : 0
    switch range {
    case "pm5": return -5 + p * 10
    case "0to10": return p * 10
    case "pm10": return -10 + p * 20
    default: return p * 5   // "0to5", the plug-in's default, and anything the editor does not know
    }
  }

  /// "+2.50 V", "0.00 V", "-5.00 V"; with three decimals "+2.505 V".
  static func text(_ v: Double, decimals: Int = 2) -> String {
    let scale = pow(10, Double(decimals))
    let r = (v * scale).rounded() / scale
    if r == 0 { return String(format: "%.*f V", decimals, 0.0) }
    return String(format: "%+.*f V", decimals, r)
  }
}

/// The Table picker: Linear (id "") first, then the library's names; a chosen name the library does not list
/// gets an entry of its own, marked missing, so the picker can show what the state holds.
enum TableChoice {
  struct Option: Equatable, Identifiable {
    /// What `setTable` sends ("" = Linear).
    let id: String
    let title: String
    let found: Bool
  }

  /// The menu's name for id "" (the stored value stays "").
  static let linearTitle = "Linear (uncalibrated)"

  static func options(names: [String], chosen: String) -> (options: [Option], selected: String) {
    var opts = [Option(id: "", title: linearTitle, found: true)] + names.map { Option(id: $0, title: $0, found: true) }
    if !chosen.isEmpty, !names.contains(chosen) {
      opts.append(Option(id: chosen, title: "\(chosen) (missing)", found: false))
    }
    return (opts, chosen)
  }
}
