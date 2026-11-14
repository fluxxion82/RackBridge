import Foundation

/// A command for the plug-in (`kMsgTagCommand`; `RackBridge::HandleCommand` in RackBridge/RackBridge.mm reads it).
/// The payload is UTF-8 JSON: `{"schema":1,"cmd":<name>, ...}`.
enum EditorCommand: Equatable {
  /// Non-empty pins the label (`labelFollowsTrack` false); empty hands it back to the track name. Re-claims the
  /// ports, so send it on commit, never per keystroke.
  case setLabel(String)
  /// The signal id (`Signal`); nil frees the signal.
  case setPort(String, String?)
  case setTrimMs(Double)
  case restart
  /// M7 Task 18 (Decision 40): the Hardware page's draft (`HardwareDraft.json()`, embedded as an object) checked by the
  /// plug-in against the engine's rules and the devices present; the answer comes back as `studio.check` for `serial`.
  case checkStudio(serial: Int, studio: String)
  /// M7 Task 18: Apply. Restarts the audio. A nil map keeps the config's (the plug-in drops the entries of devices and
  /// ports the new studio no longer has); `outputTrims` only from a recovery draft (`HardwarePage.recoveredTrims`);
  /// `confirm` once the page listed the instances that lose ports.
  case setStudio(studio: String, deviceTrimMs: [String: Double]?, deviceBufferFrames: [String: Int]?,
                 outputTrims: [String: OutputTrim]?, confirm: Bool)
  /// M7 Task 18 (v8, F4): asks for the refused studio's recovery draft (`studio.recovery`); nothing is applied.
  case draftFromMigrated
  case setRole(String)
  /// Every key optional: only what changes is sent (`EditorCore.setVoice` works that out).
  case setVoice(mode: String?, legato: Bool?, voices: Int?, velocityRange: String?, modSource: String?)
  /// name "" = Linear.
  case setTable(voice: Int, name: String)
  case setCvSlot(slot: Int, range: String?, slewMs: Double?)
  /// Restarts the audio (the plug-in writes the config and calls setConfig). Task 17b: a level or Cv12 output by name
  /// (the plug-in refuses any other port).
  case setOutputTrim(port: String, scale: Double, offset: Double)
  /// Task 17b: an output by name. volts nil = off (the plug-in disarms whatever output is armed, whatever `port` says).
  case testLevel(port: String, volts: Double?)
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
  /// The library table whose curve the calibration tables page shows; nil shows none.
  case selectCalibration(String?)
  /// M4: a route on the active role (source, dest and index required; the plug-in fills the rest with its defaults).
  case addRoute(RouteFields)
  /// Only the fields that change; switching a route off or on is an edit of `on`.
  case editRoute(id: Int, RouteFields)
  /// A removed route's contribution leaves at once (switch it off first for the 10 ms fade).
  case removeRoute(id: Int)
  /// Task 17b: Mixer slot `slot` (1...8) claims `port` (a level output by name); nil empties the slot and removes its
  /// routes. Another port in a slot keeps the slot's routes.
  case setMixerOutput(slot: Int, port: String?)
  /// The inputs switch of Audio and timing and of a jack's page (saved in config.json; off restarts the audio when the inputs are being read).
  case setInputs(Bool)
  /// Retry after the microphone was refused, or turn the inputs on before any route reads one.
  case requestInputs
  /// The loopback trim: `referencePort` (a DMM-trimmed level output, by name) patched into `inputPort` (an input port
  /// of the instance's device, by name).
  case startInputTrim(inputPort: String, referencePort: String)
  /// Ends a running trim (shown as cancelled).
  case cancelInputTrim
  /// Ends any trim run and clears what it showed (leaving the input's jack page).
  case closeInputTrim
  /// M5: one LFO or envelope of the active role (`index` 1...2); only the fields that change.
  case setModulator(kind: ModulatorKind, index: Int, ModulatorFields)
  /// M6: an envelope's Trigger button (`index` 1...2), momentary: on while pressed (a Gate envelope's every voice and an
  /// Input envelope read high), off on release. The plug-in refuses a press on a Loop or Grid envelope, never a release.
  case triggerEnvelope(index: Int, on: Bool)
  /// M6 (fable round 1 #3): the editor's undo and redo: the active role's generators and routes as a whole
  /// (`EditHistory`), every field; the plug-in matches the routes by id. `serial` correlates it with the snapshot that
  /// acknowledges it (`Snapshot.restoreSerial`, Codex plan round 3 #1): that snapshot's state is what was applied.
  case restoreModulation(ModulationState, serial: Int)

  var name: String {
    switch self {
    case .setLabel: return "setLabel"
    case .setPort: return "setPort"
    case .setTrimMs: return "setTrimMs"
    case .restart: return "restart"
    case .checkStudio: return "checkStudio"
    case .setStudio: return "setStudio"
    case .draftFromMigrated: return "draftFromMigrated"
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
    case .addRoute: return "addRoute"
    case .editRoute: return "editRoute"
    case .removeRoute: return "removeRoute"
    case .setMixerOutput: return "setMixerOutput"
    case .setInputs: return "setInputs"
    case .requestInputs: return "requestInputs"
    case .startInputTrim: return "startInputTrim"
    case .cancelInputTrim: return "cancelInputTrim"
    case .closeInputTrim: return "closeInputTrim"
    case .setModulator: return "setModulator"
    case .triggerEnvelope: return "triggerEnvelope"
    case .restoreModulation: return "restoreModulation"
    }
  }

  /// The plug-in stops and restarts the audio device on the main thread for this command (up to about 600 ms):
  /// the editor shows a busy state until the snapshot that follows it.
  var restartsAudio: Bool {
    switch self {
    // setInputs: off restarts a device that reads the inputs; on only saves the config (Bridge::setInputsAllowed).
    // requestInputs restarts only for a failed start (EditorCore.requestInputs raises the busy state for that case).
    case .setTrimMs, .restart, .setOutputTrim, .setStudio: return true
    case .setInputs(let on): return !on
    case .checkStudio, .draftFromMigrated, .setLabel, .setPort, .setRole, .setVoice, .setTable, .setCvSlot, .testLevel, .importCalibration,
         .deleteCalibration, .rescanCalibrations, .openCalibration, .setListenInput, .startCalibration,
         .cancelCalibration, .saveCalibration, .closeCalibration, .selectCalibration, .addRoute, .editRoute,
         .removeRoute, .setMixerOutput, .requestInputs, .startInputTrim, .cancelInputTrim, .closeInputTrim,
         .setModulator, .triggerEnvelope, .restoreModulation: return false
    }
  }

  /// What the busy state says while the command runs.
  var busyText: String {
    switch self {
    case .setTrimMs: return "Applying the trim…"
    case .restart: return "Restarting audio…"
    case .setStudio: return "Applying the setup…"
    case .setOutputTrim: return "Applying the output trim…"
    case .setInputs(let on): return on ? "Switching the inputs on…" : "Switching the inputs off…"
    case .requestInputs: return "Restarting audio…"   // busy only for a failed start's Retry
    case .checkStudio, .draftFromMigrated, .setLabel, .setPort, .setRole, .setVoice, .setTable, .setCvSlot, .testLevel,
         .importCalibration, .deleteCalibration, .rescanCalibrations, .openCalibration, .setListenInput, .startCalibration,
         .cancelCalibration, .saveCalibration, .closeCalibration, .selectCalibration, .addRoute, .editRoute,
         .removeRoute, .setMixerOutput, .startInputTrim, .cancelInputTrim, .closeInputTrim, .setModulator,
         .triggerEnvelope, .restoreModulation: return ""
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
    case .setTrimMs(let v): o["value"] = TrimMs.clamped(v)   // finite: JSONSerialization raises on NaN
    case .restart, .draftFromMigrated: break
    case .checkStudio(let serial, let studio):
      o["serial"] = serial
      o["studio"] = EditorCommand.embedded(studio)
    case .setStudio(let studio, let trims, let frames, let outputTrims, let confirm):
      o["studio"] = EditorCommand.embedded(studio)
      if let trims { o["deviceTrimMs"] = trims.filter { $0.value.isFinite } }
      if let frames { o["deviceBufferFrames"] = frames }
      if let outputTrims {
        o["outputTrims"] = outputTrims.reduce(into: [String: Any]()) { r, e in
          r[e.key] = ["scale": e.value.scale.isFinite ? e.value.scale : 1, "offset": e.value.offset.isFinite ? e.value.offset : 0]
        }
      }
      o["confirm"] = confirm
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
    case .setOutputTrim(let port, let scale, let offset):
      o["port"] = port
      o["scale"] = scale.isFinite ? scale : 1
      o["offset"] = offset.isFinite ? offset : 0
    case .testLevel(let port, let volts):
      o["port"] = port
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
    case .addRoute(let f): f.write(into: &o)
    case .editRoute(let id, let f):
      o["id"] = id
      f.write(into: &o)
    case .removeRoute(let id): o["id"] = id
    case .setMixerOutput(let slot, let port):
      o["slot"] = slot
      o["port"] = port.map { $0 as Any } ?? NSNull()
    case .setInputs(let on): o["enabled"] = on
    case .requestInputs, .cancelInputTrim, .closeInputTrim: break
    case .startInputTrim(let inputPort, let referencePort):
      o["inputPort"] = inputPort
      o["referencePort"] = referencePort
    case .setModulator(let kind, let index, let f):
      o["kind"] = kind.rawValue
      o["index"] = index
      f.write(into: &o)
    case .triggerEnvelope(let index, let on):
      o["index"] = index
      o["on"] = on
    case .restoreModulation(let m, let serial):
      o["serial"] = serial
      o["generators"] = m.generatorObjects
      o["routes"] = m.routeObjects
    }
    return o
  }

  /// A studio's JSON text as an object in the payload (an unreadable text is an empty object, which the plug-in refuses).
  static func embedded(_ text: String) -> Any {
    (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any] ?? [String: Any]()
  }

  /// UTF-8 JSON with sorted keys.
  var payload: Data { payload(stamp: nil) }

  /// M6 (Codex plan round 2 #1): an edit of the saved state the history records, and an undo or redo
  /// (`restoreModulation`), carries the state the editor made it against, `expectRole` and `expectStateLoads`: the
  /// plug-in refuses it when its state moved on meanwhile (a state load whose snapshot had not reached the editor yet),
  /// checked under its state mutex right before the edit. Other commands carry none.
  func payload(stamp: EditStamp?) -> Data {
    var o = object
    if let stamp, takesStamp {
      o["expectRole"] = stamp.role
      o["expectStateLoads"] = stamp.stateLoads
    }
    return (try? JSONSerialization.data(withJSONObject: o, options: [.sortedKeys])) ?? Data("{}".utf8)
  }

  var takesStamp: Bool {
    switch self {
    case .setModulator, .addRoute, .editRoute, .removeRoute, .restoreModulation: return true
    default: return false
    }
  }
}

/// M6 (Codex plan round 2 #1): the role and state-load count of the snapshot an edit was made against.
struct EditStamp: Equatable {
  let role: String
  let stateLoads: Int
}

/// A route's fields as `addRoute` and `editRoute` carry them (route_commands.h `RouteFields`): each one optional, only
/// the ones set are sent. A non-finite number is left out (the plug-in refuses it, and JSONSerialization raises on NaN).
struct RouteFields: Equatable {
  /// Task 17b: by name: an input port ("es9.in3") or a generator ("lfo1", "lfo2", "env1", "env2") (route_commands.h
  /// `readFields`; the plug-in still reads v0.1's numbers 1...8, which the editor no longer sends).
  var source: String? = nil
  /// "pitch", "fine", "aux" (M5), "cvLevel" or "mixer".
  var dest: String? = nil
  /// Voice 0...4 (0 = all voices), CV slot 1...8, Mixer slot 1...8.
  var index: Int? = nil
  /// "calibrated" or "raw".
  var mode: String? = nil
  var quantize: Bool? = nil
  var on: Bool? = nil
  var amount: Double? = nil
  var offset: Double? = nil
  var slewMs: Double? = nil

  var isEmpty: Bool { self == RouteFields() }

  func write(into o: inout [String: Any]) {
    if let source { o["source"] = source }
    if let dest { o["dest"] = dest }
    if let index { o["index"] = index }
    if let mode { o["mode"] = mode }
    if let quantize { o["quantize"] = quantize }
    if let on { o["on"] = on }
    if let amount, amount.isFinite { o["amount"] = amount }
    if let offset, offset.isFinite { o["offset"] = offset }
    if let slewMs, slewMs.isFinite { o["slewMs"] = slewMs }
  }
}

/// M5: which of the role's generators `setModulator` edits.
enum ModulatorKind: String, Equatable {
  case lfo, env
}

/// M5: a generator's fields as `setModulator` carries them (route_commands.h `LfoFields`, `EnvFields`), named as the
/// saved state names them; each optional, only the ones set are sent; a non-finite number is left out. The LFO's and the
/// envelope's fields share this one struct (`division`, `divisionKind` and `resetOnTransport` are both's); the plug-in
/// reads only the kind's.
struct ModulatorFields: Equatable {
  var shape: String? = nil
  var rateMode: String? = nil
  var rateHz: Double? = nil
  var division: String? = nil
  var divisionKind: String? = nil
  var phase: Double? = nil
  var polarity: String? = nil
  var width: Double? = nil
  var resetOnTransport: Bool? = nil
  var resetOnNote: Bool? = nil
  var trigger: String? = nil
  var attackMs: Double? = nil
  var decayMs: Double? = nil
  var releaseMs: Double? = nil
  var sustain: Double? = nil
  var curve: Double? = nil
  /// Task 17b (Codex item 89): an Input envelope's input port by name ("es9.in3"); replaces v0.1's `input` 1...4.
  var inputPort: String? = nil
  var thresholdV: Double? = nil

  var isEmpty: Bool { self == ModulatorFields() }

  func write(into o: inout [String: Any]) {
    for (key, v) in [("shape", shape), ("rateMode", rateMode), ("division", division), ("divisionKind", divisionKind),
                     ("polarity", polarity), ("trigger", trigger), ("inputPort", inputPort)] {
      if let v { o[key] = v }
    }
    for (key, v) in [("rateHz", rateHz), ("phase", phase), ("width", width), ("attackMs", attackMs), ("decayMs", decayMs),
                     ("releaseMs", releaseMs), ("sustain", sustain), ("curve", curve), ("thresholdV", thresholdV)] {
      if let v, v.isFinite { o[key] = v }
    }
    if let resetOnTransport { o["resetOnTransport"] = resetOnTransport }
    if let resetOnNote { o["resetOnNote"] = resetOnNote }
  }
}

/// The CV slew, in ms: the plug-in clamps `slewMs` to [0, 10000].
enum CvSlew {
  static let maxMs = 10_000.0
  static func clamped(_ v: Double) -> Double { v.isFinite ? min(max(v, 0), maxMs) : 0 }
}

/// The test level, in volts: the plug-in clamps `volts` to the port's ±voltsFs (10 V on Expert Sleepers outputs) and
/// never beyond ±10 V (`routes::testLevelVolts`; 10 V for a gate or Cv12 port, which has no voltsFs), and refuses a
/// non-finite one.
enum TestVolts {
  static let maxVolts = 10.0

  /// The plug-in's clamp for a port of `voltsFs` (nil or 0: 10 V); a non-finite level is nil (refused).
  static func clamped(_ v: Double, voltsFs: Double?) -> Double? {
    guard v.isFinite else { return nil }
    let fs = voltsFs.flatMap { $0.isFinite && $0 > 0 ? min($0, maxVolts) : nil } ?? maxVolts
    return min(max(v, -fs), fs)
  }
}

/// The trim, in 0.1 ms steps within the plug-in's ±50 ms.
enum TrimMs {
  static let limit = 50.0
  /// The process-wide trim's step (Audio and timing, `setTrimMs`).
  static let step = 0.1
  /// Hardware page 0.2.1: a device's timing trim moves in 0.01 ms steps (a measured −0.45 ms can be entered).
  static let deviceStep = 0.01

  /// The process-wide trim: rounded to 0.1 ms and clamped to ±50; a non-finite value is 0.
  static func clamped(_ v: Double) -> Double {
    guard v.isFinite else { return 0 }
    let r = (v * 10).rounded() / 10   // 0.1 ms steps; dividing keeps 0.3 at 0.3 (not 0.30000000000000004)
    return min(max(r, -limit), limit)
  }

  /// A device's timing trim (`deviceTrimMs`): rounded to 0.01 ms and clamped to ±50; a non-finite value is 0.
  static func deviceClamped(_ v: Double) -> Double {
    guard v.isFinite else { return 0 }
    let r = (v * 100).rounded() / 100   // dividing keeps -0.45 at -0.45
    return min(max(r, -limit), limit)
  }
}
