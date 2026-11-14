import Foundation

/// A jack page's output trim fit: two DMM readings of one output (at the +T and −T test levels, sent raw, so the current
/// trim is not in them) give the per-output scale and offset the plug-in applies as `level × scale + offset`
/// (fractions of 10 V nominal). Design §6 (Task 17b, Codex item 77: per port): `scale = 2T / (V+ − V−)`,
/// `offset = −(V+ + V−) / 2 × scale / 10`: the offset stays in nominal fractions of 10 V (the renderer applies the trim
/// before the port's gain, so `offsetText`'s mV at the jack is unchanged). T is `testVolts(voltsFs:)`: 5 V on every
/// Expert Sleepers port, less on a smaller one. The bounds are `StudioConfig`'s (config.h): a fit outside them is
/// refused here rather than clamped by the plug-in, so the user sees that the reading is off.
enum OutputTrimFit {
  static let minScale = 0.9
  static let maxScale = 1.1
  static let maxOffset = 0.05

  struct Fit: Equatable {
    let scale: Double
    let offset: Double
  }

  /// The level a row tests at: `min(5, voltsFs / 2)` (nil or 0: 10 V), so the readings stay below the port's clamp with
  /// room for the scale's 1.1 bound: 10 → 5, 8.5 → 4.25, 2 → 1, 20 → 5.
  static func testVolts(voltsFs: Double?) -> Double {
    let fs = voltsFs.flatMap { $0.isFinite && $0 > 0 ? $0 : nil } ?? 10
    return min(5, fs / 2)
  }

  /// Under Apply output trim: Test sends the raw level, so it cannot show the trim working.
  static let bypassNote = "Test bypasses the trim. To check the trimmed output, read it through a CV slot or a voice set to "
    + "Linear (uncalibrated)."

  /// A test level as the Test menu and the fields' accessibility labels say it: "+5 V", "+4.25 V", "0 V", "−4.25 V".
  static func levelText(_ volts: Double) -> String {
    if volts == 0 { return "0 V" }
    var t = String(format: "%+.2f", volts)
    while t.hasSuffix("0") { t.removeLast() }
    if t.hasSuffix(".") { t.removeLast() }
    return t.replacingOccurrences(of: "-", with: "\u{2212}") + " V"
  }

  /// "±5 V", "±4.25 V": a test level's range (the stale-reading line).
  static func rangeText(_ volts: Double) -> String { "±" + levelText(abs(volts)).dropFirst() }

  /// Task 17b: the line a row shows while its readings were taken at another level than the row's test level `testVolts`:
  /// "Read at ±5 V; this output now tests at ±4.25 V: test and read again"; nil while they agree or nothing was read.
  static func staleLine(_ reading: OutputTrimReadings.Pair, testVolts: Double) -> String? {
    guard reading.level != testVolts, !reading.vPlus.isEmpty || !reading.vMinus.isEmpty else { return nil }
    return "Read at \(rangeText(reading.level)); this output now tests at \(rangeText(testVolts)): test and read again"
  }

  /// Task 17b (Codex item 83): a pending fit applies only at the level it was made at, which is the row's test level
  /// now and the level the readings were taken at.
  static func applicable(fitLevel: Double?, testVolts: Double, readingLevel: Double) -> Bool {
    guard let f = fitLevel else { return false }
    return f == testVolts && testVolts == readingLevel
  }

  static func fit(vPlus: Double, vMinus: Double, testVolts: Double = 5) -> Fit? {
    guard vPlus.isFinite, vMinus.isFinite, vPlus > vMinus, testVolts.isFinite, testVolts > 0 else { return nil }
    let scale = 2 * testVolts / (vPlus - vMinus)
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

/// Task 17b: the output trim rows (a jack's page, one at a time): every level and Cv12 output of the instance's device (table order),
/// in sections by module.
struct OutputTrimTarget: Equatable, Identifiable {
  /// The port by name ("es3.out2").
  let port: String
  /// "ES-3 out 2 · ±10 V" (a Cv12 output: its label alone).
  let title: String
  /// The level the row tests at (`OutputTrimFit.testVolts`).
  let testVolts: Double
  /// Why nobody can hold it ("ES-5 data", "not mapped"); nil otherwise. A reserved row is shown greyed.
  let reserved: String?
  var id: String { port }

  static func groups(_ s: Snapshot) -> [(module: String, rows: [OutputTrimTarget])] {
    var rows: [(port: StudioPort, target: OutputTrimTarget)] = []
    var seen = Set<String>()
    for p in s.studio.ports where p.device == s.instanceDevice && (p.kind == "level" || p.kind == "cv12") && seen.insert(p.name).inserted {
      rows.append((p, OutputTrimTarget(port: p.name, title: PortTable.title(p, note: nil),
                                       testVolts: OutputTrimFit.testVolts(voltsFs: p.voltsFs), reserved: PortTable.reserved(p.name, in: s.studio.ports))))
    }
    // T17b-3: by module id (two ESX-8CVs with one label stay apart).
    return PortTable.sections(rows) { r in (r.port.module, PortTable.moduleLabel(r.port)) }.map { ($0.module, $0.rows.map(\.target)) }
  }

  /// The rows' ports, in order (what `TrimReadingsView` compares).
  static func ports(_ s: Snapshot) -> [String] { groups(s).flatMap { $0.rows.map(\.port) } }
}
