import Foundation

// Schema 5 (M5): a role's LFOs and envelopes (`instance.voice.mod`, `instance.cv.mod`, `instance.mixer.mod`), with the
// keys and names of the saved state (engine/src/config.cpp modJson, RackBridge/snapshot_json.h `Modulators`). Lenient
// like the rest of the snapshot: a missing or wrong-typed key keeps the plug-in's default (modulators.h), an unknown
// name stays as sent (the models show it and offer the known ones).

/// One LFO (modulators.h `LfoSettings`).
struct LfoSettings: Codable, Equatable {
  /// "sine", "triangle", "sawUp", "sawDown", "square", "random", "smoothRandom".
  var shape: String = "sine"
  /// "free" or "sync".
  var rateMode: String = "free"
  /// Free: 0.01...100 Hz.
  var rateHz: Double = 1
  /// Sync: "8bars", "4bars", "2bars", "1bar", "1/2", "1/4", "1/8", "1/16", "1/32".
  var division: String = "1/4"
  /// "straight", "dotted" or "triplet".
  var divisionKind: String = "straight"
  /// Degrees 0...360.
  var phase: Double = 0
  /// "bipolar" (−5...+5 V) or "unipolar" (0...+10 V).
  var polarity: String = "bipolar"
  /// Square: percent 5...95.
  var width: Double = 50
  var resetOnTransport: Bool = false
  var resetOnNote: Bool = false

  enum CodingKeys: String, CodingKey, CaseIterable {
    case shape, rateMode, rateHz, division, divisionKind, phase, polarity, width, resetOnTransport, resetOnNote
  }
}

/// One envelope (modulators.h `EnvSettings`).
struct EnvSettings: Codable, Equatable {
  /// "loop", "gate", "input" or "grid".
  var trigger: String = "loop"
  /// 0.5...30000 ms each.
  var attackMs: Double = 10
  var decayMs: Double = 300
  var releaseMs: Double = 300
  /// Percent of 10 V, 0...100 (Gate and Input).
  var sustain: Double = 70
  /// −1 (log) ... 0 (linear) ... +1 (exp).
  var curve: Double = 0
  /// Input: the ES-8 jack 1...4 the plug-in derives from `inputPort` (0 for any other port: T16-2 keeps it 0). Read,
  /// never edited or restored: `inputPort` is the selection (Task 17b).
  var input: Int = 1
  /// Schema 7 (Codex item 89): the input's port by name ("es8.in2"); nil when none (missing or null). Task 17b: the
  /// envelope's selection, sent and restored by name.
  var inputPort: String? = nil
  /// Input: −10...+10 V (falls 0.2 V below it).
  var thresholdV: Double = 1
  /// Grid: as `LfoSettings.division`.
  var division: String = "1/4"
  var divisionKind: String = "straight"
  /// Loop: the attack restarts when Live starts.
  var resetOnTransport: Bool = false

  enum CodingKeys: String, CodingKey, CaseIterable {
    case trigger, attackMs, decayMs, releaseMs, sustain, curve, input, inputPort, thresholdV, division, divisionKind, resetOnTransport
  }

  /// Task 17b: the input the envelope reads, by name (config.cpp `envInputName`): `inputPort`, else ES-8 in `input` (an
  /// older state without a name); nil when neither names one.
  var inputName: String? { inputPort ?? ((1...4).contains(input) ? "es8.in\(input)" : nil) }
}

/// A role's generators: always two LFOs and two envelopes (the decoder pads or cuts).
struct ModulatorSettings: Codable, Equatable {
  static let count = 2
  var lfo: [LfoSettings] = Array(repeating: LfoSettings(), count: ModulatorSettings.count)
  var env: [EnvSettings] = Array(repeating: EnvSettings(), count: ModulatorSettings.count)

  enum CodingKeys: String, CodingKey, CaseIterable {
    case lfo, env
  }
}

// MARK: - Lenient decoding

extension LfoSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    shape = c.lenientString(.shape, shape)
    rateMode = c.lenientString(.rateMode, rateMode)
    rateHz = c.lenientDouble(.rateHz, rateHz)
    division = c.lenientString(.division, division)
    divisionKind = c.lenientString(.divisionKind, divisionKind)
    phase = c.lenientDouble(.phase, phase)
    polarity = c.lenientString(.polarity, polarity)
    width = c.lenientDouble(.width, width)
    resetOnTransport = c.lenientBool(.resetOnTransport, resetOnTransport)
    resetOnNote = c.lenientBool(.resetOnNote, resetOnNote)
  }
}

extension EnvSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    trigger = c.lenientString(.trigger, trigger)
    attackMs = c.lenientDouble(.attackMs, attackMs)
    decayMs = c.lenientDouble(.decayMs, decayMs)
    releaseMs = c.lenientDouble(.releaseMs, releaseMs)
    sustain = c.lenientDouble(.sustain, sustain)
    curve = c.lenientDouble(.curve, curve)
    let n = c.lenientInt(.input, input)
    input = (0...4).contains(n) ? n : 0   // T16-2: 0 (not an ES-8 jack) stays 0
    inputPort = c.lenientOptionalString(.inputPort)
    thresholdV = c.lenientDouble(.thresholdV, thresholdV)
    division = c.lenientString(.division, division)
    divisionKind = c.lenientString(.divisionKind, divisionKind)
    resetOnTransport = c.lenientBool(.resetOnTransport, resetOnTransport)
  }
}

extension ModulatorSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    lfo = c.lenient(.lfo, LenientSlots<LfoSettings>()).fitted(ModulatorSettings.count, LfoSettings())
    env = c.lenient(.env, LenientSlots<EnvSettings>()).fitted(ModulatorSettings.count, EnvSettings())
  }
}
