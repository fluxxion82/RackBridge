import Foundation

/// A slider's readout (M4 fixes, studio-todo "Sliders: exact values"): the text shown for a plain parameter value,
/// and the plain value for text typed into the readout (nil: not a number, the field restores). A typed value outside
/// the parameter's range is clamped to it, as a drag to the end would be.
struct ParamReadout {
  let text: (Double) -> String
  let parse: (String) -> Double?

  /// kParamPulseWidthMs: "5.0 ms".
  static let pulseWidth = ParamReadout(text: { String(format: "%.1f ms", $0) },
                                       parse: { ParamEntry.number($0, unit: "ms") })
  /// kParamFine: "+12 ct".
  static let fine = ParamReadout(text: { String(format: "%+.0f ct", $0) },
                                 parse: { ParamEntry.number($0, unit: "ct") })
  /// A CV slot (kParamCv1 + i, 0–100 %): shown and typed in volts of the slot's range.
  static func cv(range: String) -> ParamReadout {
    ParamReadout(text: { CvVolts.text(CvVolts.volts(percent: $0, range: range)) },
                 parse: { ParamEntry.number($0, unit: "V").map { CvVolts.percent(volts: $0, range: range) } })
  }
}

enum ParamEntry {
  /// "3", "+3.00", "+3.00 V", "−3,5 V" (the readout's own unit may follow the number); nil for anything else.
  static func number(_ text: String, unit: String) -> Double? {
    var t = text.trimmingCharacters(in: .whitespacesAndNewlines)
    if t.lowercased().hasSuffix(unit.lowercased()) { t = String(t.dropLast(unit.count)) }
    return OutputTrimFit.reading(t)
  }
}

extension CvVolts {
  /// The inverse of `volts(percent:range:)`, clamped to the range: the parameter value (0–100 %) for a level in volts.
  static func percent(volts: Double, range: String) -> Double {
    let (lo, hi): (Double, Double) = switch range {
    case "pm5": (-5, 5)
    case "0to10": (0, 10)
    case "pm10": (-10, 10)
    default: (0, 5)   // "0to5", the plug-in's default, and anything the editor does not know (as volts(percent:))
    }
    let v = volts.isFinite ? min(max(volts, lo), hi) : lo
    return (v - lo) / (hi - lo) * 100
  }
}
