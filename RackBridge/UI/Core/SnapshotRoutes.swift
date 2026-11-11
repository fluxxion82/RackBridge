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

/// The Mixer role (`instance.mixer`): its eight output slots, the port each claims, and its routes, four per slot at most.
struct MixerSettings: Codable, Equatable {
  /// Schema 7: slot k's output port by name (index k - 1), nil for an empty slot. Always 8.
  var outputPorts: [String?] = Array(repeating: nil, count: 8)
  var routes: [RouteSettings] = []
  /// Schema 5: the Mixer role's LFOs and envelopes.
  var mod = ModulatorSettings()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case outputPorts, routes, mod
  }

  /// The slots 1...8 that name a port, ascending (a v0.1 state's slot n holds es8.out<n>: the editor's out number until
  /// Task 17b's slot pickers).
  var outputs: [Int] {
    get { outputPorts.indices.filter { outputPorts[$0] != nil }.map { $0 + 1 } }
    set { outputPorts = (1...8).map { newValue.contains($0) ? "es8.out\($0)" : nil } }   // v0.1: slot n holds es8.out<n>
  }
}

/// The device's inputs (`inputs`): the Device page's switch, the latch, the meters, the stored trims.
struct InputsStatus: Codable, Equatable {
  /// The Device page's switch (`StudioConfig::inputsAllowed`).
  var allowed: Bool = true
  /// The latch (`BridgeStatus::inputsEnabled`): a route asked for the inputs and the microphone was granted.
  var enabled: Bool = false
  /// The running device reads them (`BridgeStatus::inputsOn`).
  var on: Bool = false
  /// Why the latch is on and the device reads none (`BridgeStatus::inputError`).
  var error: String? = nil
  /// Schema 7 (T15-1): while the inputs are read, the first one the device could not carry and why
  /// (`BridgeStatus::inputSkipped`, "ES-8 in 2: device input 100 does not exist").
  var skipped: String? = nil
  /// This instance's notice: "Inputs need microphone access" while its permission was refused (Retry asks again).
  var notice: String? = nil
  /// This instance's microphone prompt is up.
  var asking: Bool = false
  var lost: Int = 0
  var nonFinite: Int = 0
  /// Schema 7: the instance's device's input ports in table order (device-local index).
  var ports: [InputPortStatus] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case allowed, enabled, on, error, skipped, notice, asking, lost, nonFinite, ports
  }

  /// The port at device-local index `i` (0-based), or nil.
  func port(_ i: Int) -> InputPortStatus? { ports.indices.contains(i) ? ports[i] : nil }
}

/// Schema 7: one input port of the instance's device (`inputs.ports`).
struct InputPortStatus: Codable, Equatable {
  /// "es8.in1".
  var name: String = ""
  /// "ES-8 in 1".
  var label: String = ""
  /// The 1-based device input carrying it; 0 = not mapped.
  var channel: Int = 0
  var meter = InputMeterStatus()
  /// The stored trim applied for the running device; nil = not trimmed.
  var trim: InputTrimStatus? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case name, label, channel, meter, trim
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
  /// Schema 7: the outputs (by name) whose routed value clamped within the last second.
  var outputClips: Set<String> = []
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
  /// Schema 7: each level or Cv12 output of the instance's device by name, its volts at the io thread's last cycle (the
  /// trim undone); absent for an output not written as a level, or no cycle yet.
  var outputVolts: [String: Double] = [:]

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
  /// Schema 7: the input's port name ("es8.in1"); nil while idle.
  var inputPort: String? = nil
  /// Schema 7: the reference output's port name ("es8.out2"); nil while idle.
  var referencePort: String? = nil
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
    case inputPort, referencePort, phase, step, of, volts, error, errorDetail, atVolts, residualMv, result
  }

  /// The input and reference numbers the trim commands still send (es8.in<n>, es8.out<n>; Task 17a sends names).
  var input: Int? { inputPort.flatMap(PortTable.es8InNumber) }
  var reference: Int? { referencePort.flatMap(PortTable.es8OutNumber) }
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
    let ports = c.lenient(.outputPorts, LenientSlots<String>()).values   // by slot; null or "" is an empty slot
    outputPorts = (0..<8).map { $0 < ports.count ? ports[$0].flatMap { $0.isEmpty ? nil : $0 } : nil }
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
    skipped = c.lenientOptionalString(.skipped)
    notice = c.lenientOptionalString(.notice)
    asking = c.lenientBool(.asking, asking)
    lost = c.lenientInt(.lost)
    nonFinite = c.lenientInt(.nonFinite)
    ports = c.lenient(.ports, LenientArray<InputPortStatus>.empty).values
  }
}

extension InputPortStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    name = c.lenientString(.name)
    label = c.lenientString(.label, name)
    channel = max(c.lenientInt(.channel), 0)
    meter = c.lenient(.meter, InputMeterStatus())
    trim = (try? c.decodeIfPresent(InputTrimStatus.self, forKey: .trim)) ?? nil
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
    outputClips = Set(c.lenient(.outputClips, LenientArray<String>.empty).values)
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
    // Schema 7: by name; a non-number (null) is no volts.
    outputVolts = c.lenient(.outputVolts, LenientMap<Double>()).values.filter { $0.value.isFinite }
  }
}

extension TrimRunStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    inputPort = c.lenientOptionalString(.inputPort)
    referencePort = c.lenientOptionalString(.referencePort)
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
