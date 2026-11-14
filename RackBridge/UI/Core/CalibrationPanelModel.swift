import Foundation

/// An input the calibration panel listens on: a CoreAudio device's UID and a 1-based channel.
struct ListenInput: Codable, Equatable, Hashable {
  var uid: String
  var channel: Int
  /// v9.12 (the owner's scenario of 2026-11-10): the studio input port the choice was made by ("es8.in1"), when it came
  /// from the picker's "Studio inputs": the next panel starts on the channel that port maps then (`defaultInput`), so
  /// a moved ES-8 is found again. nil for any other choice, and for a value an older editor saved. Not part of `==`,
  /// `hash` or the picker's tag (`id`), which stay by UID and channel, as the plug-in's `calibration.listen` is.
  var port: String? = nil
  /// The picker's tag.
  var id: String { "\(uid)#\(channel)" }

  init(uid: String, channel: Int, port: String? = nil) {
    self.uid = uid
    self.channel = channel
    self.port = port
  }

  static func == (a: ListenInput, b: ListenInput) -> Bool { a.uid == b.uid && a.channel == b.channel }
  func hash(into h: inout Hasher) {
    h.combine(uid)
    h.combine(channel)
  }
}

/// The last input the user listened on, in the host's `UserDefaults` (per user, not per set: design §6).
struct ListenInputMemory {
  static let key = "RackBridge.calibration.listenInput"
  let defaults: UserDefaults

  init(defaults: UserDefaults = .standard) { self.defaults = defaults }

  func load() -> ListenInput? {
    guard let data = defaults.data(forKey: Self.key) else { return nil }
    return try? JSONDecoder().decode(ListenInput.self, from: data)
  }

  func save(_ input: ListenInput) {
    if let data = try? JSONEncoder().encode(input) { defaults.set(data, forKey: Self.key) }
  }
}

/// The panel's Settings: the defaults, the rules the plug-in applies (`CalibrationLibrary::validName`,
/// `normaliseRequest`) and the prefilled name.
enum CalibrationSettings {
  static let defaultA4 = 440.0
  static let minA4 = 415.0
  static let maxA4 = 466.0
  static let defaultLo = -4.0
  static let defaultHi = 7.5
  /// The plug-in clamps the range to ±9 V.
  static let maxVolts = 9.0
  /// After the clamp the range spans at least 2 V: three scout steps, the fewest a run can track from.
  static let minSpan = 2.0
  static let maxNameBytes = 64
  /// `kMaxChannel`: an input channel number beyond any CoreAudio device's.
  static let maxChannel = 256

  static func clampedVolts(_ v: Double) -> Double { v.isFinite ? min(max(v, -maxVolts), maxVolts) : 0 }

  /// `CalibrationLibrary::validName`: 1–64 bytes of UTF-8, no "/", no control character, no leading ".", no blank
  /// (space or tab) at either end.
  static func validName(_ name: String) -> Bool {
    let bytes = Array(name.utf8)
    guard !bytes.isEmpty, bytes.count <= maxNameBytes, bytes.first != UInt8(ascii: ".") else { return false }
    if bytes.contains(where: { $0 == UInt8(ascii: "/") || $0 < 0x20 || $0 == 0x7F }) { return false }
    let blank: (UInt8) -> Bool = { $0 == UInt8(ascii: " ") || $0 == UInt8(ascii: "\t") }
    return !blank(bytes.first!) && !blank(bytes.last!)
  }

  /// "<label> voice N YYYY-MM-DD" (design §6), made a valid name: "/" becomes "-", leading dots and blanks go, cut
  /// to 64 bytes at a character boundary.
  static func defaultName(label: String, voice: Int, date: Date, calendar: Calendar = .current) -> String {
    let d = calendar.dateComponents([.year, .month, .day], from: date)
    let day = String(format: "%04d-%02d-%02d", d.year ?? 0, d.month ?? 0, d.day ?? 0)
    var name = "\(label) voice \(voice) \(day)".replacingOccurrences(of: "/", with: "-")
    name = String(name.unicodeScalars.filter { $0.value >= 0x20 && $0.value != 0x7F })
    while let f = name.first, f == "." || f == " " || f == "\t" { name.removeFirst() }
    while name.utf8.count > maxNameBytes { name.removeLast() }
    while let l = name.last, l == " " || l == "\t" { name.removeLast() }
    return name
  }

  /// The name a table gets from the Name field: blanks (and any other white space) at either end go, so a name typed
  /// with a trailing space saves as the name without it (C24). The field keeps what was typed.
  static func trimmedName(_ name: String) -> String { name.trimmingCharacters(in: .whitespacesAndNewlines) }

  /// Why a table cannot take this name (Start's, or Save's at the Result), trimmed first (`trimmedName`); nil when it
  /// can.
  static func nameProblem(_ name: String, library: [String]) -> String? {
    let name = trimmedName(name)
    if !validName(name) { return "Name: 1–64 bytes, no \"/\", not starting with a dot" }
    if library.contains(name) { return "A table named \"\(name)\" exists" }
    return nil
  }

  /// Why Start cannot go ahead with these settings; nil when it can. `a4`, `lo`, `hi` nil: the field does not hold a
  /// number (`OutputTrimFit.reading`).
  static func problem(name: String, a4: Double?, lo: Double?, hi: Double?, library: [String]) -> String? {
    if let p = nameProblem(name, library: library) { return p }
    guard let a4, a4.isFinite, (minA4...maxA4).contains(a4) else { return "A4 must be 415–466 Hz" }
    guard let lo, let hi, lo.isFinite, hi.isFinite else { return "The range needs two numbers" }
    if clampedVolts(hi) - clampedVolts(lo) < minSpan { return "The range must span at least 2 V (within ±9 V)" }
    return nil
  }
}

/// Text helpers for the panel and the library.
enum CalibrationText {
  /// Scientific pitch notation, as design §6's example ("notes 12–120 (C0–C9)"): 12 = C0, 60 = C4. (Live names
  /// note 60 "C3"; the panel follows the design.)
  static func noteName(_ note: Int) -> String {
    let names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
    let n = max(0, note)
    return "\(names[n % 12])\(n / 12 - 1)"
  }

  /// "+0.25 V", "−3.50 V", "0.00 V".
  static func volts(_ v: Double) -> String {
    let r = (v * 100).rounded() / 100
    if r == 0 { return "0.00 V" }
    return String(format: "%+.2f V", r).replacingOccurrences(of: "-", with: "\u{2212}")
  }

  /// "+6 V", "−3 V", "+6.5 V": the tracked range, without trailing zeros.
  static func shortVolts(_ v: Double) -> String {
    let r = (v * 100).rounded() / 100
    if r == 0 { return "0 V" }
    return String(format: "%+g V", r).replacingOccurrences(of: "-", with: "\u{2212}")
  }

  static func hz(_ v: Double) -> String { String(format: "%.1f Hz", v) }

  static func absentReason(_ reason: String) -> String {
    switch reason {
    case "octaveJump": return "octave jump"
    case "unstable": return "unstable"
    case "silent": return "silent"
    case "unsteady": return "not steady"
    case "nonMonotonic": return "not rising"
    default: return reason
    }
  }

  static func warning(_ code: String) -> String {
    switch code {
    case "drift": return "The oscillator drifted more than 10 cents during the run."
    case "clipping": return "The input clipped; lower the level or the input gain."
    case "fewNotes": return "Fewer than 24 notes were calibrated."
    case "overruns": return "The input dropped samples during the run."
    default: return code
    }
  }

  /// "Clarett 8Pre ADAT 1"; the uid as is for a device the panel did not list.
  static func inputName(_ input: ListenInput, in inputs: [InputDevice]) -> String {
    guard let d = inputs.first(where: { $0.uid == input.uid }) else { return input.uid }
    let ch = input.channel >= 1 && input.channel <= d.channels.count ? d.channels[input.channel - 1] : "In \(input.channel)"
    return "\(d.device) \(ch)"
  }

  /// The red line for a `calibration.error` code (design §8).
  static func error(_ code: String, detail: String?, voice: Int, port: String, input: String) -> String {
    switch code {
    case "permissionDenied":
      return "The host has no microphone access, so RackBridge cannot listen. Turn it on in System Settings › Privacy & Security › Microphone (for Live), then press Retry."
    case "captureFailed": return "Cannot listen on \(input): \(detail ?? "the device refused")."
    case "noSignal": return noSignal(input)
    case "unsteady": return "Not a steady tone: one oscillator only, no FM, no sync."
    case "notTracking":
      return "The oscillator does not follow \(port): patch it to the oscillator's 1 V/oct input."
    case "drifting": return "Oscillator drifting, let it warm up."
    case "driftReference":
      return "The reference step could not be measured twice in a row, so the drift is unknown; nothing was written."
    case "overruns": return "Input dropped samples; nothing was written."
    case "inputLost": return "The input stopped (device lost or its sample rate changed); nothing was written."
    case "sinkFailed": return "\(port) could not be driven (its claim or the lease went away); nothing was written."
    case "tooFewNotes": return "Fewer than two notes were measured; nothing to save."
    case "cancelled": return "Cancelled."
    case "deviceRestarted": return "The audio device restarted; nothing was written."
    case "bridgeStopped": return "The bridge stopped; nothing was written."
    case "portLost": return "Voice \(voice)'s pitch port changed or was lost; nothing was written."
    case "voicesChanged": return "The voices changed; nothing was written."
    case "roleChanged": return "The instance is no longer a Voice; nothing was written."
    case "renderedOffline": return "Live rendered offline (an export or a freeze); nothing was written."
    case "timelineLost": return "Live's timing was lost (its device stopped or dropped out); nothing was written."
    case "suspended": return "RackBridge was deactivated or bypassed; nothing was written."
    case "stateLoaded": return "A preset or the set was loaded; nothing was written."
    case "unsupportedRate":
      return "\(input) runs at a sample rate the calibrator does not take (44.1 to 96 kHz); nothing was written."
    default: return code
    }
  }

  /// Design §8's no-signal line.
  static func noSignal(_ input: String) -> String {
    "No signal on \(input). Check the cable into ES-8 in 1 and the oscillator's output; tap before any VCA."
  }

  /// "voice 2 of 'Bass' is calibrating" (the plug-in's own wording, calibration_commands.h).
  /// calibration_commands.h `holderText`: voice 0 is an input trim run (M4).
  static func holder(_ h: CalibrationHolder) -> String {
    h.voice == 0 ? "'\(h.label)' is trimming an input" : "voice \(h.voice) of '\(h.label)' is calibrating"
  }

  /// The result's summary (design §6): "Calibrated notes 12–120 (C0–C9), worst residual 1.8 cents, drift 2 cents,
  /// 2 notes absent (octave jump at +6.92 V)"; the absent clause lists at most three, then "…".
  static func resultSummary(_ r: CalibrationResultStatus) -> String {
    var s = "Calibrated notes \(r.firstNote)–\(r.lastNote) (\(noteName(r.firstNote))–\(noteName(r.lastNote))), "
      + String(format: "worst residual %.1f cents, drift %.0f cents", r.worstCents, abs(r.driftCents))
    if !r.absent.isEmpty {
      let shown = r.absent.prefix(3).map { "\(absentReason($0.reason)) at \(volts($0.volts))" }
      let more = r.absent.count > 3 ? ", …" : ""
      s += ", \(r.absent.count) note\(r.absent.count == 1 ? "" : "s") absent (\(shown.joined(separator: ", "))\(more))"
    }
    return s
  }

  /// "tracks from −3 V to +6 V" (design §8).
  static func tracked(lo: Double, hi: Double) -> String { "tracks from \(shortVolts(lo)) to \(shortVolts(hi))" }
}

/// Maps a curve's volts and cents onto a unit square for drawing (x right, y up), the cents range padded by 10 %
/// and at least ±5 cents around its middle, so a flat curve is not drawn as noise.
struct CurveScale: Equatable {
  let volts: ClosedRange<Double>
  let cents: ClosedRange<Double>

  init(points: [CurvePoint], volts given: ClosedRange<Double>? = nil) {
    let vs = points.map(\.volts)
    let cs = points.map(\.cents)
    var vLo = given?.lowerBound ?? vs.min() ?? CalibrationSettings.defaultLo
    var vHi = given?.upperBound ?? vs.max() ?? CalibrationSettings.defaultHi
    if vHi - vLo < 1 { let m = (vLo + vHi) / 2; vLo = m - 0.5; vHi = m + 0.5 }
    var cLo = cs.min() ?? 0
    var cHi = cs.max() ?? 0
    let pad = max((cHi - cLo) * 0.1, 0)
    cLo -= pad
    cHi += pad
    if cHi - cLo < 10 { let m = (cLo + cHi) / 2; cLo = m - 5; cHi = m + 5 }
    volts = vLo...vHi
    cents = cLo...cHi
  }

  /// The points in the order the line joins them: by volts (acquisition order otherwise, for equal volts). A sweep
  /// appends a successful retry of an earlier unstable step after the higher steps; joined in that order the line
  /// would run back across the curve.
  static func drawingOrder(_ points: [CurvePoint]) -> [CurvePoint] {
    points.enumerated()
      .sorted { $0.element.volts != $1.element.volts ? $0.element.volts < $1.element.volts : $0.offset < $1.offset }
      .map(\.element)
  }

  /// The sweep's volts axis: the run's range from the drafts Start sent (`lo`, `hi`, clamped as Start clamps them),
  /// widened to take in any point outside it; nil (fit to the points) when the drafts do not read as a range. Fixed
  /// for the run, so the axis does not rescale with every step.
  static func sweepVolts(lo: String, hi: String, points: [CurvePoint]) -> ClosedRange<Double>? {
    guard let l = OutputTrimFit.reading(lo).map(CalibrationSettings.clampedVolts),
          let h = OutputTrimFit.reading(hi).map(CalibrationSettings.clampedVolts), l < h else { return nil }
    let vs = points.map(\.volts)
    return min(l, vs.min() ?? l)...max(h, vs.max() ?? h)
  }

  /// 0 at the left edge, 1 at the right.
  func x(_ v: Double) -> Double { (v - volts.lowerBound) / (volts.upperBound - volts.lowerBound) }
  /// 0 at the bottom, 1 at the top.
  func y(_ c: Double) -> Double { (c - cents.lowerBound) / (cents.upperBound - cents.lowerBound) }
}

/// The Voice row's Calibrate… button and the orange note under its Table picker (design §6).
enum VoiceCalibration {
  struct Button: Equatable {
    let enabled: Bool
    /// Why it is disabled; nil when enabled.
    let caption: String?
  }

  /// The plug-in's own checks, in its order (calibration_commands.h `openRefusal`; the snapshot lacks the device-
  /// disabled and deactivated checks), so the caption names the refusal the plug-in would give. A sweep in scout or
  /// fine refuses every voice's button, the swept one included.
  static func button(_ s: Snapshot, voice: Int) -> Button {
    func off(_ c: String) -> Button { Button(enabled: false, caption: c) }
    if s.instanceId == 0 { return off("no instance slot") }
    if s.instance.role != "voice" { return off("the role is not Voice") }
    if voice < 1 || voice > s.instance.voice.voices { return off("voice \(voice) is not active") }
    if s.bridge.state != .running { return off("bridge stopped") }
    if s.instance.voice.slots[voice - 1].pitchPort == nil || s.portErrors[Signal.pitch(voice)] != nil {
      return off("set a pitch port first")
    }
    // Gate F #11: openRefusal's next check, the 12-bit (Cv12) pitch port: no table can be measured or played on it.
    if let port = s.instance.voice.slots[voice - 1].pitchPort,
       s.studio.ports.first(where: { $0.name == port })?.kind == StudioPort.cv12 {
      return off("\(port) is a 12-bit output: it cannot be calibrated")
    }
    let c = s.calibration
    if let v = c.voice, [.scout, .fine].contains(c.phase) { return off("voice \(v) is calibrating") }
    // M4: this instance's own input trim run holds the process too (voice 0): the plug-in refuses it (openRefusal).
    if let h = c.holder, h.instanceId != s.instanceId || h.voice == 0 { return off(CalibrationText.holder(h)) }
    return Button(enabled: true, caption: nil)
  }

  /// One voice in the Calibrate page's list, shown while no panel is open: "Voice 1 (ES-8 out 1)" and the state of its
  /// Calibrate… button (`button`).
  struct Entry: Equatable, Identifiable {
    let voice: Int
    let title: String
    let button: Button
    /// Task 17b: the table's volts against the port's (`tableVoltsNote`); nil when they agree.
    var note: String? = nil
    var id: Int { voice }
  }

  /// The Calibrate page's way to open a panel (C24: Close, or leaving the page, used to leave only the Voice page's
  /// Calibrate…): every active voice of a Voice instance, enabled exactly as its Voice row's button. Empty for
  /// another role or without an instance slot.
  static func entries(_ s: Snapshot) -> [Entry] {
    guard s.instanceId != 0, s.instance.role == "voice" else { return [] }
    let v = s.instance.voice
    return (0..<max(0, min(v.voices, v.slots.count))).map { i in
      let port = v.slots[i].pitchPort.map { PortTable.displayName($0, in: s.studio.ports) } ?? "no pitch port"
      return Entry(voice: i + 1, title: "Voice \(i + 1) (\(port))", button: button(s, voice: i + 1),
                   note: tableVoltsNote(v.slots[i], ports: s.studio.ports))
    }
  }

  /// Task 17b (Task 17a's sidecar): "calibrated at ±8.5 V; the port is now ±8 V: recalibrate" when the voice's table was
  /// measured on its pitch port (a table moved to another port is the user's choice, as `tableOutputNote` says) at
  /// volts other than the port's `voltsFs` now; nil otherwise (Linear, an imported table, a port without volts).
  static func tableVoltsNote(_ slot: VoiceSlot, ports: [StudioPort]) -> String? {
    guard !slot.table.isEmpty, let measured = slot.tableOutput, let pitch = slot.pitchPort, measured == pitch,
          let fs = ports.first(where: { $0.name == pitch })?.voltsFs, fs.isFinite, fs > 0,
          slot.tableVoltsFs.isFinite, abs(slot.tableVoltsFs - fs) > 1e-9 else { return nil }
    return "calibrated at \(PortTable.voltsText(slot.tableVoltsFs)); the port is now \(PortTable.voltsText(fs)): recalibrate"
  }

  /// The orange note when the voice's table was measured on another output than its pitch port; nil otherwise.
  static func tableOutputNote(_ slot: VoiceSlot, ports: [StudioPort]? = nil) -> String? {
    guard let measured = slot.tableOutput, let pitch = slot.pitchPort, measured != pitch else { return nil }
    return "This table was measured on \(PortTable.displayName(measured, in: ports)); on \(PortTable.displayName(pitch, in: ports)) it is off by the difference between the two outputs (up to half a semitone)."
  }
}

/// One line of the panel and how it is drawn.
struct PanelLine: Equatable {
  enum Tone: Equatable { case normal, secondary, warning, error }
  let text: String
  let tone: Tone
}

/// One choice of the "Listen on" picker: "Clarett 8Pre › ADAT 1"; v9.12: a channel a studio input maps,
/// "ES-8 in 1 · Clarett 8Pre › ADAT 1" (its `input.port` set).
struct InputChoice: Equatable, Identifiable {
  let input: ListenInput
  let title: String
  /// The CoreAudio device's name ("Clarett 8Pre"): a studio device recorded without a UID is found by it (the name rule).
  var device: String = ""
  var id: String { input.id }
}

/// A channel meter of the listened device.
struct ChannelMeter: Equatable, Identifiable {
  let channel: Int
  let name: String
  /// 0...1 of full scale; nil when the channel is not metered.
  let peak: Double?
  let chosen: Bool
  var id: Int { channel }
}

/// Everything the calibration panel shows and enables, from the snapshot (design §6). The views only bind to it.
struct CalibrationPanelModel: Equatable {
  enum Stage: Equatable { case closed, idle, asking, listening, sweeping, result, aborted }

  let stage: Stage
  let voice: Int
  /// "Calibrate voice 1 (ES-8 out 1)".
  let title: String
  /// "ES-8 out 1 → oscillator 1 V/oct; oscillator out → ES-8 in 1, or any input".
  let patchHint: String
  /// Every choice: `studioChoices`, then `otherChoices`.
  let choices: [InputChoice]
  /// v9.12: the "Listen on" picker's sections (`listenSections`): the channels the studio's inputs map, titled by the
  /// port first, in table order; then every other channel as before.
  let studioChoices: [InputChoice]
  let otherChoices: [InputChoice]
  /// The picker's starting selection: the input listened on, else the last used one (v9.12: by its studio port, the
  /// channel that port maps now, when it maps one), else the first channel of the input device named like the output
  /// device, else the first input.
  let defaultInput: ListenInput?
  /// The listened input; nil while not listening.
  let listening: ListenInput?
  /// Why an aborted panel cannot listen again (`VoiceCalibration.button`: the plug-in's `openRefusal`, which the
  /// re-listen runs through `TakeCalibration`); nil otherwise.
  let listenCaption: String?
  /// "Retry" after a refused permission or a failed capture, else "Start listening".
  let listenButtonTitle: String
  let listenLine: PanelLine?
  let meters: [ChannelMeter]
  /// "Listening on Clarett 8Pre › ADAT 1": the one line that stands for the Listen block where it is hidden; nil
  /// when nothing is listened on.
  let listenSummary: String?
  let errorLine: PanelLine?
  /// The microphone prompt is up.
  let asking: Bool
  private let pending: Bool
  /// An aborted panel the plug-in has ended (a reason shown) and whose voice button is enabled; any other stage: true.
  private let canRetake: Bool
  /// The phase is one this editor knows (a newer plug-in may send another).
  private let phaseKnown: Bool
  /// Start: listening to a steady tone (or a clipping one: design §8 allows the sweep, flagged).
  let canStart: Bool
  /// Why Start is disabled while listening; nil otherwise.
  let startCaption: String?
  /// "step 37 of 131, +0.25 V, 329.6 Hz" (scout: "scouting, step 3 of 12, …").
  let progressLine: String?
  /// "drift so far 0.8 cents".
  let driftLine: String?
  let curve: [CurvePoint]
  let canCancel: Bool
  let resultLines: [String]
  let warnings: [String]
  let canSave: Bool
  /// "Save and use on voice 1".
  let saveAndUseTitle: String
  /// A measurement waits for Save: Back, a role change or Restart audio ends the panel and drops it. Shown beside
  /// Save; nil in every other stage.
  var unsavedNote: String? {
    canSave ? "Not saved yet: Back discards this measurement." : nil
  }

  /// - Parameters:
  ///   - lastUsed: `ListenInputMemory.load()`.
  ///   - silentFor: seconds since the listen state turned silent (`EditorCore.silentSince`), 0 otherwise.
  ///   - startPending: the editor sent `startCalibration` and no snapshot shows the sweep yet (`EditorCore.startPending`):
  ///     the plug-in refuses Start listening and a second Start then.
  init(snapshot s: Snapshot, lastUsed: ListenInput?, silentFor: TimeInterval, startPending: Bool = false) {
    let c = s.calibration
    asking = c.asking
    pending = startPending
    let v = c.voice ?? 0
    voice = v
    let pitch = v >= 1 ? s.instance.voice.slots[v - 1].pitchPort : nil
    let port = pitch.map { PortTable.displayName($0, in: s.studio.ports) } ?? "the pitch output"
    title = v >= 1 ? "Calibrate voice \(v) (\(port))" : "Calibrate"
    patchHint = "\(port) → oscillator 1 V/oct; oscillator out → ES-8 in 1, or any input"
    let all = c.inputs.flatMap { d in
      d.channels.enumerated().map { i, name in
        InputChoice(input: ListenInput(uid: d.uid, channel: i + 1), title: "\(d.device) › \(name)", device: d.device)
      }
    }
    let sections = Self.listenSections(choices: all, ports: s.studio.ports.filter { $0.device == s.instanceDevice },
                                       devices: s.studio.devices)
    studioChoices = sections.studio
    otherChoices = sections.other
    choices = sections.studio + sections.other
    let listened = c.listen.map { ListenInput(uid: $0.uid, channel: $0.channel) }
    listening = listened
    if let l = listened {
      let name = choices.first(where: { $0.input == l })?.title ?? CalibrationText.inputName(l, in: c.inputs)
      listenSummary = "Listening on \(name)"
    } else {
      listenSummary = nil
    }
    defaultInput = Self.defaultInput(inputs: c.inputs, listening: listened, lastUsed: lastUsed,
                                     outputDevice: s.bridge.device, studio: sections.studio)

    switch (c.voice, c.phase) {
    case (nil, _): stage = .closed
    case (_, .aborted): stage = .aborted
    case (_, .result): stage = .result
    case (_, .scout), (_, .fine): stage = .sweeping
    case (_, .listen): stage = .listening
    default: stage = c.asking ? .asking : .idle
    }
    phaseKnown = c.phase != .unknown
    // The re-listen of an aborted panel takes the voice again, so the plug-in applies openRefusal there. The
    // calibrator's own abort reads "aborted" without a reason until the plug-in's hop has run, and is refused.
    if stage == .aborted {
      let retake = v >= 1 ? VoiceCalibration.button(s, voice: v) : VoiceCalibration.Button(enabled: false, caption: nil)
      canRetake = c.error != nil && retake.enabled
      listenCaption = c.error != nil ? retake.caption : nil
    } else {
      canRetake = true
      listenCaption = nil
    }

    let inputText = listened.map { CalibrationText.inputName($0, in: c.inputs) } ?? "the input"
    errorLine = c.error.map {
      PanelLine(text: CalibrationText.error($0, detail: c.errorDetail, voice: v, port: port, input: inputText), tone: .error)
    }
    listenButtonTitle = c.error == "permissionDenied" || c.error == "captureFailed" ? "Retry" : "Start listening"

    var line: PanelLine?
    var start = false
    var caption: String?
    if c.asking {
      line = PanelLine(text: "Waiting for the microphone permission…", tone: .secondary)
    } else if stage == .listening, let l = c.listen {
      switch l.state {
      case "steady":
        line = PanelLine(text: "hearing \(CalibrationText.hz(l.hz)), steady", tone: .normal)
        start = !startPending
      case "clipping":
        line = PanelLine(text: "clipping, lower the level or input gain", tone: .warning)
        start = !startPending
      case "unsteady":
        line = PanelLine(text: "Not a steady tone: one oscillator only, no FM, no sync", tone: .warning)
        caption = "Start needs a steady tone"
      default:
        line = silentFor >= 1
          ? PanelLine(text: CalibrationText.noSignal(inputText), tone: .error)
          : PanelLine(text: "silent", tone: .secondary)
        caption = "Start needs a steady tone"
      }
    }
    listenLine = line
    canStart = start
    startCaption = caption

    if let l = c.listen, let d = c.inputs.first(where: { $0.uid == l.uid }) {
      meters = d.channels.enumerated().map { i, name in
        let p = i < l.peaks.count ? l.peaks[i] : -1
        return ChannelMeter(channel: i + 1, name: name, peak: p >= 0 ? min(p, 1) : nil, chosen: i + 1 == l.channel)
      }
    } else {
      meters = []
    }

    if stage == .sweeping, let w = c.sweep {
      let head = c.phase == .scout ? "scouting, step" : "step"
      // Step 0 (a pass that has not measured yet) carries the previous pass's last reading: no volts or hertz then.
      progressLine = w.step < 1 ? "\(head) 0 of \(w.of)"
        : "\(head) \(w.step) of \(w.of), \(CalibrationText.volts(w.volts)), \(CalibrationText.hz(w.hz))"
      driftLine = String(format: "drift so far %.1f cents", abs(w.drift))
    } else {
      progressLine = nil
      driftLine = nil
    }
    curve = c.sweep?.points ?? []
    canCancel = stage == .sweeping

    if stage == .result, let r = c.result {
      resultLines = [CalibrationText.resultSummary(r), CalibrationText.tracked(lo: r.trackedLo, hi: r.trackedHi)]
      warnings = r.warnings.map(CalibrationText.warning)
      canSave = true
    } else {
      resultLines = []
      warnings = []
      canSave = false
    }
    saveAndUseTitle = "Save and use on voice \(v)"
  }

  /// The Listen block (the picker, its lines and the meters) shows only where it is used: idle, asking, listening
  /// and aborted. While sweeping and at the result `listenSummary` stands for it, so the progress, Cancel and Save
  /// are not pushed below the editor's fold by the meter grid (the Clarett's twenty channels).
  var showsListen: Bool { [.idle, .asking, .listening, .aborted].contains(stage) }

  /// Start listening (or Retry) with `selection` in the picker: an open panel, no prompt up, no sweep or result,
  /// and not the input already listened on without an error. A sweep accepted but not yet begun (`startPending`)
  /// disables it too: `HandleCommand` refuses a held panel with an accepted sweep. An aborted panel (Cancel included)
  /// listens again: the plug-in takes the hold and the mute again, as openCalibration does, so it needs what Calibrate…
  /// needs (`listenCaption` says what is missing) and a reason shown (the plug-in has ended the run).
  func listenEnabled(for selection: ListenInput?) -> Bool {
    guard let sel = selection, !asking, !pending, phaseKnown, canRetake,
          stage == .idle || stage == .listening || stage == .aborted else { return false }
    return !(stage == .listening && sel == listening && errorLine == nil)
  }

  /// v9.12: the "Listen on" picker's two sections. "Studio inputs": each choice (device UID, channel) a studio input
  /// port maps (an input of `ports` with a channel; its device's UID in `devices`, or, for a device recorded without a
  /// UID, the CoreAudio device its name finds: the engine's name rule), titled "<label> · <device> › <channel>" ("ES-8
  /// in 1 · Clarett 8Pre › ADAT 1"; an AC-coupled one "<label> (AC-coupled) · …", still selectable: it hears a VCO's
  /// audio), its `input.port` set, in table order. "Other inputs": every other choice, as given.
  static func listenSections(choices: [InputChoice], ports: [StudioPort], devices: [StudioDeviceStatus])
    -> (studio: [InputChoice], other: [InputChoice]) {
    let names = Array(Set(choices.map(\.device))).sorted()
    var studio: [InputChoice] = []
    var taken = Set<String>()
    for p in ports where p.kind == StudioPort.input && p.channel >= 1 {
      guard let d = devices.first(where: { $0.id == p.device }) else { continue }
      let match: (InputChoice) -> Bool
      if !d.uid.isEmpty {
        match = { $0.input.uid == d.uid && $0.input.channel == p.channel }
      } else {
        let hits = DeviceNameRule.matches(names: names, want: d.name)
        guard hits.count == 1 else { continue }
        let name = names[hits[0]]
        match = { $0.device == name && $0.input.channel == p.channel }
      }
      guard let c = choices.first(where: match), !taken.contains(c.id) else { continue }
      taken.insert(c.id)
      let label = p.reserved == PortTable.acCoupled ? "\(p.label) (AC-coupled)" : p.label
      studio.append(InputChoice(input: ListenInput(uid: c.input.uid, channel: c.input.channel, port: p.name),
                                title: "\(label) · \(c.title)", device: c.device))
    }
    return (studio, choices.filter { !taken.contains($0.id) })
  }

  static func defaultInput(inputs: [InputDevice], listening: ListenInput?, lastUsed: ListenInput?,
                           outputDevice: String, studio: [InputChoice] = []) -> ListenInput? {
    func valid(_ i: ListenInput) -> Bool {
      inputs.contains { $0.uid == i.uid && i.channel >= 1 && i.channel <= $0.channels.count }
    }
    if let l = listening, valid(l) { return studio.first { $0.input == l }?.input ?? l }
    // v9.12: a choice made by a studio port starts on the channel that port maps now (the ES-8 moved: Task 18).
    if let port = lastUsed?.port, let c = studio.first(where: { $0.input.port == port }) { return c.input }
    if let l = lastUsed, valid(l) { return studio.first { $0.input == l }?.input ?? ListenInput(uid: l.uid, channel: l.channel) }
    if let d = inputs.first(where: { $0.device == outputDevice && !$0.channels.isEmpty }) {
      return ListenInput(uid: d.uid, channel: 1)
    }
    return inputs.first { !$0.channels.isEmpty }.map { ListenInput(uid: $0.uid, channel: 1) }
  }
}

/// The library list's detail for the selected table (design §6): a curve and a summary, or "imported".
struct LibraryTableModel: Equatable {
  let name: String
  let imported: Bool
  let lines: [String]
  let curve: [CurvePoint]

  /// `ports`: the snapshot's `studio.ports`, for the measured output's label (schema 7).
  init(_ t: LibraryTableStatus, ports: [StudioPort]? = nil) {
    name = t.name
    imported = t.imported
    curve = t.points
    if t.imported {
      lines = ["imported"]
      return
    }
    var l = [CalibrationText.tracked(lo: t.trackedLo, hi: t.trackedHi)
               + String(format: ", worst residual %.1f cents, drift %.0f cents", t.worstCents, abs(t.driftCents))]
    var made = "measured"
    if let p = t.outputPort { made += " on \(PortTable.displayName(p, in: ports))" }
    if !t.date.isEmpty { made += ", \(t.date.replacingOccurrences(of: "T", with: " "))" }
    made += String(format: ", A4 %.0f Hz", t.a4)
    if t.absent > 0 { made += ", \(t.absent) note\(t.absent == 1 ? "" : "s") absent" }
    l.append(made)
    l += t.warnings.map(CalibrationText.warning)
    lines = l
  }
}

/// The panel's drafts: the picker's selection, the name, A4 and the range, the user's until Start. Filled once per
/// panel (it opens, or opens for another voice; closing forgets it), never by a view appearing again: SwiftUI runs a
/// Form row's `onAppear` whenever the row scrolls back in or a stage change rebuilds the section, which would
/// overwrite an edited name. `RackBridgeState` keeps one and calls `follow` with every snapshot; the panel binds to it.
struct CalibrationDrafts: Equatable {
  var selection = ""
  var name = ""
  var a4 = "440"
  var lo = "-4"
  var hi = "7.5"
  /// The panel these drafts were filled for: its voice; nil while no panel is open.
  private(set) var voice: Int?

  /// A new panel model: a panel that opened (or opened for another voice) fills every draft; an open panel only gets
  /// a selection when the user has none or the choices no longer hold it; a closed one is forgotten.
  mutating func follow(_ m: CalibrationPanelModel, label: String, date: Date, calendar: Calendar = .current) {
    guard m.stage != .closed else {
      voice = nil
      return
    }
    if voice != m.voice {
      self = CalibrationDrafts()
      voice = m.voice
      name = CalibrationSettings.defaultName(label: label, voice: m.voice, date: date, calendar: calendar)
    }
    if !m.choices.contains(where: { $0.id == selection }) { selection = m.defaultInput?.id ?? "" }
  }
}

/// The engine's device name rule (studio.cpp `matchDeviceName`): the names equal to `want` ignoring case, else the ones
/// containing it; a device is found when exactly one matches.
enum DeviceNameRule {
  static func matches(names: [String], want: String) -> [Int] {
    let w = want.lowercased()
    guard !w.isEmpty else { return [] }
    let lowered = names.map { $0.lowercased() }
    let exact = lowered.indices.filter { lowered[$0] == w }
    return exact.isEmpty ? lowered.indices.filter { lowered[$0].contains(w) } : exact
  }
}
