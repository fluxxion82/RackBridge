import Foundation

/// M7 (design §11.1): the Hardware page's draft of the studio: devices, modules and Live's device as the editor edits
/// them before Apply. The plug-in validates (`checkStudio`: its studioError, the one rule set) and applies (`setStudio`);
/// this model only edits, generates ids and channels as the engine's catalogue does, and encodes the studio JSON
/// (config.json v3's "devices", "nextDeviceId", "liveDevice", "modules"). Review round 1: an empty Live-device record
/// ("Same as <device>") is left out of the JSON, which the engine reads as module es8's device; device ids are never handed
/// out twice (nextDeviceId); the catalogue's defaults apply on add and on a link change; a connected device can be
/// replaced or removed.
struct DraftDevice: Equatable, Codable {
  var id: String
  var uid: String
  var name: String

  init(id: String, uid: String, name: String) {
    self.id = id
    self.uid = uid
    self.name = name
  }

  /// Gate F #7: the UID is optional in config.json (a record placed by its name, as the migrated "Clarett"): missing
  /// reads "".
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    id = try c.decode(String.self, forKey: .id)
    uid = try c.decodeIfPresent(String.self, forKey: .uid) ?? ""
    name = try c.decode(String.self, forKey: .name)
  }
}

struct DraftLiveDevice: Equatable, Codable {
  var uid: String = ""
  var name: String = ""
  var channel: Int = 1

  init(uid: String = "", name: String = "", channel: Int = 1) {
    self.uid = uid
    self.name = name
    self.channel = channel
  }

  /// Gate F #7: each key is optional in config.json (a record by name only, or by UID only): missing reads the default.
  init(from decoder: Decoder) throws {
    let c = try decoder.container(keyedBy: CodingKeys.self)
    uid = try c.decodeIfPresent(String.self, forKey: .uid) ?? ""
    name = try c.decodeIfPresent(String.self, forKey: .name) ?? ""
    channel = try c.decodeIfPresent(Int.self, forKey: .channel) ?? 1
  }
}

struct DraftModule: Equatable, Codable {
  var id: String
  var type: String            // "es8", "es3", "es9", "es6", "es5", "esx8gt", "esx8cv", "ntx8cv", "generic"
  var label: String
  var device: String? = nil   // a base module's
  var link: String? = nil     // ES-8: "usb" / "adat"
  var es7: Bool? = nil        // ES-6 with an ES-7
  var outs: [Int]? = nil
  var ins: [Int]? = nil
  var host: String? = nil     // ES-5 / ESX
  var pair: Int? = nil        // ES-5 on an ES-8 or ES-3
  var dataChannels: [Int]? = nil   // ES-5 on an ES-9
  var header: Int? = nil      // ESX: 2-6
  var range: String? = nil    // ESX-8CV: "calibrated" / "wide"
  var outVolts: Double? = nil // generic (design §4.5): volts at full scale of its outputs, 1-20; nil = not given
  var inVolts: Double? = nil  // generic: the same for its inputs
  var inDc: Bool? = nil       // generic: its inputs are DC-coupled (nil / false: AC-coupled, unavailable for CV)
  /// Phase H (config v4): the ADAT port the lightpipe of an ES-3, an ES-8 over ADAT or an ES-6 goes to: nil an ADAT port
  /// of its own interface, else an ES-8 on USB on that interface (its ADAT out, in, or both). An ES-6's `host` is the ES-8
  /// or ES-3 whose header it is on.
  var adatPort: String? = nil
  /// The engine's v4 migration, or the editor moving it with its host (`rewire`), chose this wiring: the Edit form asks to
  /// confirm it.
  var wiringToConfirm: Bool? = nil
  /// Review round 2: its channels are a guess (a bank allocated, not measured), kept in config.json across Apply until the
  /// user changes them or presses Channels checked.
  var channelsToCheck: Bool? = nil

  /// A module on its interface's channels (every type but an ES-5 and an ESX, which sit on a host's pair or header; an
  /// ES-6 sits on its device's inputs and names the header it is on).
  var onDevice: Bool { !["es5", "esx8gt", "esx8cv"].contains(type) }
}

struct HardwareDraft: Equatable {
  var devices: [DraftDevice] = []
  var liveDevice = DraftLiveDevice()
  var modules: [DraftModule] = []
  /// The device ids' high-water mark as config.json records it (0: not recorded, one past the highest dev<n>).
  var nextDeviceId: Int = 0
  /// Review h3: the modules `rewire` took out (a move left them no ADAT port), also ones added in this draft and never
  /// applied, so the Rack bar names them before Apply. Never written to the JSON: Revert and Apply start a draft without
  /// them; one whose id is in the draft again (re-added) is no longer named.
  struct RemovedModule: Equatable {
    var id: String
    var label: String
  }
  var autoRemoved: [RemovedModule] = []
  /// Modules whose channels the editor guessed (a bank allocated) and the user has not changed or checked since: their
  /// Edit form says so (`HardwareText.channelCaptions`). Review round 2: the modules' `channelsToCheck`, so the guess is
  /// written to config.json and survives Apply (the user measures the applied jacks, then presses Channels checked).
  var guessed: Set<String> {
    get { Set(modules.filter { $0.channelsToCheck == true }.map(\.id)) }
    set { for k in modules.indices { modules[k].channelsToCheck = newValue.contains(modules[k].id) ? true : nil } }
  }

  static let displayNames = ["es8": "ES-8", "es3": "ES-3", "es9": "ES-9", "es6": "ES-6", "es5": "ES-5",
                             "esx8gt": "ESX-8GT", "esx8cv": "ESX-8CV", "ntx8cv": "NTX-8CV", "generic": "Interface"]
  static let baseTypes = ["es8", "es3", "es9", "es6", "ntx8cv", "generic"]
  /// The engine catalogue's `verified` (design §4.3): the types the project has run on a rig. The page marks every
  /// other module "not yet tested on hardware".
  static let verifiedTypes: Set<String> = ["es8", "es3", "es5"]
  /// The engine's kMaxGenericIdNumber: generic, generic-2 ... generic-9 (a port name stays within 15 characters).
  static let maxGenericIdNumber = 9

  /// The engine's freeModuleId: the type itself first, then "-2", "-3", ...; a deleted id comes back as its type. Nil
  /// once a generic interface's ids up to generic-9 are taken.
  func freeModuleId(_ type: String) -> String? {
    let used = Set(modules.map(\.id))
    if !used.contains(type) { return type }
    var n = 2
    while used.contains("\(type)-\(n)") { n += 1 }
    if type == "generic" && n > HardwareDraft.maxGenericIdNumber { return nil }
    return "\(type)-\(n)"
  }

  /// The engine's kDeviceIdsExhausted: every id up to dev999 was handed out in this file.
  static let deviceIdsExhausted = 1000

  /// The engine's freeDeviceId: dev<n>, n the larger of nextDeviceId and one past the highest "dev<n>" (an id handed
  /// out once in the file is never handed out again, so a removed device's saved references cannot rebind); nil once
  /// dev999 was handed out (review round 2: the mark is then the exhaustion sentinel, never dev999 again).
  func freeDeviceId() -> String? {
    let mark = deviceIdMark()
    return mark >= HardwareDraft.deviceIdsExhausted ? nil : "dev\(mark)"
  }

  func deviceIdMark() -> Int {
    let highest = devices.compactMap { $0.id.hasPrefix("dev") ? Int($0.id.dropFirst(3)) : nil }.max() ?? 0
    return min(max(nextDeviceId, highest + 1), HardwareDraft.deviceIdsExhausted)
  }

  /// Adds a detected device (Add, a suggestion); returns its id, nil (nothing added) when the ids are exhausted. The
  /// mark moves past it.
  @discardableResult
  mutating func addDevice(uid: String, name: String) -> String? {
    guard let id = freeDeviceId() else { return nil }
    devices.append(DraftDevice(id: id, uid: uid, name: name))
    nextDeviceId = deviceIdMark()
    return id
  }

  /// A button title starts with a capital, like the other action buttons.
  static func capitalised(_ s: String) -> String { s.prefix(1).uppercased() + s.dropFirst() }

  /// The device Live's empty record stands for: module es8's device, else the first.
  func impliedLiveDevice() -> DraftDevice? {
    let es8Device = modules.first { $0.id == "es8" }?.device
    return devices.first { $0.id == es8Device } ?? devices.first
  }

  /// The Live picker's label for the empty record (Hardware page 0.2.1: "The same interface", the interface RackBridge
  /// plays on, in every studio).
  var liveDefaultLabel: String { HardwareTitle.sameInterface }

  /// Replaces a device's record (connected or not) with another detected device; its modules stay on it. Live's device
  /// stays where it was: an empty record that stood for this device is written out first.
  mutating func replaceDevice(_ id: String, uid: String, name: String) {
    guard let i = devices.firstIndex(where: { $0.id == id }) else { return }
    if liveDevice.uid.isEmpty && liveDevice.name.isEmpty, let implied = impliedLiveDevice(), implied.id == id {
      liveDevice = DraftLiveDevice(uid: implied.uid, name: implied.name, channel: liveDevice.channel)
    }
    devices[i].uid = uid
    devices[i].name = name
  }

  /// Removes a device with every module on it (and what they host); Live's device stays where it was.
  mutating func removeDevice(_ id: String) {
    if liveDevice.uid.isEmpty && liveDevice.name.isEmpty, let implied = impliedLiveDevice(), implied.id == id {
      liveDevice = DraftLiveDevice(uid: implied.uid, name: implied.name, channel: liveDevice.channel)
    }
    for m in modules where m.device == id { remove(m.id) }
    devices.removeAll { $0.id == id }
    nextDeviceId = min(max(nextDeviceId, (Int(id.dropFirst(3)) ?? 0) + 1), HardwareDraft.deviceIdsExhausted)
  }

  /// The engine's defaultChannels (module_catalogue.cpp): an ES-8 on USB outs 1-8 / ins 1-4, an ES-9 outs 9-16 / ins
  /// 1-14, an NTX-8CV outs 1-8; nil where the catalogue has none (Phase G: an ES-8 over ADAT, whose channels are the
  /// interface's own, whatever its name).
  static func defaultChannels(type: String, link: String) -> (outs: [Int], ins: [Int])? {
    switch type {
    case "es8":
      if link == "usb" { return (Array(1...8), Array(1...4)) }
      return nil
    case "es9": return (Array(9...16), Array(1...14))
    case "ntx8cv": return (Array(1...8), [])
    default: return nil
    }
  }

  /// The type's display name, then " 2", " 3" for later ones (design §4.2). T18-5: the first of them no module of the
  /// draft carries (remove the ES-3, keep "ES-3 2", add an ES-3: "ES-3", never "ES-3 2" twice).
  func defaultLabel(_ type: String) -> String {
    let base = HardwareDraft.displayNames[type] ?? type
    let used = Set(modules.map(\.label))
    if !used.contains(base) { return base }
    var n = 2
    while used.contains("\(base) \(n)") { n += 1 }
    return "\(base) \(n)"
  }

  /// Output (or input) channels already taken on `device` by base modules (but `except`). Phase H: an ADAT bank is taken
  /// whole: an ES-6's inputs 7 and 8 stay its ES-7's, a standalone ES-8's inputs 5–8 arrive silent on its lightpipe.
  func usedChannels(device: String, inputs: Bool, except: String? = nil) -> Set<Int> {
    var s = Set<Int>()
    for m in modules where m.device == device && m.id != except && m.onDevice {
      let chans = (inputs ? m.ins : m.outs) ?? []
      for c in chans where c > 0 { s.insert(c) }
      if inputs, let first = chans.first, first > 0, chans == Array(first..<(first + chans.count)),
         (m.type == "es6" && chans.count == 6) || (m.type == "es8" && m.link == "adat" && chans.count == 4) {
        for c in (first + chans.count)..<(first + 8) { s.insert(c) }
      }
    }
    return s
  }

  /// Phase H: a complete bank of eight free consecutive channels on `device` (outputs or inputs, `except` not counted):
  /// one ADAT lightpipe's, so a module's jacks keep their positions in it.
  func freeBank(device: String, inputs: Bool, except: String? = nil) -> [Int] {
    let used = usedChannels(device: device, inputs: inputs, except: except)
    var c = 1
    while (c..<(c + 8)).contains(where: used.contains) { c += 1 }
    return Array(c..<(c + 8))
  }

  /// Phase H: the ADAT channels of ES-8 on USB `p`: its outputs 9–16 and inputs 5–12 counted from its own first output
  /// and input (16 out / 12 in over USB, 8 and 4 of them its jacks; Expert Sleepers' pages do not number them).
  func es8Bank(_ p: DraftModule, inputs: Bool) -> [Int] {
    let first = ((inputs ? p.ins : p.outs) ?? []).first { $0 > 0 } ?? 1
    let start = first + (inputs ? 4 : 8)
    return Array(start..<(start + 8))
  }

  /// Phase H: ES-8 on USB `port`'s ADAT out (or in) is free of other modules but `except`: its out feeds one ES-3 or
  /// standalone ES-8, its in takes one ES-6 or standalone ES-8 (the engine's studioError counts the same).
  func adatFree(_ port: String, out: Bool, except: String? = nil) -> Bool {
    !modules.contains { $0.id != except && $0.adatPort == port && (out ? $0.type != "es6" : $0.type != "es3") }
  }

  /// Phase H: the ES-8s on USB on `device` whose ADAT out (`out`) and / or in (`in`) is free for module `except`.
  func freeEs8Ports(device: String, out: Bool, in: Bool, except: String? = nil) -> [DraftModule] {
    modules.filter { $0.type == "es8" && $0.link != "adat" && $0.device == device && $0.id != except
      && (!out || adatFree($0.id, out: true, except: except)) && (!`in` || adatFree($0.id, out: false, except: except)) }
  }

  /// The device's next `count` free channels (catalogue rule "the device's next free 8").
  func nextFree(device: String, count: Int, inputs: Bool, except: String? = nil) -> [Int] {
    let used = usedChannels(device: device, inputs: inputs, except: except)
    var out: [Int] = []
    var c = 1
    while out.count < count { if !used.contains(c) { out.append(c) }; c += 1 }
    return out
  }

  /// Adds a base module on `device` with the catalogue's default channels; returns its id. An ES-8 with no `link` given
  /// is on USB when its interface is an Expert Sleepers USB device (or has no name yet), else behind that interface over
  /// ADAT (the only way to reach it), on a free bank of the interface's channels. Phase H: an ES-3 records the ADAT port
  /// it is on (an ES-8 on USB here whose ADAT out is free, its bank; else the interface's own, a free bank); an ES-6 the
  /// first ES-8 or ES-3 here whose ES-6 header is free, and its lightpipe's port the same way (inputs at bank positions
  /// 1–6).
  @discardableResult
  mutating func addBase(_ type: String, device: String, link given: String? = nil) -> String {
    let id = freeModuleId(type) ?? type
    var m = DraftModule(id: id, type: type, label: defaultLabel(type), device: device)
    switch type {
    case "es8":
      let name = devices.first { $0.id == device }?.name ?? ""
      m.link = given ?? (name.isEmpty || HardwareDraft.isExpertSleepersUsb(name) ? "usb" : "adat")
      (m.outs, m.ins) = defaultsOrFree(type: type, link: m.link ?? "usb", device: device, except: nil)
      if m.link == "adat" { m.channelsToCheck = true }
    case "es3":
      if let p = freeEs8Ports(device: device, out: true, in: false).first {
        m.adatPort = p.id
        m.outs = es8Bank(p, inputs: false)
      } else {
        m.outs = freeBank(device: device, inputs: false)
      }
      m.channelsToCheck = true
    case "es9":
      m.outs = Array(9...16)
      m.ins = Array(1...14)
    case "es6":
      m.host = freeEs6Hosts(device: device).first?.id
      if let p = freeEs8Ports(device: device, out: false, in: true).first {
        m.adatPort = p.id
        m.ins = Array(es8Bank(p, inputs: true).prefix(6))
      } else {
        m.ins = Array(freeBank(device: device, inputs: true).prefix(6))
      }
      m.channelsToCheck = true   // Phase H: its lightpipe's ADAT channels are an inference (an ES-8's) or the interface's own
    case "ntx8cv":
      m.outs = defaultsOrFree(type: type, link: "usb", device: device, except: nil).0
      m.ins = []
    default:
      break
    }
    modules.append(m)
    return id
  }

  /// Adds a generic interface (design §4.5) on `device`: `outs` outputs and `ins` inputs on the device's next free
  /// channels, the volts the user gave (no default: nil leaves the draft refused until given), inputs AC-coupled
  /// unless `inDc`. Nil (nothing added) once generic-9 is taken.
  @discardableResult
  mutating func addGeneric(device: String, outs: Int, ins: Int, outVolts: Double?, inVolts: Double?, inDc: Bool = false) -> String? {
    guard let id = freeModuleId("generic") else { return nil }
    var m = DraftModule(id: id, type: "generic", label: defaultLabel("generic"), device: device)
    m.outs = nextFree(device: device, count: max(0, outs), inputs: false)
    m.ins = nextFree(device: device, count: max(0, ins), inputs: true)
    m.outVolts = outVolts
    m.inVolts = inVolts
    m.inDc = inDc
    modules.append(m)
    return id
  }

  /// The catalogue's channels where it has them (T18-7: exactly, as the M6 repair assigns them: they are the module's
  /// jacks, so another module on them is a clash `checkStudio` reports, never a silent move to other channels), else the
  /// device's next free ones (an ES-8 over ADAT behind an interface the catalogue does not know).
  func defaultsOrFree(type: String, link: String, device: String, except: String?) -> ([Int], [Int]) {
    if let d = HardwareDraft.defaultChannels(type: type, link: link) { return (d.outs, d.ins) }
    // Phase H: a standalone ES-8 on its interface's own ADAT port: a free bank each way, its inputs at positions 1–4.
    return (freeBank(device: device, inputs: false, except: except),
            Array(freeBank(device: device, inputs: true, except: except).prefix(4)))
  }

  /// An ES-8's link changes (USB / ADAT): its channels follow the catalogue's defaults for the new link; `nextFree`: the
  /// interface's next free ones whatever the link (a USB ES-8 inside another interface, `moveEs8`). Channels not from the
  /// catalogue are guesses (`guessed`).
  mutating func setLink(_ id: String, _ link: String, nextFree free: Bool = false) {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].type == "es8", let device = modules[i].device else { return }
    modules[i].link = link
    modules[i].adatPort = nil   // Phase H: USB, or its interface's own ADAT port (an ES-8's port: `connect`)
    modules[i].wiringToConfirm = nil
    if free {
      modules[i].outs = nextFree(device: device, count: 8, inputs: false, except: id)
      modules[i].ins = nextFree(device: device, count: 4, inputs: true, except: id)
    } else {
      (modules[i].outs, modules[i].ins) = defaultsOrFree(type: "es8", link: link, device: device, except: id)
    }
    if free || HardwareDraft.defaultChannels(type: "es8", link: link) == nil { guessed.insert(id) } else { guessed.remove(id) }
  }

  /// Adds an ES-5 on `host` (pair 4, the module's standard outs 7/8, as the engine's kDefaultEs5Pair: the pair is how
  /// the ES-5 is connected, which no software can see; on an ES-9 `es9DataChannels`), or an ESX on an ES-5 header.
  @discardableResult
  mutating func addExpander(_ type: String, host: String, header: Int? = nil) -> String {
    let id = freeModuleId(type) ?? type
    var m = DraftModule(id: id, type: type, label: defaultLabel(type), host: host)
    if type == "es5" {
      if modules.first(where: { $0.id == host })?.type == "es9" { m.dataChannels = es9DataChannels(host) } else { m.pair = 4 }
    } else {
      m.header = header ?? freeHeader(es5: host) ?? 2
      if type == "esx8cv" { m.range = "calibrated" }
    }
    modules.append(m)
    return id
  }

  /// The first ES-5 header 2-6 no expander uses; nil when all are taken.
  func freeHeader(es5: String) -> Int? {
    let used = Set(modules.filter { $0.host == es5 && $0.header != nil }.compactMap(\.header))
    return (2...6).first { !used.contains($0) }
  }

  /// Removes a module and everything hosted on it (an ES-8's ES-5 and that ES-5's expanders).
  mutating func remove(_ id: String) {
    var gone: Set<String> = [id]
    var grew = true
    while grew {
      grew = false
      // Phase H: an ES-6 goes with its header's module, an ES-3 or ES-6 with the ES-8 whose ADAT port it uses.
      for m in modules where !gone.contains(m.id) && (m.host.map(gone.contains) == true || m.adatPort.map(gone.contains) == true) {
        gone.insert(m.id)
        grew = true
      }
    }
    modules.removeAll { gone.contains($0.id) }
    guessed.subtract(gone)
  }

  /// T18-2: the output ports of this draft an output trim can name (the engine's `trimmable`: a table output that is not a
  /// gate): every output of a base module ("es3.out1", a generic interface's up to its count) and of an ESX-8CV; no ES-5
  /// or ESX-8GT gate.
  func trimmableOutputs() -> Set<String> {
    var out = Set<String>()
    for m in modules {
      let n = m.type == "esx8cv" ? 8 : m.onDevice ? (m.outs?.count ?? 0) : 0
      for k in stride(from: 1, through: n, by: 1) { out.insert("\(m.id).out\(k)") }
    }
    return out
  }

  /// The ids `remove(id)` would take with it, `id` first.
  func removal(_ id: String) -> [String] {
    var copy = self
    copy.remove(id)
    let left = Set(copy.modules.map(\.id))
    return [id] + modules.map(\.id).filter { !left.contains($0) && $0 != id }
  }

  /// The studio JSON (config.json v3's keys) for `setStudio` / `checkStudio`. An empty Live-device record ("Same as
  /// <device>") is left out: the engine reads a missing liveDevice as module es8's device (studioError refuses an empty one).
  func json() -> String {
    struct Body: Encodable {
      let devices: [DraftDevice]; let nextDeviceId: Int?; let liveDevice: DraftLiveDevice?; let modules: [DraftModule]
    }
    let live = liveDevice.uid.isEmpty && liveDevice.name.isEmpty ? nil : liveDevice
    let enc = JSONEncoder()
    enc.outputFormatting = [.sortedKeys]
    let body = Body(devices: devices, nextDeviceId: nextDeviceId > 0 ? nextDeviceId : nil, liveDevice: live, modules: modules)
    let data = (try? enc.encode(body)) ?? Data("{}".utf8)
    return String(decoding: data, as: UTF8.self)
  }

  /// Decodes the snapshot's studio JSON (an unreadable one is an empty draft; `read` says why).
  static func decode(_ text: String) -> HardwareDraft { read(text).draft ?? HardwareDraft() }

  /// Gate F #7: the typed draft of a studio JSON, or why it cannot be typed ("modules[0].outs[1]: Expected to decode Int
  /// but found a string instead."): a refused config.json may hold keys of the wrong type, which the page then shows
  /// as written instead of an empty draft. An empty text is an empty draft.
  static func read(_ text: String) -> (draft: HardwareDraft?, why: String?) {
    struct Body: Decodable {
      let devices: [DraftDevice]?; let nextDeviceId: Int?; let liveDevice: DraftLiveDevice?; let modules: [DraftModule]?
    }
    if text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return (HardwareDraft(), nil) }
    do {
      let b = try JSONDecoder().decode(Body.self, from: Data(text.utf8))
      return (HardwareDraft(devices: b.devices ?? [], liveDevice: b.liveDevice ?? DraftLiveDevice(), modules: b.modules ?? [],
                            nextDeviceId: b.nextDeviceId ?? 0), nil)
    } catch {
      return (nil, describe(error))
    }
  }

  /// "modules[0].outs[1]: <the decoder's text>", "devices[0].name: missing".
  static func describe(_ error: Error) -> String {
    guard let d = error as? DecodingError else { return "\(error)" }
    func path(_ keys: [CodingKey]) -> String {
      var out = ""
      for k in keys {
        if let i = k.intValue { out += "[\(i)]" } else { out += (out.isEmpty ? "" : ".") + k.stringValue }
      }
      return out.isEmpty ? "the setup" : out
    }
    switch d {
    case .typeMismatch(_, let c), .valueNotFound(_, let c), .dataCorrupted(let c): return "\(path(c.codingPath)): \(c.debugDescription)"
    case .keyNotFound(let k, let c): return "\(path(c.codingPath + [k])): missing"
    @unknown default: return "\(error)"
    }
  }
}

/// A detected CoreAudio device (snapshot `devices`).
struct DetectedDevice: Equatable {
  var uid: String
  var name: String
  var outputs: Int
  var inputs: Int
  /// Phase H: CoreAudio's channel names (snapshot `devices[].outputNames` / `inputNames`), one per channel.
  var outputNames: [String] = []
  var inputNames: [String] = []
}

enum HardwareSuggestions {
  /// "ES-8 (USB, 16 out / 12 in): add an ES-8 here" for an Expert Sleepers interface the studio does not use yet (an
  /// NTX-8CV likewise, by name; any other device can take a generic interface from the Modules menu).
  static func suggestions(detected: [DetectedDevice], draft: HardwareDraft) -> [(uid: String, type: String, text: String)] {
    let used = Set(draft.devices.map(\.uid))
    var out: [(uid: String, type: String, text: String)] = []
    for d in detected where !used.contains(d.uid) {
      let n = d.name.uppercased()
      let type: String? = n.contains("ES-9") ? "es9" : n.contains("ES-8") ? "es8" : n.contains("NTX-8CV") ? "ntx8cv" : nil
      guard let t = type, let label = HardwareDraft.displayNames[t] else { continue }
      out.append((d.uid, t, "\(d.name) (USB, \(d.outputs) out / \(d.inputs) in): add an \(label) here"))
    }
    return out
  }
}

// MARK: - Task 18 Step 3 (v9.12 and the page's edits; specified, written after Step 1b's blocks)

extension HardwareDraft {
  /// The engine's kMaxLabelChars (studio.cpp labelError): 1-24 UTF-8 code points.
  static let maxLabelScalars = 24

  /// The engine's label rule (studio.cpp labelError), for immediate feedback: 1-24 code points counted as unicode
  /// scalars (not `String.count`: "👍🏽" is two), not only spaces, no C0 control character and no DEL. The plug-in's
  /// checkStudio stays the authority (carry-forward 161eb3f).
  static func labelError(_ label: String) -> String? {
    let n = label.unicodeScalars.count
    if n < 1 || n > maxLabelScalars || label.unicodeScalars.allSatisfy({ $0 == " " }) {
      return "The label needs 1 to \(maxLabelScalars) characters"
    }
    if label.unicodeScalars.contains(where: { $0.value < 0x20 || $0.value == 0x7F }) {
      return "The label cannot contain control characters"
    }
    return nil
  }

  /// Sets a module's label when `labelError` passes; false (the draft unchanged) otherwise.
  @discardableResult
  mutating func setLabel(_ id: String, _ label: String) -> Bool {
    guard HardwareDraft.labelError(label) == nil, let i = modules.firstIndex(where: { $0.id == id }) else { return false }
    modules[i].label = label
    return true
  }

  /// "First channel": every jack of a base module's outputs (or inputs) shifts to first, first + 1, ...
  mutating func setFirstChannel(_ id: String, inputs: Bool, first: Int) {
    guard let i = modules.firstIndex(where: { $0.id == id }) else { return }
    let n = (inputs ? modules[i].ins : modules[i].outs)?.count ?? 0
    let chans = n == 0 ? [] : Array(max(1, first)..<(max(1, first) + n))
    if inputs { modules[i].ins = chans } else { modules[i].outs = chans }
    guessed.remove(id)
  }

  /// One jack's channel (1-based jack; channel 0 = not mapped).
  mutating func setChannel(_ id: String, inputs: Bool, jack: Int, channel: Int) {
    guard let i = modules.firstIndex(where: { $0.id == id }) else { return }
    var chans = (inputs ? modules[i].ins : modules[i].outs) ?? []
    guard jack >= 1, jack <= chans.count else { return }
    chans[jack - 1] = max(0, channel)
    if inputs { modules[i].ins = chans } else { modules[i].outs = chans }
    guessed.remove(id)
  }

  mutating func setPair(_ id: String, _ pair: Int) {
    if let i = modules.firstIndex(where: { $0.id == id }) { modules[i].pair = pair }
  }

  mutating func setHeader(_ id: String, _ header: Int) {
    if let i = modules.firstIndex(where: { $0.id == id }) { modules[i].header = header }
  }

  mutating func setRange(_ id: String, _ range: String) {
    if let i = modules.firstIndex(where: { $0.id == id }) { modules[i].range = range }
  }

  /// Phase H: an ES-7 adds the ES-6's lightpipe channels 7 and 8: its inputs 7 and 8 follow its input 6 (the bank's last
  /// two positions); its six inputs keep their channels.
  mutating func setEs7(_ id: String, _ on: Bool) {
    if let i = modules.firstIndex(where: { $0.id == id }), modules[i].type == "es6" {
      modules[i].es7 = on ? true : nil
      var ins = Array((modules[i].ins ?? []).prefix(6))
      if on, let last = ins.last { ins += [last == 0 ? 0 : last + 1, last == 0 ? 0 : last + 2] }
      modules[i].ins = ins
    }
  }

  /// A generic interface's counts (outputs 0-32, inputs 0-24), each from its first channel (nil: the device's next free
  /// ones), its volts (nil: not given; the check says so) and its DC flag (design §4.5). Gate F #5: a side whose count and
  /// first channel are what the module already has keeps its per-jack channels exactly (outputs [1, 3] stay [1, 3] when
  /// only the volts change); only an explicit change of that side's count or first channel rebuilds it.
  mutating func setGeneric(_ id: String, outs: Int, ins: Int, outFirst: Int?, inFirst: Int?, outVolts: Double?, inVolts: Double?,
                           inDc: Bool) {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].type == "generic", let device = modules[i].device else { return }
    let o = min(max(outs, 0), 32), n = min(max(ins, 0), 24)
    let curOuts = modules[i].outs ?? [], curIns = modules[i].ins ?? []
    if o != curOuts.count || outFirst != curOuts.first {
      modules[i].outs = outFirst.map { o == 0 ? [] : Array(max(1, $0)..<(max(1, $0) + o)) }
        ?? nextFree(device: device, count: o, inputs: false, except: id)
    }
    if n != curIns.count || inFirst != curIns.first {
      modules[i].ins = inFirst.map { n == 0 ? [] : Array(max(1, $0)..<(max(1, $0) + n)) }
        ?? nextFree(device: device, count: n, inputs: true, except: id)
    }
    modules[i].outVolts = outVolts
    modules[i].inVolts = inVolts
    modules[i].inDc = inDc
  }

  /// Hardware page 0.2.1: a module's one plain line, what it gives and what it is connected to. A base module: its jacks
  /// ("8 outputs, 4 inputs"), then "USB" for an ES-8 on USB, an ES-9 or an NTX-8CV, "ADAT" for an ES-8 behind an
  /// interface; its channels ("channels 11–18 / 13–16": outputs / inputs) behind an interface, for the other types, and
  /// wherever they are not the module's ordinary ones (`ordinaryChannels`). Phase G: no wiring is guessed (an ES-3 at
  /// 9–16 after an ES-8 on USB was "ES-8's ADAT out"): RackBridge detects interfaces, never how a module is cabled. A hosted module: what it gives and where it sits ("8 gates · on ES-8 (uses its output 7)",
  /// both outputs of the pair while an expander sits on header 4–6, as the engine's es5RightUsed; "8 CV outputs · on
  /// ES-5, header 3").
  static func moduleLine(_ m: DraftModule, in d: HardwareDraft) -> String {
    if !m.onDevice, let hostId = m.host {
      let host = d.modules.first { $0.id == hostId }
      let gives = m.type == "esx8cv" ? "8 CV outputs" : "8 gates"
      if let header = m.header { return "\(gives) · on \(host?.label ?? hostId), header \(header)" }
      let both = d.es5RightUsed(m.id)
      if let data = m.dataChannels, data.count == 2 {
        return "\(gives) · on \(host?.label ?? hostId) (uses its " + (both ? "channels \(data[0]) and \(data[1]))" : "channel \(data[0]))")
      }
      if let pair = m.pair {
        return "\(gives) · on \(host?.label ?? hostId) (uses its " + (both ? "outputs \(2 * pair - 1) and \(2 * pair))" : "output \(2 * pair - 1))")
      }
      return gives
    }
    let outs = m.outs ?? [], ins = m.ins ?? []
    func count(_ n: Int, _ word: String) -> String { "\(n) \(word)\(n == 1 ? "" : "s")" }
    let jacks = [outs.isEmpty ? nil : count(outs.count, "output"), ins.isEmpty ? nil : count(ins.count, "input")].compactMap { $0 }
    if jacks.isEmpty { return "no jacks" }
    let channels = "channels " + [outs.isEmpty ? nil : runs(outs), ins.isEmpty ? nil : runs(ins)].compactMap { $0 }.joined(separator: " / ")
    let ordinary = d.isOrdinary(m.id)
    let link: String?
    switch m.type {
    case "es8": link = m.link == "adat" ? "ADAT" : "USB"
    case "es9", "ntx8cv": link = "USB"
    default: link = nil
    }
    let showChannels = !ordinary || link == nil || link == "ADAT"
    let place = [link, showChannels ? channels : nil].compactMap { $0 }.joined(separator: ", ")
    return jacks.joined(separator: ", ") + " · " + place
  }

  /// Hardware page 0.2.1: Live plays on interface record `id`: the empty record ("The same interface") stands for it
  /// (`impliedLiveDevice`), or (review of 0.2.1, finding 3) Live's record and this one resolve to the same connected
  /// device by the engine's UID/name rule (`resolve`: a recovery draft's "Clarett" and Live's "Clarett 8Pre" are one
  /// device; two devices both named "USB Audio" are not). When either is not connected, only the empty record counts.
  /// Its timing trim has no effect then (Audio and timing's Trim applies), so the page greys the field.
  func livePlaysOn(_ id: String, detected: [DetectedDevice]) -> Bool {
    guard let d = devices.first(where: { $0.id == id }) else { return false }
    let live = liveDevice
    if live.uid.isEmpty && live.name.isEmpty { return impliedLiveDevice()?.id == id }
    guard let mine = HardwareDraft.resolve(d, in: detected),
          let lives = HardwareDraft.resolve(DraftDevice(id: "", uid: live.uid, name: live.name), in: detected) else { return false }
    return mine.uid == lives.uid
  }

  /// Live plays on RackBridge's own interface (`impliedLiveDevice`: the empty record, or a record resolving to the same
  /// connected device): Live's output channel is then not used.
  func livePlaysOnOwnInterface(detected: [DetectedDevice]) -> Bool {
    guard let own = impliedLiveDevice() else { return liveDevice.uid.isEmpty && liveDevice.name.isEmpty }
    return livePlaysOn(own.id, detected: detected)
  }

  /// Hardware page 0.2.1: the base modules whose channels are not their ordinary ones (`ordinaryChannels`; a generic
  /// interface never: it has no default).
  func customChannels() -> Set<String> {
    Set(modules.compactMap { m in ordinaryChannels(m.id) == nil || isOrdinary(m.id) ? nil : m.id })
  }

  /// A base module sits on its ordinary channels: the draft's own default for it (`ordinaryChannels`) and, review of
  /// 0.2.1 finding 2, each side one ascending run (a next-free map split around another module's channels, [1, 2,
  /// 11…16], is never ordinary). False for a module without a default.
  func isOrdinary(_ id: String) -> Bool {
    guard let m = modules.first(where: { $0.id == id }), let o = ordinaryChannels(id) else { return false }
    let outs = m.outs ?? [], ins = m.ins ?? []
    func run(_ c: [Int]) -> Bool { zip(c, c.dropFirst()).allSatisfy { $1 == $0 + 1 } }
    return o.outs == outs && o.ins == ins && run(outs) && run(ins)
  }

  /// The engine's es5RightUsed: an expander sits on one of the ES-5's headers 4 to 6, so both its data channels are used.
  func es5RightUsed(_ es5: String) -> Bool {
    modules.contains { $0.host == es5 && ($0.header.map { (4...6).contains($0) } ?? false) }
  }

  /// Hardware page 0.2.1: the channels the draft itself would give a base module on its interface and link (the same
  /// defaults as on Add and on a change of "Connected by"), computed with that module left out of the occupied channels,
  /// so a module on its own default run is ordinary: an ES-8 on USB at 1–8 / 1–4, an ES-3 after an ES-8 on USB at 9–16. Nil where there is no default (a generic interface: its form sets its channels;
  /// Phase G: an ES-8 over ADAT, whose channels are the interface's own) and for a hosted module.
  func ordinaryChannels(_ id: String) -> (outs: [Int], ins: [Int])? {
    guard let m = modules.first(where: { $0.id == id }), m.onDevice, let device = m.device else { return nil }
    switch m.type {
    case "es8":
      guard m.link != "adat" else { return nil }
      return defaultsOrFree(type: "es8", link: "usb", device: device, except: id)
    case "es3": return (nextFree(device: device, count: 8, inputs: false, except: id), [])
    case "es9": return (Array(9...16), Array(1...14))
    case "es6": return ([], nextFree(device: device, count: m.es7 == true ? 8 : 6, inputs: true, except: id))
    case "ntx8cv": return (defaultsOrFree(type: "ntx8cv", link: "usb", device: device, except: id).0, [])
    default: return nil
    }
  }

  /// Channels as ascending runs: [1...8] "1–8", [3, 0, 5...10] "3, 0, 5–10".
  static func runs(_ c: [Int]) -> String {
    var out: [String] = []
    var i = 0
    while i < c.count {
      var j = i
      while j + 1 < c.count, c[i] > 0, c[j + 1] == c[j] + 1 { j += 1 }
      out.append(j > i ? "\(c[i])–\(c[j])" : "\(c[i])")
      i = j + 1
    }
    return out.joined(separator: ", ")
  }

  /// The engine's name rule (design §4.1) over the detected devices: by UID; a record without one by its name, exact
  /// (ignoring case) first, else contained, and only when exactly one device matches.
  static func resolve(_ d: DraftDevice, in detected: [DetectedDevice]) -> DetectedDevice? {
    if !d.uid.isEmpty { return detected.first { $0.uid == d.uid } }
    let want = d.name.lowercased()
    let exact = detected.filter { $0.name.lowercased() == want }
    let hits = exact.isEmpty ? detected.filter { $0.name.lowercased().contains(want) } : exact
    return hits.count == 1 ? hits[0] : nil
  }

  /// Names an ES-8 itself (F7's rule: case-insensitive "ES-8").
  static func namesEs8(_ name: String) -> Bool { name.uppercased().contains("ES-8") }

  /// An Expert Sleepers USB interface (or an NTX-8CV) by name: never a device an ES-8 sits behind over ADAT.
  static func isExpertSleepersUsb(_ name: String) -> Bool {
    let n = name.uppercased()
    return n.contains("ES-8") || n.contains("ES-9") || n.contains("NTX-8CV")
  }

  /// The USB choice's device (v9.12): the detected device whose name names an ES-8, a plain one (16 out, 12 in) first;
  /// none detected: a record {uid: "", name: "ES-8"} the name rule finds once it is connected.
  static func usbTarget(detected: [DetectedDevice]) -> (uid: String, name: String) {
    let named = detected.filter { namesEs8($0.name) }
    if let d = named.first(where: { $0.outputs == 16 && $0.inputs == 12 }) ?? named.first { return (d.uid, d.name) }
    return ("", "ES-8")
  }

  /// The ES-8's "Connected by" choices: "USB", then "ADAT behind <device>" for each detected device that is not one Expert
  /// Sleepers USB device (review h4: by its exact name, `isKnownDevice`; "ES-8 + Clarett" may be an aggregate), then
  /// (`current`: the interface the ES-8 sits on) "USB, inside <interface>" when that is not one either: an aggregate
  /// device with a name of its own that holds a USB ES-8. It keeps the
  /// interface (its UID) and the ES-8 on the next free channels, where plain "USB" would replace it with the ES-8 itself.
  static func linkChoices(detected: [DetectedDevice], current: (uid: String, name: String)? = nil)
    -> [(link: String, uid: String, name: String, title: String)] {
    let usb = usbTarget(detected: detected)
    var out: [(link: String, uid: String, name: String, title: String)] = [("usb", usb.uid, usb.name, "USB")]
    for d in detected where !isKnownDevice(d.name) {
      out.append(("adat", d.uid, d.name, "ADAT behind \(d.name)"))
    }
    if let c = current, !c.name.isEmpty, !isKnownDevice(c.name) { out.append(("usb", c.uid, c.name, "USB, inside \(c.name)")) }
    return out
  }

  /// The ES-8's current choice in `linkChoices`' words: ADAT behind its interface, USB inside it (an interface that is not
  /// an Expert Sleepers USB one by name), else USB.
  static func linkTitle(_ m: DraftModule, interface name: String?) -> String {
    let n = name ?? ""
    if m.link == "adat" { return "ADAT behind \(n.isEmpty ? "?" : n)" }
    if !n.isEmpty, !isExpertSleepersUsb(n) { return "USB, inside \(n)" }
    return "USB"
  }

  /// v9.12: the ES-8's link in one step. With one device per studio (M7) the link decides the studio's device: the ES-8's
  /// device is replaced by the chosen one (replaceDevice: Live's device stays where it was, an implied empty record is
  /// written out first), then setLink applies the catalogue's channels for the new link on it (USB outs 1-8 / ins 1-4;
  /// ADAT the first free, which the Edit form shows to change: Phase G). The ES-5 and the expanders follow their host;
  /// other modules on that device keep their channels (checkStudio reports a clash).
  @discardableResult
  mutating func moveEs8(link: String, uid: String, name: String, id: String = "es8") -> String? {
    guard let m = modules.first(where: { $0.id == id && $0.type == "es8" }), let device = m.device else { return nil }
    replaceDevice(device, uid: uid, name: name)
    setLink(id, link, nextFree: link == "usb" && !name.isEmpty && !HardwareDraft.isExpertSleepersUsb(name))
    return rewire(id)   // review round 2: an ES-8 leaving USB lends no ADAT port: what used it moves or goes
  }

  /// v9.12 (Step 2b): the ES-8 module on USB with the Clarett's ADAT channels (outs 11-18, ins 13-16, in order) whose
  /// device the detected devices resolve to a plain ES-8 (16 outputs, 12 inputs); nil otherwise (an aggregate's counts,
  /// an absent device, any other map).
  func usbChannelsRepair(detected: [DetectedDevice]) -> String? {
    for m in modules where m.type == "es8" && m.link == "usb" && m.outs == Array(11...18) && m.ins == Array(13...16) {
      guard let dev = devices.first(where: { $0.id == m.device }), let found = HardwareDraft.resolve(dev, in: detected) else { continue }
      if found.outputs == 16 && found.inputs == 12 { return m.id }
    }
    return nil
  }

  /// The repair's one button: exactly outs 1-8 and ins 1-4 (not setLink, whose defaultsOrFree falls back to the next free
  /// channels when another module holds them); the devices and Live's device unchanged.
  mutating func applyUsbChannelsRepair(_ id: String) {
    guard let i = modules.firstIndex(where: { $0.id == id }) else { return }
    modules[i].outs = Array(1...8)
    modules[i].ins = Array(1...4)
    guessed.remove(id)
  }

  /// The instances that hold a port this draft no longer has, or no longer lets them hold ("Bass (pitch 1)", each once, in
  /// port order): a port of a module the draft dropped, one past a generic interface's outputs, or (Phase G review round
  /// 1) one the draft reserves (`reservation`: an ES-5 added, moved or re-paired onto it, a channel set to "off"). The
  /// plug-in's setStudio asks for the same confirmation (studio_commands.h lossText).
  func losses(ports: [StudioPort]) -> [String] {
    var out: [String] = []
    for p in ports {
      guard let owner = p.owner else { continue }
      let module = modules.first { $0.id == p.module }
      var gone = module == nil || reservation(p.name) != nil
      // The bridge drops a claim whose port is not on the interface the instance plays on after the change (an ES-5 and
      // its expanders moved to a host on another interface record); the ports still exist, but nothing reaches them.
      if let m = module, let there = deviceOf(m.id), there != instanceDevice() { gone = true }
      if let m = module, m.type == "generic", let r = p.name.range(of: ".out"), let n = Int(p.name[r.upperBound...]) {
        gone = gone || n > (m.outs?.count ?? 0)
      }
      let who = "\(owner.label) (\(owner.signal))"
      if gone && !out.contains(who) { out.append(who) }
    }
    return out
  }

  /// The interface record a module sits on: a base module's own, a hosted module's host's (the engine's moduleDevice).
  func deviceOf(_ id: String) -> String? {
    var cur = id
    for _ in 0..<8 {
      guard let m = modules.first(where: { $0.id == cur }) else { return nil }
      if !m.onDevice, let h = m.host { cur = h } else { return m.device }
    }
    return nil
  }

  /// The interface record the instance plays on after Apply, as the bridge picks it (the engine's defaultInstanceDevice:
  /// the ES-8's record, else the first record).
  func instanceDevice() -> String {
    if let d = deviceOf("es8"), !d.isEmpty { return d }
    return devices.first?.id ?? ""
  }

  /// Phase G review round 1: why output port `name` ("es8.out7") cannot be held in this draft, as the engine's table
  /// reserves it: "ES-5 data" for a host output an ES-5 on an ES-8 or ES-3 uses (its pair's first output; both while an
  /// expander sits on header 4–6), "not mapped" for a base module's output on channel 0 ("off"); nil otherwise.
  func reservation(_ name: String) -> String? {
    guard let r = name.range(of: ".out"), let n = Int(name[r.upperBound...]) else { return nil }
    let id = String(name[..<r.lowerBound])
    guard let m = modules.first(where: { $0.id == id }), m.onDevice else { return nil }
    if let outs = m.outs, n >= 1, n <= outs.count, outs[n - 1] == 0 { return "not mapped" }
    for e in modules where e.type == "es5" && e.host == id {
      guard let pair = e.pair else { continue }
      if n == 2 * pair - 1 || (n == 2 * pair && es5RightUsed(e.id)) { return "ES-5 data" }
    }
    return nil
  }

  /// Addition B: the removal confirmation's first line: every module `remove(id)` takes, by name, `id` first ("Removes
  /// ES-8, ES-3, ES-5."), also those no instance holds a port of.
  func removalLine(_ id: String) -> String {
    "Removes \(removal(id).compactMap { i in modules.first { $0.id == i }?.label }.joined(separator: ", "))."
  }

  static func lossLine(_ holders: [String]) -> String {
    holders.joined(separator: ", ") + (holders.count == 1 ? " loses its port" : " lose their ports")
  }
}

extension HardwareDraft {
  /// The page's line under a module of a type the project has not run on a rig (design §4.3).
  static let unverifiedLine = "not yet tested on hardware"
  /// Design §4.5: the cabling warning under a generic interface (Expert Sleepers' compatibility notes).
  static let cablingWarning = "Use TRS-to-TS cables with the ring unconnected: a mono lead shorts a balanced output's ring"
  /// The F14 sentence under a module's Remove (design §4.2); Gate F fixes (H3, Note 5): its example is the removed
  /// module's own first port.
  static func removalNote(_ m: DraftModule) -> String {
    "Ports of this module are named after its type (\(firstPort(m))); sets that refer to them will show them unresolved, also if you add another module in its place."
  }

  /// The modules `remove(id)` takes with it that could sit on another host instead (an ES-5 on an ES-8, an ESX on an ES-5,
  /// by `hostChoices` leaving out the modules going): the ones the user could keep by moving them first.
  func movableOnRemoval(_ id: String) -> [DraftModule] { keepableOnRemoval(id).map(\.module) }

  /// Review round 2: what `remove(id)` takes with it that could stay, each with the fields to change first: a choice of
  /// Connected to, of Lightpipe to (an ES-6), or of both, tried on a copy of the draft, after which removing `id` no
  /// longer takes it.
  func keepableOnRemoval(_ id: String) -> [(module: DraftModule, fields: [String])] {
    removal(id).dropFirst().compactMap { cid in
      guard let m = modules.first(where: { $0.id == cid }) else { return nil }
      func stays(_ d: HardwareDraft) -> Bool { !d.removal(id).contains(cid) }
      let moves = connectionChoices(cid, detected: []).filter { $0.id != connection(cid)?.id }.map { c -> HardwareDraft in
        var d = self
        d.connect(cid, to: c.id, detected: [])
        return d
      }
      if moves.contains(where: stays) { return (m, [HardwareTitle.connectedTo]) }
      guard m.type == "es6" else { return nil }
      for l in lightpipeChoices(cid) where l.id != lightpipe(cid)?.id {
        var d = self
        d.setLightpipe(cid, l.id)
        if stays(d) { return (m, [HardwareTitle.lightpipeTo]) }
      }
      for d in moves {
        for l in d.lightpipeChoices(cid) where l.id != d.lightpipe(cid)?.id {
          var e = d
          e.setLightpipe(cid, l.id)
          if stays(e) { return (m, [HardwareTitle.connectedTo, HardwareTitle.lightpipeTo]) }
        }
      }
      return nil
    }
  }

  /// Under a removal's "Removes ...": how to keep what sits on the module, naming the fields to change (nil when nothing
  /// can stay).
  static func removalMoveLine(_ kept: [(module: DraftModule, fields: [String])]) -> String? {
    var groups: [(fields: String, labels: [String])] = []
    for k in kept {
      let f = k.fields.joined(separator: " and ")
      if let g = groups.firstIndex(where: { $0.fields == f }) { groups[g].labels.append(k.module.label) } else { groups.append((f, [k.module.label])) }
    }
    guard !groups.isEmpty else { return nil }
    return groups.map { g in
      g.labels.count == 1 ? "To keep \(g.labels[0]), change its \(g.fields) first (in its Edit form)."
        : "To keep \(g.labels.dropLast().joined(separator: ", ")) or \(g.labels[g.labels.count - 1]), change their \(g.fields) first (in their Edit forms)."
    }.joined(separator: " ")
  }

  /// The name of a module's first port (the engine catalogue's jack words): a gate module's gate 1, an ESX-8CV's out 1,
  /// an input-only module's in 1 (an ES-6, a generic interface without outputs), every other module's out 1.
  static func firstPort(_ m: DraftModule) -> String {
    switch m.type {
    case "es5", "esx8gt": return "\(m.id).gate1"
    case "esx8cv": return "\(m.id).out1"
    case "es6": return "\(m.id).in1"
    case "generic": return (m.outs ?? []).isEmpty ? "\(m.id).in1" : "\(m.id).out1"
    default: return "\(m.id).out1"
    }
  }

  /// The coupling note under a module (design §4.3, Decision 56); nil for none.
  static func note(_ m: DraftModule) -> String? {
    switch m.type {
    case "es9": return "Turn its DC-block filters off (per input pair, in its Configurator) to read CV; the factory setting is not documented"
    case "es6": return "An ES-6 mk3 ships with a DC-blocking jumper fitted on each input pair: remove them to read CV"
    case "esx8cv": return m.range == "wide" ? "About ±9.1–9.5 V: measure and trim" : nil
    case "ntx8cv": return "Tick “Enable audio channel” for each output RackBridge uses (NTX configuration tool); its CoreAudio name and channel order are not confirmed yet"
    case "generic": return cablingWarning
    default: return nil
    }
  }

  /// The modules on `device` as the page's tree: each base module, then what it hosts (an ES-5, then its expanders),
  /// with their depth. Each module is placed once, by its position: a refused setup's text (kept in every snapshot) may
  /// repeat an id or host a module on itself ("es8" hosted by "es8"), which made the walk recurse without end.
  func tree(device: String) -> [(module: DraftModule, depth: Int)] {
    var out: [(module: DraftModule, depth: Int)] = []
    var placed = Set<Int>()
    // Phase H: an ES-6 sits under its header's module only when that is a valid header (an ES-8 or ES-3, itself not, on
    // the same interface); review round 2: a refused file's ES-6 on itself or on another ES-6 stays a root, repairable.
    func underHeader(_ m: DraftModule) -> Bool {
      m.type == "es6" && m.host != m.id && modules.contains { $0.id == m.host && ["es8", "es3"].contains($0.type) && $0.device == m.device }
    }
    func add(_ i: Int, _ depth: Int) {
      guard placed.insert(i).inserted else { return }
      out.append((modules[i], depth))
      for (k, c) in modules.enumerated() where c.host == modules[i].id && !placed.contains(k) && (c.type != "es6" || underHeader(c)) {
        add(k, depth + 1)
      }
    }
    for (i, m) in modules.enumerated() where m.onDevice && m.device == device && !underHeader(m) { add(i, 0) }
    for (i, m) in modules.enumerated() where m.device == device && !placed.contains(i) { add(i, 0) }   // nothing left unplaced
    return out
  }
}

// MARK: - Hardware page 0.2.1: the Audio interface section

extension HardwareDraft {
  /// The empty state's line, above the connected interfaces.
  static let emptyInterfaceLine = "Choose the interface RackBridge plays on"
  /// Under the rows of a file with several interface records (the reader allows four; a later version plays them).
  static let severalInterfacesLine = "This version plays on one interface at a time."

  /// A connected interface offered in the empty state: Add, or the catalogue's suggestion ("add an ES-8 here", for an
  /// NTX-8CV its own module), and "add an interface here" (the generic form) for one that is not an Expert Sleepers
  /// USB interface.
  struct AddRow: Equatable {
    var device: DetectedDevice
    var suggestion: (type: String, title: String)?
    var generic: Bool
    /// "ES-8 · 16 out / 12 in".
    var title: String { "\(device.name) · \(device.outputs) out / \(device.inputs) in" }

    static func == (a: AddRow, b: AddRow) -> Bool {
      a.device == b.device && a.suggestion?.type == b.suggestion?.type && a.suggestion?.title == b.suggestion?.title && a.generic == b.generic
    }
  }

  /// One interface's group in the Modules section: "Modules", or with several records "Modules · <its name>".
  struct ModuleGroup: Equatable {
    var device: String
    var title: String
  }

  struct InterfaceSection: Equatable {
    /// The interface records' ids, one row each.
    var records: [String]
    /// Only without a record: the connected interfaces to choose from.
    var addRows: [AddRow]
    /// Only with several records.
    var severalLine: String?
    var groups: [ModuleGroup]
  }

  /// What the Audio interface section shows and which module groups follow: one row per interface record (ordinarily
  /// one); without a record, the connected interfaces as Add rows (only then: with a record they are in Change…'s menu);
  /// with several, every record keeps its row and its group, headed by its name, and one line says this version plays
  /// on one at a time (whether such a draft can be applied stays the plug-in's answer).
  func interfaceSection(detected: [DetectedDevice]) -> InterfaceSection {
    let several = devices.count > 1
    let groups = devices.map { ModuleGroup(device: $0.id, title: several ? "\(HardwareTitle.modules) · \($0.name)" : HardwareTitle.modules) }
    guard devices.isEmpty else {
      return InterfaceSection(records: devices.map(\.id), addRows: [], severalLine: several ? HardwareDraft.severalInterfacesLine : nil,
                              groups: groups)
    }
    let suggestions = HardwareSuggestions.suggestions(detected: detected, draft: self)
    let rows = detected.map { d -> AddRow in
      let sug = suggestions.first { $0.uid == d.uid }
      return AddRow(device: d, suggestion: sug.map { ($0.type, HardwareDraft.capitalised($0.text.components(separatedBy: ": ").last ?? "Add")) },
                    generic: sug == nil && !HardwareDraft.isExpertSleepersUsb(d.name))
    }
    return InterfaceSection(records: [], addRows: rows, severalLine: nil, groups: [])
  }
}

// MARK: - Phase G: what adding a module assumes, shown and changeable at once

extension HardwareDraft {
  /// An ES-5 on ES-9 `host`: its data channels, the ES-9's USB channels 7 and 8 (the engine's kDefaultEs9Es5Channels),
  /// moved with the ES-9's outputs (its 9–16) when they are shifted, as inside an aggregate device whose first channels are
  /// another interface's: 7/8 for an ES-9 on 9–16, 15/16 for one on 17–24.
  func es9DataChannels(_ host: String) -> [Int] {
    let first = modules.first { $0.id == host }?.outs?.first ?? 9
    return first >= 3 ? [first - 2, first - 1] : [7, 8]
  }

  /// An ES-5 on an ES-9: its two data channels (0 = not mapped), as the Edit form sets them.
  mutating func setDataChannels(_ id: String, left: Int, right: Int) {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].dataChannels != nil else { return }
    modules[i].dataChannels = [max(0, left), max(0, right)]
  }

  /// The modules hosted module `id` can sit on, in the setup's order: for an ES-5 every ES-8, ES-3 or ES-9 that hosts no
  /// other ES-5; for an ESX every ES-5 with a free header; its current host always. Empty for a base module.
  func hostChoices(_ id: String) -> [DraftModule] {
    guard let m = modules.first(where: { $0.id == id }), m.type == "es6" || !m.onDevice else { return [] }
    let current = m.host ?? ""
    return modules.filter { h in
      if h.id == current { return true }
      switch m.type {
      case "es6": return ["es8", "es3"].contains(h.type) && !modules.contains { $0.type == "es6" && $0.host == h.id }
      case "es5": return ["es8", "es3", "es9"].contains(h.type) && !modules.contains { $0.host == h.id && $0.type == "es5" }
      case "esx8gt", "esx8cv": return h.type == "es5" && freeHeader(es5: h.id) != nil
      default: return false
      }
    }
  }

  /// Moves hosted module `id` to `host`. An ES-5: on an ES-9 its data channels (`es9DataChannels`), on an ES-8 or ES-3
  /// pair 4 (the standard connection; the Edit form says to match it to the module); its expanders stay on it. An ESX
  /// keeps its header when it is free on the new ES-5, else the first free one.
  /// Addition A: an ES-6 whose lightpipe has nowhere to go on the new header's interface is not moved; the reason is
  /// returned (nil: moved).
  @discardableResult
  mutating func setHost(_ id: String, _ host: String) -> String? {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].type == "es6" || modules[i].host != nil,
          modules[i].host != host, let h = modules.first(where: { $0.id == host }) else { return nil }
    if modules[i].type == "es6" {
      // Phase H: on another interface's header its lightpipe goes to that interface too, on a new bank (review round 2:
      // allocated whatever the choice's id, `placeLightpipe`).
      if let d = h.device, d != modules[i].device {
        let target = lightpipeTarget(id, device: d, host: host)
        if let why = target.why { return why }
        modules[i].wiringToConfirm = nil
        modules[i].host = host
        modules[i].device = d
        placeLightpipe(id, port: target.port)
        return nil
      }
      modules[i].wiringToConfirm = nil
      modules[i].host = host
    } else if modules[i].type == "es5" {
      modules[i].wiringToConfirm = nil
      modules[i].host = host
      if h.type == "es9" {
        modules[i].pair = nil
        modules[i].dataChannels = es9DataChannels(host)
      } else {
        modules[i].dataChannels = nil
        modules[i].pair = 4
      }
    } else {
      modules[i].wiringToConfirm = nil
      let header = modules[i].header ?? 2
      let taken = modules.contains { $0.host == host && $0.header == header && $0.id != id }
      modules[i].host = host
      modules[i].header = taken ? (freeHeader(es5: host) ?? header) : header
    }
    return nil
  }

  /// Phase G: the sentence a module's Edit form opens with, what it uses in the user's words ("ES-3 uses outputs 9–16 of
  /// ES-8.", "ES-5 on ES-3, using its outputs 7 and 8.", "ESX-8CV on ES-5, header 3."). An ES-5 uses its pair's first
  /// output, both while an expander sits on header 4–6 (the engine's es5RightUsed).
  static func placement(_ m: DraftModule, in d: HardwareDraft) -> String {
    if !m.onDevice, let hostId = m.host {
      let host = d.modules.first { $0.id == hostId }?.label ?? hostId
      if let header = m.header { return "\(m.label) on \(host), header \(header)." }
      let both = d.es5RightUsed(m.id)
      let (word, first, second): (String, Int, Int)
      if let data = m.dataChannels, data.count == 2 { (word, first, second) = ("channel", data[0], data[1]) }
      else if let pair = m.pair { (word, first, second) = ("output", 2 * pair - 1, 2 * pair) }
      else { return "\(m.label) on \(host)." }
      if both { return "\(m.label) on \(host), using its \(word)s \(first) and \(second)." }
      return "\(m.label) on \(host), using its \(word) \(first) (and \(second) once an expander sits on header 4, 5 or 6)."
    }
    let device = d.devices.first { $0.id == m.device }.map { $0.name.isEmpty ? $0.id : $0.name } ?? (m.device ?? "")
    let outs = m.outs ?? [], ins = m.ins ?? []
    // Phase H: an ES-3 or ES-6 opens with what it is connected to, derived from the interface it is on.
    if m.type == "es3", !outs.isEmpty, let c = d.connection(m.id) { return "\(m.label) on the \(c.title), using its outputs \(runs(outs))." }
    if m.type == "es6", !ins.isEmpty, let c = d.connection(m.id) { return "\(m.label) on the \(c.title), using inputs \(runs(ins)) of \(device)." }
    let parts = [outs.isEmpty ? nil : "outputs \(runs(outs))", ins.isEmpty ? nil : "inputs \(runs(ins))"].compactMap { $0 }
    if parts.isEmpty { return "\(m.label) uses no channel of \(device)." }
    return "\(m.label) uses \(parts.joined(separator: " and ")) of \(device)."
  }

  /// Phase G: interface record `device`, chosen with Change…, cannot hold its modules as mapped: one sentence saying so
  /// ("MacBook Pro Speakers has 2 outputs; the modules below use outputs up to 16: Apply setup waits until they fit."),
  /// from the counts CoreAudio reports for the device the record resolves to; nil when they fit, or when the record
  /// resolves to no connected device (its counts are not known). Outputs beyond the device are what the plug-in refuses;
  /// inputs beyond it it accepts, and they do not arrive (studio.cpp, "never refused"): the sentence says which. An ES-5
  /// on an ES-9 counts both its data channels, as the engine range-checks both.
  func misfit(device: String, detected: [DetectedDevice]) -> String? {
    guard let d = devices.first(where: { $0.id == device }), let found = HardwareDraft.resolve(d, in: detected) else { return nil }
    var outs = 0, ins = 0
    for m in modules where m.onDevice && m.device == device {
      outs = max(outs, (m.outs ?? []).max() ?? 0)
      ins = max(ins, (m.ins ?? []).max() ?? 0)
    }
    for m in modules where m.type == "es5" {
      guard let h = modules.first(where: { $0.id == m.host }), h.device == device, let data = m.dataChannels, data.count == 2 else { continue }
      outs = max(outs, data.max() ?? 0)
    }
    func count(_ n: Int, _ word: String) -> String { "\(n) \(word)\(n == 1 ? "" : "s")" }
    let name = d.name.isEmpty ? d.id : d.name
    let inputsLost = found.inputs == 0 ? "It has no inputs, so theirs will not arrive."
      : "It has \(count(found.inputs, "input")), so theirs above \(found.inputs) will not arrive."
    switch (outs > found.outputs, ins > found.inputs) {
    case (true, let alsoInputs):
      return "\(name) has \(count(found.outputs, "output")); the modules below use outputs up to \(outs): Apply setup waits until "
        + "they fit." + (alsoInputs ? " " + inputsLost : "")
    case (false, true):
      return found.inputs == 0
        ? "\(name) has no inputs; the modules' inputs will not arrive (Apply setup still works)."
        : "\(name) has \(count(found.inputs, "input")); the modules below read inputs up to \(ins): those above \(found.inputs) will "
          + "not arrive (Apply setup still works)."
    case (false, false): return nil
    }
  }

  /// Phase G, "Start this interface empty": every module on interface record `device` goes, with what it hosts; the
  /// record, Live plays on and the other interfaces' modules stay.
  mutating func emptyDevice(_ device: String) {
    for m in modules where m.device == device { remove(m.id) }
  }

  /// Phase G: the plug-in's check `error` names the module labelled `label` (so the Edit form shows it beside the
  /// fields): the label as a whole word, not the start of a longer label ("ES-8" in "ES-8 2 out 1" is "ES-8 2").
  static func mentions(_ error: String, label: String) -> Bool {
    guard !label.isEmpty else { return false }
    var from = error.startIndex
    while let r = error.range(of: label, range: from..<error.endIndex) {
      from = r.upperBound
      let before = r.lowerBound == error.startIndex ? nil : error[error.index(before: r.lowerBound)]
      if let b = before, b.isLetter || b.isNumber || b == "-" { continue }
      if r.upperBound == error.endIndex { return true }
      let after = error[r.upperBound]
      if after.isLetter || after.isNumber { continue }
      if after == " ", let next = error[error.index(after: r.upperBound)...].first, next.isNumber { continue }
      return true
    }
    return false
  }
}

// MARK: - Phase H: Connected to, the wiring the setup records

extension HardwareDraft {
  /// One entry of a module's Connected to (or an ES-6's Lightpipe to) menu: `id` is what `connect` takes ("usb",
  /// "usb:<uid>", "adat:<uid>", "port:<ES-8>", "dev:<record>", "device:<record>", "host:<module>"), `title` what it shows.
  struct Connection: Equatable {
    var id: String
    var title: String
  }

  /// A device name is module type `type` itself: exactly the product's name ("ES-8", "ES-9", "NTX-8CV", any case,
  /// spaces around it ignored). Review h3: any other name ("ES-8 + Clarett", "Studio Aggregate") may be an aggregate
  /// device, so it is offered every connection the engine allows (an interface's ADAT ports with the line that RackBridge
  /// cannot see them, "USB, inside <name>").
  static func names(_ type: String, _ name: String) -> Bool {
    let n = name.trimmingCharacters(in: .whitespaces).uppercased()
    switch type {
    case "es8": return n == "ES-8"
    case "es9": return n == "ES-9"
    case "ntx8cv": return n == "NTX-8CV"
    default: return false
    }
  }

  /// Review h3: record name `name` is one Expert Sleepers USB device itself (`names`), not a possible aggregate.
  static func isKnownDevice(_ name: String) -> Bool { ["es8", "es9", "ntx8cv"].contains { names($0, name) } }

  /// Review h4: why module `id`'s recorded connection cannot exist on its interface record, when that record is one known
  /// Expert Sleepers device (named exactly "ES-8", "ES-9" or "NTX-8CV"): an ES-9 or NTX-8CV has no ADAT port of its own
  /// (an ES-8's is its module's, `port:`), and none of them holds another USB device inside it. Nil when it can exist (any
  /// other record may be an aggregate). It arises when the interface is changed under the modules (Change…, another
  /// editor's setup); the form says it under Connected to, and Apply setup waits (`HardwarePage.state`).
  func impossibleWiring(_ id: String) -> String? {
    guard let m = modules.first(where: { $0.id == id }), m.onDevice, let d = devices.first(where: { $0.id == m.device }),
          let kind = ["es8", "es9", "ntx8cv"].first(where: { HardwareDraft.names($0, d.name) }) else { return nil }
    let usbDevice = m.type == "es9" || m.type == "ntx8cv" || (m.type == "es8" && m.link != "adat")
    if usbDevice && m.type != kind {
      return "\(d.name) is one \(HardwareDraft.displayNames[kind] ?? kind), not an aggregate: choose what this \(m.label) is connected to, or remove it."
    }
    let ownPort = m.adatPort == nil && (m.type == "es3" || m.type == "es6" || (m.type == "es8" && m.link == "adat"))
    guard ownPort else { return nil }
    if kind == "es8" {
      return m.type == "es6" ? "\(d.name)'s ADAT input is its module's: choose where this \(m.label)'s lightpipe goes, or remove it."
        : "\(d.name)'s ADAT out is its module's: choose what this \(m.label) is connected to, or remove it."
    }
    return m.type == "es6" ? "\(d.name) has no ADAT input: choose where this \(m.label)'s lightpipe goes, or remove it."
      : "\(d.name) has no ADAT output: choose what this \(m.label) is connected to, or remove it."
  }

  /// Review h4: the first module whose wiring cannot exist (`impossibleWiring`), in the setup's order; nil when none.
  func wiringError() -> String? { modules.lazy.compactMap { impossibleWiring($0.id) }.first }

  /// Interface record `id`'s name as the page shows it (its id while it has none).
  func deviceName(_ id: String) -> String {
    devices.first { $0.id == id }.map { $0.name.isEmpty ? $0.id : $0.name } ?? id
  }

  /// Record `device` may have ADAT ports of its own: not when it is one Expert Sleepers USB device by its exact name
  /// (an ES-8's port is its module's, `port:`; an ES-9's optical ports are S/PDIF, es9.html; an NTX-8CV has none). Any
  /// other name may be an aggregate (review h3).
  func ownAdat(_ device: String) -> Bool {
    devices.first { $0.id == device }.map { !HardwareDraft.isKnownDevice($0.name) } ?? false
  }

  /// The ES-8s and ES-3s on `device` whose ES-6 header is free (`except`: the ES-6 being moved, not counted).
  func freeEs6Hosts(device: String, except: String? = nil) -> [DraftModule] {
    modules.filter { h in ["es8", "es3"].contains(h.type) && h.device == device
      && !modules.contains { $0.type == "es6" && $0.host == h.id && $0.id != except } }
  }

  private func label(_ id: String?) -> String { id.flatMap { i in modules.first { $0.id == i }?.label } ?? (id ?? "") }

  /// What module `id` is connected to, exactly as the setup records it (nil for no such module): an ES-5's, an ESX's or
  /// an ES-6's header; an ES-8 on USB (its own device, or inside an aggregate); an ES-3 or a standalone ES-8 on an ES-8's
  /// ADAT out (`adatPort`) or on its interface's own; an ES-9 or NTX-8CV its USB device; a generic interface its jacks.
  func connection(_ id: String) -> Connection? {
    guard let m = modules.first(where: { $0.id == id }) else { return nil }
    let device = m.device ?? ""
    if !m.onDevice || m.type == "es6" {
      return Connection(id: "host:\(m.host ?? "")", title: m.host == nil ? "no header chosen" : "header of \(label(m.host))")
    }
    switch m.type {
    case "es8" where m.link != "adat":
      let d = devices.first { $0.id == device }
      if let d, !d.name.isEmpty, !HardwareDraft.names("es8", d.name) { return Connection(id: "usb:\(d.uid)", title: "USB, inside \(d.name)") }
      return Connection(id: "usb", title: HardwareText.usbOwn)
    case "es8", "es3":
      if let p = m.adatPort { return Connection(id: "port:\(p)", title: "ADAT out of \(label(p))") }
      if m.type == "es8" { return Connection(id: "adat:\(devices.first { $0.id == device }?.uid ?? "")", title: "ADAT out of \(deviceName(device))") }
      return Connection(id: "dev:\(device)", title: "ADAT out of \(deviceName(device))")
    case "es9", "ntx8cv":
      return Connection(id: "device:\(device)", title: HardwareDraft.names(m.type, deviceName(device)) ? HardwareText.usbOwn : "USB, inside \(deviceName(device))")
    default:
      return Connection(id: "device:\(device)", title: "its own jacks (\(deviceName(device)))")
    }
  }

  /// An ES-6's (or a standalone ES-8's) lightpipe into: an ES-8's ADAT input, or an ADAT input of its interface.
  func lightpipe(_ id: String) -> Connection? {
    guard let m = modules.first(where: { $0.id == id }), m.type == "es6", let device = m.device else { return nil }
    if let p = m.adatPort { return Connection(id: "port:\(p)", title: "ADAT input of \(label(p))") }
    return Connection(id: "dev:\(device)", title: "an ADAT input of \(deviceName(device))")
  }

  /// What module `id` can be connected to (its current connection always among them, first only if it comes first):
  /// - an ES-5 or ESX: `hostChoices`; an ES-6: the header of any ES-8 or ES-3 whose ES-6 header is free (`hostChoices`);
  /// - an ES-3: the ADAT out of any ES-8 on USB whose ADAT out is free, and the ADAT out of any record that may have one
  ///   (`ownAdat`);
  /// - an ES-8: `linkChoices` (USB, USB inside its aggregate, ADAT behind a detected interface), and standalone on the ADAT
  ///   port of any other ES-8 on USB whose out and in are free;
  /// - an ES-9 or NTX-8CV: any record not named after another Expert Sleepers device; a generic interface its own jacks.
  func connectionChoices(_ id: String, detected: [DetectedDevice]) -> [Connection] {
    guard let m = modules.first(where: { $0.id == id }), let current = connection(id) else { return [] }
    var out: [Connection]
    switch m.type {
    case "es5", "esx8gt", "esx8cv", "es6":
      out = hostChoices(id).map { Connection(id: "host:\($0.id)", title: "header of \($0.label)") }
    case "es3":
      out = devices.flatMap { d -> [Connection] in
        freeEs8Ports(device: d.id, out: true, in: false, except: id).map { Connection(id: "port:\($0.id)", title: "ADAT out of \($0.label)") }
          + (ownAdat(d.id) ? [Connection(id: "dev:\(d.id)", title: "ADAT out of \(deviceName(d.id))")] : [])
      }
    case "es8":
      out = es8Choices(id, detected: detected).map(\.connection)
        + devices.flatMap { d in freeEs8Ports(device: d.id, out: true, in: true, except: id).map { Connection(id: "port:\($0.id)", title: "ADAT out of \($0.label)") } }
    case "es9", "ntx8cv":
      out = devices.compactMap { d in
        let other = ["es8", "es9", "ntx8cv"].filter { $0 != m.type }.contains { HardwareDraft.names($0, d.name) }
        let taken = modules.contains { $0.type == m.type && $0.device == d.id && $0.id != id }
        return d.id == m.device || (!other && !taken)
          ? Connection(id: "device:\(d.id)", title: HardwareDraft.names(m.type, d.name) ? HardwareText.usbOwn : "USB, inside \(deviceName(d.id))") : nil
      }
    default:
      out = [current]
    }
    if !out.contains(where: { $0.id == current.id }) { out.append(current) }   // a record not connected, a host not free
    return out
  }

  /// An ES-6's lightpipe choices: the ADAT input of any ES-8 on USB on its interface whose ADAT in is free, and an ADAT
  /// input of its interface when it may have one; its current one always among them.
  func lightpipeChoices(_ id: String) -> [Connection] {
    guard let m = modules.first(where: { $0.id == id }), let device = m.device, let current = lightpipe(id) else { return [] }
    var out = freeEs8Ports(device: device, out: false, in: true, except: id).map { Connection(id: "port:\($0.id)", title: "ADAT input of \($0.label)") }
    if ownAdat(device) { out.append(Connection(id: "dev:\(device)", title: "an ADAT input of \(deviceName(device))")) }
    if !out.contains(where: { $0.id == current.id }) { out.append(current) }
    return out
  }

  /// Connects module `id` as `choice` (an id from `connectionChoices`; anything else, or the current one, changes
  /// nothing) and records it; what depends on it is set again: an ES-5's pair or data channels, an ESX's header, an
  /// ES-6's interface (`setHost`); an ES-8's interface and channels (`moveEs8`); an ES-3's or standalone ES-8's bank on its
  /// new port (`setAdatPort`); an ES-9's or NTX-8CV's interface (`moveToDevice`). What sits on the module follows it.
  /// Addition A: the change is made whole or not at all: when an ES-6 it moves (itself, or one on its header) would have no
  /// ADAT input for its lightpipe there, nothing changes and the reason is returned (the form shows it under Connected
  /// to); nil when it was made (or there was nothing to change).
  @discardableResult
  mutating func connect(_ id: String, to choice: String, detected: [DetectedDevice]) -> String? {
    guard choice != connection(id)?.id, connectionChoices(id, detected: detected).contains(where: { $0.id == choice }),
          let i = modules.firstIndex(where: { $0.id == id }) else { return nil }
    var d = self
    d.modules[i].wiringToConfirm = nil
    let value = String(choice.drop { $0 != ":" }.dropFirst())
    var why: String? = nil
    if choice.hasPrefix("host:") { why = d.setHost(id, value) }
    else if choice.hasPrefix("device:") { d.moveToDevice(id, value) }
    else if choice.hasPrefix("port:") || choice.hasPrefix("dev:") { d.setAdatPort(id, choice) }
    else if let c = d.es8Choices(id, detected: detected).first(where: { $0.connection.id == choice }) {
      why = d.moveEs8(link: c.link, uid: c.uid, name: c.name, id: id)
    }
    if let why = why ?? d.rewire(id) { return why }
    self = d
    return nil
  }

  /// Addition A: why `connect(id, to: choice)` would change nothing (the reason it refuses), tried on a copy; nil when it
  /// would be made.
  func connectRefusal(_ id: String, to choice: String, detected: [DetectedDevice]) -> String? {
    var d = self
    return d.connect(id, to: choice, detected: detected)
  }

  /// Addition A: where the lightpipe of ES-6 `id`, moved onto header `host` on record `device`, goes: a free ES-8 ADAT
  /// input there (its header's ES-8 first); else an ADAT input of the interface when it may have one (not counted; the
  /// header gives only the clock, review h3). Never a port that is not there:
  /// otherwise `why` says which input is taken, as the plug-in's check does.
  func lightpipeTarget(_ id: String, device: String, host: String?) -> (port: String?, why: String?) {
    let free = freeEs8Ports(device: device, out: false, in: true, except: id)
    if let p = free.first(where: { $0.id == host }) ?? free.first { return (p.id, nil) }
    if ownAdat(device) { return (nil, nil) }   // review h3: the header gives the clock; the lightpipe may go elsewhere
    let es6 = modules.first { $0.id == id }?.label ?? id
    let es8 = modules.first { $0.id == host && $0.type == "es8" && $0.link != "adat" }
      ?? modules.first { $0.type == "es8" && $0.link != "adat" && $0.device == device }
    if let e = es8, let user = modules.first(where: { $0.id != id && $0.adatPort == e.id && $0.type != "es3" }) {
      return (nil, "\(e.label)'s ADAT input already takes \(user.label): \(es6)'s lightpipe has nowhere to go there.")
    }
    return (nil, "\(deviceName(device)) has no ADAT input for \(es6)'s lightpipe.")
  }

  /// Review round 2: the one step after every change of where a module sits (`connect`, `moveEs8`): what depends on it
  /// moves with it at once. An ES-6 on its header goes to the header's interface (a lightpipe and a bank there); what uses
  /// the ADAT port of a module that is no longer an ES-8 on USB moves to another free port on its interface (an ES-8's,
  /// else the interface's own when it may have one) or, with none left, is removed (the Rack bar lists the instances that
  /// lose ports). Every module moved so is marked wiringToConfirm and its channels channelsToCheck.
  /// Addition A: an ES-6 carried along whose lightpipe has nowhere to go returns the reason (`connect` then changes
  /// nothing); nil otherwise.
  @discardableResult
  mutating func rewire(_ id: String) -> String? {
    guard let m = modules.first(where: { $0.id == id }) else { return nil }
    if let device = m.device {
      for c in modules where c.type == "es6" && c.host == id && c.device != device {
        guard let k = modules.firstIndex(where: { $0.id == c.id }) else { continue }
        let target = lightpipeTarget(c.id, device: device, host: id)
        if let why = target.why { return why }
        modules[k].device = device
        placeLightpipe(c.id, port: target.port)
        modules[k].wiringToConfirm = true
      }
    }
    guard !(m.type == "es8" && m.link != "adat") else { return nil }   // an ES-8 on USB still lends its port
    for c in modules where c.adatPort == id {
      guard let k = modules.firstIndex(where: { $0.id == c.id }), let device = c.device else { continue }
      let out = c.type != "es6", into = c.type != "es3"
      let port = freeEs8Ports(device: device, out: out, in: into, except: c.id).first
      guard port != nil || ownAdat(device) else {
        autoRemoved += removal(c.id).compactMap { r in modules.first { $0.id == r }.map { RemovedModule(id: r, label: $0.label) } }
        remove(c.id)
        continue
      }
      if c.type == "es6" { placeLightpipe(c.id, port: port?.id) } else { placeOnPort(c.id, port: port, device: device) }
      modules[k].wiringToConfirm = true
    }
    return nil
  }

  /// An ES-6's lightpipe to `choice` (an id from `lightpipeChoices`): its inputs at bank positions 1–6 (and 7–8 with an
  /// ES-7): an ES-8's ADAT input bank, or a free bank of its interface's inputs.
  mutating func setLightpipe(_ id: String, _ choice: String) {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].type == "es6", choice != lightpipe(id)?.id,
          lightpipeChoices(id).contains(where: { $0.id == choice }) else { return }
    placeLightpipe(id, port: choice.hasPrefix("port:") ? String(choice.dropFirst(5)) : nil)
    modules[i].wiringToConfirm = nil
  }

  /// An ES-6's lightpipe into ES-8 `port`'s ADAT input (nil: an ADAT input of its interface), on a new bank whatever it
  /// had: positions 1–6, 7–8 with an ES-7; its channels to check.
  mutating func placeLightpipe(_ id: String, port: String?) {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].type == "es6", let device = modules[i].device else { return }
    modules[i].adatPort = port
    modules[i].ins = nil   // its own channels are not counted against the new bank
    let bank = port.flatMap { p in modules.first { $0.id == p } }.map { es8Bank($0, inputs: true) } ?? freeBank(device: device, inputs: true, except: id)
    modules[i].ins = Array(bank.prefix(modules[i].es7 == true ? 8 : 6))
    guessed.insert(id)
  }

  /// An ES-3 or standalone ES-8 on `choice` ("port:<ES-8>" or "dev:<record>"): its interface becomes the port's, its
  /// outputs that port's bank (an ES-8's ADAT out, or a free bank), a standalone ES-8's inputs positions 1–4 of the
  /// matching input bank.
  mutating func setAdatPort(_ id: String, _ choice: String) {
    let port = choice.hasPrefix("port:") ? modules.first { $0.id == String(choice.dropFirst(5)) } : nil
    guard let device = port?.device ?? (choice.hasPrefix("dev:") ? String(choice.dropFirst(4)) : nil) else { return }
    placeOnPort(id, port: port, device: device)
  }

  /// An ES-3 or standalone ES-8 on ES-8 `port`'s ADAT port (nil: an ADAT port of record `device`), its banks there.
  mutating func placeOnPort(_ id: String, port: DraftModule?, device: String) {
    guard let i = modules.firstIndex(where: { $0.id == id }), ["es3", "es8"].contains(modules[i].type) else { return }
    modules[i].device = device
    modules[i].adatPort = port?.id
    modules[i].outs = port.map { es8Bank($0, inputs: false) } ?? freeBank(device: device, inputs: false, except: id)
    if modules[i].type == "es8" {
      modules[i].link = "adat"
      modules[i].ins = Array((port.map { es8Bank($0, inputs: true) } ?? freeBank(device: device, inputs: true, except: id)).prefix(4))
    }
    guessed.insert(id)
  }

  /// An ES-8's `linkChoices` (with its own interface as `current`) as Connected to entries: "USB (its own audio device)",
  /// "ADAT out of <interface>" (standalone mode), "USB, inside <interface>" (an aggregate that holds the USB ES-8).
  func es8Choices(_ id: String, detected: [DetectedDevice]) -> [(connection: Connection, link: String, uid: String, name: String)] {
    let d = modules.first { $0.id == id }.flatMap { m in devices.first { $0.id == m.device } }
    var out: [(connection: Connection, link: String, uid: String, name: String)] =
      HardwareDraft.linkChoices(detected: detected, current: d.map { ($0.uid, $0.name) }).map { c in
      let connection = c.link == "adat" ? Connection(id: "adat:\(c.uid)", title: "ADAT out of \(c.name)")
        : c.title == "USB" ? Connection(id: "usb", title: HardwareText.usbOwn) : Connection(id: "usb:\(c.uid)", title: c.title)
      return (connection, c.link, c.uid, c.name)
    }
    // Review h3: a record not named exactly "ES-8" may be an aggregate: USB inside it, and standalone on its own ADAT port.
    if let d, !d.name.isEmpty, !HardwareDraft.isKnownDevice(d.name) {   // review h4: never inside an ES-9 or NTX-8CV
      if !out.contains(where: { $0.connection.id == "usb:\(d.uid)" }) {
        out.append((Connection(id: "usb:\(d.uid)", title: "USB, inside \(d.name)"), "usb", d.uid, d.name))
      }
      if ownAdat(d.id), !out.contains(where: { $0.connection.id == "adat:\(d.uid)" }) {
        out.append((Connection(id: "adat:\(d.uid)", title: "ADAT out of \(d.name)"), "adat", d.uid, d.name))
      }
    }
    return out
  }

  /// An ES-9 or NTX-8CV moves to interface record `device`: an NTX-8CV takes its outputs 1–8 (or the next free); an ES-9
  /// keeps its USB channels.
  mutating func moveToDevice(_ id: String, _ device: String) {
    guard let i = modules.firstIndex(where: { $0.id == id }), modules[i].onDevice, modules[i].device != device,
          devices.contains(where: { $0.id == device }) else { return }
    modules[i].device = device
    if modules[i].type == "ntx8cv" { modules[i].outs = defaultsOrFree(type: "ntx8cv", link: "usb", device: device, except: id).0 }
  }

  /// The engine's migration chose module `id`'s wiring among several and the user confirms it as it is.
  mutating func confirmWiring(_ id: String) {
    if let i = modules.firstIndex(where: { $0.id == id }) { modules[i].wiringToConfirm = nil }
  }
}

// MARK: - Phase H: one flat Add a module list

extension HardwareDraft {
  /// An entry of Add a module: a module type ("es7": an ES-7 fitted on an ES-6; "generic": the interface's own jacks),
  /// its title, and why it cannot be added now (nil: it can).
  struct AddChoice: Equatable {
    var type: String
    var title: String
    var why: String?
  }

  /// Every module RackBridge knows, in the menu's one order.
  static let addOrder = ["es8", "es9", "es3", "es5", "es6", "es7", "esx8gt", "esx8cv", "ntx8cv", "generic"]

  /// Add a module on interface record `device`: every type, each enabled only when this setup has somewhere to connect it.
  func addChoices(device: String) -> [AddChoice] {
    HardwareDraft.addOrder.map { t in
      AddChoice(type: t, title: t == "es7" ? "ES-7 (into an ES-6)" : t == "generic" ? HardwareText.ownJacks : HardwareDraft.displayNames[t] ?? t,
                why: addBlocker(t, device: device))
    }
  }

  private func hostsEs5(_ id: String) -> Bool { modules.contains { $0.host == id && $0.type == "es5" } }

  /// The first module on `device` that can take an added `type` (an ES-5's host, an ESX's ES-5, an ES-7's ES-6), in the
  /// setup's order.
  private func addHost(_ type: String, device: String) -> DraftModule? {
    switch type {
    case "es5": return modules.first { ["es8", "es3", "es9"].contains($0.type) && $0.device == device && !hostsEs5($0.id) }
    case "esx8gt", "esx8cv": return modules.first { $0.type == "es5" && deviceOf($0.id) == device && freeHeader(es5: $0.id) != nil }
    case "es7": return modules.first { $0.type == "es6" && $0.device == device && $0.es7 != true }
    default: return nil
    }
  }

  /// Why `type` cannot be added on `device` now, in one sentence for the entry's help; nil when it can.
  func addBlocker(_ type: String, device: String) -> String? {
    guard let d = devices.first(where: { $0.id == device }) else { return "Add the interface first." }
    let name = deviceName(device)
    let label = HardwareDraft.displayNames[type] ?? type
    let otherUsb = ["es8", "es9", "ntx8cv"].filter { $0 != type }.first { HardwareDraft.names($0, d.name) }
    let noAdat = HardwareDraft.names("es9", d.name) ? "\(name)'s optical ports are S/PDIF, not ADAT." : "\(name) has no ADAT port."
    switch type {
    case "es8":
      let usbHere = modules.contains { $0.type == "es8" && $0.device == device && $0.link != "adat" }
      if (d.name.isEmpty || HardwareDraft.namesEs8(d.name)) && !usbHere { return nil }   // likely its USB ES-8
      if ownAdat(device) || !freeEs8Ports(device: device, out: true, in: true).isEmpty { return nil }
      if usbHere { return "The ES-8's ADAT out or input is taken: a standalone ES-8 on it needs both." }
      return noAdat
    case "es9", "ntx8cv":
      if otherUsb != nil { return "An \(label) is a USB audio device of its own: choose it with \(HardwareTitle.change)." }
      return modules.contains { $0.type == type && $0.device == device } ? "\(name) already has its \(label)." : nil
    case "es3":
      if ownAdat(device) || !freeEs8Ports(device: device, out: true, in: false).isEmpty { return nil }
      if let used = modules.first(where: { $0.device == device && $0.adatPort != nil && $0.type != "es6" }) {
        return "The ES-8's ADAT out carries eight channels, and \(used.label) uses them."
      }
      return HardwareDraft.names("es8", d.name) ? "Add the ES-8 first: an ES-3 sits on its ADAT out." : noAdat
    case "es5":
      if addHost("es5", device: device) != nil { return nil }
      return modules.contains { ["es8", "es3", "es9"].contains($0.type) && $0.device == device }
        ? "Every ES-8, ES-3 and ES-9 here already has an ES-5."
        : "An ES-5 connects to the header of an ES-8, ES-3 or ES-9: add one of those first."
    case "es6":
      if freeEs6Hosts(device: device).isEmpty {
        return modules.contains { ["es8", "es3"].contains($0.type) && $0.device == device } ? "Every ES-8 and ES-3 here already has an ES-6."
          : "An ES-6 connects to the header of an ES-8 or ES-3 on this interface: add one of those first."
      }
      if ownAdat(device) || !freeEs8Ports(device: device, out: false, in: true).isEmpty { return nil }
      let used = modules.first { $0.device == device && $0.adatPort != nil && $0.type != "es3" }
      return "Its lightpipe needs an ADAT input: the ES-8's already takes \(used?.label ?? "another module")."
    case "es7":
      if addHost("es7", device: device) != nil { return nil }
      return modules.contains { $0.type == "es6" && $0.device == device } ? "Every ES-6 here already has an ES-7."
        : "An ES-7 plugs into an ES-6: add the ES-6 first."
    case "esx8gt", "esx8cv":
      if addHost(type, device: device) != nil { return nil }
      return modules.contains { $0.type == "es5" && deviceOf($0.id) == device } ? "Every ES-5 header is taken."
        : "An \(label) plugs into a header of an ES-5: add the ES-5 first."
    case "generic":
      return HardwareDraft.isKnownDevice(d.name) ? "\(name)'s jacks are its module's: add the module instead." : nil
    default:
      return "RackBridge does not know this module."
    }
  }

  /// Adds `type` on `device` with the most likely wiring and returns the module whose Edit form opens: an ES-8 by USB on
  /// a record named after it that has none yet, else standalone on the interface's own ADAT port, else (a record that is
  /// an ES-8) on that ES-8's ADAT port; an ES-3, ES-6 as `addBase` records them; an ES-5 or ESX on `addHost`'s first
  /// host; an ES-7 in the first ES-6 without one (its form opens; its six inputs keep their channels). Nil (nothing added)
  /// for an entry that is disabled and for the generic interface, whose own form adds it.
  @discardableResult
  mutating func add(_ type: String, device: String) -> String? {
    guard addBlocker(type, device: device) == nil else { return nil }
    switch type {
    case "es5", "esx8gt", "esx8cv":
      guard let h = addHost(type, device: device) else { return nil }
      return addExpander(type, host: h.id)
    case "es7":
      guard let e = addHost("es7", device: device) else { return nil }
      setEs7(e.id, true)
      return e.id
    case "es8":
      let name = devices.first { $0.id == device }?.name ?? ""
      let usbHere = modules.contains { $0.type == "es8" && $0.device == device && $0.link != "adat" }
      if (name.isEmpty || HardwareDraft.namesEs8(name)) && !usbHere { return addBase("es8", device: device, link: "usb") }
      if ownAdat(device) { return addBase("es8", device: device, link: "adat") }
      guard let p = freeEs8Ports(device: device, out: true, in: true).first else { return nil }
      let id = addBase("es8", device: device, link: "adat")
      setAdatPort(id, "port:\(p.id)")
      return id
    case "es9", "es3", "es6", "ntx8cv":
      return addBase(type, device: device)
    default:
      return nil
    }
  }
}

// MARK: - Phase H, Task 5 (optional): banks an interface names ADAT

extension HardwareDraft {
  /// A channel name that labels an ADAT channel of a port: a prefix that says ADAT ("ADAT", "ADAT B", "ADAT Out") and the
  /// channel's number at its end ("ADAT 3" → ("adat", 3)); nil for any other name (many drivers give "Out 9").
  static func adatLabel(_ name: String) -> (prefix: String, number: Int)? {
    let digits = String(name.reversed().prefix { $0.isNumber }.reversed())
    guard !digits.isEmpty, let n = Int(digits) else { return nil }
    let prefix = String(name.dropLast(digits.count)).trimmingCharacters(in: .whitespaces).lowercased()
    return prefix.contains("adat") ? (prefix, n) : nil
  }

  /// The banks interface record `device` names as one ADAT port's (outputs or inputs), as its connected device reports
  /// them; none when it is not connected. Review round 2: a bank is eight consecutive channels with one prefix and the
  /// numbers 1–8 (or 9–16, …) in order, so four channels left of one port and four of the next never make one.
  func namedAdatBanks(device: String, inputs: Bool, detected: [DetectedDevice]) -> [[Int]] {
    guard let d = devices.first(where: { $0.id == device }), let found = HardwareDraft.resolve(d, in: detected) else { return [] }
    let labels = (inputs ? found.inputNames : found.outputNames).map(HardwareDraft.adatLabel)
    var banks: [[Int]] = []
    var c = 0
    while c + 8 <= labels.count {
      if let first = labels[c], (first.number - 1) % 8 == 0,
         (0..<8).allSatisfy({ k in labels[c + k].map { $0.prefix == first.prefix && $0.number == first.number + k } ?? false }) {
        banks.append(Array((c + 1)...(c + 8)))
        c += 8
      } else {
        c += 1
      }
    }
    return banks
  }

  /// A module on its interface's own ADAT port (an ES-3, an ES-6, a standalone ES-8 with no `adatPort`) takes the first
  /// bank the interface names ADAT whose channels are all free, each jack at its position, when every side it has finds
  /// one; otherwise nothing changes. True when it moved.
  @discardableResult
  mutating func useNamedAdatChannels(_ id: String, detected: [DetectedDevice]) -> Bool {
    guard let i = modules.firstIndex(where: { $0.id == id }), let device = modules[i].device, modules[i].adatPort == nil else { return false }
    let m = modules[i]
    guard m.type == "es3" || m.type == "es6" || (m.type == "es8" && m.link == "adat") else { return false }
    func bank(_ inputs: Bool) -> [Int]? {
      let used = usedChannels(device: device, inputs: inputs, except: id)
      return namedAdatBanks(device: device, inputs: inputs, detected: detected).first { !$0.contains(where: used.contains) }
    }
    let nOut = m.outs?.count ?? 0, nIn = m.ins?.count ?? 0
    guard nOut + nIn > 0, let outs = nOut > 0 ? bank(false) : [], let ins = nIn > 0 ? bank(true) : [] else { return false }
    let newOuts = Array(outs.prefix(nOut)), newIns = Array(ins.prefix(nIn))
    if newOuts == (m.outs ?? []) && newIns == (m.ins ?? []) { return false }
    modules[i].outs = newOuts
    modules[i].ins = newIns
    return true
  }

  /// Every jack of module `id` (on its interface's own ADAT port) sits on a channel its interface names ADAT.
  func onNamedAdatChannels(_ id: String, detected: [DetectedDevice]) -> Bool {
    guard let m = modules.first(where: { $0.id == id }), let device = m.device, m.adatPort == nil else { return false }
    let outs = m.outs ?? [], ins = m.ins ?? []
    guard !outs.isEmpty || !ins.isEmpty else { return false }
    return Set(outs).isSubset(of: namedAdatBanks(device: device, inputs: false, detected: detected).joined())
      && Set(ins).isSubset(of: namedAdatBanks(device: device, inputs: true, detected: detected).joined())
  }

  /// The Add a module entry's action: `add`, then a module it created (not an ES-6 an ES-7 is fitted on) takes the banks
  /// its interface names ADAT.
  @discardableResult
  mutating func addFromMenu(_ type: String, device: String, detected: [DetectedDevice]) -> String? {
    let before = Set(modules.map(\.id))
    guard let id = add(type, device: device) else { return nil }
    if !before.contains(id) { useNamedAdatChannels(id, detected: detected) }
    return id
  }

  /// Connected to's action: `connect`, then, only when the connection changed, the module takes the named banks. Addition
  /// A: a refused change (nothing changed) returns `connect`'s reason.
  @discardableResult
  mutating func connectFromMenu(_ id: String, to choice: String, detected: [DetectedDevice]) -> String? {
    let before = connection(id)
    if let why = connect(id, to: choice, detected: detected) { return why }
    if connection(id) != before { useNamedAdatChannels(id, detected: detected) }
    return nil
  }

  /// Lightpipe to's action: `setLightpipe`, then, only when it changed, the ES-6 takes the named bank.
  mutating func setLightpipeFromMenu(_ id: String, _ choice: String, detected: [DetectedDevice]) {
    let before = lightpipe(id)
    setLightpipe(id, choice)
    if lightpipe(id) != before { useNamedAdatChannels(id, detected: detected) }
  }
}
