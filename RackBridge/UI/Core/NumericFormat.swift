import Foundation

/// M6 (review D1): how one numeric value reads and how it is typed, shared by every numeric field (`NumericFieldView`)
/// and a knob's type-in (`KnobControl`). `text` is the readout with its unit. `parse` takes what a user types: a number
/// with or without a unit, the value's own unit or another the format accepts ("1.2 s" in a milliseconds field), a comma
/// as the decimal point and "−" as the minus sign; nil for anything else (the field restores the value).
struct NumericFormat {
  /// A unit the format accepts after a number: the typed number times `factor` is the value (in the value's unit).
  struct Unit: Equatable {
    let symbol: String
    let factor: Double
  }

  let units: [Unit]
  let text: (Double) -> String
  /// Tried first: a whole entry that is not a number and a unit ("lin", "log 0.5").
  var special: ((String) -> Double?)? = nil

  func parse(_ typed: String) -> Double? {
    let t = typed.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    if let special, let v = special(t) { return v }
    // Longest symbol first: "ms" before "s", "mv" before "v".
    for u in units.sorted(by: { $0.symbol.count > $1.symbol.count }) where t.hasSuffix(u.symbol.lowercased()) {
      if let v = OutputTrimFit.reading(String(t.dropLast(u.symbol.count))) { return v * u.factor }
    }
    return OutputTrimFit.reading(t)   // a bare number, in the value's unit
  }

  /// Three significant digits (the readouts show no more): 999.6 is 1000, 0.01234 is 0.0123.
  static func significant(_ v: Double, digits: Int = 3) -> Double {
    guard v.isFinite, v != 0 else { return v.isFinite ? 0 : v }
    let scale = pow(10, Double(digits) - ceil(log10(abs(v))))
    return (v * scale).rounded() / scale
  }

  /// `r` (already at three significant digits) with the decimals its three digits need, trailing zeros past `minimum`
  /// dropped: with 2, 0.512 is "0.512", 0.51 is "0.51", 0.5 is "0.50" (fix A, Codex gate 1 #4: the readout shows what a
  /// log knob sends).
  static func digits(_ r: Double, minimum: Int) -> String {
    let needed = r == 0 || !r.isFinite ? 0 : max(0, 2 - Int(floor(log10(abs(r)))))
    var s = String(format: "%.*f", max(minimum, needed), r)
    var extra = max(0, needed - minimum)
    while extra > 0, s.hasSuffix("0") {
      s.removeLast()
      extra -= 1
    }
    return s
  }

  /// Hardware page 0.2.1: a device's timing trim, in ms with two decimals ("-0.45 ms"); typed "-0.45" or "-0.45 ms".
  static let deviceTrim = NumericFormat(units: [Unit(symbol: "ms", factor: 1)], text: { StatusText.deviceTrim($0) })

  /// Envelope times, in ms: "0.50 ms", "0.512 ms", "45.0 ms", "450 ms", "1.20 s", "30.0 s"; typed "450", "450 ms",
  /// "1.2 s".
  static let milliseconds = NumericFormat(units: [Unit(symbol: "ms", factor: 1), Unit(symbol: "s", factor: 1000)],
                                          text: { v in
    let r = significant(v)
    switch r {
    case ..<10: return digits(r, minimum: 2) + " ms"
    case ..<100: return String(format: "%.1f ms", r)
    case ..<1000: return String(format: "%.0f ms", r)
    case ..<10_000: return String(format: "%.2f s", r / 1000)
    default: return String(format: "%.1f s", r / 1000)
    }
  })

  /// LFO rates: "0.015 Hz", "0.0123 Hz", "0.125 Hz", "5.00 Hz", "12.5 Hz", "100 Hz"; typed "5", "5 Hz".
  static let hertz = NumericFormat(units: [Unit(symbol: "hz", factor: 1)], text: { v in
    let r = significant(v)
    switch r {
    case ..<0.1: return digits(r, minimum: 3) + " Hz"
    case ..<10: return digits(r, minimum: 2) + " Hz"
    case ..<100: return String(format: "%.1f Hz", r)
    default: return String(format: "%.0f Hz", r)
    }
  })

  /// Sustain, width: "70 %"; typed "70", "70 %", "70%".
  static let percent = NumericFormat(units: [Unit(symbol: "%", factor: 1)], text: { String(format: "%.0f %%", $0.rounded()) })

  /// Phase: "90°"; typed "90", "90°", "90 deg".
  static let degrees = NumericFormat(units: [Unit(symbol: "°", factor: 1), Unit(symbol: "deg", factor: 1)],
                                     text: { String(format: "%.0f°", $0.rounded()) })

  /// Volts: "+2.50 V" (CvVolts' text); typed "2.5", "2.5 V", "2500 mV".
  static func volts(decimals: Int = 2) -> NumericFormat {
    NumericFormat(units: [Unit(symbol: "v", factor: 1), Unit(symbol: "mv", factor: 0.001)],
                  text: { CvVolts.text($0, decimals: decimals) })
  }

  /// The envelope curve, −1…+1: "lin" at 0, "log 0.50" below, "exp 0.50" above; typed "0", "lin", "-0.5", "log 0.5",
  /// "exp 0.5".
  static let curve = NumericFormat(units: [], text: { v in
    let r = (v * 100).rounded() / 100
    if r == 0 { return "lin" }
    return String(format: r < 0 ? "log %.2f" : "exp %.2f", abs(r))
  }, special: { t in
    if t == "lin" { return 0 }
    for (word, sign) in [("log", -1.0), ("exp", 1.0)] where t.hasPrefix(word) {
      return OutputTrimFit.reading(String(t.dropFirst(word.count))).map { sign * abs($0) }
    }
    return nil
  })

  /// A signed value in `unit` with `decimals`: "+1.20 st", "0.00 st", "−2.50 V"; typed with or without the unit.
  /// (Route depths and offsets in the destination's unit: st, ct, V, %.) Two decimals become one from 10 ("+12.3 st"),
  /// so a readout under a knob stays narrow (fable round 1 #14).
  static func signed(unit: String, decimals: Int) -> NumericFormat {
    NumericFormat(units: [Unit(symbol: unit, factor: 1)], text: { v in
      let scale = pow(10, Double(decimals))
      let r = (v * scale).rounded() / scale
      let d = shownDecimals(r, decimals)
      return r == 0 ? String(format: "%.*f %@", decimals, 0.0, unit) : String(format: "%+.*f %@", d, r, unit)
    })
  }

  /// The decimals a signed readout shows: `decimals`, one fewer from 10 when it is two or more.
  static func shownDecimals(_ v: Double, _ decimals: Int) -> Int { decimals >= 2 && abs(v) >= 10 ? decimals - 1 : decimals }
}

/// A field's typed text (nil: nothing typed; the field shows the value), as `ParamDraft` for a host parameter's readout:
/// Return, leaving the field and the editor closing commit it; ↑ / ↓ step from the typed value when it parses.
enum NumericDraft {
  /// The value to send: the draft parsed; nil for no draft or text that is not a number (the field restores).
  static func committed(_ draft: String?, format: NumericFormat) -> Double? {
    draft.flatMap(format.parse)
  }

  /// The draft to keep after the field's text became `text`: nil when it reads exactly as the value does.
  static func edited(_ text: String, value: Double, format: NumericFormat) -> String? {
    text == format.text(value) ? nil : text
  }
}
