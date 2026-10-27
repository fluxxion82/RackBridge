import Foundation

/// A linear iPlug2 parameter as the editor sees it: iPlug2's Cocoa shim reports and accepts normalised values
/// (`onParamChangeUI`, `sendParameterValueFromUI`), the views show plain ones. Both Clock-role parameters are
/// linear (an enum and a double), so no shape is needed.
struct ParamScale: Equatable {
  var min: Double
  var max: Double
  /// 0 = continuous.
  var step: Double

  /// kParamRate: InitEnum with six values.
  static let rate = ParamScale(min: 0, max: 5, step: 1)
  /// kParamPulseWidthMs: 1..50 ms in 0.1 ms steps.
  static let pulseWidthMs = ParamScale(min: 1, max: 50, step: 0.1)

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

/// The device picker: the bridge selects the output device whose whole name equals `config.deviceName`, else the
/// first whose name contains it, ignoring case (`findDevice` in bridge/src/coreaudio_client.mm), so picking "X"
/// selects "X" even when "X USB" is listed first. The picker lists the enumerated devices; when none matches, the configured name
/// gets an entry of its own so the picker can show it.
enum DeviceChoice {
  struct Option: Equatable, Identifiable {
    /// What `setDevice` sends.
    let name: String
    let title: String
    let found: Bool
    var id: String { name }
  }

  /// The option the bridge would pick for `configured`, or nil when no device matches.
  static func match(_ configured: String, in devices: [String]) -> String? {
    let want = configured.lowercased()
    if let exact = devices.first(where: { $0.lowercased() == want }) { return exact }
    return devices.first { want.isEmpty || $0.lowercased().contains(want) }
  }

  static func options(devices: [String], configured: String) -> (options: [Option], selected: String) {
    var opts = devices.map { Option(name: $0, title: $0, found: true) }
    if let m = match(configured, in: devices) { return (opts, m) }
    let title = configured.isEmpty ? "(none)" : "\(configured) (not found)"
    opts.insert(Option(name: configured, title: title, found: false), at: 0)
    return (opts, configured)
  }
}
