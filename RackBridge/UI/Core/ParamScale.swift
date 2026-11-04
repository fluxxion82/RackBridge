import Foundation

/// A linear iPlug2 parameter as the editor sees it: iPlug2's Cocoa shim reports and accepts normalised values
/// (`onParamChangeUI`, `sendParameterValueFromUI`), the views show plain ones. Every parameter (RackBridge-Shared.h,
/// the union of the roles') is linear (an enum, an int or a double), so no shape is needed.
struct ParamScale: Equatable {
  var min: Double
  var max: Double
  /// 0 = continuous.
  var step: Double

  /// kParamRate: InitEnum with six values.
  static let rate = ParamScale(min: 0, max: 5, step: 1)
  /// kParamPulseWidthMs: 1..50 ms in 0.1 ms steps.
  static let pulseWidthMs = ParamScale(min: 1, max: 50, step: 0.1)
  /// kParamOctave: InitInt -4..4.
  static let octave = ParamScale(min: -4, max: 4, step: 1)
  /// kParamFine: -100..100 cents in 1 cent steps.
  static let fine = ParamScale(min: -100, max: 100, step: 1)
  /// kParamBendRange: 0..24 semitones in 1 semitone steps.
  static let bendRange = ParamScale(min: 0, max: 24, step: 1)
  /// kParamCv1 ... kParamCv1 + 7: 0..100 % in 0.1 % steps.
  static let cvPercent = ParamScale(min: 0, max: 100, step: 0.1)

  /// The plain value of a normalised one, snapped to `step` and clamped.
  func value(fromNormalized n: Double) -> Double {
    let x = n.isFinite ? Swift.min(Swift.max(n, 0), 1) : 0
    return constrain(min + x * (max - min))
  }

  /// The normalised value of a plain one (after snapping and clamping).
  func normalized(_ v: Double) -> Double {
    guard max > min else { return 0 }
    return (constrain(v) - min) / (max - min)
  }

  /// `steps` arrow presses from `v` (M4 fixes): one `step` each (a hundredth of the range for a continuous
  /// parameter), snapped and clamped.
  func stepped(_ v: Double, by steps: Int) -> Double {
    let unit = step > 0 ? step : (max - min) / 100
    return constrain(constrain(v) + Double(steps) * unit)
  }

  func constrain(_ v: Double) -> Double {
    var out = v.isFinite ? v : min
    if step > 0 { out = min + ((out - min) / step).rounded() * step }
    return Swift.min(Swift.max(out, min), max)
  }
}

/// The clock rate parameter's choices, in parameter order (RackBridge.mm's InitEnum; the view controller reads the
/// plug-in's own display texts and falls back to these).
enum ClockRateNames {
  static let fallback = ["1/4", "1/8", "1/16", "1/32", "24 PPQN", "48 PPQN"]
}
