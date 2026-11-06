import Foundation

// Schema 4 (M4): the routes in the instance state, the Mixer role, the ES-8 inputs, the routes' clip lights and the
// input trim run, as `rackbridge::plugin::snapshotJson()` writes them (RackBridge/snapshot_json.h). Lenient like the rest
// of the snapshot (Snapshot.swift): a missing or wrong-typed key falls back to the plug-in's default. Schema 5 (M5): the
// generator sources and the Aux destination in the routes, the Mixer's generators, their live values in `mod`.

/// A route as the instance state keeps it (`instance.voice.routes`, `instance.cv.routes`, `instance.mixer.routes`).
struct RouteSettings: Codable, Equatable, Identifiable {
  var id: Int = 0
  /// "es8.in1" ... "es8.in4"; schema 5: "lfo1", "lfo2", "env1", "env2".
  var source: String = "es8.in1"
  /// "pitch", "fine", "aux" (schema 5), "cvLevel" or "mixer".
  var dest: String = "pitch"
  /// Voice 0...4 (0 = all voices), CV slot 1...8, ES-8 out 1...8.
  var index: Int = 0
  /// "calibrated" or "raw" (pitch routes).
  var mode: String = "calibrated"
  var quantize: Bool = false
  var on: Bool = true
  var amount: Double = 1
  /// In the destination's unit (`RouteUnit`).
  var offset: Double = 0
  var slewMs: Double = 0

  enum CodingKeys: String, CodingKey, CaseIterable {
    case id, source, dest, index, mode, quantize, on, amount, offset, slewMs
  }

  /// The ES-8 input 1...4 `source` names; 0 for anything else.
  var input: Int {
    guard source.hasPrefix("es8.in"), let n = Int(source.dropFirst(6)), (1...4).contains(n) else { return 0 }
    return n
  }
}

/// The Mixer role (`instance.mixer`): the ES-8 outputs it claims and its routes, four per output at most.
struct MixerSettings: Codable, Equatable {
  /// ES-8 outs 1...8, ascending.
  var outputs: [Int] = []
  var routes: [RouteSettings] = []
  /// Schema 5: the Mixer role's LFOs and envelopes.
  var mod = ModulatorSettings()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case outputs, routes, mod
  }
}

/// The ES-8 inputs (`inputs`): the Device page's switch, the latch, the meters, the stored trims.
struct InputsStatus: Codable, Equatable {
  /// The Device page's switch (`StudioConfig::inputsAllowed`).
  var allowed: Bool = true
  /// The latch (`BridgeStatus::inputsEnabled`): a route asked for the inputs and the microphone was granted.
  var enabled: Bool = false
  /// The running device reads them (`BridgeStatus::inputsOn`).
  var on: Bool = false
  /// Why the latch is on and the device reads none (`BridgeStatus::inputError`).
  var error: String? = nil
  /// This instance's notice: "Inputs need microphone access" while its permission was refused (Retry asks again).
  var notice: String? = nil
  /// This instance's microphone prompt is up.
  var asking: Bool = false
  var lost: Int = 0
  var nonFinite: Int = 0
  /// The device inputs carrying ES-8 in 1...4 (1-based; 0 = not mapped). Always 4.
  var channels: [Int] = [13, 14, 15, 16]
  /// Always 4.
  var meters: [InputMeterStatus] = Array(repeating: InputMeterStatus(), count: 4)
  /// The stored trim per input for the running device; nil = not trimmed. Always 4.
  var trims: [InputTrimStatus?] = Array(repeating: nil, count: 4)

  enum CodingKeys: String, CodingKey, CaseIterable {
    case allowed, enabled, on, error, notice, asking, lost, nonFinite, channels, meters, trims
  }
}

struct InputMeterStatus: Codable, Equatable {
  /// Volts: the largest |V| of the last 0.3 s.
  var peak: Double = 0
  /// Volts: the last cycle's mean.
  var volts: Double = 0
  /// The clip count moved within the last second.
  var clip: Bool = false
  var delivered: Bool = false
  var trimmed: Bool = false
  /// The labels of the instances whose routes read this input.
  var readers: [String] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case peak, volts, clip, delivered, trimmed, readers
  }
}

struct InputTrimStatus: Codable, Equatable {
  var gain: Double = 10
  var offset: Double = 0
  /// The reference output, "es8.out2".
  var reference: String = ""
  var date: String = ""
  /// The residuals at −3 V and +3 V, millivolts. Always 2.
  var checkMv: [Double] = [0, 0]

  enum CodingKeys: String, CodingKey, CaseIterable {
    case gain, offset, reference, date, checkMv
  }
}

/// This instance's routes at run time (`mod`).
struct ModStatus: Codable, Equatable {
  /// The ids of its routes that clamped an output within the last second.
  var routeClips: [Int] = []
  /// ES-8 outs 1...8 whose routed value clamped within the last second. Always 8.
  var outputClips: [Bool] = Array(repeating: false, count: 8)
  /// Routes the last published bank left out (a Mixer output whose claim failed, a count exceeded).
  var dropped: Int = 0
  /// Schema 5: LFO 1, LFO 2, Env 1, Env 2 in volts at the io thread's last cycle (a Gate envelope: its highest voice);
  /// nil when the bridge has none (no bank: the Clock role, no slot, the device stopped). Always 4 when set.
  var values: [Double]? = nil
  /// Schema 6 (M6): from the same publication as `values`, nil with it. LFO 1, LFO 2: the output phase (0...1, the
  /// offset included); Env 1, Env 2: the linear position u (0...1; the volts are 10 × the curve at u). Always 4 when set.
  var phases: [Double]? = nil
  /// Schema 6: Env 1 and Env 2's stage ("idle", "attack", "decay", "sustain", "release"; another name reads "idle").
  /// Always 2 when set.
  var stages: [String]? = nil
  /// Schema 6: LFO 1 and LFO 2's rates in cycles per second (free: the rate; synced: the tempo's), nil with `values`.
  /// The shape panels' cursor speed: a synced LFO can run whole cycles between two snapshots. Always 2 when set.
  var rates: [Double]? = nil
  /// Schema 6: the publication the positions were read from; the same number again is the same io frame (a stalled io
  /// thread). Nil with `values`.
  var seq: Int? = nil
  /// Schema 6: each ES-8 output's volts at the io thread's last cycle (the trim undone); nil for an output not mapped,
  /// the ES-5 word, or no cycle yet. Always 8.
  var outputVolts: [Double?] = Array(repeating: nil, count: 8)

  enum CodingKeys: String, CodingKey, CaseIterable {
    case routeClips, outputClips, dropped, values, phases, stages, rates, seq, outputVolts
  }

  /// The envelope stages the plug-in names (modulators.h EnvStage).
  static let stageNames = ["idle", "attack", "decay", "sustain", "release"]
}

/// The trim run's phase; `unknown` for a name this editor does not know.
enum TrimPhase: String, Codable, Equatable {
  case idle, waiting, measuring, result, refused, aborted, unknown

  init(from decoder: Decoder) throws {
    let raw = (try? decoder.singleValueContainer().decode(String.self)) ?? ""
    self = TrimPhase(rawValue: raw) ?? .unknown
  }
}

/// This instance's input trim run (`trim`).
struct TrimRunStatus: Codable, Equatable {
  var input: Int? = nil
  var reference: Int? = nil
  var phase: TrimPhase = .idle
  var step: Int = 0
  var of: Int = 7
  var volts: Double = 0
  /// A code: clipping, unstable, noSignal, checkFailed, inputLost, sinkFailed, cancelled, referenceLost, saveFailed,
  /// deviceRestarted, bridgeStopped, suspended, renderedOffline, stateLoaded.
  var error: String? = nil
  var errorDetail: String? = nil
  var atVolts: Double = 0
  var residualMv: Double = 0
  var result: TrimResultStatus? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case input, reference, phase, step, of, volts, error, errorDetail, atVolts, residualMv, result
  }
}

struct TrimResultStatus: Codable, Equatable {
  var gain: Double = 10
  var offset: Double = 0
  /// Always 2.
  var checkMv: [Double] = [0, 0]

  enum CodingKeys: String, CodingKey, CaseIterable {
    case gain, offset, checkMv
  }
}

// MARK: - Lenient decoding

extension RouteSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    id = c.lenientInt(.id)
    source = c.lenientString(.source, source)
    dest = c.lenientString(.dest, dest)
    index = c.lenientInt(.index)
    mode = c.lenientString(.mode, mode)
    quantize = c.lenientBool(.quantize, quantize)
    on = c.lenientBool(.on, on)
    amount = c.lenientDouble(.amount, amount)
    offset = c.lenientDouble(.offset, offset)
    slewMs = c.lenientDouble(.slewMs, slewMs)
  }
}

extension MixerSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    outputs = c.lenient(.outputs, LenientArray<Int>.empty).values.filter { (1...8).contains($0) }
    routes = c.lenient(.routes, LenientArray<RouteSettings>.empty).values
    mod = c.lenient(.mod, ModulatorSettings())
  }
}

extension InputsStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    allowed = c.lenientBool(.allowed, allowed)
    enabled = c.lenientBool(.enabled, enabled)
    on = c.lenientBool(.on, on)
    error = c.lenientOptionalString(.error)
    notice = c.lenientOptionalString(.notice)
    asking = c.lenientBool(.asking, asking)
    lost = c.lenientInt(.lost)
    nonFinite = c.lenientInt(.nonFinite)
    channels = c.lenient(.channels, LenientDoubles()).fittedInts(channels)
    meters = c.lenient(.meters, LenientSlots<InputMeterStatus>()).slotted(meters)
    trims = c.lenient(.trims, LenientSlots<InputTrimStatus>()).slottedOptional(trims)
  }
}

extension InputMeterStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    peak = c.lenientDouble(.peak)
    volts = c.lenientDouble(.volts)
    clip = c.lenientBool(.clip, false)
    delivered = c.lenientBool(.delivered, false)
    trimmed = c.lenientBool(.trimmed, false)
    readers = c.lenient(.readers, LenientArray<String>.empty).values
  }
}

extension InputTrimStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    gain = c.lenientDouble(.gain, gain)
    offset = c.lenientDouble(.offset, offset)
    reference = c.lenientString(.reference)
    date = c.lenientString(.date)
    checkMv = c.lenient(.checkMv, LenientDoubles()).fitted(checkMv)
  }
}

extension ModStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    routeClips = c.lenient(.routeClips, LenientArray<Int>.empty).values
    outputClips = c.lenient(.outputClips, LenientSlots<Bool>()).slotted(outputClips)
    dropped = c.lenientInt(.dropped)
    // Four numbers or nothing: a short array, or one with a non-number, shows no values rather than wrong ones.
    let v = c.lenient(.values, LenientDoubles())
    values = v.values.count >= 4 && v.values.prefix(4).allSatisfy({ $0 != nil }) ? v.values.prefix(4).map { $0 ?? 0 } : nil
    // Schema 6: four numbers or nothing, as `values`; two stages or nothing (an unknown name reads "idle").
    let p = c.lenient(.phases, LenientDoubles())
    phases = p.values.count >= 4 && p.values.prefix(4).allSatisfy({ $0 != nil }) ? p.values.prefix(4).map { $0 ?? 0 } : nil
    let st = c.lenient(.stages, LenientArray<String>.empty).values
    stages = st.count >= 2 ? st.prefix(2).map { ModStatus.stageNames.contains($0) ? $0 : "idle" } : nil
    let r = c.lenient(.rates, LenientDoubles())   // two numbers or nothing
    rates = r.values.count >= 2 && r.values.prefix(2).allSatisfy({ $0 != nil }) ? r.values.prefix(2).map { $0 ?? 0 } : nil
    seq = try? c.decodeIfPresent(Int.self, forKey: .seq)
    let ov = c.lenient(.outputVolts, LenientDoubles()).values   // by index; a non-number (null) is no volts
    outputVolts = (0..<8).map { $0 < ov.count ? ov[$0] : nil }
  }
}

extension TrimRunStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    input = c.strictInt(.input).flatMap { (1...4).contains($0) ? $0 : nil }
    reference = c.strictInt(.reference).flatMap { (1...8).contains($0) ? $0 : nil }
    phase = c.lenient(.phase, TrimPhase.idle)
    step = c.lenientInt(.step)
    of = c.lenientInt(.of, of)
    volts = c.lenientDouble(.volts)
    error = c.lenientOptionalString(.error)
    errorDetail = c.lenientOptionalString(.errorDetail)
    atVolts = c.lenientDouble(.atVolts)
    residualMv = c.lenientDouble(.residualMv)
    result = (try? c.decodeIfPresent(TrimResultStatus.self, forKey: .result)) ?? nil
  }
}

extension TrimResultStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    gain = c.lenientDouble(.gain, gain)
    offset = c.lenientDouble(.offset, offset)
    checkMv = c.lenient(.checkMv, LenientDoubles()).fitted(checkMv)
  }
}
