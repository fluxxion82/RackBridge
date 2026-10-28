import Foundation

/// The Calibrate page's fit: two DMM readings of one ES-8 output (at the +5 V and −5 V test levels, sent raw, so
/// the current trim is not in them) give the per-output scale and offset the plug-in applies as
/// `level × scale + offset` (fractions of full scale, 10 V). Design §6: `scale = 10 / (V+ − V−)`,
/// `offset = −(V+ + V−) / 2 × scale / 10`. The bounds are `StudioConfig`'s (config.h): a fit outside them is
/// refused here rather than clamped by the plug-in, so the user sees that the reading is off.
enum OutputTrimFit {
  static let minScale = 0.9
  static let maxScale = 1.1
  static let maxOffset = 0.05

  struct Fit: Equatable {
    let scale: Double
    let offset: Double
  }

  static func fit(vPlus: Double, vMinus: Double) -> Fit? {
    guard vPlus.isFinite, vMinus.isFinite, vPlus > vMinus else { return nil }
    let scale = 10 / (vPlus - vMinus)
    let offset = -(vPlus + vMinus) / 2 * scale / 10
    guard scale >= minScale, scale <= maxScale, abs(offset) <= maxOffset else { return nil }
    return Fit(scale: scale, offset: offset)
  }

  /// A reading typed into the V+ / V− field: a plain number, decimal point or comma, spaces around it; nil
  /// for anything else (units, empty).
  static func reading(_ text: String) -> Double? {
    let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
      .replacingOccurrences(of: "\u{2212}", with: "-")
      .replacingOccurrences(of: ",", with: ".")
    guard !t.isEmpty, !t.contains("x"), !t.contains("X"), let v = Double(t), v.isFinite else { return nil }
    return v
  }

  /// "1.0000".
  static func scaleText(_ scale: Double) -> String { String(format: "%.4f", scale) }

  /// The offset in millivolts of output: "+12 mV", "-100 mV", "0 mV".
  static func offsetText(_ offset: Double) -> String {
    let mv = (offset * 10_000).rounded()
    if mv == 0 { return "0 mV" }
    return String(format: "%+.0f mV", mv)
  }
}
