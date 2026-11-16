import Foundation

/// The editor's logic as a value: the last snapshot, the drafts, and the busy state of a command that restarts the
/// audio device. `RackBridgeState` (UI/, main thread) owns one, calls a method per event with the current time and
/// carries out the `Effect`s it returns, in order, after storing the new value (an effect may re-enter: a sent
/// command's answering snapshot arrives inside the send).
///
/// Busy: `SendArbitraryMsgFromUI` calls the plug-in's `OnMessage` synchronously, a restarting command blocks the
/// plug-in's main thread (and this editor) for up to about 600 ms, and the snapshot that answers it is pushed inside
/// that call. So `send` raises `busy` and asks for a tick `sendDelay` later (the busy panel is drawn meanwhile); the
/// tick sends the command. Snapshots inside that window are the periodic ones and leave `busy` alone; the first
/// payload after the send is the answer and clears it. Should none come, the tick `busyTimeout` after the send
/// clears it and asks for a snapshot.
struct EditorCore: Equatable {
  /// Between raising the busy state and sending the command.
  static let sendDelay: TimeInterval = 0.05
  /// After the send, how long the editor waits for an answering snapshot.
  static let busyTimeout: TimeInterval = 3

  struct Busy: Equatable {
    let serial: Int
    let command: EditorCommand
    let raisedAt: Date
    /// When the command went out; nil during the `sendDelay` window.
    var sentAt: Date?
    var text: String { command.busyText }
  }

  enum Effect: Equatable {
    /// Send this command to the plug-in now (`kMsgTagCommand`).
    case send(EditorCommand)
    /// Call `tick(serial:now:)` with `serial` after `after` seconds.
    case schedule(serial: Int, after: TimeInterval)
    /// Ask the plug-in for a snapshot (`kMsgTagRequestSnapshot`).
    case requestSnapshot
    /// Write this to the log (a snapshot that could not be read; once per distinct error).
    case log(String)
  }

  /// The last snapshot that decoded; nil until the first one arrives.
  private(set) var snapshot: Snapshot?
  /// Why the last payload could not be read; nil after a good one. While set, the editor takes no input (the
  /// snapshot shown is stale).
  private(set) var decodeError: String?
  private(set) var busy: Busy?
  /// The label being typed, not yet sent; nil while the field shows the snapshot's label.
  var labelDraft: String?
  /// The trim being dialled in, not yet applied (each apply restarts the audio device); nil = the config's value.
  var trimDraft: Double? {
    didSet { if let t = trimDraft { trimDraft = TrimMs.clamped(t) } }
  }
  /// When the calibration panel's listen state turned silent, while it stays silent; nil otherwise. The panel says
  /// "No signal on …" after a second of it (design §8), not at the first silent 200 ms window.
  private(set) var silentSince: Date?
  /// The input `silentSince` was measured on; a listen on another input starts the second again.
  private var silentInput: ListenInput?
  /// `startCalibration` went out for this panel and no snapshot shows the sweep (or the panel gone) yet. The plug-in
  /// refuses `setListenInput` on a held panel with an accepted sweep; a refused Start would leave this set, so it
  /// lapses after `startPendingWindow`.
  private(set) var startPending = false
  private var startSentAt: Date?
  static let startPendingWindow: TimeInterval = 2
  private var lastSerial = 0
  /// M6 (design §6): the generators' positions with the time each snapshot brought them; the shape panels move on from
  /// there between snapshots.
  private(set) var motion = ModulatorMotion()
  /// M6 (design §10.2; round 3): the editor's own undo of modulator and route edits (Live's Undo sees host parameters
  /// only): the modulation state before each edit (`EditHistory`).
  private(set) var history = EditHistory()
  /// The instance, role and state-load count the history belongs to; a snapshot with another clears it.
  private var historyScope: HistoryScope?
  /// After an undo or a redo: the state it asked for, the editor's view of the state until the snapshot that acknowledges
  /// its serial arrives (`Snapshot.restoreSerial`: that snapshot's state is what the plug-in applied, routes left out or
  /// renumbered included; Codex plan round 3 #1), so a second ⌘Z right after the first captures the right state.
  /// `restoreWindow` is the fallback when no acknowledgement comes (a dropped message).
  private(set) var restoring: Restoring?
  static let restoreWindow: TimeInterval = 2
  /// The last restore serial sent; the next is past it and past the plug-in's (a reopened editor never reuses one).
  private var restoreSerial = 0
  /// The knob gesture (one drag, press to release) the edits being sent belong to, nil between drags: one gesture's
  /// edits of one field are one undo step (Codex plan round 1 #8).
  private(set) var gesture: Int?
  private var gestures = 0
  /// Where the editor is (instance-and-rack §4.1): changed only by `go`, `setRole` and `settle`. Each editor opens on
  /// the role page (a new `EditorCore` per editor session).
  private(set) var place: Place = .role
  /// The calibration page's request while the place is `.calibrate(voice:)` (instance-and-rack §4.1), nil on every other
  /// place: set by `go`, followed by `settle`, cleared by `leave`.
  private(set) var calibrationRequest: CalibrationRequest?
  /// The port of a test level this editor armed since the last readable snapshot (nil once one arrived): leaving the
  /// place releases it even when no snapshot shows it yet. The release is the one cleanup kept behind a guard:
  /// RackBridge.mm's testLevel with null volts always marks the ports dirty (a ports pass), so it is not a free no-op.
  private var testArmSent: String?

  struct HistoryScope: Equatable {
    let instanceId: Int
    let role: String
    let stateLoads: Int
  }

  struct Restoring: Equatable {
    let state: ModulationState
    let serial: Int
    let at: Date
    /// Fix E (review 17-18 #8): the history before the undo or redo moved it, and as it left it: a restore the plug-in
    /// refused puts the step back (when nothing moved the history since).
    var historyBefore = EditHistory()
    var historyAfter = EditHistory()
  }

  init() {}

  /// The header and the pages take input: a current snapshot is shown and no restart runs.
  var editable: Bool { snapshot != nil && decodeError == nil && busy == nil }

  /// The trim the stepper shows: the draft, else the config's.
  var trimShown: Double { trimDraft ?? snapshot?.config.trimMs ?? 0 }

  // MARK: - From the plug-in

  /// A `kMsgTagSnapshot` payload, arrived at `now` (the silence timer and the Start window).
  mutating func receive(_ data: Data, now: Date = Date()) -> [Effect] {
    var effects: [Effect] = []
    let roleBefore = snapshot?.instance.role
    do {
      let s = try Snapshot.decode(data)
      if s != snapshot { snapshot = s }
      PortTable.knownPorts = s.studio.ports   // schema 7: the labels displayName shows
      decodeError = nil
      motion.observe(s.mod, now: now)
      followHistory(s, now: now)
      if s.calibration.phase == .listen, let l = s.calibration.listen, l.state == "silent" {
        let input = ListenInput(uid: l.uid, channel: l.channel)
        if silentSince == nil || silentInput != input { silentSince = now }
        silentInput = input
      } else {
        silentSince = nil
        silentInput = nil
      }
      if startPending {
        // The sweep shows (scout, fine, an end) or the panel went: the window closed. Still listening: a refused
        // Start (or one the calibrator has not begun) until the window lapses.
        if s.calibration.voice == nil || s.calibration.phase != .listen { startPending = false }
        else if let sent = startSentAt, now.timeIntervalSince(sent) > Self.startPendingWindow { startPending = false }
      }
      testArmSent = nil
      effects += settle(roleBefore: roleBefore)
    } catch {
      let text = (error as? SnapshotError)?.description ?? "the snapshot could not be read: \(error)"
      if text != decodeError { effects.append(.log("RackBridge editor: \(text)")) }
      decodeError = text
    }
    // After the send, any payload is the answer (an unreadable one too: the plug-in is no longer blocked).
    if busy?.sentAt != nil { busy = nil }
    return effects
  }

  /// A scheduled tick (`Effect.schedule`). A tick for an earlier busy state does nothing; one that fires early
  /// asks again for the rest.
  mutating func tick(serial: Int, now: Date) -> [Effect] {
    guard var b = busy, b.serial == serial else { return [] }
    if let sent = b.sentAt {
      let due = sent.addingTimeInterval(Self.busyTimeout)
      if now < due { return [.schedule(serial: serial, after: due.timeIntervalSince(now))] }
      busy = nil
      return [.requestSnapshot]
    }
    let due = b.raisedAt.addingTimeInterval(Self.sendDelay)
    if now < due { return [.schedule(serial: serial, after: due.timeIntervalSince(now))] }
    b.sentAt = now
    busy = b
    return [.send(b.command), .schedule(serial: serial, after: Self.busyTimeout)]
  }

  // MARK: - From the user

  /// Sends `command`; refused (nothing happens) while busy. A command that restarts the audio raises the busy
  /// state and goes out on the next tick; a label still being typed is committed first (the busy state disables
  /// the field, and the commit its focus loss triggers would be refused), then the place's cleanups (`depart`:
  /// instance-and-rack §4.1). They go out now, while `busy.sentAt` is nil, never from `tick` beside the command: a
  /// cleanup's answering snapshot after `sentAt` is set would clear busy before the restart's answer (and
  /// `HardwarePage.follow` would take an Apply as done).
  mutating func send(_ command: EditorCommand, now: Date, restartsAudio: Bool? = nil) -> [Effect] {
    guard busy == nil else { return [] }
    guard restartsAudio ?? command.restartsAudio else { return [.send(command)] }
    var effects = takeLabelDraft()
    effects += depart(from: place)
    lastSerial += 1
    busy = Busy(serial: lastSerial, command: command, raisedAt: now, sentAt: nil)
    effects.append(.schedule(serial: lastSerial, after: Self.sendDelay))
    return effects
  }

  /// Return or focus loss in the label field: sends the typed label when it changes something. Unchanged text
  /// sends nothing; empty text hands the label back to the track name (sends `setLabel ""`) unless it follows
  /// already. While busy the draft is kept for the next commit.
  mutating func commitLabel() -> [Effect] {
    guard busy == nil else { return [] }
    return takeLabelDraft()
  }

  /// Every signal id `setPort` takes (`Signal`): the Clock role's three, the Voice role's pitch and gate per voice
  /// plus velocity and mod, the CV role's eight slots. Not `test` (the test level has its own command).
  static let knownSignals: Set<String> = Set(
    [Signal.clock, Signal.run, Signal.reset, Signal.velocity, Signal.mod]
      + (1...VoiceSettings.maxVoices).flatMap { [Signal.pitch($0), Signal.gate($0), Signal.aux($0)] }
      + (1...CvSettings.slotCount).map { Signal.cv($0) })

  /// Picks `port` for `signal` (a `Signal` id); nothing when it is already chosen, the signal is not one the
  /// plug-in knows, or no snapshot arrived yet.
  mutating func setPort(_ signal: String, _ port: String?, now: Date) -> [Effect] {
    // `port(for:)` is nil both for "none chosen" and for an unknown id: the known set tells them apart.
    guard let s = snapshot, Self.knownSignals.contains(signal), s.instance.port(for: signal) != port else { return [] }
    return send(.setPort(signal, port), now: now)
  }

  /// Switches the instance's role (`Choices.roles`); nothing for the active role, an unknown id or while busy. An
  /// instance place other than the role page is left first (its cleanups, then the role page: instance-and-rack §4.1;
  /// the plug-in invalidates a calibration on a role change but leaves its panel, which would block the input trim). A
  /// rack place stays: the rack does not depend on the role.
  mutating func setRole(_ role: String, now: Date) -> [Effect] {
    guard busy == nil, let s = snapshot, Choices.roles.contains(where: { $0.id == role }), s.instance.role != role
    else { return [] }
    let cleanups = place.isRack ? [] : leave(to: .role)
    return cleanups + send(.setRole(role), now: now)
  }

  /// Sends the keys that differ from the snapshot's voice settings; nothing when none do or `voices` is out of 1...4.
  mutating func setVoice(mode: String?, legato: Bool?, voices: Int?, velocityRange: String?, modSource: String?,
                         now: Date) -> [Effect] {
    guard let s = snapshot else { return [] }
    if let v = voices, !(1...VoiceSettings.maxVoices).contains(v) { return [] }
    let v = s.instance.voice
    let cmd = EditorCommand.setVoice(mode: mode != v.mode ? mode : nil,
                                     legato: legato != v.legato ? legato : nil,
                                     voices: voices != v.voices ? voices : nil,
                                     velocityRange: velocityRange != v.velocityRange ? velocityRange : nil,
                                     modSource: modSource != v.modSource ? modSource : nil)
    if case .setVoice(nil, nil, nil, nil, nil) = cmd { return [] }
    return send(cmd, now: now)
  }

  /// Picks voice `voice`'s (1...4) calibration table ("" = Linear); nothing when it already holds `name`. The
  /// plug-in refuses an invalid name and stores a valid one the library does not list.
  mutating func setTable(voice: Int, name: String, now: Date) -> [Effect] {
    guard let s = snapshot, (1...VoiceSettings.maxVoices).contains(voice), s.instance.voice.slots[voice - 1].table != name else { return [] }
    return send(.setTable(voice: voice, name: name), now: now)
  }

  /// Sends the range and slew of CV slot `slot` (1...8) that differ from the snapshot's (a non-finite slew is 0);
  /// nothing when neither does.
  mutating func setCvSlot(slot: Int, range: String?, slewMs: Double?, now: Date) -> [Effect] {
    guard let s = snapshot, (1...CvSettings.slotCount).contains(slot) else { return [] }
    let c = s.instance.cv.slots[slot - 1]
    let r = range != c.range ? range : nil
    let m = slewMs.map(CvSlew.clamped)
    let sl = m != CvSlew.clamped(c.slewMs) ? m : nil
    if r == nil && sl == nil { return [] }
    return send(.setCvSlot(slot: slot, range: r, slewMs: sl), now: now)
  }

  /// Arms (or re-aims) the test level on `port`, or turns it off (volts nil: whatever is armed); nothing when the
  /// snapshot already shows that. A level is clamped to the port's ±voltsFs as the plug-in does (`TestVolts.clamped`:
  /// so a request beyond it compares with the level the plug-in holds); a non-finite one sends nothing (the plug-in
  /// refuses it), nor does arming an output the instance's device lacks (a gate, an input, a name the studio does not
  /// know: the plug-in refuses it). The release is cleanup, so it goes out while busy too (instance-and-rack §4.1:
  /// RackBridge.mm's testLevel with null volts disarms without resolving a port, safe during a restart); arming is
  /// refused then.
  mutating func setTestLevel(port: String, volts: Double?, now: Date) -> [Effect] {
    guard let s = snapshot else { return [] }
    guard let v = volts else {
      guard let armed = s.test else { return [] }
      return [.send(.testLevel(port: armed.port, volts: nil))]
    }
    guard let p = s.studio.ports.first(where: { $0.name == port && $0.kind != StudioPort.input && $0.kind != StudioPort.gate }),
          let c = TestVolts.clamped(v, voltsFs: p.voltsFs) else { return [] }
    if let t = s.test, t.port == port, t.volts == c { return [] }
    let effects = send(.testLevel(port: port, volts: c), now: now)
    if !effects.isEmpty { testArmSent = port }
    return effects
  }

  /// A restarting command; nothing when the config already holds these values, or for a port that is not a level or
  /// Cv12 output of the studio (the plug-in refuses it: design §10).
  mutating func applyOutputTrim(port: String, scale: Double, offset: Double, now: Date) -> [Effect] {
    guard let s = snapshot, scale.isFinite, offset.isFinite,
          s.studio.ports.contains(where: { $0.name == port && ($0.kind == "level" || $0.kind == "cv12") }) else { return [] }
    let sc = min(max(scale, OutputTrimFit.minScale), OutputTrimFit.maxScale)
    let of = min(max(offset, -OutputTrimFit.maxOffset), OutputTrimFit.maxOffset)
    if s.config.outputTrim(port) == OutputTrim(scale: sc, offset: of) { return [] }
    return send(.setOutputTrim(port: port, scale: sc, offset: of), now: now)
  }

  /// Applies the trim draft; nothing when there is none or it equals the config's trim (the draft is dropped),
  /// and nothing while busy (the draft is kept).
  mutating func applyTrim(now: Date) -> [Effect] {
    guard let t = trimDraft, busy == nil else { return [] }
    trimDraft = nil
    let v = TrimMs.clamped(t)
    if let s = snapshot, TrimMs.clamped(s.config.trimMs) == v { return [] }
    return send(.setTrimMs(v), now: now)
  }

  // MARK: - Calibration (M3)

  /// Opens the panel for `voice`; nothing without a snapshot, when `VoiceCalibration.button` is disabled (the
  /// plug-in's `openRefusal`: not a Voice, voice not active, bridge stopped, no claimed pitch port, any voice
  /// sweeping, another instance holding the run), or when the panel is already open for that voice (and not
  /// aborted: an aborted panel opens again).
  mutating func openCalibration(voice: Int, now: Date) -> [Effect] {
    guard let s = snapshot, VoiceCalibration.button(s, voice: voice).enabled else { return [] }
    if s.calibration.voice == voice, s.calibration.phase != .aborted { return [] }
    startPending = false
    return send(.openCalibration(voice: voice), now: now)
  }

  /// Listens on `input`; nothing while the panel is closed, the prompt is up, a sweep runs or a result waits, a
  /// sweep was accepted and has not begun (`startPending`), the input is not one the panel lists (`listenRefusal`;
  /// an aborted panel lists them again at the plug-in, so it is not checked), when an aborted panel fails
  /// `VoiceCalibration.button` (TakeCalibration applies openRefusal there) or shows no reason yet (the calibrator's
  /// own abort, before the plug-in's hop), or when the panel already listens
  /// there without an error. An aborted panel listens again (the plug-in takes the hold and the mute again).
  mutating func setListenInput(_ input: ListenInput, now: Date) -> [Effect] {
    guard let s = snapshot, let voice = s.calibration.voice, !s.calibration.asking, !startPending,
          [.idle, .listen, .aborted].contains(s.calibration.phase),
          !input.uid.isEmpty, (1...CalibrationSettings.maxChannel).contains(input.channel) else { return [] }
    if s.calibration.phase == .aborted {
      // TakeCalibration applies openRefusal; a calibrator's abort not yet reported (no reason) is refused too.
      guard s.calibration.error != nil, VoiceCalibration.button(s, voice: voice).enabled else { return [] }
    } else {
      guard let d = s.calibration.inputs.first(where: { $0.uid == input.uid }), input.channel <= d.channels.count
      else { return [] }
    }
    if s.calibration.phase == .listen, s.calibration.error == nil, let l = s.calibration.listen,
       l.uid == input.uid, l.channel == input.channel { return [] }
    return send(.setListenInput(uid: input.uid, channel: input.channel), now: now)
  }

  /// Starts the sweep; nothing unless the panel listens to a steady (or clipping: design §8) tone, the microphone
  /// prompt is down (the plug-in refuses Start while it asks) and no Start is pending, or the settings have a
  /// problem (`CalibrationSettings.problem`). The name goes out trimmed (`CalibrationSettings.trimmedName`).
  mutating func startCalibration(name: String, a4: Double, lo: Double, hi: Double, now: Date) -> [Effect] {
    let name = CalibrationSettings.trimmedName(name)
    guard let s = snapshot, s.calibration.phase == .listen, !s.calibration.asking, !startPending,
          let state = s.calibration.listen?.state, state == "steady" || state == "clipping",
          CalibrationSettings.problem(name: name, a4: a4, lo: lo, hi: hi, library: s.calibrations) == nil
    else { return [] }
    let effects = send(.startCalibration(name: name, a4: a4, lo: CalibrationSettings.clampedVolts(lo),
                                         hi: CalibrationSettings.clampedVolts(hi)), now: now)
    if !effects.isEmpty {
      startPending = true
      startSentAt = now
    }
    return effects
  }

  /// Ends a sweep; nothing unless one runs (scout or fine).
  mutating func cancelCalibration(now: Date) -> [Effect] {
    guard let s = snapshot, [.scout, .fine].contains(s.calibration.phase) else { return [] }
    return send(.cancelCalibration, now: now)
  }

  /// Saves the result, under `name` when given (after a Save refused with "name in use"); nothing unless one is
  /// shown, or when `name` breaks the library's rules or is listed already (`CalibrationSettings`). The name goes out
  /// trimmed (`CalibrationSettings.trimmedName`).
  mutating func saveCalibration(use: Bool, name: String? = nil, now: Date) -> [Effect] {
    let name = name.map(CalibrationSettings.trimmedName)
    guard let s = snapshot, s.calibration.phase == .result, s.calibration.result != nil else { return [] }
    if let name, !CalibrationSettings.validName(name) || s.calibrations.contains(name) { return [] }
    return send(.saveCalibration(use: use, name: name), now: now)
  }

  /// Closes the panel (Discard, Close, leaving the calibration page); nothing while it is closed. Cleanup, so it goes
  /// out while busy too (`send` refuses everything then): leaving the page during a restart's send delay must still
  /// end the panel. It restarts nothing, and the plug-in runs it before or after the restart, never inside it.
  mutating func closeCalibration(now: Date) -> [Effect] {
    guard let s = snapshot, s.calibration.voice != nil else { return [] }
    startPending = false
    if busy != nil { return [.send(.closeCalibration)] }
    return send(.closeCalibration, now: now)
  }

  /// Shows a library table's curve; nothing when the snapshot already shows that one (or none, for nil).
  mutating func selectCalibration(_ name: String?, now: Date) -> [Effect] {
    guard let s = snapshot, s.calibration.library?.name != name else { return [] }
    return send(.selectCalibration(name), now: now)
  }

  // MARK: - Routes and inputs (M4)

  /// Adds a route; nothing without a snapshot, without a source, destination and index, for a destination the active
  /// role does not offer (`RouteText.destinations`), past the plug-in's counts (8 per Voice or CV, 4 per Mixer output),
  /// or (M5) for a Gate envelope outside a Voice (route_commands.h admit).
  mutating func addRoute(_ f: RouteFields, now: Date) -> [Effect] {
    guard let s = snapshot, s.instanceId != 0, let source = f.source, ModSection.isSource(source, s), let dest = f.dest,
          let index = f.index, RouteText.destinations(s).contains(RouteDestination(dest: dest, index: index)),
          !Self.readsGateOutsideVoice(source, s) else { return [] }
    let routes = RouteText.routes(s)
    if dest == "mixer" {
      if routes.filter({ $0.index == index }).count >= RouteLimits.perMixerOutput { return [] }
    } else if routes.count >= RouteLimits.perInstance {
      return []
    }
    return sendRecorded(.addRoute(f), now: now)
  }

  /// Edits route `id` of the active role: only the fields that differ from the snapshot's (numbers clamped as the
  /// plug-in does, compared at the float precision it keeps them in) are sent; nothing when none do, for an unknown
  /// id, or for a destination the role does not offer. `origin`: the role, slot and state-load count of the row the edit
  /// comes from; nothing when the snapshot no longer shows them (a draft committed after a state load: the same id
  /// may name a loaded route, Codex plan round 1 #3).
  mutating func editRoute(id: Int, _ f: RouteFields, origin: ModulatorOrigin? = nil, now: Date) -> [Effect] {
    guard let s = snapshot, let r = RouteText.routes(s).first(where: { $0.id == id }) else { return [] }
    if let origin, origin != ModulatorOrigin(s) { return [] }
    let same = { (a: Double, b: Double) in Float(a) == Float(b) }
    var c = RouteFields()
    if let v = f.source, v != r.source {
      guard ModSection.isSource(v, s), !Self.readsGateOutsideVoice(v, s) else { return [] }
      c.source = v
    }
    let dest = f.dest ?? r.dest
    let index = f.index ?? r.index
    if dest != r.dest || index != r.index {
      guard RouteText.destinations(s).contains(RouteDestination(dest: dest, index: index)) else { return [] }
      // route_commands.h admit(): four other routes on the target output refuse a Mixer route moved onto it.
      if dest == "mixer", index != r.index || r.dest != "mixer",
         RouteText.routes(s).filter({ $0.id != id && $0.index == index }).count >= RouteLimits.perMixerOutput { return [] }
      if dest != r.dest { c.dest = dest }
      if index != r.index { c.index = index }
    }
    if let v = f.mode, v != r.mode { c.mode = v }
    if let v = f.quantize, v != r.quantize { c.quantize = v }
    if let v = f.on, v != r.on { c.on = v }
    if let v = f.amount.map(RouteUnit.clampedAmount), !same(v, r.amount) { c.amount = v }
    let unit = RouteUnit.of(dest: dest, mode: c.mode ?? r.mode)
    if let v = f.offset.map(unit.clampedOffset), !same(v, r.offset) { c.offset = v }
    if let v = f.slewMs.map(RouteUnit.clampedSlew), !same(v, r.slewMs) { c.slewMs = v }
    if c.isEmpty { return [] }
    return sendRecorded(.editRoute(id: id, c), now: now)
  }

  /// M5 (route_commands.h admit): a route source that is a Gate envelope while the role is not Voice (a hand-edited state).
  private static func readsGateOutsideVoice(_ source: String, _ s: Snapshot) -> Bool {
    guard let e = RouteSourceId.env(source) else { return false }
    return s.instance.role != "voice" && RouteText.modulators(s).env[e - 1].trigger == "gate"
  }

  // MARK: - Modulators (M5)

  /// Edits LFO or Env `index` of the active role: only the kind's fields that differ from the snapshot's (numbers clamped
  /// as the plug-in clamps them, compared at the float precision it keeps; names checked against the plug-in's) are
  /// sent. Nothing without an instance slot, for the Clock role, for an index outside 1...2, for an unknown name or a
  /// non-finite number, for the Gate trigger outside a Voice (route_commands.h setModulator), for an envelope input that
  /// is not a selectable input port of the instance's device (Task 17b, Codex item 89: `inputPort` by name, of
  /// `studio.ports`, available), or when nothing changes.
  /// `origin`: the role and slot of the row the edit comes from; nothing when the snapshot no longer shows them (a
  /// draft committed after a state load changed the role or the slot: it belongs to a generator no longer shown).
  mutating func setModulator(kind: ModulatorKind, index: Int, _ f: ModulatorFields, origin: ModulatorOrigin? = nil,
                             now: Date) -> [Effect] {
    guard let s = snapshot, s.instanceId != 0, ["voice", "cv", "mixer"].contains(s.instance.role),
          (1...ModulatorSettings.count).contains(index) else { return [] }
    if let origin, origin != ModulatorOrigin(s) { return [] }
    let same = { (a: Double, b: Double) in Float(a) == Float(b) }
    func name(_ v: String?, _ current: String, _ list: [Choice]) -> String?? {
      guard let v, v != current else { return .some(nil) }
      return list.contains(where: { $0.id == v }) ? .some(v) : nil   // nil: refused
    }
    func number(_ v: Double?, _ current: Double, _ range: ClosedRange<Double>) -> Double?? {
      guard let v else { return .some(nil) }
      guard let c = ModulatorLimits.clamped(v, range) else { return nil }
      return .some(same(c, current) ? nil : c)
    }
    let mod = RouteText.modulators(s)
    var c = ModulatorFields()
    switch kind {
    case .lfo:
      let l = mod.lfo[index - 1]
      guard let shape = name(f.shape, l.shape, ModulatorChoices.shapes),
            let rateMode = name(f.rateMode, l.rateMode, ModulatorChoices.rateModes),
            let division = name(f.division, l.division, ModulatorChoices.divisions),
            let divisionKind = name(f.divisionKind, l.divisionKind, ModulatorChoices.divisionKinds),
            let polarity = name(f.polarity, l.polarity, ModulatorChoices.polarities),
            let rateHz = number(f.rateHz, l.rateHz, ModulatorLimits.rateHz),
            let phase = number(f.phase, l.phase, ModulatorLimits.phase),
            let width = number(f.width, l.width, ModulatorLimits.width) else { return [] }
      (c.shape, c.rateMode, c.division, c.divisionKind, c.polarity) = (shape, rateMode, division, divisionKind, polarity)
      (c.rateHz, c.phase, c.width) = (rateHz, phase, width)
      if let v = f.resetOnTransport, v != l.resetOnTransport { c.resetOnTransport = v }
      if let v = f.resetOnNote, v != l.resetOnNote { c.resetOnNote = v }
    case .env:
      let e = mod.env[index - 1]
      guard let trigger = name(f.trigger, e.trigger, ModulatorChoices.triggers),
            let division = name(f.division, e.division, ModulatorChoices.divisions),
            let divisionKind = name(f.divisionKind, e.divisionKind, ModulatorChoices.divisionKinds),
            let attackMs = number(f.attackMs, e.attackMs, ModulatorLimits.envMs),
            let decayMs = number(f.decayMs, e.decayMs, ModulatorLimits.envMs),
            let releaseMs = number(f.releaseMs, e.releaseMs, ModulatorLimits.envMs),
            let sustain = number(f.sustain, e.sustain, ModulatorLimits.sustain),
            let curve = number(f.curve, e.curve, ModulatorLimits.curve),
            let thresholdV = number(f.thresholdV, e.thresholdV, ModulatorLimits.thresholdV) else { return [] }
      if trigger == "gate", s.instance.role != "voice" { return [] }
      if let v = f.inputPort, !ModSection.inputSources(s).contains(where: { $0.id == v && $0.selectable }) { return [] }
      (c.trigger, c.division, c.divisionKind) = (trigger, division, divisionKind)
      (c.attackMs, c.decayMs, c.releaseMs, c.sustain, c.curve, c.thresholdV) = (attackMs, decayMs, releaseMs, sustain, curve, thresholdV)
      if let v = f.inputPort, v != e.inputName { c.inputPort = v }
      if let v = f.resetOnTransport, v != e.resetOnTransport { c.resetOnTransport = v }
    }
    if c.isEmpty { return [] }
    return sendRecorded(.setModulator(kind: kind, index: index, c), now: now)
  }

  /// M6 (design §10.1): an envelope's Trigger button (`index` 1...2). A press goes out for a Gate envelope in a Voice or an
  /// Input envelope of a Voice, CV or Mixer instance (the plug-in refuses the rest), and not while busy. A release always
  /// goes out, busy or not, whatever the trigger is now (cleanup, as closeCalibration: a button must never stay held; the
  /// plug-in never refuses a release).
  mutating func triggerEnvelope(index: Int, on: Bool, now: Date) -> [Effect] {
    guard (1...ModulatorSettings.count).contains(index) else { return [] }
    guard on else { return [.send(.triggerEnvelope(index: index, on: false))] }
    guard let s = snapshot, s.instanceId != 0, ["voice", "cv", "mixer"].contains(s.instance.role) else { return [] }
    let trigger = RouteText.modulators(s).env[index - 1].trigger
    guard trigger == "input" || (trigger == "gate" && s.instance.role == "voice") else { return [] }
    return send(.triggerEnvelope(index: index, on: true), now: now)
  }

  /// Removes route `id` of the active role; nothing for an unknown id.
  mutating func removeRoute(id: Int, now: Date) -> [Effect] {
    guard let s = snapshot, RouteText.routes(s).contains(where: { $0.id == id }) else { return [] }
    return sendRecorded(.removeRoute(id: id), now: now)
  }

  /// Task 17b: Mixer slot `slot` (1...8) takes `port`, or empties (nil); nothing when the slot already holds it (or is
  /// empty), for a slot outside 1...8, or for a port "Add output" does not offer (`MixerModel.addChoices`: the instance
  /// device's free level outputs; a reserved one, out 7 carrying the ES-5's data, is not among them).
  mutating func setMixerOutput(slot: Int, port: String?, now: Date) -> [Effect] {
    guard let s = snapshot, (1...MixerModel.maxSlots).contains(slot), s.instance.mixer.port(slot) != port else { return [] }
    if let p = port, !MixerModel.addChoices(s).contains(where: { $0.id == p }) { return [] }
    return send(.setMixerOutput(slot: slot, port: port), now: now)
  }

  /// "Add output": `port` into the first empty slot; nothing when all eight hold a port (a ninth is refused) or the port
  /// is not offered.
  mutating func addMixerOutput(port: String, now: Date) -> [Effect] {
    guard let s = snapshot, let slot = MixerModel.nextSlot(s) else { return [] }
    return setMixerOutput(slot: slot, port: port, now: now)
  }

  /// The inputs switch (Audio and timing, a jack's page); nothing when it already reads `on`.
  mutating func setInputsAllowed(_ on: Bool, now: Date) -> [Effect] {
    guard let s = snapshot, s.inputs.allowed != on else { return [] }
    return send(.setInputs(on), now: now)
  }

  /// Retry or Turn on (`InputsModel.retry`, `.turnOn`), by the buttons' own rule (`InputsModel.requestEligible`):
  /// nothing while the switch is off (the plug-in refuses), while the prompt is up, or when the inputs are read.
  mutating func requestInputs(now: Date) -> [Effect] {
    guard let s = snapshot, InputsModel.requestEligible(s) else { return [] }
    // A failed start's Retry restarts the audio once (Bridge::retryInputs, main thread): busy, like `.restart`.
    return send(.requestInputs, now: now, restartsAudio: InputsModel.retriesFailedStart(s))
  }

  /// Starts a trim run on `inputPort` against `referencePort` (by name); nothing while `TrimPanelModel.refusal` says why
  /// not, or for an input or reference the panel does not offer.
  mutating func startInputTrim(inputPort: String, referencePort: String, now: Date) -> [Effect] {
    guard let s = snapshot else { return [] }
    let m = TrimPanelModel(s, inputPort: inputPort, referencePort: referencePort)
    guard m.inputs.contains(where: { $0.id == inputPort && $0.selectable }),
          m.references.contains(where: { $0.id == referencePort && $0.selectable }),
          TrimPanelModel.refusal(s, inputPort: inputPort, referencePort: referencePort) == nil else { return [] }
    return send(.startInputTrim(inputPort: inputPort, referencePort: referencePort), now: now)
  }

  /// Cancels a running trim; nothing unless one runs (waiting or measuring).
  mutating func cancelInputTrim(now: Date) -> [Effect] {
    guard let s = snapshot, [.waiting, .measuring].contains(s.trim.phase) else { return [] }
    return send(.cancelInputTrim, now: now)
  }

  /// Ends any trim run and clears its lines (leaving a jack); nothing while none is shown. Cleanup, so it
  /// goes out while busy too, like closeCalibration.
  mutating func closeInputTrim(now: Date) -> [Effect] {
    guard let s = snapshot, s.trim.inputPort != nil else { return [] }
    if busy != nil { return [.send(.closeInputTrim)] }
    return send(.closeInputTrim, now: now)
  }

  // MARK: - Navigation (instance-and-rack §4.1)

  /// A user's navigation (the Rack button, Back, an overview row, a jack's button or In-use line, Previous and Next,
  /// Calibrate… on a voice row, Manage tables…): the cleanups of the place left (`depart`), then the opening command of
  /// the place entered. Nothing while the editor takes no input (busy, no snapshot, an unreadable one), for the place
  /// already shown, for a calibration page of a voice outside 1...4, for a jack the setup does not have, or from a
  /// maintenance place straight into a calibration page (no view offers it, and a close followed at once by an open is
  /// refused by the plug-in while the ports settle: RackBridge.mm AbortCalibration and EndTrim mark them dirty,
  /// TakeCalibration refuses until they are clean). A jack opens nothing: from one jack to the next (Previous, Next) the
  /// jack left is ended as any maintenance place and nothing is armed or started on the one entered (design §2.2). The
  /// calibration page of voice `n` sends `openCalibration(n)` and its request is `.requested`; when the panel is open for
  /// `n` already nothing is sent and the request is `.open`; when `VoiceCalibration.button` declines (the button is
  /// disabled: no pitch port, another instance calibrating …) nothing is sent and the place does not change. The adapter
  /// flushes the typed drafts before calling this.
  mutating func go(_ to: Place, now: Date) -> [Effect] {
    guard canGo(to) else { return [] }
    var effects = leave(to: to)
    if case .calibrate(let n) = to {
      let open = openCalibration(voice: n, now: now)
      calibrationRequest = open.isEmpty ? .open : .requested
      effects += open
    }
    return effects
  }

  /// Whether `go(to)` moves the editor (phase E: a notice's Show is enabled by it). Every refusal `go` documents: the
  /// editor takes no input, `to` is the place shown or not a valid one, a calibration page entered straight from a
  /// maintenance place (a jack, another calibration page), a calibration page whose voice row's button is disabled, a
  /// jack the setup does not have.
  func canGo(_ to: Place) -> Bool {
    guard editable, let s = snapshot, to != place, to.isValid else { return false }
    if place.isMaintenance && to.isCalibration { return false }
    if case .calibrate(let n) = to, !VoiceCalibration.button(s, voice: n).enabled { return false }
    if case .jack(let p) = to, !s.studio.ports.contains(where: { $0.name == p }) { return false }
    return true
  }

  /// Phase E: whether a notice's Show for `to` does something: on the page it points to it scrolls to its row
  /// (`Place.rowInPlace`), elsewhere it goes (`canGo`); never while the editor takes no input. So a Show leading from a
  /// calibration page or a jack straight into a calibration page is disabled, as `go` refuses it (no notice leads to
  /// one: design §4.2).
  func canShow(_ to: Place) -> Bool {
    editable && (place.rowInPlace(for: to) != nil || canGo(to))
  }

  /// The commands that end the instance's maintenance `place` showed (a test level, a calibration panel, an input trim
  /// run). Cleanups: they go out while busy too. Used by every change of place (`go`, `setRole`, `settle`) and before a
  /// restart (`send`). The calibration page and a jack hold them, all three in the order of 0.2.1's `onDisappear`.
  /// `closeCalibration` and `closeInputTrim` go out whatever the snapshot shows (a panel or a run opened by a command
  /// whose snapshot has not come yet is ended too; commands reach the plug-in in order): with nothing open the plug-in
  /// returns at once (AbortCalibration and EndTrim's first lines), so they are idempotent. The release goes out when the
  /// snapshot shows a level or this editor armed one since the last snapshot (`testArmSent`): a release with nothing
  /// armed still makes a ports pass.
  mutating func depart(from place: Place) -> [Effect] {
    guard let s = snapshot, place.isMaintenance else { return [] }
    var effects: [Effect] = []
    if let port = s.test?.port ?? testArmSent { effects.append(.send(.testLevel(port: port, volts: nil))) }
    testArmSent = nil
    startPending = false
    effects.append(.send(.closeCalibration))
    effects.append(.send(.closeInputTrim))
    return effects
  }

  /// `depart` from the current place, then `to` is the place, with no calibration request (`go` sets the new one).
  private mutating func leave(to: Place) -> [Effect] {
    let effects = depart(from: place)
    place = to
    calibrationRequest = nil
    return effects
  }

  /// Each readable snapshot: follows the calibration page's request and moves the place only when it has become
  /// impossible. A forced exit sends the cleanups like any other (from this snapshot) but no flush: the adapter does not
  /// flush here.
  /// - A role changed under the editor (a state load; the user's own change left the place in `setRole`, and an undo
  ///   restores modulators and routes, never the role) takes an instance place other than the role page back to it;
  ///   rack places stay.
  /// - A jack whose port the setup no longer has (another editor applied a setup without it) goes back to the overview.
  /// - On the calibration page of voice `v`: a request still `.requested` becomes `.refused` when the snapshot carries
  ///   the plug-in's `openCalibration` refusal (checked first: a refused re-open leaves an aborted panel showing), else
  ///   `.open` when it shows `v`'s panel. An `.open` page whose snapshot shows no panel, or another voice's, goes back
  ///   to the role page (Save, Discard and Close end the panel; so does a restart's cleanup). A page of a voice that is
  ///   no longer active and has no panel goes back too (an aborted panel of that voice stays until Back, with its
  ///   message: the plug-in keeps it after "voicesChanged").
  private mutating func settle(roleBefore: String?) -> [Effect] {
    guard let s = snapshot else { return [] }
    if let before = roleBefore, before != s.instance.role, !place.isRack, place != .role { return leave(to: .role) }
    if case .jack(let p) = place, !s.studio.ports.contains(where: { $0.name == p }) { return leave(to: .rack) }
    guard case .calibrate(let v) = place else { return [] }
    let shown = s.calibration.voice == v
    switch calibrationRequest {
    case .requested?:
      if let e = s.commandError, e.hasPrefix(CalibrationRequest.refusalPrefix) {
        calibrationRequest = .refused(String(e.dropFirst(CalibrationRequest.refusalPrefix.count)))
      } else if shown {
        calibrationRequest = .open
      }
    case .open?:
      if !shown { return leave(to: .role) }
    case .refused?, nil:
      break
    }
    if !shown, v > s.instance.voice.voices { return leave(to: .role) }
    return []
  }

  // MARK: - Undo (M6)

  /// The modulation state the editor goes by: the one an undo or redo asked for until it is acknowledged, else the
  /// snapshot's.
  var modulationState: ModulationState? { restoring?.state ?? snapshot.map(ModulationState.init) }

  /// The stamp an edit goes out with (Codex plan round 2 #1): the role and state-load count of the snapshot it was made
  /// against.
  var editStamp: EditStamp? { snapshot.map { EditStamp(role: $0.instance.role, stateLoads: $0.stateLoads) } }

  /// ⌘Z: restores the state before the newest edit (`restoreModulation`); nothing while the editor takes no input (busy,
  /// or a snapshot it could not read: fix E, Codex gate 5 #1; the history is kept) or with nothing to undo.
  /// Fix H4: entries that would change nothing are skipped; when only such entries were left the stack is kept drained
  /// (nothing sent), so the next ⌘Z with an empty history is the host's.
  mutating func undo(now: Date) -> [Effect] {
    guard editable, let current = modulationState, history.canUndo else { return [] }
    var h = history
    guard let target = h.undo(current: current) else {
      history = h
      return []
    }
    return restore(target, history: h, now: now)
  }

  /// ⇧⌘Z: restores the state the newest undo replaced (no-op entries skipped and drained, as for undo).
  mutating func redo(now: Date) -> [Effect] {
    guard editable, let current = modulationState, history.canRedo else { return [] }
    var h = history
    guard let target = h.redo(current: current) else {
      history = h
      return []
    }
    return restore(target, history: h, now: now)
  }

  /// Fix E (review 17-18 #5): ⌘Z and ⇧⌘Z are the editor's while its history holds anything, done or undone; only an empty
  /// one hands them to the host (Live's Undo). One key too many beeps instead of changing the set.
  var historyTakesKeys: Bool { history.canUndo || history.canRedo }

  /// ⌘Z (`redo` false) or ⇧⌘Z: what it sends, and whether the editor took the key (false: the host's). Judged on the
  /// history the key found (fix H4, review m3): a key that only drained no-op entries is taken (it beeps: `taken` and
  /// nothing sent), and the next, with the history empty, is the host's.
  mutating func historyKey(redo: Bool, now: Date) -> (effects: [Effect], taken: Bool) {
    let held = historyTakesKeys
    let effects = redo ? self.redo(now: now) : undo(now: now)
    return (effects, !effects.isEmpty || held || historyTakesKeys)
  }

  /// A knob drag begins (its edits of one field are one undo step until `endGesture`) or ends.
  mutating func beginGesture() {
    gestures += 1
    gesture = gestures
  }

  mutating func endGesture() { gesture = nil }

  /// Sends the restore unrecorded, under a new serial; the history moves only once it went out.
  private mutating func restore(_ target: ModulationState, history h: EditHistory, now: Date) -> [Effect] {
    let serial = max(restoreSerial, snapshot?.restoreSerial ?? 0) + 1
    let c = EditorCommand.restoreModulation(target, serial: serial)
    let effects = send(c, now: now)
    if effects.contains(.send(c)) {
      restoring = Restoring(state: target, serial: serial, at: now, historyBefore: history, historyAfter: h)
      history = h
      restoreSerial = serial
    }
    return effects
  }

  /// Sends an edit and, when it went out, records the state it was made against.
  private mutating func sendRecorded(_ c: EditorCommand, now: Date) -> [Effect] {
    guard let before = modulationState else { return [] }
    let effects = send(c, now: now)
    if effects.contains(.send(c)) { history.record(before: before, key: EditKey.of(c), gesture: gesture) }
    return effects
  }

  /// A snapshot arrived: another instance, role or state load ends the history; the snapshot that acknowledges a
  /// restore's serial ends `restoring` (its state, not the one asked for, is what the next edit or undo goes by).
  private mutating func followHistory(_ s: Snapshot, now: Date) {
    let scope = HistoryScope(instanceId: s.instanceId, role: s.instance.role, stateLoads: s.stateLoads)
    if historyScope != scope {
      if historyScope != nil {
        history.clear()
        restoring = nil
      }
      historyScope = scope
    }
    if let r = restoring, s.restoreSerial == r.serial || now.timeIntervalSince(r.at) > Self.restoreWindow {
      restoring = nil
      // Fix E (review 17-18 #8): the acknowledging snapshot carries the restore's refusal: nothing was undone, so the step
      // goes back where it was (a partial restore, its left-out routes named, was applied and keeps the move). Fix H round 2
      // (Codex gate H1, review m2): compared without the entries' `settled` marks, which a snapshot in between moves.
      if s.restoreSerial == r.serial, let why = s.commandError, EditorCore.restoreRefused(why),
         history.sameSteps(as: r.historyAfter) {
        history = r.historyBefore
      }
    }
    history.settle()   // fix H4: the edits sent so far are in this snapshot (commands are handled before it is built)
  }

  /// A `restoreModulation` refusal (not the note of one applied with routes left out: "route N left out: …").
  static func restoreRefused(_ commandError: String) -> Bool {
    let prefix = "restoreModulation: "
    guard commandError.hasPrefix(prefix) else { return false }
    return commandError.dropFirst(prefix.count).range(of: #"^route \d+ left out: "#, options: .regularExpression) == nil
  }

  /// Clears the label draft and returns the `setLabel` it calls for, if any.
  private mutating func takeLabelDraft() -> [Effect] {
    guard let draft = labelDraft else { return [] }
    labelDraft = nil
    guard let s = snapshot else { return [] }
    let typed = draft.trimmingCharacters(in: .whitespacesAndNewlines)
    if typed.isEmpty {
      return s.instance.labelFollowsTrack ? [] : [.send(.setLabel(""))]
    }
    return typed == s.instance.label ? [] : [.send(.setLabel(typed))]
  }
}
