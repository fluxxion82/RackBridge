import Foundation

/// Codable mirror of the plug-in's snapshot JSON (schema 7), which `rackbridge::plugin::snapshotJson()`
/// (RackBridge/snapshot_json.cpp, filled by `RackBridge::BuildSnapshot()`) writes and the plug-in pushes as
/// `kMsgTagSnapshot` while the editor is open: every 250 ms, after every command, soon after a device generation
/// change, and once on open. The fixtures in tests/RackBridgeUICoreTests/Fixtures are that function's output
/// (pinned byte for byte by tests/snapshot_golden.cpp); the tests decode them and require every key in each
/// `CodingKeys` below to be present there, and every key there to be read here.
///
/// Decoding is lenient below the top level: a missing or wrong-typed key falls back to the plug-in's own
/// default, and unknown keys are ignored, so an editor built against this file still reads a snapshot from a
/// slightly older or newer plug-in build. Only `schema` is strict: a snapshot without it, or with another value,
/// is refused (`SnapshotError`). Numbers are read as Int or Double, whichever the JSON holds (nlohmann writes a
/// C++ double such as 44100.0 with a fraction). Parameter values (rate, pulse width) are not in the snapshot:
/// they reach the editor through iPlug2's parameter path.
struct Snapshot: Codable, Equatable {
  static let supportedSchema = 7

  var schema: Int = Snapshot.supportedSchema
  /// This instance's id in the bridge; 0 = no free instance slot (the instance is inert).
  var instanceId: Int = 0
  var hostSampleRate: Double = 0
  /// The host's maximum block size (VST3 `maxSamplesPerBlock`, iPlug2's `GetBlockSize()`); 0 if unknown.
  var hostBlockSize: Int = 0
  /// `nFrames` of the last `ProcessBlock`; 0 before the first.
  var lastBlockFrames: Int = 0
  /// The offset within Live's IO cycle the last block was stamped with (the IO cycle identity rule).
  var lastCycleOffset: Int = 0
  /// M6: state loads and presets since the plug-in loaded (RackBridge mRoutesRecalls): a change ends the editor's undo
  /// history (design §10.2).
  var stateLoads: Int = 0
  /// M6 (Codex plan round 3 #1): the serial of the last `restoreModulation` the plug-in handled (applied or refused),
  /// with the state it left: the editor's undo takes this snapshot's state as the restore's result. Missing reads 0.
  var restoreSerial: Int = 0
  /// Why the last command was refused; nil after a valid one.
  var commandError: String? = nil
  var instance = InstanceState()
  /// signal ("clock", "run", "reset") → why its chosen port is not claimed.
  var portErrors: [String: String] = [:]
  var bridge = BridgeStatus()
  /// M7 Task 15a: this instance's place on Live's timeline while its engine is foreign (the coherent record).
  var timeline = TimelineStatus()
  var config = StudioConfig()
  /// Schema 7 (Decision 37): the studio, its devices and every port by name (the old top-level `ports`).
  var studio = StudioStatus()
  /// Schema 7: the studio device id this instance plays on ("dev1").
  var instanceDevice: String = ""
  /// Schema 7: Live's device as the studio records it.
  var liveDevice = LiveDeviceRef()
  /// Schema 7: the CoreAudio devices present (were their names).
  var devices: [DetectedDeviceStatus] = []
  var producer = ProducerStatus()
  /// A jack page's test level; nil when off.
  var test: TestLevel? = nil
  /// The calibration library's table names, sorted.
  var calibrations: [String] = []
  /// Schema 3: the calibration panel, the process's run holder and the selected library table.
  var calibration = CalibrationStatus()
  /// Schema 4 (M4): the ES-8 inputs (SnapshotRoutes.swift).
  var inputs = InputsStatus()
  /// Schema 4: this instance's routes at run time: clip lights and the routes the bank left out; schema 5: the
  /// generators' live values.
  var mod = ModStatus()
  /// Schema 4: this instance's input trim run.
  var trim = TrimRunStatus()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case schema, instanceId, hostSampleRate, hostBlockSize, lastBlockFrames, lastCycleOffset, stateLoads, restoreSerial, commandError, instance
    case portErrors, bridge, timeline, config, studio, instanceDevice, liveDevice, devices, producer, test, calibrations
    case calibration
    case inputs, mod, trim
  }

  /// Decodes one `kMsgTagSnapshot` payload.
  static func decode(_ data: Data) throws -> Snapshot {
    do {
      return try JSONDecoder().decode(Snapshot.self, from: data)
    } catch let e as SnapshotError {
      throw e
    } catch DecodingError.dataCorrupted {
      throw SnapshotError.notJSON
    } catch DecodingError.typeMismatch {
      throw SnapshotError.notAnObject
    }
  }
}

enum SnapshotError: Error, Equatable, CustomStringConvertible {
  case notJSON
  case notAnObject
  case missingSchema
  case unsupportedSchema(Int)

  var description: String {
    switch self {
    case .notJSON: return "the snapshot is not JSON"
    case .notAnObject: return "the snapshot is not a JSON object"
    case .missingSchema: return "the snapshot has no schema"
    case .unsupportedSchema(let n):
      return "the plug-in sent snapshot schema \(n); this editor reads schema \(Snapshot.supportedSchema)"
    }
  }
}

/// The instance's persisted state as the snapshot shows it. Every role's settings are there, whichever role is
/// active (switching roles and back restores them).
struct InstanceState: Codable, Equatable {
  var version: Int = 2
  /// "clock", "voice" or "cv".
  var role: String = "clock"
  var label: String = "Clock"
  /// The label follows the host's track name (VST3) until a label is typed; an empty `setLabel` sets it again.
  var labelFollowsTrack: Bool = true
  var clock = ClockSettings()
  var voice = VoiceSettings()
  var cv = CvSettings()
  /// Schema 4: the Mixer role's outputs and routes.
  var mixer = MixerSettings()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case version, role, label, labelFollowsTrack, clock, voice, cv, mixer
  }

  /// The port chosen for a signal id as the plug-in names it in `setPort` and `portErrors`: `clock`, `run`,
  /// `reset`; `pitch1`–`pitch4`, `gate1`–`gate4`, `aux1`–`aux4` (schema 5), `velocity`, `mod`; `cv1`–`cv8`. nil when
  /// none is chosen or the id is not one of these.
  func port(for signal: String) -> String? {
    switch signal {
    case "clock": return clock.clockPort
    case "run": return clock.runPort
    case "reset": return clock.resetPort
    case "velocity": return voice.velocityPort
    case "mod": return voice.modPort
    default: break
    }
    func index(_ prefix: String, _ count: Int) -> Int? {
      guard signal.hasPrefix(prefix), let n = Int(signal.dropFirst(prefix.count)),
            String(n) == signal.dropFirst(prefix.count), (1...count).contains(n) else { return nil }
      return n - 1
    }
    if let i = index("pitch", voice.slots.count) { return voice.slots[i].pitchPort }
    if let i = index("gate", voice.slots.count) { return voice.slots[i].gatePort }
    if let i = index("aux", voice.slots.count) { return voice.slots[i].auxPort }
    if let i = index("cv", cv.slots.count) { return cv.slots[i].port }
    return nil
  }
}

/// The Voice role's settings (`instance.voice`); kept while another role is active.
struct VoiceSettings: Codable, Equatable {
  static let maxVoices = 4
  /// "mono" or "poly".
  var mode: String = "mono"
  var legato: Bool = false
  /// 1...4.
  var voices: Int = 1
  /// Always `maxVoices` slots (the decoder pads or cuts).
  var slots: [VoiceSlot] = Array(repeating: VoiceSlot(), count: VoiceSettings.maxVoices)
  var velocityPort: String? = nil
  /// "5v" or "8v".
  var velocityRange: String = "5v"
  var modPort: String? = nil
  /// "modwheel" or "aftertouch".
  var modSource: String = "modwheel"
  /// Schema 4: the pitch and fine routes (schema 5: and the Aux routes).
  var routes: [RouteSettings] = []
  /// Schema 5: the Voice role's LFOs and envelopes.
  var mod = ModulatorSettings()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case mode, legato, voices, slots, velocityPort, velocityRange, modPort, modSource, routes, mod
  }
}

/// One voice: its pitch and gate ports, its calibration table and (schema 5) its Aux port.
struct VoiceSlot: Codable, Equatable {
  var pitchPort: String? = nil
  var gatePort: String? = nil
  /// A calibration library name; "" = Linear 1 V/oct.
  var table: String = ""
  /// The port the table was measured on (its sidecar's output, "es8.out3"); nil for Linear, an imported table or a
  /// sidecar that names none.
  var tableOutput: String? = nil
  /// Schema 7: the volts at full scale the table was measured at (its sidecar; Task 17a); missing reads 10.
  var tableVoltsFs: Double = 10
  /// Schema 5: the voice's Aux output (an ES-8 out), the `Voice aux` destination; nil when none is chosen.
  var auxPort: String? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case pitchPort, gatePort, table, tableOutput, tableVoltsFs, auxPort
  }
}

/// The CV role's settings (`instance.cv`); kept while another role is active.
struct CvSettings: Codable, Equatable {
  static let slotCount = 8
  /// Always `slotCount` slots (the decoder pads or cuts).
  var slots: [CvSlot] = Array(repeating: CvSlot(), count: CvSettings.slotCount)
  /// Schema 4: the slot level routes.
  var routes: [RouteSettings] = []
  /// Schema 5: the CV role's LFOs and envelopes.
  var mod = ModulatorSettings()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case slots, routes, mod
  }
}

struct CvSlot: Codable, Equatable {
  var port: String? = nil
  /// "pm5", "0to5", "0to10" or "pm10".
  var range: String = "0to5"
  /// 0 = step.
  var slewMs: Double = 5.0

  enum CodingKeys: String, CodingKey, CaseIterable {
    case port, range, slewMs
  }
}

/// The ports chosen for the Clock role's three signals. A chosen port stays here when its claim failed; the
/// failure is in `Snapshot.portErrors` (chosen is not claimed).
struct ClockSettings: Codable, Equatable {
  var clockPort: String? = nil
  var runPort: String? = nil
  var resetPort: String? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case clockPort, runPort, resetPort
  }

  subscript(signal: ClockSignal) -> String? {
    switch signal {
    case .clock: return clockPort
    case .run: return runPort
    case .reset: return resetPort
    }
  }
}

/// The Clock role's three outputs, named as the plug-in names them in `setPort` and `portErrors`.
enum ClockSignal: String, CaseIterable, Identifiable {
  case clock, run, reset
  var id: String { rawValue }
  var title: String {
    switch self {
    case .clock: return "Clock"
    case .run: return "Run"
    case .reset: return "Reset"
    }
  }
}

enum BridgeState: String, Codable, Equatable {
  case running, stopped, lost, error
  /// A state name this editor does not know, or none.
  case unknown

  init(from decoder: Decoder) throws {
    let raw = (try? decoder.singleValueContainer().decode(String.self)) ?? ""
    self = BridgeState(rawValue: raw) ?? .unknown
  }
}

/// The process-wide bridge's status (`bridge::BridgeStatus`).
struct BridgeStatus: Codable, Equatable {
  var state: BridgeState = .unknown
  var device: String = ""
  var error: String = ""
  var warning: String = ""
  var sampleRate: Double = 0
  var bufferFrames: Int = 0
  var generation: Int = 0
  var instances: Int = 0
  /// Live clock entries in the renderer (Clock-role instances that hold ports).
  var clocks: Int = 0
  /// "after-host", "before-host" or "unknown".
  var renderOrder: String = "unknown"
  var late: Int = 0
  var lateAnchors: Int = 0
  var dropped: Int = 0
  var overloads: Int = 0
  var badCycles: Int = 0
  var pushFailures: Int = 0
  var zombies: Int = 0
  var cycles: Int = 0
  var rejected: Int = 0
  /// ClockPorts the renderer refused: a port already drives another instance's clock.
  var refused: Int = 0
  /// SetCv/SetGate/ClockPorts the leases refused; routine after every new grant.
  var fenced: Int = 0
  /// This instance is in the Clock role with ports claimed, and the renderer accepted its current ClockPorts.
  var clockActive: Bool = false
  var evicted: Int = 0
  var lastEviction: Eviction? = nil
  var restartRequested: Bool = false
  var rewinds: Int = 0
  /// The port registry's mutation revision (the plug-in re-tries failed claims when it moves); not displayed.
  var registryRevision: Int = 0
  /// M7 Task 15a: the engine runs on another device than Live's (the timing tap maps Live's blocks).
  var foreign: Bool = false
  /// While foreign: how long after Live's audio the devices sound, the Δ the commands carry, the Live blocks held.
  var commonDelayMs: Double = 0
  var deltaMs: Double = 0
  var liveBlocksHeld: Int = 0
  /// v9.12 (Decision 61): instances cut on a destination anomaly, commands the cut-generation fence dropped.
  var cuts: Int = 0
  var cutFenced: Int = 0
  /// M7 Task 15c: the io thread's cut record (every cut by cause, every drop, the undecided gauges) and the commands
  /// counted unanchored. `cutRecord.events` are the destination breaks (eligible events) Diagnostics shows.
  var cutRecord = CutRecord()
  var unanchored: Int = 0
  /// M7 Task 15c (GD-3): the newest engine restart attempts with their causes, newest last.
  var restarts: [RestartAttempt] = []
  /// Schema 7: Live's device as resolved (else as configured), why its timeline is unknown, its rate and buffer while the
  /// tap runs, the modules' stream-latency residuals ("ES-3: +0.4 ms against ES-8") and the device's notices.
  var liveDevice: String = ""
  var liveError: String = ""
  var liveRate: Double = 0
  var liveBufferFrames: Int = 0
  var residuals: [String] = []
  var deviceNotices: [String] = []

  static let afterHost = "after-host"
  static let beforeHost = "before-host"

  /// M7 Task 15c (`bridge.cutRecord`): lenient, every missing count reads 0.
  struct CutRecord: Codable, Equatable {
    var eligibleCuts: Int = 0, eligibleDiscards: Int = 0, events: Int = 0, failingCuts: Int = 0, failingDiscards: Int = 0
    var failingBy = FailingBy()
    var overBound: Int = 0, unanchoredOther: Int = 0, cutFenced: Int = 0, rendererDropped: Int = 0, mismatched: Int = 0
    var rewindDropped: Int = 0, undecidedCuts: Int = 0, undecidedDiscards: Int = 0
    /// Task 15c fixes: cuts the io thread's undecided table had no room for (unclassified).
    var untrackedCuts: Int = 0, untrackedDiscards: Int = 0

    struct FailingBy: Codable, Equatable {
      var invalidContinuous: Int = 0, invalidTimeout: Int = 0, continuousReanchor: Int = 0, pendingFull: Int = 0
      var unplaceable: Int = 0, overBound: Int = 0
      enum CodingKeys: String, CodingKey, CaseIterable {
        case invalidContinuous, invalidTimeout, continuousReanchor, pendingFull, unplaceable, overBound
      }
    }
    enum CodingKeys: String, CodingKey, CaseIterable {
      case eligibleCuts, eligibleDiscards, events, failingCuts, failingDiscards, failingBy, overBound, unanchoredOther
      case cutFenced, rendererDropped, mismatched, rewindDropped, undecidedCuts, undecidedDiscards
      case untrackedCuts, untrackedDiscards
    }
  }

  enum CodingKeys: String, CodingKey, CaseIterable {
    case state, device, error, warning, sampleRate, bufferFrames, generation, instances, clocks, renderOrder
    case late, lateAnchors, dropped, overloads, badCycles, pushFailures, zombies, cycles, rejected, refused, fenced
    case clockActive, evicted, lastEviction, restartRequested, rewinds, registryRevision
    case foreign, commonDelayMs, deltaMs, liveBlocksHeld, cuts, cutFenced, cutRecord, unanchored, restarts
    case liveDevice, liveError, liveRate, liveBufferFrames, residuals, deviceNotices
  }
}

/// M7 Task 15a (`timeline`): FrameLock's state and counters as one coherent record (cumulative counts), and the
/// device-timeline filters' counters. Lenient: a missing count reads 0, a missing reason "none".
struct TimelineStatus: Codable, Equatable {
  var held: Bool = false
  /// frameLockUnlockName of the last unlock: "none", "no record", "new timeline", "rewind", "stale", "dropout", "mismatch".
  var reason: String = "none"
  var locks: Int = 0
  var losses: Int = 0
  /// The most blocks a single Live cycle held (Decision 33's factor; Gate D records it).
  var maxBlocksPerCycle: Int = 0
  var lastLoss: String = "none"
  var lossesBy = LossesBy()
  var tap = Tap()
  var liveBreaks: Int = 0
  var liveGeneration: Int = 0
  var liveGaps: Int = 0
  /// Decision 60's filter counters; nil when the snapshot has none. No view shows them.
  var filter: Filter? = nil

  struct LossesBy: Codable, Equatable {
    var noRecord: Int = 0, newTimeline: Int = 0, rewind: Int = 0, stale: Int = 0, dropout: Int = 0, mismatch: Int = 0
    enum CodingKeys: String, CodingKey, CaseIterable { case noRecord, newTimeline, rewind, stale, dropout, mismatch }
  }
  struct Tap: Codable, Equatable {
    var before: Int = 0, after: Int = 0
    enum CodingKeys: String, CodingKey, CaseIterable { case before, after }
  }
  struct Filter: Codable, Equatable {
    var liveReanchors: Int = 0, liveOutliers: Int = 0, deviceReanchors: Int = 0, deviceOutliers: Int = 0
    var liveLargeOutliers: Int = 0, tapEarlyStarts: Int = 0
    // Gate D rerun: the tap filter's period (ppm from nominal) and the rule of its newest line (diagnostic, not shown).
    var livePeriodPpm: Double = 0, liveLastRestart: String = "none"
    enum CodingKeys: String, CodingKey, CaseIterable {
      case liveReanchors, liveOutliers, deviceReanchors, deviceOutliers, liveLargeOutliers, tapEarlyStarts
      case livePeriodPpm, liveLastRestart
    }
  }

  enum CodingKeys: String, CodingKey, CaseIterable {
    case held, reason, locks, losses, maxBlocksPerCycle, lastLoss, lossesBy, tap, liveBreaks, liveGeneration, liveGaps, filter
  }
}

/// Schema 7: one port of the studio (`studio.ports`, ordinal order: the table's outputs, then its inputs).
struct StudioPort: Codable, Equatable, Identifiable {
  /// "es3.out2": the persisted identity.
  var name: String = ""
  /// "ES-3 out 2": what the editor shows.
  var label: String = ""
  /// "level", "gate", "cv12" or "input".
  var kind: String = "level"
  var module: String = ""
  /// The studio device id ("dev1").
  var device: String = ""
  /// 1-based device channel; 0 for gates, Cv12 outputs and unmapped ports.
  var channel: Int = 0
  /// Decision 56: volts at full scale (level outputs and inputs); nil for gate and Cv12 ports.
  var voltsFs: Double? = nil
  /// The project has run its module type on a rig.
  var verified: Bool = false
  var available: Bool = true
  /// Why nobody can hold it ("ES-5 data", "not mapped", "AC-coupled: cannot carry CV"); nil otherwise.
  var reserved: String? = nil
  var owner: PortOwner? = nil
  var id: String { name }

  static let input = "input"
  static let gate = "gate"
  static let cv12 = "cv12"

  enum CodingKeys: String, CodingKey, CaseIterable {
    case name, label, kind, module, device, channel, voltsFs, verified, available, reserved, owner
  }
}

/// Schema 7: a studio device and how it stands (`studio.devices`).
struct StudioDeviceStatus: Codable, Equatable {
  var id: String = ""
  var uid: String = ""
  var name: String = ""
  /// "running", "stopped", "offline" or "error".
  var status: String = "stopped"
  var error: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case id, uid, name, status, error
  }
}

/// Schema 7: a level output's trim (`config.outputTrims`, by port name; absent = identity).
struct OutputTrim: Codable, Equatable {
  var scale: Double = 1
  /// Fractions of full scale (0.01 = 100 mV).
  var offset: Double = 0
  static let identity = OutputTrim()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case scale, offset
  }
}

/// Schema 7: the refused studio's recovery draft (`studio.recovery`; Task 18 fills it).
struct RecoveryDraft: Codable, Equatable {
  /// The draft studio's JSON, re-encoded with sorted keys like `StudioStatus.json`.
  var studio: String = ""
  var outputTrims: [String: OutputTrim] = [:]

  enum CodingKeys: String, CodingKey, CaseIterable {
    case studio, outputTrims
  }
}

/// Schema 7: the last checkStudio's answer (`studio.check`; Task 18).
struct StudioCheck: Codable, Equatable {
  var serial: Int = 0
  /// "" = valid.
  var error: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case serial, error
  }
}

/// Schema 7 (`studio`): the studio as config.json v3 holds it and as it stands.
struct StudioStatus: Codable, Equatable {
  /// studioJson(config.studio), re-encoded from the object with sorted keys (HardwareDraft.decode reads it).
  var json: String = ""
  var devices: [StudioDeviceStatus] = []
  var ports: [StudioPort] = []
  /// This instance's references that do not resolve: name → why.
  var unresolved: [String: String] = [:]
  var recovery: RecoveryDraft? = nil
  /// Why config.json's studio was refused; nil when it was not.
  var refused: String? = nil
  var check: StudioCheck? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case json, devices, ports, unresolved, recovery, refused, check
  }
}

/// Schema 7 (`liveDevice`): Live's device as the studio records it.
struct LiveDeviceRef: Codable, Equatable {
  var uid: String = ""
  var name: String = ""
  var channel: Int = 1

  enum CodingKeys: String, CodingKey, CaseIterable {
    case uid, name, channel
  }
}

/// Schema 7 (`devices`): a CoreAudio device present.
struct DetectedDeviceStatus: Codable, Equatable {
  var uid: String = ""
  var name: String = ""
  var outputs: Int = 0
  var inputs: Int = 0
  var rate: Double = 0
  /// Phase H: the name CoreAudio gives each output and input channel ("ADAT 3"; the bridge writes "Out 3" / "In 3" when
  /// the driver gives none).
  var outputNames: [String] = []
  var inputNames: [String] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case uid, name, outputs, inputs, rate, outputNames, inputNames
  }
}

/// The last claim a reservation released (ES-5 enabled or disabled while an instance held the port).
/// M7 Task 15c (GD-3, `bridge.restarts[]`): one engine restart attempt: its cause ("buffer", "latency", "rate",
/// "stream layout", "aggregate", "tap", "studio", "restart audio", "rewind", "start", "inputs"), the device and the fact
/// that changed, the generations before and after, and how its start ended ("started", "refused: …", "stopped").
struct RestartAttempt: Codable, Equatable {
  var attempt: Int = 0
  var cause: String = ""
  var device: String = ""
  var detail: String = ""
  var fromGeneration: Int = 0
  var toGeneration: Int = 0
  var result: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case attempt, cause, device, detail, fromGeneration, toGeneration, result
  }
}

struct Eviction: Codable, Equatable {
  var port: String = ""
  var instanceId: Int = 0
  var label: String = ""
  var reason: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case port, instanceId, label, reason
  }
}

/// The studio config file's user-facing fields (schema 7: no per-index arrays, no device name, no ES-5 switch).
struct StudioConfig: Codable, Equatable {
  var trimMs: Double = 0
  /// Each level or Cv12 output's trim by port name; absent = identity.
  var outputTrims: [String: OutputTrim] = [:]
  /// Per studio device id, milliseconds.
  var deviceTrimMs: [String: Double] = [:]
  /// M7 Task 18 (Task 15b's key): the IO buffer size the bridge sets on a studio device, frames, by device id.
  var deviceBufferFrames: [String: Int] = [:]

  enum CodingKeys: String, CodingKey, CaseIterable {
    case trimMs, outputTrims, deviceTrimMs, deviceBufferFrames
  }

  /// `port`'s trim (absent = scale 1, offset 0).
  func outputTrim(_ port: String) -> OutputTrim { outputTrims[port] ?? .identity }
}

/// The render thread's counters since the plug-in loaded.
struct ProducerStatus: Codable, Equatable {
  /// MIDI events or commands a block could not take.
  var overflow: Int = 0
  var activeVoices: Int = 0
  /// Settings pushes the settings ring refused (retried).
  var settingsPushFailures: Int = 0

  enum CodingKeys: String, CodingKey, CaseIterable {
    case overflow, activeVoices, settingsPushFailures
  }
}

/// A jack page's test level: one output held at a voltage.
struct TestLevel: Codable, Equatable {
  /// Schema 7: the port by name ("es8.out3").
  var port: String = ""
  var volts: Double = 0
  /// The plug-in still owes the push.
  var pending: Bool = false

  enum CodingKeys: String, CodingKey, CaseIterable {
    case port, volts, pending
  }
}

struct PortOwner: Codable, Equatable {
  var instanceId: Int = 0
  var label: String = ""
  var role: String = ""
  var signal: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case instanceId, label, role, signal
  }
}

// MARK: - Lenient decoding

extension KeyedDecodingContainer {
  /// The value at `key` as Int: an integer, or a finite integral-range double (truncated); else `fallback`.
  func lenientInt(_ key: Key, _ fallback: Int = 0) -> Int {
    if let i = try? decodeIfPresent(Int.self, forKey: key) { return i }
    if let d = try? decodeIfPresent(Double.self, forKey: key), d.isFinite, abs(d) < 9.0e18 { return Int(d) }
    return fallback
  }

  /// The value only when the JSON number is an integer (no fraction); nil otherwise, also for a missing key.
  func strictInt(_ key: Key) -> Int? {
    guard let d = try? decodeIfPresent(Double.self, forKey: key), d.isFinite, d == d.rounded(.towardZero) else { return nil }
    return try? decodeIfPresent(Int.self, forKey: key)
  }

  func lenientDouble(_ key: Key, _ fallback: Double = 0) -> Double {
    if let d = try? decodeIfPresent(Double.self, forKey: key), d.isFinite { return d }
    return fallback
  }

  func lenientString(_ key: Key, _ fallback: String = "") -> String {
    (try? decodeIfPresent(String.self, forKey: key)) ?? fallback
  }

  /// nil when the key is missing, null or not a string.
  func lenientOptionalString(_ key: Key) -> String? {
    (try? decodeIfPresent(String.self, forKey: key)) ?? nil
  }

  func lenientBool(_ key: Key, _ fallback: Bool) -> Bool {
    (try? decodeIfPresent(Bool.self, forKey: key)) ?? fallback
  }

  /// A nested object decoded with its own lenient rules; missing, null or wrong-typed gives `fallback`.
  func lenient<T: Decodable>(_ key: Key, _ fallback: T) -> T {
    ((try? decodeIfPresent(T.self, forKey: key)) ?? nil) ?? fallback
  }
}

/// Decodes an array element by element: elements that are not `T` are skipped instead of failing the array.
struct LenientArray<T: Decodable>: Decodable {
  var values: [T] = []
  init(from decoder: Decoder) throws {
    var c = try decoder.unkeyedContainer()
    while !c.isAtEnd {
      if let v = try? c.decode(T.self) {
        values.append(v)
      } else {
        _ = try? c.decode(Skip.self)
      }
    }
  }
  private struct Skip: Decodable {}
}

/// Decodes an array by position: an element that is not `T` (null included) is nil (it keeps its index).
struct LenientSlots<T: Decodable>: Decodable {
  var values: [T?] = []
  init(from decoder: Decoder) throws {
    var c = try decoder.unkeyedContainer()
    while !c.isAtEnd {
      if (try? c.decodeNil()) == true {
        values.append(nil)
      } else if let v = try? c.decode(T.self) {
        values.append(v)
      } else {
        values.append(nil)
        _ = try? c.decode(Skip.self)
      }
    }
  }
  init() {}
  private struct Skip: Decodable {}

  /// Exactly `count` values: each element, or `fill` where it failed to decode, cut or padded with `fill`.
  func fitted(_ count: Int, _ fill: T) -> [T] {
    (0..<count).map { $0 < values.count ? (values[$0] ?? fill) : fill }
  }

  /// `fallback` unless the array holds at least `fallback.count` elements; then each element, or the fallback's value
  /// at its index where the element failed to decode.
  func slotted(_ fallback: [T]) -> [T] {
    guard values.count >= fallback.count else { return fallback }
    return fallback.indices.map { values[$0] ?? fallback[$0] }
  }

  /// As `slotted`, for optional slots: an element that failed to decode is nil at its index.
  func slottedOptional(_ fallback: [T?]) -> [T?] {
    guard values.count >= fallback.count else { return fallback }
    return fallback.indices.map { values[$0] }
  }
}

/// A string → T object whose values that are not T are dropped.
struct LenientMap<T: Decodable>: Decodable {
  var values: [String: T] = [:]
  init() {}
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: AnyKey.self)
    for k in c.allKeys {
      if let v = try? c.decode(T.self, forKey: k) { values[k.stringValue] = v }
    }
  }
  private struct AnyKey: CodingKey {
    var stringValue: String
    var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
  }
}

/// Schema 7: an embedded JSON object (`studio.json`, `studio.recovery.studio`) as text, re-encoded with sorted keys; a
/// string (this file's own encoding of it) is taken as it is. Anything else is "".
struct EmbeddedJSON: Decodable {
  var text: String = ""
  init(from decoder: Decoder) throws {
    if let s = try? decoder.singleValueContainer().decode(String.self) {
      text = s
      return
    }
    guard let v = try? JSONValue(from: decoder), case .object = v,
          let data = try? JSONEncoder.sorted.encode(v), let s = String(data: data, encoding: .utf8) else { return }
    text = s
  }
  init() {}
}

/// Any JSON value, for re-encoding an embedded object (integers stay integers).
enum JSONValue: Codable, Equatable {
  case null, bool(Bool), int(Int), double(Double), string(String), array([JSONValue]), object([String: JSONValue])

  init(from decoder: Decoder) throws {
    if var a = try? decoder.unkeyedContainer() {
      var out: [JSONValue] = []
      while !a.isAtEnd { out.append(try a.decode(JSONValue.self)) }
      self = .array(out)
      return
    }
    if let o = try? decoder.container(keyedBy: Key.self) {
      var out: [String: JSONValue] = [:]
      for k in o.allKeys { out[k.stringValue] = try o.decode(JSONValue.self, forKey: k) }
      self = .object(out)
      return
    }
    let c = try decoder.singleValueContainer()
    if c.decodeNil() { self = .null }
    else if let b = try? c.decode(Bool.self) { self = .bool(b) }
    else if let i = try? c.decode(Int.self) { self = .int(i) }
    else if let d = try? c.decode(Double.self) { self = .double(d) }
    else { self = .string(try c.decode(String.self)) }
  }

  func encode(to encoder: Encoder) throws {
    switch self {
    case .null: var c = encoder.singleValueContainer(); try c.encodeNil()
    case .bool(let b): var c = encoder.singleValueContainer(); try c.encode(b)
    case .int(let i): var c = encoder.singleValueContainer(); try c.encode(i)
    case .double(let d): var c = encoder.singleValueContainer(); try c.encode(d)
    case .string(let s): var c = encoder.singleValueContainer(); try c.encode(s)
    case .array(let a): var c = encoder.unkeyedContainer(); for v in a { try c.encode(v) }
    case .object(let o):
      var c = encoder.container(keyedBy: Key.self)
      for (k, v) in o { try c.encode(v, forKey: Key(stringValue: k)!) }
    }
  }

  private struct Key: CodingKey {
    var stringValue: String
    var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
  }
}

extension JSONEncoder {
  /// Sorted keys, no whitespace: the embedded studio's text.
  static var sorted: JSONEncoder {
    let e = JSONEncoder()
    e.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
    return e
  }
}

/// A string → string object whose non-string values are dropped.
private struct LenientStringMap: Decodable {
  var values: [String: String] = [:]
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: AnyKey.self)
    for k in c.allKeys {
      if let s = try? c.decode(String.self, forKey: k) { values[k.stringValue] = s }
    }
  }
  private struct AnyKey: CodingKey {
    var stringValue: String
    var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
  }
}

extension Snapshot {
  init(from decoder: Decoder) throws {
    guard let c = try? decoder.container(keyedBy: CodingKeys.self) else { throw SnapshotError.notAnObject }
    guard c.contains(.schema) else { throw SnapshotError.missingSchema }
    // Strict, unlike every other key: an integer or nothing (1.9 is not schema 1, "1" is not a number).
    let schema = c.strictInt(.schema) ?? -1
    guard schema == Snapshot.supportedSchema else { throw SnapshotError.unsupportedSchema(schema) }
    self.init()
    self.schema = schema
    instanceId = c.lenientInt(.instanceId)
    hostSampleRate = c.lenientDouble(.hostSampleRate)
    hostBlockSize = c.lenientInt(.hostBlockSize)
    lastBlockFrames = c.lenientInt(.lastBlockFrames)
    lastCycleOffset = c.lenientInt(.lastCycleOffset)
    stateLoads = c.lenientInt(.stateLoads)
    restoreSerial = c.lenientInt(.restoreSerial)
    commandError = c.lenientOptionalString(.commandError)
    instance = c.lenient(.instance, InstanceState())
    portErrors = c.lenient(.portErrors, LenientStringMap.empty).values
    bridge = c.lenient(.bridge, BridgeStatus())
    timeline = c.lenient(.timeline, TimelineStatus())
    config = c.lenient(.config, StudioConfig())
    studio = c.lenient(.studio, StudioStatus())
    instanceDevice = c.lenientString(.instanceDevice)
    liveDevice = c.lenient(.liveDevice, LiveDeviceRef())
    devices = c.lenient(.devices, LenientArray<DetectedDeviceStatus>.empty).values
    producer = c.lenient(.producer, ProducerStatus())
    test = (try? c.decodeIfPresent(TestLevel.self, forKey: .test)) ?? nil
    calibrations = c.lenient(.calibrations, LenientArray<String>.empty).values
    calibration = c.lenient(.calibration, CalibrationStatus())
    inputs = c.lenient(.inputs, InputsStatus())
    mod = c.lenient(.mod, ModStatus())
    trim = c.lenient(.trim, TrimRunStatus())
  }
}

private extension LenientStringMap {
  static var empty: LenientStringMap { LenientStringMap() }
  init() { values = [:] }
}

extension LenientArray {
  static var empty: LenientArray { LenientArray() }
  init() { values = [] }

  /// Exactly `count` values: the decoded ones, cut or padded with `fill`.
  func fitted(_ count: Int, _ fill: T) -> [T] {
    Array(values.prefix(count)) + Array(repeating: fill, count: max(0, count - values.count))
  }
}

/// An array of numbers by position: an element that is not a finite number is nil (it keeps its index).
struct LenientDoubles: Decodable {
  var values: [Double?] = []
  init(from decoder: Decoder) throws {
    var c = try decoder.unkeyedContainer()
    while !c.isAtEnd {
      if let d = try? c.decode(Double.self) {
        values.append(d.isFinite ? d : nil)
      } else {
        values.append(nil)
        _ = try? c.decode(Skip.self)
      }
    }
  }
  init() {}
  private struct Skip: Decodable {}

  /// `fallback` unless the array holds at least `fallback.count` elements; then each element, or the fallback's
  /// value at its index where the element is not a number.
  func fitted(_ fallback: [Double]) -> [Double] {
    guard values.count >= fallback.count else { return fallback }
    return fallback.indices.map { values[$0] ?? fallback[$0] }
  }

  /// `fitted` for integers, by `lenientInt`'s rule: a number is truncated; one outside the Int range is not a number.
  func fittedInts(_ fallback: [Int]) -> [Int] {
    guard values.count >= fallback.count else { return fallback }
    return fallback.indices.map { i in values[i].flatMap { abs($0) < 9.0e18 ? Int($0) : nil } ?? fallback[i] }
  }
}

extension InstanceState {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    version = c.lenientInt(.version, version)
    role = c.lenientString(.role, role)
    label = c.lenientString(.label, label)
    labelFollowsTrack = c.lenientBool(.labelFollowsTrack, labelFollowsTrack)
    clock = c.lenient(.clock, ClockSettings())
    voice = c.lenient(.voice, VoiceSettings())
    cv = c.lenient(.cv, CvSettings())
    mixer = c.lenient(.mixer, MixerSettings())
  }
}

extension VoiceSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    mode = c.lenientString(.mode, mode)
    legato = c.lenientBool(.legato, legato)
    voices = min(max(c.lenientInt(.voices, voices), 1), VoiceSettings.maxVoices)
    slots = c.lenient(.slots, LenientSlots<VoiceSlot>()).fitted(VoiceSettings.maxVoices, VoiceSlot())
    velocityPort = c.lenientOptionalString(.velocityPort)
    velocityRange = c.lenientString(.velocityRange, velocityRange)
    modPort = c.lenientOptionalString(.modPort)
    modSource = c.lenientString(.modSource, modSource)
    routes = c.lenient(.routes, LenientArray<RouteSettings>.empty).values
    mod = c.lenient(.mod, ModulatorSettings())
  }
}

extension VoiceSlot {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    pitchPort = c.lenientOptionalString(.pitchPort)
    gatePort = c.lenientOptionalString(.gatePort)
    table = c.lenientString(.table, table)
    tableOutput = c.lenientOptionalString(.tableOutput)
    tableVoltsFs = c.lenientDouble(.tableVoltsFs, tableVoltsFs)
    auxPort = c.lenientOptionalString(.auxPort)
  }
}

extension CvSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    slots = c.lenient(.slots, LenientSlots<CvSlot>()).fitted(CvSettings.slotCount, CvSlot())
    routes = c.lenient(.routes, LenientArray<RouteSettings>.empty).values
    mod = c.lenient(.mod, ModulatorSettings())
  }
}

extension CvSlot {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    port = c.lenientOptionalString(.port)
    range = c.lenientString(.range, range)
    slewMs = c.lenientDouble(.slewMs, slewMs)
  }
}

extension ClockSettings {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    clockPort = c.lenientOptionalString(.clockPort)
    runPort = c.lenientOptionalString(.runPort)
    resetPort = c.lenientOptionalString(.resetPort)
  }
}

extension BridgeStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    state = c.lenient(.state, BridgeState.unknown)
    device = c.lenientString(.device)
    error = c.lenientString(.error)
    warning = c.lenientString(.warning)
    sampleRate = c.lenientDouble(.sampleRate)
    bufferFrames = c.lenientInt(.bufferFrames)
    generation = c.lenientInt(.generation)
    instances = c.lenientInt(.instances)
    clocks = c.lenientInt(.clocks)
    renderOrder = c.lenientString(.renderOrder, renderOrder)
    late = c.lenientInt(.late)
    lateAnchors = c.lenientInt(.lateAnchors)
    dropped = c.lenientInt(.dropped)
    overloads = c.lenientInt(.overloads)
    badCycles = c.lenientInt(.badCycles)
    pushFailures = c.lenientInt(.pushFailures)
    zombies = c.lenientInt(.zombies)
    cycles = c.lenientInt(.cycles)
    rejected = c.lenientInt(.rejected)
    refused = c.lenientInt(.refused)
    fenced = c.lenientInt(.fenced)
    clockActive = c.lenientBool(.clockActive, false)
    evicted = c.lenientInt(.evicted)
    lastEviction = (try? c.decodeIfPresent(Eviction.self, forKey: .lastEviction)) ?? nil
    restartRequested = c.lenientBool(.restartRequested, false)
    rewinds = c.lenientInt(.rewinds)
    registryRevision = c.lenientInt(.registryRevision)
    foreign = c.lenientBool(.foreign, false)
    commonDelayMs = c.lenientDouble(.commonDelayMs)
    deltaMs = c.lenientDouble(.deltaMs)
    liveBlocksHeld = c.lenientInt(.liveBlocksHeld)
    cuts = c.lenientInt(.cuts)
    cutFenced = c.lenientInt(.cutFenced)
    cutRecord = c.lenient(.cutRecord, CutRecord())
    unanchored = c.lenientInt(.unanchored)
    restarts = c.lenient(.restarts, LenientArray<RestartAttempt>.empty).values
    liveDevice = c.lenientString(.liveDevice)
    liveError = c.lenientString(.liveError)
    liveRate = c.lenientDouble(.liveRate)
    liveBufferFrames = c.lenientInt(.liveBufferFrames)
    residuals = c.lenient(.residuals, LenientArray<String>.empty).values
    deviceNotices = c.lenient(.deviceNotices, LenientArray<String>.empty).values
  }
}

extension BridgeStatus.CutRecord {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    eligibleCuts = c.lenientInt(.eligibleCuts)
    eligibleDiscards = c.lenientInt(.eligibleDiscards)
    events = c.lenientInt(.events)
    failingCuts = c.lenientInt(.failingCuts)
    failingDiscards = c.lenientInt(.failingDiscards)
    failingBy = c.lenient(.failingBy, FailingBy())
    overBound = c.lenientInt(.overBound)
    unanchoredOther = c.lenientInt(.unanchoredOther)
    cutFenced = c.lenientInt(.cutFenced)
    rendererDropped = c.lenientInt(.rendererDropped)
    mismatched = c.lenientInt(.mismatched)
    rewindDropped = c.lenientInt(.rewindDropped)
    undecidedCuts = c.lenientInt(.undecidedCuts)
    undecidedDiscards = c.lenientInt(.undecidedDiscards)
    untrackedCuts = c.lenientInt(.untrackedCuts)
    untrackedDiscards = c.lenientInt(.untrackedDiscards)
  }
}

extension BridgeStatus.CutRecord.FailingBy {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    invalidContinuous = c.lenientInt(.invalidContinuous)
    invalidTimeout = c.lenientInt(.invalidTimeout)
    continuousReanchor = c.lenientInt(.continuousReanchor)
    pendingFull = c.lenientInt(.pendingFull)
    unplaceable = c.lenientInt(.unplaceable)
    overBound = c.lenientInt(.overBound)
  }
}

extension TimelineStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    held = c.lenientBool(.held, false)
    reason = c.lenientString(.reason, reason)
    locks = c.lenientInt(.locks)
    losses = c.lenientInt(.losses)
    maxBlocksPerCycle = c.lenientInt(.maxBlocksPerCycle)
    lastLoss = c.lenientString(.lastLoss, lastLoss)
    lossesBy = c.lenient(.lossesBy, LossesBy())
    tap = c.lenient(.tap, Tap())
    liveBreaks = c.lenientInt(.liveBreaks)
    liveGeneration = c.lenientInt(.liveGeneration)
    liveGaps = c.lenientInt(.liveGaps)
    filter = (try? c.decodeIfPresent(Filter.self, forKey: .filter)) ?? nil
  }
}

extension TimelineStatus.LossesBy {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    noRecord = c.lenientInt(.noRecord)
    newTimeline = c.lenientInt(.newTimeline)
    rewind = c.lenientInt(.rewind)
    stale = c.lenientInt(.stale)
    dropout = c.lenientInt(.dropout)
    mismatch = c.lenientInt(.mismatch)
  }
}

extension TimelineStatus.Tap {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    before = c.lenientInt(.before)
    after = c.lenientInt(.after)
  }
}

extension TimelineStatus.Filter {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    liveReanchors = c.lenientInt(.liveReanchors)
    liveOutliers = c.lenientInt(.liveOutliers)
    deviceReanchors = c.lenientInt(.deviceReanchors)
    deviceOutliers = c.lenientInt(.deviceOutliers)
    liveLargeOutliers = c.lenientInt(.liveLargeOutliers)
    tapEarlyStarts = c.lenientInt(.tapEarlyStarts)
    livePeriodPpm = c.lenientDouble(.livePeriodPpm)
    liveLastRestart = c.lenientString(.liveLastRestart, "none")
  }
}

extension StudioPort {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    name = c.lenientString(.name)
    label = c.lenientString(.label, name)
    kind = c.lenientString(.kind, kind)
    module = c.lenientString(.module)
    device = c.lenientString(.device)
    channel = c.lenientInt(.channel)
    voltsFs = (try? c.decodeIfPresent(Double.self, forKey: .voltsFs)).flatMap { $0 }.flatMap { $0.isFinite ? $0 : nil }
    verified = c.lenientBool(.verified, false)
    available = c.lenientBool(.available, true)
    reserved = c.lenientOptionalString(.reserved)
    owner = (try? c.decodeIfPresent(PortOwner.self, forKey: .owner)) ?? nil
  }
}

extension StudioDeviceStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    id = c.lenientString(.id)
    uid = c.lenientString(.uid)
    name = c.lenientString(.name)
    status = c.lenientString(.status, status)
    error = c.lenientString(.error)
  }
}

extension OutputTrim {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    scale = c.lenientDouble(.scale, scale)
    offset = c.lenientDouble(.offset, offset)
  }
}

extension RecoveryDraft {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    studio = c.lenient(.studio, EmbeddedJSON()).text
    outputTrims = c.lenient(.outputTrims, LenientMap<OutputTrim>()).values
  }
}

extension StudioCheck {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    serial = c.lenientInt(.serial)
    error = c.lenientString(.error)
  }
}

extension StudioStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    json = c.lenient(.json, EmbeddedJSON()).text
    devices = c.lenient(.devices, LenientArray<StudioDeviceStatus>.empty).values
    ports = c.lenient(.ports, LenientArray<StudioPort>.empty).values
    unresolved = c.lenient(.unresolved, LenientMap<String>()).values
    recovery = (try? c.decodeIfPresent(RecoveryDraft.self, forKey: .recovery)) ?? nil
    refused = c.lenientOptionalString(.refused)
    check = (try? c.decodeIfPresent(StudioCheck.self, forKey: .check)) ?? nil
  }
}

extension LiveDeviceRef {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    uid = c.lenientString(.uid)
    name = c.lenientString(.name)
    channel = c.lenientInt(.channel, channel)
  }
}

extension DetectedDeviceStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    uid = c.lenientString(.uid)
    name = c.lenientString(.name)
    outputs = c.lenientInt(.outputs)
    inputs = c.lenientInt(.inputs)
    rate = c.lenientDouble(.rate)
    // Each name keeps its channel's position: an element that is not a string reads "" (review: never shift the rest).
    outputNames = ((try? c.decodeIfPresent(LenientSlots<String>.self, forKey: .outputNames)) ?? nil)?.values.map { $0 ?? "" } ?? []
    inputNames = ((try? c.decodeIfPresent(LenientSlots<String>.self, forKey: .inputNames)) ?? nil)?.values.map { $0 ?? "" } ?? []
  }
}

extension RestartAttempt {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    attempt = c.lenientInt(.attempt)
    cause = c.lenientString(.cause)
    device = c.lenientString(.device)
    detail = c.lenientString(.detail)
    fromGeneration = c.lenientInt(.fromGeneration)
    toGeneration = c.lenientInt(.toGeneration)
    result = c.lenientString(.result)
  }
}

extension Eviction {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    port = c.lenientString(.port)
    instanceId = c.lenientInt(.instanceId)
    label = c.lenientString(.label)
    reason = c.lenientString(.reason)
  }
}

extension StudioConfig {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    trimMs = c.lenientDouble(.trimMs, trimMs)
    outputTrims = c.lenient(.outputTrims, LenientMap<OutputTrim>()).values
    deviceTrimMs = c.lenient(.deviceTrimMs, LenientMap<Double>()).values.filter { $0.value.isFinite }
    deviceBufferFrames = c.lenient(.deviceBufferFrames, LenientMap<Int>()).values
  }
}

extension ProducerStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    overflow = c.lenientInt(.overflow)
    activeVoices = c.lenientInt(.activeVoices)
    settingsPushFailures = c.lenientInt(.settingsPushFailures)
  }
}

extension TestLevel {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    port = c.lenientString(.port)
    volts = c.lenientDouble(.volts, volts)
    pending = c.lenientBool(.pending, false)
  }
}

extension PortOwner {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    instanceId = c.lenientInt(.instanceId)
    label = c.lenientString(.label)
    role = c.lenientString(.role)
    signal = c.lenientString(.signal)
  }
}

// MARK: - Schema 3: calibration

/// The calibration panel's phase (`calPhaseName`); `unknown` for a name this editor does not know.
enum CalibrationPhase: String, Codable, Equatable {
  case idle, listen, scout, fine, result, aborted, unknown

  init(from decoder: Decoder) throws {
    let raw = (try? decoder.singleValueContainer().decode(String.self)) ?? ""
    self = CalibrationPhase(rawValue: raw) ?? .unknown
  }
}

/// One point of a calibration curve: volts on the pitch output, cents against Linear 1 V/oct at A4. JSON `[v, c]`.
struct CurvePoint: Codable, Equatable {
  var volts: Double
  var cents: Double

  init(volts: Double, cents: Double) {
    self.volts = volts
    self.cents = cents
  }

  init(from decoder: Decoder) throws {
    var c = try decoder.unkeyedContainer()
    let v = try c.decode(Double.self)
    let ct = try c.decode(Double.self)
    guard v.isFinite, ct.isFinite else {
      throw DecodingError.dataCorruptedError(in: c, debugDescription: "a curve point is not two finite numbers")
    }
    volts = v
    cents = ct
  }

  func encode(to encoder: Encoder) throws {
    var c = encoder.unkeyedContainer()
    try c.encode(volts)
    try c.encode(cents)
  }
}

/// An input device the panel can listen on (`InputCapture::inputs()`).
struct InputDevice: Codable, Equatable {
  var device: String = ""
  var uid: String = ""
  /// One name per input channel ("In 13" where the device names none).
  var channels: [String] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case device, uid, channels
  }
}

/// The chosen input while the plug-in captures it.
struct ListenStatus: Codable, Equatable {
  var uid: String = ""
  /// 1-based.
  var channel: Int = 1
  /// RMS of the last 200 ms window, fraction of full scale.
  var level: Double = 0
  /// Per input channel of the device since the last snapshot, fraction of full scale; -1 = not metered.
  var peaks: [Double] = []
  var hz: Double = 0
  var clarity: Double = 0
  /// "silent", "steady", "unsteady" or "clipping".
  var state: String = "silent"

  enum CodingKeys: String, CodingKey, CaseIterable {
    case uid, channel, level, peaks, hz, clarity, state
  }
}

/// The sweep's progress, from the scout's first step on.
struct SweepStatus: Codable, Equatable {
  var step: Int = 0
  var of: Int = 0
  var volts: Double = 0
  var hz: Double = 0
  var points: [CurvePoint] = []
  /// Cents, the last reference against the first.
  var drift: Double = 0

  enum CodingKeys: String, CodingKey, CaseIterable {
    case step, of, volts, hz, points, drift
  }
}

/// A note the table leaves absent, and why.
struct AbsentNoteStatus: Codable, Equatable {
  var note: Int = 0
  /// "octaveJump", "unstable", "silent", "unsteady" or "nonMonotonic".
  var reason: String = ""
  var volts: Double = 0

  enum CodingKeys: String, CodingKey, CaseIterable {
    case note, reason, volts
  }
}

/// A finished run, before Save.
struct CalibrationResultStatus: Codable, Equatable {
  var firstNote: Int = -1
  var lastNote: Int = -1
  var worstCents: Double = 0
  var driftCents: Double = 0
  var trackedLo: Double = 0
  var trackedHi: Double = 0
  var absent: [AbsentNoteStatus] = []
  /// "drift", "clipping", "fewNotes", "overruns".
  var warnings: [String] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case firstNote, lastNote, worstCents, driftCents, trackedLo, trackedHi, absent, warnings
  }
}

/// The instance that holds the process's one calibration run.
struct CalibrationHolder: Codable, Equatable {
  var instanceId: Int = 0
  var voice: Int = 0
  var label: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case instanceId, voice, label
  }
}

/// The table selected in the calibration tables page's list (`selectCalibration`).
struct LibraryTableStatus: Codable, Equatable {
  var name: String = ""
  /// No sidecar: the curve and summary fields keep their defaults.
  var imported: Bool = true
  var outputPort: String? = nil
  var date: String = ""
  var a4: Double = 440
  var trackedLo: Double = 0
  var trackedHi: Double = 0
  var driftCents: Double = 0
  var worstCents: Double = 0
  var absent: Int = 0
  var warnings: [String] = []
  var points: [CurvePoint] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case name, imported, outputPort, date, a4, trackedLo, trackedHi, driftCents, worstCents, absent, warnings, points
  }
}

/// `calibration`: always an object; `voice` nil while the panel is closed.
struct CalibrationStatus: Codable, Equatable {
  var voice: Int? = nil
  var phase: CalibrationPhase = .idle
  /// The microphone prompt is up.
  var asking: Bool = false
  var inputs: [InputDevice] = []
  var listen: ListenStatus? = nil
  var sweep: SweepStatus? = nil
  var result: CalibrationResultStatus? = nil
  /// A code: permissionDenied, captureFailed, noSignal, unsteady, notTracking, drifting, overruns, inputLost,
  /// sinkFailed, tooFewNotes, unsupportedRate, driftReference, cancelled, deviceRestarted, bridgeStopped, portLost,
  /// voicesChanged, roleChanged, renderedOffline, suspended, stateLoaded.
  var error: String? = nil
  var errorDetail: String? = nil
  var holder: CalibrationHolder? = nil
  var library: LibraryTableStatus? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case voice, phase, asking, inputs, listen, sweep, result, error, errorDetail, holder, library
  }
}

extension CalibrationStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    if let v = c.strictInt(.voice), (1...VoiceSettings.maxVoices).contains(v) { voice = v }
    phase = c.lenient(.phase, CalibrationPhase.idle)
    asking = c.lenientBool(.asking, false)
    inputs = c.lenient(.inputs, LenientArray<InputDevice>.empty).values
    listen = (try? c.decodeIfPresent(ListenStatus.self, forKey: .listen)) ?? nil
    sweep = (try? c.decodeIfPresent(SweepStatus.self, forKey: .sweep)) ?? nil
    result = (try? c.decodeIfPresent(CalibrationResultStatus.self, forKey: .result)) ?? nil
    error = c.lenientOptionalString(.error)
    errorDetail = c.lenientOptionalString(.errorDetail)
    holder = (try? c.decodeIfPresent(CalibrationHolder.self, forKey: .holder)) ?? nil
    library = (try? c.decodeIfPresent(LibraryTableStatus.self, forKey: .library)) ?? nil
  }
}

extension InputDevice {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    device = c.lenientString(.device)
    uid = c.lenientString(.uid)
    channels = c.lenient(.channels, LenientArray<String>.empty).values
  }
}

extension ListenStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    uid = c.lenientString(.uid)
    channel = max(1, c.lenientInt(.channel, channel))
    level = c.lenientDouble(.level)
    peaks = c.lenient(.peaks, LenientDoubles()).values.map { $0 ?? -1 }
    hz = c.lenientDouble(.hz)
    clarity = c.lenientDouble(.clarity)
    state = c.lenientString(.state, state)
  }
}

extension SweepStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    step = c.lenientInt(.step)
    of = c.lenientInt(.of)
    volts = c.lenientDouble(.volts)
    hz = c.lenientDouble(.hz)
    points = c.lenient(.points, LenientArray<CurvePoint>.empty).values
    drift = c.lenientDouble(.drift)
  }
}

extension AbsentNoteStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    note = c.lenientInt(.note)
    reason = c.lenientString(.reason)
    volts = c.lenientDouble(.volts)
  }
}

extension CalibrationResultStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    firstNote = c.lenientInt(.firstNote, firstNote)
    lastNote = c.lenientInt(.lastNote, lastNote)
    worstCents = c.lenientDouble(.worstCents)
    driftCents = c.lenientDouble(.driftCents)
    trackedLo = c.lenientDouble(.trackedLo)
    trackedHi = c.lenientDouble(.trackedHi)
    absent = c.lenient(.absent, LenientArray<AbsentNoteStatus>.empty).values
    warnings = c.lenient(.warnings, LenientArray<String>.empty).values
  }
}

extension CalibrationHolder {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    instanceId = c.lenientInt(.instanceId)
    voice = c.lenientInt(.voice)
    label = c.lenientString(.label)
  }
}

extension LibraryTableStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    name = c.lenientString(.name)
    imported = c.lenientBool(.imported, true)
    outputPort = c.lenientOptionalString(.outputPort)
    date = c.lenientString(.date)
    a4 = c.lenientDouble(.a4, a4)
    trackedLo = c.lenientDouble(.trackedLo)
    trackedHi = c.lenientDouble(.trackedHi)
    driftCents = c.lenientDouble(.driftCents)
    worstCents = c.lenientDouble(.worstCents)
    absent = c.lenientInt(.absent)
    warnings = c.lenient(.warnings, LenientArray<String>.empty).values
    points = c.lenient(.points, LenientArray<CurvePoint>.empty).values
  }
}
