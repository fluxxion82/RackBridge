import Foundation

/// A command for the plug-in (`kMsgTagCommand`; `RackBridge::HandleCommand` in RackBridge/RackBridge.mm reads it).
/// The payload is UTF-8 JSON: `{"schema":1,"cmd":<name>, ...}`.
enum EditorCommand: Equatable {
  /// Non-empty pins the label (`labelFollowsTrack` false); empty hands it back to the track name. Re-claims the
  /// ports, so send it on commit, never per keystroke.
  case setLabel(String)
  /// The signal id (`Signal`); nil frees the signal.
  case setPort(String, String?)
  case setDevice(String)
  case setTrimMs(Double)
  case setEs5(Bool)
  case restart
  case setRole(String)
  /// Every key optional: only what changes is sent (`EditorCore.setVoice` works that out).
  case setVoice(mode: String?, legato: Bool?, voices: Int?, velocityRange: String?, modSource: String?)
  /// name "" = Linear.
  case setTable(voice: Int, name: String)
  case setCvSlot(slot: Int, range: String?, slewMs: Double?)
  /// Restarts the audio (the plug-in writes the config and calls setConfig).
  case setOutputTrim(out: Int, scale: Double, offset: Double)
  /// volts nil = off (the plug-in disarms whatever output is armed, whatever `out` says).
  case testLevel(out: Int, volts: Double?)
  /// `path` absolute.
  case importCalibration(path: String, name: String)
  case deleteCalibration(String)
  case rescanCalibrations
  /// M3: opens the calibration panel for voice 1...4 (the plug-in takes the run's hold and mutes the voice).
  case openCalibration(voice: Int)
  /// The input the panel listens on; the first one asks for the microphone permission. On an aborted panel the
  /// plug-in takes the hold and the mute again first.
  case setListenInput(uid: String, channel: Int)
  /// Starts the sweep; the plug-in refuses an invalid or existing name, A4 outside 415–466, a range under 2 V, and
  /// anything but a steady (or clipping) tone.
  case startCalibration(name: String, a4: Double, lo: Double, hi: Double)
  /// Ends a sweep (the plug-in releases the voice and shows the panel aborted, "cancelled").
  case cancelCalibration
  /// Saves the result under the started name, or under `name` (the plug-in checks it as Start's: a Save refused with
  /// "name in use" is retried under another); `use` also picks it as the voice's table.
  case saveCalibration(use: Bool, name: String? = nil)
  /// Closes the panel (Discard, leaving the page); ends any run.
  case closeCalibration
  /// The library table whose curve the Calibrate page shows; nil shows none.
  case selectCalibration(String?)

  var name: String {
    switch self {
    case .setLabel: return "setLabel"
    case .setPort: return "setPort"
    case .setDevice: return "setDevice"
    case .setTrimMs: return "setTrimMs"
    case .setEs5: return "setEs5"
    case .restart: return "restart"
    case .setRole: return "setRole"
    case .setVoice: return "setVoice"
    case .setTable: return "setTable"
    case .setCvSlot: return "setCvSlot"
    case .setOutputTrim: return "setOutputTrim"
    case .testLevel: return "testLevel"
    case .importCalibration: return "importCalibration"
    case .deleteCalibration: return "deleteCalibration"
    case .rescanCalibrations: return "rescanCalibrations"
    case .openCalibration: return "openCalibration"
    case .setListenInput: return "setListenInput"
    case .startCalibration: return "startCalibration"
    case .cancelCalibration: return "cancelCalibration"
    case .saveCalibration: return "saveCalibration"
    case .closeCalibration: return "closeCalibration"
    case .selectCalibration: return "selectCalibration"
    }
  }

  /// The plug-in stops and restarts the audio device on the main thread for this command (up to about 600 ms):
  /// the editor shows a busy state until the snapshot that follows it.
  var restartsAudio: Bool {
    switch self {
    case .setDevice, .setTrimMs, .setEs5, .restart, .setOutputTrim: return true
    case .setLabel, .setPort, .setRole, .setVoice, .setTable, .setCvSlot, .testLevel, .importCalibration,
         .deleteCalibration, .rescanCalibrations, .openCalibration, .setListenInput, .startCalibration,
         .cancelCalibration, .saveCalibration, .closeCalibration, .selectCalibration: return false
    }
  }

  /// What the busy state says while the command runs.
  var busyText: String {
    switch self {
    case .setDevice: return "Switching the audio device…"
    case .setTrimMs: return "Applying the trim…"
    case .setEs5(let on): return on ? "Enabling the ES-5…" : "Disabling the ES-5…"
    case .restart: return "Restarting audio…"
    case .setOutputTrim: return "Applying the output trim…"
    case .setLabel, .setPort, .setRole, .setVoice, .setTable, .setCvSlot, .testLevel, .importCalibration,
         .deleteCalibration, .rescanCalibrations, .openCalibration, .setListenInput, .startCalibration,
         .cancelCalibration, .saveCalibration, .closeCalibration, .selectCalibration: return ""
    }
  }

  /// The JSON object, before serialisation.
  var object: [String: Any] {
    var o: [String: Any] = ["schema": 1, "cmd": name]
    switch self {
    case .setLabel(let l): o["label"] = l
    case .setPort(let s, let p):
      o["signal"] = s
      o["port"] = p.map { $0 as Any } ?? NSNull()
    case .setDevice(let n): o["name"] = n
    case .setTrimMs(let v): o["value"] = TrimMs.clamped(v)   // finite: JSONSerialization raises on NaN
    case .setEs5(let on): o["enabled"] = on
    case .restart: break
    case .setRole(let r): o["role"] = r
    case .setVoice(let mode, let legato, let voices, let range, let source):
      if let mode { o["mode"] = mode }
      if let legato { o["legato"] = legato }
      if let voices { o["voices"] = voices }
      if let range { o["velocityRange"] = range }
      if let source { o["modSource"] = source }
    case .setTable(let voice, let name):
      o["voice"] = voice
      o["name"] = name
    case .setCvSlot(let slot, let range, let slew):
      o["slot"] = slot
      if let range { o["range"] = range }
      if let slew { o["slewMs"] = CvSlew.clamped(slew) }
    case .setOutputTrim(let out, let scale, let offset):
      o["out"] = out
      o["scale"] = scale.isFinite ? scale : 1
      o["offset"] = offset.isFinite ? offset : 0
    case .testLevel(let out, let volts):
      o["out"] = out
      o["volts"] = volts.map { ($0.isFinite ? $0 : 0) as Any } ?? NSNull()
    case .importCalibration(let path, let name):
      o["path"] = path
      o["name"] = name
    case .deleteCalibration(let name): o["name"] = name
    case .rescanCalibrations: break
    case .openCalibration(let voice): o["voice"] = voice
    case .setListenInput(let uid, let channel):
      o["deviceUID"] = uid
      o["channel"] = channel
    case .startCalibration(let name, let a4, let lo, let hi):
      o["name"] = name
      o["a4"] = a4.isFinite ? a4 : CalibrationSettings.defaultA4   // finite: JSONSerialization raises on NaN
      o["lo"] = lo.isFinite ? lo : CalibrationSettings.defaultLo
      o["hi"] = hi.isFinite ? hi : CalibrationSettings.defaultHi
    case .cancelCalibration, .closeCalibration: break
    case .saveCalibration(let use, let name):
      o["use"] = use
      if let name { o["name"] = name }
    case .selectCalibration(let name): o["name"] = name.map { $0 as Any } ?? NSNull()
    }
    return o
  }

  /// UTF-8 JSON with sorted keys.
  var payload: Data {
    (try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])) ?? Data("{}".utf8)
  }
}

/// The CV slew, in ms: the plug-in clamps `slewMs` to [0, 10000].
enum CvSlew {
  static let maxMs = 10_000.0
  static func clamped(_ v: Double) -> Double { v.isFinite ? min(max(v, 0), maxMs) : 0 }
}

/// The test level, in volts: the plug-in clamps `volts` to the ES-8's ±10 V full scale (`1 / kFsPerVolt`) and
/// refuses a non-finite one.
enum TestVolts {
  static let maxVolts = 10.0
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
