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
    /// T18-1: the studio changed under a started draft (another instance applied one, or a recovery): Apply waits until
    /// the user keeps the edits over it (`rebase`) or takes it (Revert).
    case moved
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
  /// Gate F #7: the studio JSON the typed draft could not take (a refused config.json's key of the wrong type), as
  /// written, with why; the page shows it instead of passing the empty draft off as the file's studio. Nil otherwise.
  struct Unreadable: Equatable {
    var text: String
    var why: String
  }
  private(set) var unreadable: Unreadable? = nil
  /// The per-device trims and buffer sizes the user edited, over the config's (nil: none edited); a buffer edited to the
  /// device's own size is `.some(nil)`. T18-4: a device whose record is replaced loses its edits and the config's values.
  private(set) var trims: [String: Double]? = nil
  private(set) var buffers: [String: Int?]? = nil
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
  /// Addition A: a Connected to choice the editor refused (`HardwareDraft.connectRefusal`: nothing changed), with the
  /// reason the module's form shows under Connected to until the next edit.
  struct RefusedConnection: Equatable {
    var module: String
    var text: String
  }
  var refusedConnection: RefusedConnection? = nil
  /// Hardware page 0.2.1: the Advanced disclosure (the rare field: Live's output channel; instance-and-rack phase D moved
  /// the timing trims and buffers to Audio and timing, Phase G a module's channels and pair to its Edit form and Remove
  /// interface to the interface's row) is open. View state only: closed by default, never sent or saved, and a snapshot leaves it as it is. It opens by
  /// itself once when the page appears (and after Revert or a completed Apply) if one of its fields is custom
  /// (`Custom.advanced`); the user's own open or close stands until the page is left.
  var advancedOpen = false {
    didSet { advancedSettled = true }
  }
  /// Review of 0.2.1, finding 1: the timing trim's text as typed and not applied yet, for one interface identity (its
  /// id and UID). It lives here, not in the field, so every reset of the page cancels it (Revert, a completed Apply,
  /// another editor's studio taken, the recovery draft), a replaced record cancels it, and a commit counts only for the
  /// identity it was typed for.
  struct TrimEntry: Equatable {
    var device: String
    var uid: String
    var name: String
    var text: String
    /// Confirmation round 4: the committed trim the text was typed over; the entry is an edit only when its value
    /// differs from this, whatever later snapshots commit.
    var baseline: Double
  }
  var trimEntry: TrimEntry? = nil
  /// Owner's review: the Advanced row a "custom" mark asked to bring into view (`AdvancedTarget`); the view scrolls to it
  /// once Advanced has opened, then clears it.
  var scrollTarget: String? = nil

  /// The id of Advanced's row a "custom" mark can take the user to: Live's output channel (an interface's "custom: timing
  /// trim, buffer" mark opens Audio and timing at that interface instead, `AudioFocus.interface`; Phase G: a module's
  /// "custom: channels, pair" opens its Edit form, `showModule`).
  enum AdvancedTarget {
    static let live = "advanced.live"
  }

  /// A "custom" mark was pressed: Advanced opens (the user's choice) and that field is brought into view.
  mutating func showInAdvanced(_ target: String) {
    advancedOpen = true
    scrollTarget = target
  }

  /// Phase G: a module's "custom" mark was pressed: its Edit form opens, where its channels and pair are.
  mutating func showModule(_ id: String) {
    editing = id
    removing = nil
  }

  /// Phase G: interface records (by id) whose modules the user kept after Change… chose an interface that cannot hold them
  /// (`misfit`), for the record chosen then: another Change… on that record forgets it (`edit`; review round 1: A → B, keep,
  /// → C, → B asks again), and so does every reset of the page. View state.
  private(set) var keptModules: Set<String> = []

  /// Phase G: the one sentence under interface `device`'s row when Change… chose a device that cannot hold its modules as
  /// mapped (`HardwareDraft.misfit`), until the user keeps them (`keepModules`) or starts the interface empty; nil for
  /// the record the applied setup has (the plug-in's check speaks for it) and once kept.
  func misfit(_ device: String, detected: [DetectedDevice]) -> String? {
    guard replaced(device), !keptModules.contains(device) else { return nil }
    return draft.misfit(device: device, detected: detected)
  }

  /// "Keep the modules": today's behaviour (the draft stays as it is; the Rack bar names the check's error).
  mutating func keepModules(_ device: String) {
    guard draft.devices.contains(where: { $0.id == device }) else { return }
    keptModules.insert(device)
  }

  /// "Start this interface empty" and Remove interface: the instances that would lose a port ("Bass (pitch 1)"), for
  /// the confirmation that lists them.
  func emptyLosses(_ device: String, _ s: Snapshot) -> [String] {
    var d = draft
    d.emptyDevice(device)
    return d.losses(ports: s.studio.ports)
  }

  /// Phase G: a module added (the Add menu, an Add row's suggestion): `f` adds it and returns its id; its Edit form opens
  /// at once, showing what it assumed (host, pair, channels) to change. Nothing added (nil): the page stays as it was.
  mutating func add(_ f: (inout HardwareDraft) -> String?) {
    let before = self   // nothing added: not an edit either (a clean page stays clean and follows another editor's Apply)
    var id: String?
    edit { id = f(&$0) }
    guard let id else {
      self = before
      return
    }
    editing = id
    removing = nil
  }

  /// Phase G: the plug-in's check error, beside the fields of the module it names (`HardwareDraft.mentions`); nil while
  /// the draft is valid, checking, or the error is about another module.
  func fieldError(_ m: DraftModule, _ s: Snapshot) -> String? {
    guard case .error(let e) = state(s), HardwareDraft.mentions(e, label: m.label) else { return nil }
    return StatusText.plain(e)
  }

  /// Review in Live: the info texts open inline, under their title (a popover covered the row it explained). The open
  /// ones by key (a section's title; "<field>.<device id>" for a field of Advanced). View state only.
  var helpOpen: Set<String> = []

  static func helpKey(_ field: String, device: String) -> String { "\(field).\(device)" }

  /// The info button: opens its text, or closes it.
  mutating func toggleHelp(_ key: String) {
    if helpOpen.contains(key) { helpOpen.remove(key) } else { helpOpen.insert(key) }
  }

  /// Escape: every open info text closes; true when one was open (the key is then the editor's, not Live's).
  @discardableResult
  mutating func closeAllHelp() -> Bool {
    guard !helpOpen.isEmpty else { return false }
    helpOpen = []
    return true
  }

  /// Review in Live: the row Advanced's flash marks after a mark's jump (view state), with the activation it belongs
  /// to (review: a second press on the same row gets its own token, so the first flash's timer cannot end it).
  struct Highlight: Equatable {
    var id: String
    var token: Int
  }
  private(set) var highlight: Highlight? = nil
  private var highlightTokens = 0
  var highlighted: String? { highlight?.id }

  /// The view takes the request once (it scrolls once); the row it names is highlighted until `endHighlight` with this
  /// activation's token.
  mutating func takeScrollTarget() -> Highlight? {
    guard let t = scrollTarget else { return nil }
    scrollTarget = nil
    return flash(t)
  }

  /// Instance and Rack, phase D: a jump that comes with a place (`SetupFocus`, `AudioFocus`) rather than a mark's
  /// request: row `id` is highlighted until `endHighlight` with this activation's token, as after a mark's jump. The
  /// view scrolls to it itself (on Edit setup and on Audio and timing alike: one jump at a time per editor).
  mutating func flash(_ id: String) -> Highlight {
    highlightTokens += 1
    let h = Highlight(id: id, token: highlightTokens)
    highlight = h
    return h
  }

  /// The flash of activation `token` ends; a later activation's flash stays.
  mutating func endHighlight(_ token: Int) {
    if highlight?.token == token { highlight = nil }
  }

  /// No flash (Reduce Motion).
  mutating func clearHighlight() { highlight = nil }

  /// Whether Advanced's state was decided (by itself or by the user) since the page appeared.
  private(set) var advancedSettled = false
  /// The page is on screen (`appeared` / `left`).
  private(set) var visible = false

  /// The IO buffer sizes the page offers (Task 15b: 16-4096 frames); nil = the device's own.
  static let bufferChoices: [Int?] = [nil, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096]

  /// A snapshot arrived (`busy`: a restarting command is in flight, its answer not here yet). True when a check is due
  /// (a recovery draft opened).
  mutating func follow(_ s: Snapshot, busy: Bool) -> Bool {
    if applyPending && !busy {
      applyPending = false
      if s.commandError == nil {   // applied: the studio is the snapshot's now
        reset(s)
        decideAdvanced(s)
      }
      return false
    }
    // Review round 1 of phase E: a recovery asked for and refused by the plug-in ("draftFromMigrated: the studio is not
    // refused": another editor repaired the setup first), or a setup no longer refused, ends the wait; otherwise it
    // would hide `moved` for good.
    if awaitingRecovery, s.studio.refused == nil || s.commandError?.hasPrefix("draftFromMigrated:") == true {
      awaitingRecovery = false
    }
    if awaitingRecovery, let r = s.studio.recovery {
      awaitingRecovery = false
      base = s.studio.json
      draft = HardwareDraft.decode(r.studio)
      unreadable = nil
      recoveredTrims = r.outputTrims
      trims = nil
      buffers = nil
      trimEntry = nil
      started = true
      return true
    }
    if !holdsEdit(s) && s.studio.json != base { reset(s) }
    // An unchanged entry follows: once the committed trim moved away from the value it was typed over, it is dropped
    // (the field shows the new value). A changed or still unparsed entry stays.
    if let e = trimEntry, let p = pendingTrim(), p.ms == e.baseline, (committedTrims(s)[e.device] ?? 0) != e.baseline { trimEntry = nil }
    if visible && !advancedSettled { decideAdvanced(s) }   // the page appeared before any snapshot: the first decides
    return false
  }

  /// The page appeared (`s`: the snapshot it has, nil before the first): Advanced opens if a field is custom, unless its
  /// state was decided since the page last appeared.
  mutating func appeared(_ s: Snapshot?) {
    visible = true
    if let s, !advancedSettled { decideAdvanced(s) }
  }

  /// The page left the screen: the user's open or close of Advanced no longer stands.
  mutating func left() {
    visible = false
    advancedSettled = false
  }

  /// Advanced opens if any field is custom, closes otherwise (on screen; off screen the next appearance decides).
  private mutating func decideAdvanced(_ s: Snapshot) {
    if visible { advancedOpen = custom(s).advanced } else { advancedSettled = false }
  }

  /// T18-1: the studio is no longer the one the started draft began from (and no Apply of ours is awaiting its answer).
  func moved(_ s: Snapshot) -> Bool { holdsEdit(s) && !applyPending && !awaitingRecovery && s.studio.json != base }

  /// Confirmation round 3: the page holds an edit: the draft, a trim or a buffer edited (or a recovery opened), or a
  /// valid typed trim that differs from the committed one. One predicate for `follow` (no snapshot replaces it), `moved`
  /// (Continue with my changes), `changed` and so the Apply gate.
  func holdsEdit(_ s: Snapshot) -> Bool { started || pendingChanges(s) }

  /// A valid typed trim for its interface that differs from the value it was typed over (confirmation round 4: not from
  /// what a later snapshot commits).
  private func pendingChanges(_ s: Snapshot) -> Bool {
    guard let p = pendingTrim(), let e = trimEntry else { return false }
    return p.ms != e.baseline
  }

  /// T18-1, "Continue with my changes": the draft now edits the studio the snapshot has; its check is due again.
  mutating func rebase(_ s: Snapshot) -> EditorCommand {
    base = s.studio.json
    return nextCheck()
  }

  /// Drops the draft: the studio as the snapshot has it (Advanced decided again).
  mutating func revert(_ s: Snapshot) {
    reset(s)
    decideAdvanced(s)
  }

  private mutating func reset(_ s: Snapshot) {
    base = s.studio.json
    let read = HardwareDraft.read(base)
    draft = read.draft ?? HardwareDraft()
    unreadable = read.why.map { Unreadable(text: base, why: $0) }
    trims = nil
    buffers = nil
    recoveredTrims = nil
    started = false
    editing = nil
    removing = nil
    genericForm = nil
    trimEntry = nil
    keptModules = []
    refusedConnection = nil
  }

  /// One edit of the draft; a check is due afterwards. T18-4: a device whose record the edit replaced (same id, another
  /// UID or name: Replace, the ES-8 moved) drops the trim and buffer size edited for the old one.
  mutating func edit(_ f: (inout HardwareDraft) -> Void) {
    let before = draft.devices
    f(&draft)
    for d in draft.devices {
      guard let old = before.first(where: { $0.id == d.id }), old.uid != d.uid || old.name != d.name else { continue }
      trims?[d.id] = nil
      buffers?[d.id] = nil
      if trimEntry?.device == d.id { trimEntry = nil }   // the text was typed for the record replaced (UID or name)
      keptModules.remove(d.id)   // Phase G: "Keep the modules" was for the record chosen before
    }
    if let e = trimEntry, !matches(e) { trimEntry = nil }
    refusedConnection = nil   // Addition A: the reason was for the draft before this edit
    started = true
  }

  /// T18-4: device `id`'s record in the draft is not the one the studio has under that id (replaced by another device):
  /// the config's trim and buffer size, measured and set for that one, do not apply to it.
  func replaced(_ id: String) -> Bool {
    guard let d = draft.devices.first(where: { $0.id == id }),
          let was = HardwareDraft.decode(base).devices.first(where: { $0.id == id }) else { return false }
    return was.uid != d.uid || was.name != d.name
  }

  /// The config's map as it stands for the draft: its devices', a replaced device's left out, the edits over it.
  private func effective<V>(_ config: [String: V], _ edits: [String: V?]?) -> [String: V] {
    let ids = Set(draft.devices.map(\.id))
    var out = config.filter { ids.contains($0.key) && !replaced($0.key) }
    for (k, v) in edits ?? [:] where ids.contains(k) { out[k] = v }
    return out
  }

  mutating func edit(trim device: String, ms: Double) {
    var t = trims ?? [:]
    t[device] = TrimMs.deviceClamped(ms)   // 0.2.1: 0.01 ms steps (the process-wide trim keeps 0.1)
    trims = t
    if trimEntry?.device == device { trimEntry = nil }   // a step supersedes the text typed for that interface
    started = true
  }

  /// The timing trim field's text: the text typed for this interface, else its trim ("-0.45 ms").
  func trimText(_ device: String, _ s: Snapshot) -> String {
    if let e = trimEntry, e.device == device, matches(e) { return e.text }
    return StatusText.deviceTrim(deviceTrim(device, s))
  }

  /// Text typed into interface `device`'s timing trim field (for its current identity).
  mutating func typeTrim(_ device: String, _ text: String, _ s: Snapshot) {
    guard let d = draft.devices.first(where: { $0.id == device }) else { return }
    // The baseline is the committed trim at the first keystroke; later keystrokes for the same interface keep it.
    let kept = trimEntry.flatMap { $0.device == device && matches($0) ? $0.baseline : nil }
    trimEntry = TrimEntry(device: device, uid: d.uid, name: d.name, text: text, baseline: kept ?? (committedTrims(s)[device] ?? 0))
  }

  /// ↑ / ↓ in the field: from the typed value when it parses (for this interface), else from the committed trim.
  mutating func stepTrim(_ device: String, by n: Int, _ s: Snapshot) {
    let from = deviceTrim(device, s)
    trimEntry = nil
    edit(trim: device, ms: TrimMs.deviceClamped(from + Double(n) * TrimMs.deviceStep))
  }

  /// Return, or the field losing the keyboard: the typed text becomes the trim when it is a number and the interface is
  /// still the one it was typed for; it is dropped either way. True when a trim was set.
  @discardableResult
  mutating func commitTrim(_ s: Snapshot) -> Bool {
    guard let e = trimEntry else { return false }
    trimEntry = nil
    guard matches(e), let v = NumericFormat.deviceTrim.parse(e.text) else { return false }
    // Confirmation round 3: an unchanged value (a missing entry is 0) sets nothing and leaves no entry behind.
    guard TrimMs.deviceClamped(v) != (committedTrims(s)[e.device] ?? 0) else { return false }
    edit(trim: e.device, ms: v)
    return true
  }

  /// Escape: the typed text is dropped.
  mutating func cancelTrim() { trimEntry = nil }

  /// Apply commits a pending timing trim text first (an invalid one is dropped, as Return drops it).
  mutating func commitBeforeApply(_ s: Snapshot) { commitTrim(s) }

  mutating func edit(buffer device: String, frames: Int?) {
    var b = buffers ?? [:]
    b[device] = .some(frames)
    buffers = b
    started = true
  }

  /// The trim the page shows for a device: the edited one, else the config's (0 when none, or replaced).
  func deviceTrim(_ device: String, _ s: Snapshot) -> Double { effectiveTrims(s)[device] ?? 0 }

  /// The buffer size the page shows for a device: the edited one, else the config's (nil: the device's own).
  func bufferFrames(_ device: String, _ s: Snapshot) -> Int? { effectiveBuffers(s)[device] }

  /// The committed trims: the config's with the edits over it.
  private func committedTrims(_ s: Snapshot) -> [String: Double] { effective(s.config.deviceTrimMs, trims.map { $0.mapValues { Optional($0) } }) }
  /// Confirmation review (b): the trims as the page judges them: the committed ones, with a valid typed value for the
  /// matching interface over them (parsed and clamped) as the prospective trim.
  private func effectiveTrims(_ s: Snapshot) -> [String: Double] {
    var t = committedTrims(s)
    if let p = pendingTrim() { t[p.device] = p.ms }
    return t
  }

  /// The typed text's value, when it parses and the interface is still the one it was typed for.
  private func pendingTrim() -> (device: String, ms: Double)? {
    guard let e = trimEntry, matches(e), let v = NumericFormat.deviceTrim.parse(e.text) else { return nil }
    return (e.device, TrimMs.deviceClamped(v))
  }

  /// The entry's interface is still in the draft with the identity (id, UID and name) it was typed for.
  private func matches(_ e: TrimEntry) -> Bool {
    draft.devices.contains { $0.id == e.device && $0.uid == e.uid && $0.name == e.name }
  }
  private func effectiveBuffers(_ s: Snapshot) -> [String: Int] { effective(s.config.deviceBufferFrames, buffers) }

  /// The maps differ from the config's for the draft's devices (an edit, or a replaced device).
  func trimsMoved(_ s: Snapshot) -> Bool {
    // Confirmation round 3: numerically, a missing entry as 0 (a typed or stepped 0 where none is set is no change).
    let eff = effectiveTrims(s), cfg = s.config.deviceTrimMs
    return draft.devices.contains { (eff[$0.id] ?? 0) != (cfg[$0.id] ?? 0) }
  }
  func buffersMoved(_ s: Snapshot) -> Bool {
    let ids = Set(draft.devices.map(\.id))
    return effectiveBuffers(s) != s.config.deviceBufferFrames.filter { ids.contains($0.key) }
  }

  /// The check for the draft as it is now (the view sends it after its debounce).
  mutating func nextCheck() -> EditorCommand {
    serial += 1
    let json = draft.json()
    checked = json
    return .checkStudio(serial: serial, studio: json)
  }

  /// Asks for the refused studio's recovery draft; it opens when the snapshot carries it. Nothing (nil) unless `s`, the
  /// snapshot the button was drawn from, still shows the setup refused (review round 1 of phase E: a stale press after
  /// another editor's repair).
  mutating func askRecovery(_ s: Snapshot) -> EditorCommand? {
    guard s.studio.refused != nil else { return nil }
    awaitingRecovery = true
    return .draftFromMigrated
  }

  /// The draft differs from the studio it started from (its devices, modules, Live's device), or carries edited trims,
  /// buffer sizes or recovered output trims.
  func changed(_ s: Snapshot) -> Bool {
    guard holdsEdit(s) else { return false }   // a typed trim counts before it is committed
    return draft.json() != HardwareDraft.decode(base).json() || trimsMoved(s) || buffersMoved(s) || recoveredTrims != nil ||
      s.studio.refused != nil
  }

  func state(_ s: Snapshot) -> CheckState {
    if moved(s) { return .moved }
    guard changed(s) else { return .unchanged }
    if let e = draft.wiringError() { return .error(e) }   // review h4: a wiring no device can have; Apply waits
    guard serial > 0, checked == draft.json(), let c = s.studio.check, c.serial == serial else { return .pending }
    return c.error.isEmpty ? .valid : .error(c.error)
  }

  /// Apply is enabled only here: something changed and the plug-in's latest check of this very draft is valid.
  func canApply(_ s: Snapshot) -> Bool { state(s) == .valid }

  /// Apply's command: the draft; the per-device maps when the page changed them (an edit, or a replaced device: T18-4),
  /// whole (setStudio replaces a map it is sent) for the draft's devices; the recovered output trims of outputs the draft
  /// still has (T18-2: a removed module's would refuse the whole Apply); the confirmation once the page has listed the
  /// instances that lose ports.
  func applyCommand(_ s: Snapshot) -> EditorCommand {
    let outputs = draft.trimmableOutputs()
    return .setStudio(studio: draft.json(), deviceTrimMs: trimsMoved(s) ? effectiveTrims(s) : nil,
                      deviceBufferFrames: buffersMoved(s) ? effectiveBuffers(s) : nil,
                      outputTrims: recoveredTrims?.filter { outputs.contains($0.key) },
                      confirm: !draft.losses(ports: s.studio.ports).isEmpty)
  }

  /// Apply went out: the answering snapshot decides (no error: the new studio; setStudio's refusal: the draft stays).
  mutating func applied() { applyPending = true }

  /// The detected devices as the draft's helpers take them.
  static func detected(_ s: Snapshot) -> [DetectedDevice] {
    s.devices.map { DetectedDevice(uid: $0.uid, name: $0.name, outputs: $0.outputs, inputs: $0.inputs, outputNames: $0.outputNames,
                                   inputNames: $0.inputNames) }
  }

  /// An interface row's status while it is not connected, with what to do (Hardware page 0.2.1; was "offline: not
  /// connected").
  static let notConnected = "not connected: plug it in, or choose another with \(HardwareTitle.change)"

  /// A device row's status: "running · 48 kHz · 128", `notConnected`, the error, "stopped"; a device the applied studio
  /// does not have yet, as the detected devices find it.
  static func statusLine(_ d: DraftDevice, _ s: Snapshot) -> String {
    guard let st = s.studio.devices.first(where: { $0.id == d.id && $0.uid == d.uid && $0.name == d.name }) else {
      return HardwareDraft.resolve(d, in: detected(s)) == nil ? notConnected : "connected · not applied yet"
    }
    switch st.status {
    case "running": return "running · \(StatusText.sampleRate(s.bridge.sampleRate)) · \(s.bridge.bufferFrames)"
    case "offline": return notConnected
    case "error": return st.error.isEmpty ? "error" : StatusText.plain(st.error, refused: s.studio.refused)
    default: return st.status
    }
  }

  /// T18-3: the bridge's notices under the device they concern: "deviceBufferFrames.<id> …" under device <id>, any other
  /// (a drift-corrected sub-device) under the running device.
  static func notices(_ d: DraftDevice, _ s: Snapshot) -> [String] {
    let running = s.studio.devices.first { $0.id == d.id && $0.uid == d.uid && $0.name == d.name }?.status == "running"
    return s.bridge.deviceNotices.filter { n in
      if n.hasPrefix("deviceBufferFrames.") { return n.hasPrefix("deviceBufferFrames.\(d.id) ") }
      return running
    }
  }

  /// v9.12: the bridge's start error under an offline device ("'ES-8' is not connected", "device 'ES-8' not found").
  static func startError(_ d: DraftDevice, _ s: Snapshot) -> String? {
    guard statusLine(d, s) == notConnected, !s.bridge.error.isEmpty else { return nil }
    return StatusText.plain(s.bridge.error, refused: s.studio.refused)
  }

  /// The generic form's volts field: a number 1-20 given, else nil (not given: the check says so). T18-6: finite only
  /// ("nan", "inf" and "1e400" parse; JSONEncoder cannot write them and the draft's JSON would read "{}").
  static func volts(_ text: String) -> Double? {
    guard let v = Double(text.trimmingCharacters(in: .whitespaces).replacingOccurrences(of: ",", with: ".")),
          v.isFinite, (1...20).contains(v) else { return nil }
    return v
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

// MARK: - Hardware page 0.2.1: "ordinary or custom"

extension HardwarePage {
  /// The fields that are not their ordinary value: a trim ≠ 0, a buffer ≠ Own (per interface record, as the page shows
  /// them: the config's, the edits and the reset after Change… combined); Live's channel ≠ 1 (for a named interface; the
  /// empty record's is not written); a module's channels ≠ the draft's own default for it (`HardwareDraft.customChannels`);
  /// an ES-5's pair ≠ 4. A generic interface's volts, counts and channels are never custom (no default; its form).
  struct Custom: Equatable {
    var trims: Set<String> = []
    var buffers: Set<String> = []
    var liveChannel = false
    var channels: Set<String> = []
    var pairs: Set<String> = []

    var any: Bool { !trims.isEmpty || !buffers.isEmpty || liveChannel || !channels.isEmpty || !pairs.isEmpty }
    /// Phase D: a field Advanced holds is custom: Advanced opens by itself. Phase G: that is Live's channel only (a
    /// module's channels and an ES-5's pair are in its Edit form, whose mark opens it; a trim or a buffer is on Audio and
    /// timing, whose mark opens that page).
    var advanced: Bool { liveChannel }
    /// Owner's review: the custom fields by name, for the mark ("custom: timing trim, buffer").
    func deviceFields(_ id: String) -> [String] {
      (trims.contains(id) ? ["timing trim"] : []) + (buffers.contains(id) ? ["buffer"] : [])
    }
    func moduleFields(_ id: String) -> [String] {
      (channels.contains(id) ? ["channels"] : []) + (pairs.contains(id) ? ["pair"] : [])
    }
    var liveFields: [String] { liveChannel ? ["Live's output channel"] : [] }
    /// The mark's text: "custom: timing trim, buffer".
    static func label(_ fields: [String]) -> String { "custom: " + fields.joined(separator: ", ") }
    /// The mark's accessibility label (it is a button that opens Advanced at those fields).
    static func accessibility(_ fields: [String]) -> String { "Show \(fields.joined(separator: ", ")) in Advanced" }
    /// Phase D: an interface's mark opens Audio and timing at its timing trim and buffer.
    static func audioAccessibility(_ fields: [String]) -> String { "Show \(fields.joined(separator: ", ")) in Audio and timing" }
    /// Phase G: a module's mark opens its Edit form.
    static func editAccessibility(_ fields: [String], module: String) -> String { "Edit \(module): \(fields.joined(separator: ", "))" }
    /// An interface record's row carries the mark.
    func device(_ id: String) -> Bool { trims.contains(id) || buffers.contains(id) }
    /// A module's row carries the mark.
    func module(_ id: String) -> Bool { channels.contains(id) || pairs.contains(id) }
  }

  func custom(_ s: Snapshot) -> Custom {
    var c = Custom()
    for d in draft.devices {
      if deviceTrim(d.id, s) != 0 { c.trims.insert(d.id) }
      if bufferFrames(d.id, s) != nil { c.buffers.insert(d.id) }
    }
    let live = draft.liveDevice
    c.liveChannel = !(live.uid.isEmpty && live.name.isEmpty) && live.channel != 1
    c.channels = draft.customChannels()
    c.pairs = Set(draft.modules.filter { $0.type == "es5" && $0.pair != nil && $0.pair != 4 }.map(\.id))
    return c
  }
}
