import Foundation

/// A command for the plug-in (`kMsgTagCommand`; `RackBridge::HandleCommand` in RackBridge/RackBridge.mm reads it).
/// The payload is UTF-8 JSON: `{"schema":1,"cmd":<name>, ...}`.
enum EditorCommand: Equatable {
  /// Non-empty pins the label (`labelFollowsTrack` false); empty hands it back to the track name. Re-claims the
  /// ports, so send it on commit, never per keystroke.
  case setLabel(String)
  /// nil frees the signal.
  case setPort(ClockSignal, String?)
  case setDevice(String)
  case setTrimMs(Double)
  case setEs5(Bool)
  case restart

  var name: String {
    switch self {
    case .setLabel: return "setLabel"
    case .setPort: return "setPort"
    case .setDevice: return "setDevice"
    case .setTrimMs: return "setTrimMs"
    case .setEs5: return "setEs5"
    case .restart: return "restart"
    }
  }

  /// The plug-in stops and restarts the audio device on the main thread for this command (up to about 600 ms):
  /// the editor shows a busy state until the snapshot that follows it.
  var restartsAudio: Bool {
    switch self {
    case .setDevice, .setTrimMs, .setEs5, .restart: return true
    case .setLabel, .setPort: return false
    }
  }

  /// What the busy state says while the command runs.
  var busyText: String {
    switch self {
    case .setDevice: return "Switching the audio device…"
    case .setTrimMs: return "Applying the trim…"
    case .setEs5(let on): return on ? "Enabling the ES-5…" : "Disabling the ES-5…"
    case .restart: return "Restarting audio…"
    case .setLabel, .setPort: return ""
    }
  }

  /// The JSON object, before serialisation.
  var object: [String: Any] {
    var o: [String: Any] = ["schema": 1, "cmd": name]
    switch self {
    case .setLabel(let l): o["label"] = l
    case .setPort(let s, let p):
      o["signal"] = s.rawValue
      o["port"] = p.map { $0 as Any } ?? NSNull()
    case .setDevice(let n): o["name"] = n
    case .setTrimMs(let v): o["value"] = TrimMs.clamped(v)   // finite: JSONSerialization raises on NaN
    case .setEs5(let on): o["enabled"] = on
    case .restart: break
    }
    return o
  }

  /// UTF-8 JSON with sorted keys.
  var payload: Data {
    (try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])) ?? Data("{}".utf8)
  }
}

/// The trim, in 0.1 ms steps within the plug-in's ±50 ms.
enum TrimMs {
  static let limit = 50.0
  static let step = 0.1

  /// Rounded to 0.1 ms and clamped to ±50; a non-finite value is 0.
  static func clamped(_ v: Double) -> Double {
    guard v.isFinite else { return 0 }
    let r = (v * 10).rounded() / 10   // 0.1 ms steps; dividing keeps 0.3 at 0.3 (not 0.30000000000000004)
    return min(max(r, -limit), limit)
  }
}
