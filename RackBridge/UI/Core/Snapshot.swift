import Foundation

/// Codable mirror of the plug-in's snapshot JSON (schema 1), which `rackbridge::plugin::snapshotJson()`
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
  static let supportedSchema = 1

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
  /// Why the last command was refused; nil after a valid one.
  var commandError: String? = nil
  var instance = InstanceState()
  /// signal ("clock", "run", "reset") → why its chosen port is not claimed.
  var portErrors: [String: String] = [:]
  var bridge = BridgeStatus()
  var config = StudioConfig()
  var ports: [PortStatus] = []
  var devices: [String] = []

  enum CodingKeys: String, CodingKey, CaseIterable {
    case schema, instanceId, hostSampleRate, hostBlockSize, lastBlockFrames, lastCycleOffset, commandError, instance
    case portErrors, bridge, config, ports, devices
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

/// The instance's persisted state as the snapshot shows it.
struct InstanceState: Codable, Equatable {
  var version: Int = 1
  var role: String = "clock"
  var label: String = "Clock"
  /// The label follows the host's track name (VST3) until a label is typed; an empty `setLabel` sets it again.
  var labelFollowsTrack: Bool = true
  var clock = ClockSettings()

  enum CodingKeys: String, CodingKey, CaseIterable {
    case version, role, label, labelFollowsTrack, clock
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
  var clockOwner: Int = 0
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
  var evicted: Int = 0
  var lastEviction: Eviction? = nil
  var restartRequested: Bool = false
  var rewinds: Int = 0
  /// The port registry's mutation revision (the plug-in re-tries failed claims when it moves); not displayed.
  var registryRevision: Int = 0

  static let afterHost = "after-host"
  static let beforeHost = "before-host"

  enum CodingKeys: String, CodingKey, CaseIterable {
    case state, device, error, warning, sampleRate, bufferFrames, generation, instances, clockOwner, renderOrder
    case late, lateAnchors, dropped, overloads, badCycles, pushFailures, zombies, cycles, rejected, evicted
    case lastEviction, restartRequested, rewinds, registryRevision
  }
}

/// The last claim a reservation released (ES-5 enabled or disabled while an instance held the port).
struct Eviction: Codable, Equatable {
  var port: String = ""
  var instanceId: Int = 0
  var label: String = ""
  var reason: String = ""

  enum CodingKeys: String, CodingKey, CaseIterable {
    case port, instanceId, label, reason
  }
}

/// The studio config file's user-facing fields.
struct StudioConfig: Codable, Equatable {
  /// The CoreAudio device: an exact name (case-insensitive), else the first device containing it ("Clarett").
  var deviceName: String = "Clarett"
  var es5Enabled: Bool = true
  var trimMs: Double = 0

  enum CodingKeys: String, CodingKey, CaseIterable {
    case deviceName, es5Enabled, trimMs
  }
}

/// One logical port of the registry: who holds it, or why nobody can.
struct PortStatus: Codable, Equatable {
  var id: String = ""
  var owner: PortOwner? = nil
  var reserved: String? = nil

  enum CodingKeys: String, CodingKey, CaseIterable {
    case id, owner, reserved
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
private struct LenientArray<T: Decodable>: Decodable {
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
    commandError = c.lenientOptionalString(.commandError)
    instance = c.lenient(.instance, InstanceState())
    portErrors = c.lenient(.portErrors, LenientStringMap.empty).values
    bridge = c.lenient(.bridge, BridgeStatus())
    config = c.lenient(.config, StudioConfig())
    ports = c.lenient(.ports, LenientArray<PortStatus>.empty).values
    devices = c.lenient(.devices, LenientArray<String>.empty).values
  }
}

private extension LenientStringMap {
  static var empty: LenientStringMap { LenientStringMap() }
  init() { values = [:] }
}

private extension LenientArray {
  static var empty: LenientArray { LenientArray() }
  init() { values = [] }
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
    clockOwner = c.lenientInt(.clockOwner)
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
    evicted = c.lenientInt(.evicted)
    lastEviction = (try? c.decodeIfPresent(Eviction.self, forKey: .lastEviction)) ?? nil
    restartRequested = c.lenientBool(.restartRequested, false)
    rewinds = c.lenientInt(.rewinds)
    registryRevision = c.lenientInt(.registryRevision)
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
    deviceName = c.lenientString(.deviceName, deviceName)
    es5Enabled = c.lenientBool(.es5Enabled, es5Enabled)
    trimMs = c.lenientDouble(.trimMs, trimMs)
  }
}

extension PortStatus {
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    self.init()
    id = c.lenientString(.id)
    owner = (try? c.decodeIfPresent(PortOwner.self, forKey: .owner)) ?? nil
    reserved = c.lenientOptionalString(.reserved)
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
