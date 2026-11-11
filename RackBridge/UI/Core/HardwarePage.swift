import Foundation

/// M7 Task 18 (design §11.1, Decisions 39, 40): the Hardware page's state against the snapshots. The draft starts from
/// `studio.json` and follows it until the user edits; every edit asks for a `checkStudio` (the view debounces it, 150 ms)
/// whose answer, `studio.check`, counts only for the serial of the latest draft; Apply (`setStudio`) only for a changed
/// draft whose latest check is valid; Revert drops the draft. The plug-in is the authority on every rule (studioError):
/// the page never applies or saves anything the plug-in has not accepted, and a refused config.json is shown as read and
/// replaced only by an explicit, valid Apply. Pure (UI/Core): `RackBridgeState` owns one and sends its commands.
struct HardwarePage: Equatable {
  enum CheckState: Equatable {
    /// The draft is the studio as it is (nothing to apply).
    case unchanged
    /// Waiting for the plug-in's answer to the latest draft.
    case pending
    case valid
    case error(String)
  }

  /// The generic interface's form (design §4.5): adding one on `device`, or editing module `module`.
  struct GenericForm: Equatable {
    var device: String
    var module: String? = nil
    var label = "Interface"
    var outs = 2
    var ins = 0
    var outFirst: Int? = nil
    var inFirst: Int? = nil
    var outVolts = ""
    var inVolts = ""
    var inDc = false
    /// For a device not in the draft yet ("add an interface here"): its record.
    var newDevice: DraftDevice? = nil
  }

  /// The studio JSON the draft started from (`studio.json`), and the draft.
  private(set) var base = ""
  private(set) var draft = HardwareDraft()
  /// The per-device trims and buffer sizes as edited (nil: the config's, not sent).
  private(set) var trims: [String: Double]? = nil
  private(set) var buffers: [String: Int]? = nil
  /// The refused studio's recovery: its output trims, sent with Apply (`HardwareDraft.recoveredTrims` in the plan).
  private(set) var recoveredTrims: [String: OutputTrim]? = nil
  /// The user edited (or recovery opened) a draft: snapshots no longer replace it.
  private(set) var started = false
  /// The last check's serial and the draft it checked.
  private(set) var serial = 0
  private(set) var checked: String? = nil
  private(set) var awaitingRecovery = false
  private(set) var applyPending = false
  /// View state, kept across snapshots: the module whose fields are open, the removal awaiting its confirmation, the
  /// generic form.
  var editing: String? = nil
  var removing: String? = nil
  var genericForm: GenericForm? = nil

  /// The IO buffer sizes the page offers (Task 15b: 16-4096 frames); nil = the device's own.
  static let bufferChoices: [Int?] = [nil, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096]

  /// A snapshot arrived (`busy`: a restarting command is in flight, its answer not here yet). True when a check is due
  /// (a recovery draft opened).
  mutating func follow(_ s: Snapshot, busy: Bool) -> Bool {
    if applyPending && !busy {
      applyPending = false
      if s.commandError == nil { reset(s) }   // applied: the studio is the snapshot's now
      return false
    }
    if awaitingRecovery, let r = s.studio.recovery {
      awaitingRecovery = false
      base = s.studio.json
      draft = HardwareDraft.decode(r.studio)
      recoveredTrims = r.outputTrims
      trims = nil
      buffers = nil
      started = true
      return true
    }
    if !started && s.studio.json != base { reset(s) }
    return false
  }

  /// Drops the draft: the studio as the snapshot has it.
  mutating func revert(_ s: Snapshot) { reset(s) }

  private mutating func reset(_ s: Snapshot) {
    base = s.studio.json
    draft = HardwareDraft.decode(base)
    trims = nil
    buffers = nil
    recoveredTrims = nil
    started = false
    editing = nil
    removing = nil
    genericForm = nil
  }

  /// One edit of the draft; a check is due afterwards.
  mutating func edit(_ f: (inout HardwareDraft) -> Void) {
    f(&draft)
    started = true
  }

  mutating func edit(trim device: String, ms: Double) {
    var t = trims ?? [:]
    t[device] = TrimMs.clamped(ms)
    trims = t
    started = true
  }

  mutating func edit(buffer device: String, frames: Int?) {
    var b = buffers ?? [:]
    b[device] = frames
    buffers = b
    started = true
  }

  /// The trim the page shows for a device: the edited one, else the config's (0 when none).
  func deviceTrim(_ device: String, _ s: Snapshot) -> Double { (trims ?? s.config.deviceTrimMs)[device] ?? 0 }

  func bufferFrames(_ device: String, _ s: Snapshot) -> Int? {
    guard let b = buffers else { return s.config.deviceBufferFrames[device] }
    return b[device]
  }

  /// The check for the draft as it is now (the view sends it after its debounce).
  mutating func nextCheck() -> EditorCommand {
    serial += 1
    let json = draft.json()
    checked = json
    return .checkStudio(serial: serial, studio: json)
  }

  /// Asks for the refused studio's recovery draft; it opens when the snapshot carries it.
  mutating func askRecovery() -> EditorCommand {
    awaitingRecovery = true
    return .draftFromMigrated
  }

  /// The draft differs from the studio it started from (its devices, modules, Live's device), or carries edited trims,
  /// buffer sizes or recovered output trims.
  func changed(_ s: Snapshot) -> Bool {
    guard started else { return false }
    let ids = Set(draft.devices.map(\.id))
    let trimsMoved = trims.map { t in t.filter { ids.contains($0.key) } != s.config.deviceTrimMs.filter { ids.contains($0.key) } } ?? false
    let buffersMoved = buffers.map { b in b.filter { ids.contains($0.key) } != s.config.deviceBufferFrames.filter { ids.contains($0.key) } } ?? false
    return draft.json() != HardwareDraft.decode(base).json() || trimsMoved || buffersMoved || recoveredTrims != nil ||
      s.studio.refused != nil
  }

  func state(_ s: Snapshot) -> CheckState {
    guard changed(s) else { return .unchanged }
    guard serial > 0, checked == draft.json(), let c = s.studio.check, c.serial == serial else { return .pending }
    return c.error.isEmpty ? .valid : .error(c.error)
  }

  /// Apply is enabled only here: something changed and the plug-in's latest check of this very draft is valid.
  func canApply(_ s: Snapshot) -> Bool { state(s) == .valid }

  /// Apply's command: the draft, the trims and buffer sizes the page edited (of the draft's devices), the recovered
  /// output trims, and the confirmation once the page has listed the instances that lose ports.
  func applyCommand(_ s: Snapshot) -> EditorCommand {
    let ids = Set(draft.devices.map(\.id))
    return .setStudio(studio: draft.json(), deviceTrimMs: trims?.filter { ids.contains($0.key) },
                      deviceBufferFrames: buffers?.filter { ids.contains($0.key) }, outputTrims: recoveredTrims,
                      confirm: !draft.losses(ports: s.studio.ports).isEmpty)
  }

  /// Apply went out: the answering snapshot decides (no error: the new studio; setStudio's refusal: the draft stays).
  mutating func applied() { applyPending = true }

  /// The detected devices as the draft's helpers take them.
  static func detected(_ s: Snapshot) -> [DetectedDevice] {
    s.devices.map { DetectedDevice(uid: $0.uid, name: $0.name, outputs: $0.outputs, inputs: $0.inputs) }
  }

  /// A device row's status: "running · 48 kHz · 128", "offline: not connected", the error, "stopped"; a device the
  /// applied studio does not have yet, as the detected devices find it.
  static func statusLine(_ d: DraftDevice, _ s: Snapshot) -> String {
    guard let st = s.studio.devices.first(where: { $0.id == d.id && $0.uid == d.uid && $0.name == d.name }) else {
      return HardwareDraft.resolve(d, in: detected(s)) == nil ? "offline: not connected" : "connected · not applied yet"
    }
    switch st.status {
    case "running": return "running · \(StatusText.sampleRate(s.bridge.sampleRate)) · \(s.bridge.bufferFrames)"
    case "offline": return "offline: not connected"
    case "error": return st.error.isEmpty ? "error" : st.error
    default: return st.status
    }
  }

  /// v9.12: the bridge's start error under an offline device ("'ES-8' is not connected", "device 'ES-8' not found").
  static func startError(_ d: DraftDevice, _ s: Snapshot) -> String? {
    guard statusLine(d, s).hasPrefix("offline"), !s.bridge.error.isEmpty else { return nil }
    return s.bridge.error
  }

  /// The generic form's volts field: a number 1-20 given, else nil (not given: the check says so).
  static func volts(_ text: String) -> Double? {
    Double(text.trimmingCharacters(in: .whitespaces).replacingOccurrences(of: ",", with: "."))
  }

  /// Opens the generic form on `device` (a new one: `newDevice`), or on module `module` with its fields.
  mutating func openGeneric(device: String, newDevice: DraftDevice? = nil, module: String? = nil) {
    var f = GenericForm(device: device, newDevice: newDevice)
    if let id = module, let m = draft.modules.first(where: { $0.id == id }) {
      f.module = id
      f.label = m.label
      f.outs = m.outs?.count ?? 0
      f.ins = m.ins?.count ?? 0
      f.outFirst = m.outs?.first
      f.inFirst = m.ins?.first
      f.outVolts = m.outVolts.map { String(format: "%g", $0) } ?? ""
      f.inVolts = m.inVolts.map { String(format: "%g", $0) } ?? ""
      f.inDc = m.inDc ?? false
    } else {
      f.label = draft.defaultLabel("generic")
    }
    genericForm = f
  }

  /// The form's Add (or Done): the interface added (its device first, when new) or edited; false when nothing changed
  /// (generic-9 taken, or a label the engine refuses).
  @discardableResult
  mutating func commitGeneric() -> Bool {
    guard let f = genericForm, HardwareDraft.labelError(f.label) == nil else { return false }
    var d = draft
    var device = f.device
    if let n = f.newDevice {
      guard let id = d.addDevice(uid: n.uid, name: n.name) else { return false }
      device = id
    }
    let id: String
    if let m = f.module {
      id = m
    } else {
      guard let added = d.addGeneric(device: device, outs: f.outs, ins: f.ins, outVolts: nil, inVolts: nil) else { return false }
      id = added
    }
    d.setGeneric(id, outs: f.outs, ins: f.ins, outFirst: f.outFirst, inFirst: f.inFirst, outVolts: HardwarePage.volts(f.outVolts),
                 inVolts: HardwarePage.volts(f.inVolts), inDc: f.inDc)
    d.setLabel(id, f.label)
    draft = d
    started = true
    genericForm = nil
    return true
  }
}
