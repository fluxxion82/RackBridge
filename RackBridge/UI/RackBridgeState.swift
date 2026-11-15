#if canImport(AppKit)
import AppKit
#endif
import SwiftUI

/// UI-side state. The plug-in owns everything; this object mirrors what it pushes (the snapshot, the host
/// parameters) and forwards the user's intent back (commands, parameter gestures). Main thread only: iPlug2 calls
/// the view controller's `onMessage` / `onParamChangeUI` there, except AU state restores, which the controller
/// hops to main, and the views call the methods below. The rules (busy state, label commit, no-op commands) live
/// in `EditorCore` (UI/Core, unit-tested); this object feeds it events with the current time and carries out the
/// effects it returns.
@MainActor
final class RackBridgeState: ObservableObject {
  /// Snapshot, decode error, busy state and drafts. Republished only when it changes (the plug-in pushes an
  /// identical snapshot every 250 ms).
  @Published private(set) var core = EditorCore()
  /// The rack page's jump-target rows that are on screen now, as `JumpTarget` reports them (view presentation state only:
  /// a notice's Show is drawn on its own page only while its row is not in this set, `Notices.dropShowHere`).
  @Published private(set) var visibleRows: Set<String> = []
  func rowVisibility(_ id: String, _ visible: Bool) {
    if visible { if !visibleRows.contains(id) { visibleRows.insert(id) } } else if visibleRows.contains(id) { visibleRows.remove(id) }
  }
  /// The calibration panel's drafts (UI/Core `CalibrationDrafts`): filled once per panel, kept across snapshots and
  /// stage changes, bound by `CalibrationPanelView`.
  @Published var calibrationDrafts = CalibrationDrafts()
  /// Plain values by parameter index (RackBridge-Shared.h), as the plug-in last reported them (or the defaults
  /// before it did).
  @Published private(set) var params: [Int: Double] = RackBridgeState.defaults
  /// M6 (design §7): which modulator row is open and whether the section is, for this editor's session (not saved).
  @Published private(set) var disclosure = ModulatorDisclosure()
  /// M6 (design §8.3): counts the route rows' "show the source" clicks; the pages scroll to the opened row on a change.
  @Published private(set) var revealSerial = 0
  /// M7 Task 18 (design §11.1): the Hardware page's draft, its checks and its Apply (UI/Core `HardwarePage`); kept across
  /// snapshots and page switches for this editor's session.
  @Published private(set) var hardware = HardwarePage()
  /// The pending checkStudio's debounce (150 ms after the last edit, Decision 40).
  private var hardwareCheck: Task<Void, Never>?
  static let hardwareCheckDelay: TimeInterval = 0.15

  /// Fix E (review 17-18 #2): called when the editor sends an edit its history records (and when a knob's drag begins):
  /// the view controller makes the plug-in window key there, so ⌘Z goes to the editor's monitor, not to Live.
  var onEdit: (() -> Void)?

  /// The rate parameter's display texts (from the plug-in, falling back to `ClockRateNames.fallback`).
  var rateNames = ClockRateNames.fallback
  /// Each parameter's range and step; the view controller replaces them with the plug-in's own on load.
  var scales: [Int: ParamScale] = RackBridgeState.defaultScales

  private let beginEdit: @MainActor (Int) -> Void
  private let doEdit: @MainActor (Int, Double) -> Void
  private let endEdit: @MainActor (Int) -> Void
  private let sendCommand: @MainActor (Data) -> Void
  /// Asks the plug-in for a snapshot (kMsgTagRequestSnapshot).
  let requestSnapshot: @MainActor () -> Void
  private let now: () -> Date
  /// The input the calibration panel last listened on, in the host's UserDefaults (design §6: per user).
  let listenMemory: ListenInputMemory
  /// The Output trim rows' DMM readings, in the host's UserDefaults (M4 fixes): read and written through on every
  /// access, never cached here, so two open editors never overwrite each other's readings.
  let trimReadingsMemory: OutputTrimReadings
  /// The readings as this editor last saw them at a snapshot push: another editor's edit publishes here at the next
  /// push, whether or not the snapshot changed (no UserDefaults observer: it would fire for every preference the host
  /// writes, off main).
  private var trimView = TrimReadingsView()
  /// The sliders' typed, unapplied drafts (UI/Core `PendingDrafts`): `flushPendingEdits` applies them before the
  /// plug-in drops the editor's delegate.
  let pendingDrafts = PendingDrafts()
  /// The parameters under a drag (between `beginGesture` and `endGesture`).
  private var gestures: Set<Int> = []
  /// Plain values the host reported for a parameter under a drag, after the drag's last write. Ordering decides
  /// which side wins at the end: a host update during a drag is held here (the drag's value stays on screen); a
  /// later `setParam` for that index clears it (the UI write went to the host after the host's, so the host now
  /// holds the UI's value); `endGesture` shows what is left, the host's newer value, without writing it back.
  /// Without this a dropped host update would leave the UI showing the drag's value while the host holds its own,
  /// and a later request for the shown value would be suppressed as unchanged.
  private var hostDuringGesture: [Int: Double] = [:]

  init(beginEdit: @escaping @MainActor (Int) -> Void = { _ in },
       doEdit: @escaping @MainActor (Int, Double) -> Void = { _, _ in },
       endEdit: @escaping @MainActor (Int) -> Void = { _ in },
       sendCommand: @escaping @MainActor (Data) -> Void = { _ in },
       requestSnapshot: @escaping @MainActor () -> Void = {},
       now: @escaping () -> Date = Date.init,
       listenMemory: ListenInputMemory = ListenInputMemory(),
       trimReadingsMemory: OutputTrimReadings = OutputTrimReadings()) {
    self.beginEdit = beginEdit
    self.doEdit = doEdit
    self.endEdit = endEdit
    self.sendCommand = sendCommand
    self.requestSnapshot = requestSnapshot
    self.now = now
    self.listenMemory = listenMemory
    self.trimReadingsMemory = trimReadingsMemory
  }

  var snapshot: Snapshot? { core.snapshot }
  var decodeError: String? { core.decodeError }
  /// What the plug-in is doing while a restarting command blocks its main thread; nil otherwise.
  var busy: String? { core.busy?.text }
  /// The header and the pages take input (a current snapshot, no restart running).
  var editable: Bool { core.editable }
  var labelDraft: String? {
    get { core.labelDraft }
    set { update { $0.labelDraft = newValue; return [] } }
  }
  var trimDraft: Double? {
    get { core.trimDraft }
    set { update { $0.trimDraft = newValue; return [] } }
  }
  var trimShown: Double { core.trimShown }
  /// M6 (design §6): the generators' positions as the snapshots brought them; the shape panels move on from there.
  var motion: ModulatorMotion { core.motion }
  /// Where the editor is (`EditorCore.place`); `ContentView` switches on it.
  var place: Place { core.place }
  /// The calibration page's request (`EditorCore.calibrationRequest`); nil on every other place.
  var calibrationRequest: CalibrationRequest? { core.calibrationRequest }

  /// A user's navigation (instance-and-rack §4.1): the Rack button, Back, a hub row, Calibrate… on a voice row, Manage
  /// tables… in its table menu.
  /// Refused while the editor takes no input (busy, no snapshot, an unreadable one): no navigation under the busy
  /// overlay. The typed drafts of the place left are applied first, while their fields still exist (T37); then
  /// `EditorCore.go` sends the cleanups of the place left and the opening command of the place entered. `update`
  /// stores the core before the effects run, so a snapshot that re-enters during a cleanup's send sees the new place.
  func go(_ to: Place) {
    guard editable, to != core.place else { return }
    pendingDrafts.flush()
    update { $0.go(to, now: now()) }
  }

  /// Phase E, a notice's Show (design §4.2): on the page it points to (Edit setup or Audio and timing, whatever its focus)
  /// the row is brought into view and flashed where the user is, through the page's jump requests
  /// (`HardwarePage.scrollTarget`, `JumpRequests`): no flush, no new page; elsewhere `go`, with its flush and its cleanups
  /// (from a jack or a calibration page they go out first). Nothing while `EditorCore.canShow` says no: busy, no snapshot,
  /// a calibration page straight from a maintenance place.
  func show(_ to: Place) {
    guard core.canShow(to) else { return }
    if let row = place.rowInPlace(for: to) { setHardwareView { $0.scrollTarget = row } } else { go(to) }
  }
  /// Whether a Show for `to` does something (its button is enabled).
  func canShow(_ to: Place) -> Bool { core.canShow(to) }
  /// Phase E, the overview's Start from a working setup (design §2.2): Edit setup at the refused setup's reason; the
  /// recovery draft is asked for (`recoverStudio`) only when this editor holds no draft of its own, so a held draft is
  /// never replaced by a button outside Edit setup (Edit setup's own button asks whatever the draft).
  func startRecovery() {
    guard let s = snapshot, s.studio.refused != nil, core.canShow(.setup(focus: .refused)) else { return }
    let ask = !hardware.holdsEdit(s)
    show(.setup(focus: .refused))
    if ask, place.isSetup { recoverStudio() }
  }
  /// A notice's button, and the overview's recovery button but Start from a working setup.
  func perform(_ action: Notice.Action) {
    switch action {
    case .restartAudio: send(.restart)
    case .show(let p): show(p)
    }
  }

  // MARK: - From the plug-in

  func applySnapshot(_ data: Data) {
    update { $0.receive(data, now: now()) }
    if let panel = calibrationPanel {
      var d = calibrationDrafts
      d.follow(panel, label: snapshot?.instance.label ?? "", date: now())
      if d != calibrationDrafts { calibrationDrafts = d }   // published only on a change
    }
    // M7 Task 18: the Hardware page's draft follows the snapshot until edited; a recovery draft that opened is checked.
    if let s = snapshot {
      var h = hardware
      let due = h.follow(s, busy: core.busy != nil)
      if h != hardware { hardware = h }
      if due { scheduleHardwareCheck() }
    }
    // Another editor's trim reading: published at this push even when the snapshot is identical (a stopped bridge).
    if trimView.changed(trimReadingsMemory, ports: snapshot.map(OutputTrimTarget.ports) ?? []) { objectWillChange.send() }
  }

  /// The calibration panel as the current snapshot shows it; nil before the first snapshot.
  var calibrationPanel: CalibrationPanelModel? {
    guard let s = snapshot else { return nil }
    let silent = core.silentSince.map { now().timeIntervalSince($0) } ?? 0
    return CalibrationPanelModel(snapshot: s, lastUsed: listenMemory.load(), silentFor: silent,
                                 startPending: core.startPending)
  }

  /// iPlug2 reports parameters normalised (`CocoaEditorDelegate::OnParamChangeUI`). A value for a parameter
  /// under a drag is held until the drag ends (`hostDuringGesture`: the drag's own value stays on screen); an index
  /// without a scale is not one of the plug-in's.
  func paramChanged(_ index: Int, normalized: Double) {
    guard scales[index] != nil else { return }
    let v = scale(index).value(fromNormalized: normalized)
    if gestures.contains(index) {
      hostDuringGesture[index] = v
    } else if v != params[index] {
      params[index] = v
    }
  }

  // MARK: - Parameters

  /// Restates the plug-in's Init defaults (RackBridge.mm:193-199); shown only until OnUIOpen delivers the real ones.
  static let defaults: [Int: Double] = {
    var d: [Int: Double] = [Int(kParamRate): 4, Int(kParamPulseWidthMs): 5, Int(kParamOctave): 0, Int(kParamFine): 0,
                            Int(kParamBendRange): 2]
    for i in 0..<CvSettings.slotCount { d[Int(kParamCv1) + i] = 0 }
    return d
  }()

  static let defaultScales: [Int: ParamScale] = {
    var s: [Int: ParamScale] = [Int(kParamRate): .rate, Int(kParamPulseWidthMs): .pulseWidthMs, Int(kParamOctave): .octave,
                                Int(kParamFine): .fine, Int(kParamBendRange): .bendRange]
    for i in 0..<CvSettings.slotCount { s[Int(kParamCv1) + i] = .cvPercent }
    return s
  }()

  /// The plain value of parameter `index`.
  func value(_ index: Int) -> Double { params[index] ?? Self.defaults[index] ?? 0 }
  func scale(_ index: Int) -> ParamScale { scales[index] ?? ParamScale(min: 0, max: 1, step: 0) }

  /// A slider's drag: `beginGesture` when it starts, `setParam` per change, `endGesture` when it ends. A change
  /// outside a gesture (a picker, a stepper, the keyboard, accessibility) is a gesture of its own.
  func beginGesture(_ index: Int) {
    guard !gestures.contains(index) else { return }
    gestures.insert(index)
    beginEdit(index)
  }

  func setParam(_ index: Int, _ plain: Double) {
    let v = scale(index).constrain(plain)
    // A write equal to the shown value is suppressed and never reaches the host, so it leaves a held host value.
    guard v != value(index) else { return }
    hostDuringGesture[index] = nil   // this write reaches the host after the held update: it supersedes it
    params[index] = v
    if gestures.contains(index) {
      doEdit(index, scale(index).normalized(v))
    } else {
      beginEdit(index)
      doEdit(index, scale(index).normalized(v))
      endEdit(index)
    }
  }

  /// Ends the drag (also a slider's `.onDisappear`); a host value held since the drag's last write is shown now
  /// (display only: the host already holds it, so nothing is sent).
  func endGesture(_ index: Int) {
    guard gestures.remove(index) != nil else { return }
    endEdit(index)
    if let v = hostDuringGesture.removeValue(forKey: index), v != params[index] { params[index] = v }
  }

  /// The editor is closing (RackBridgeViewController.flushPendingEdits, before the plug-in drops its delegate): the
  /// sliders' typed drafts are applied and every open drag is ended while the sends still reach the host. The views'
  /// own `onDisappear` would do both too late on VST3 (CloseEditor drops the delegate before they disappear).
  func flushPendingEdits() {
    pendingDrafts.flush()
    for index in gestures.sorted() { endGesture(index) }
  }

  // MARK: - Commands

  func send(_ command: EditorCommand) { update { $0.send(command, now: now()) } }
  func commitLabel() { update { $0.commitLabel() } }
  func setPort(_ signal: String, _ port: String?) { update { $0.setPort(signal, port, now: now()) } }
  /// The typed drafts apply first, to the role they were typed for (Codex gate D 4): once the switch lands, the
  /// fields' own commits would find another role and be discarded.
  func setRole(_ role: String) {
    if let s = snapshot, s.instance.role != role { pendingDrafts.flush() }
    update { $0.setRole(role, now: now()) }
  }
  func setVoice(mode: String?, legato: Bool?, voices: Int?, velocityRange: String?, modSource: String?) {
    update { $0.setVoice(mode: mode, legato: legato, voices: voices, velocityRange: velocityRange, modSource: modSource, now: now()) }
  }
  func setTable(voice: Int, name: String) { update { $0.setTable(voice: voice, name: name, now: now()) } }
  func setCvSlot(slot: Int, range: String?, slewMs: Double?) { update { $0.setCvSlot(slot: slot, range: range, slewMs: slewMs, now: now()) } }
  func setTestLevel(port: String, volts: Double?) { update { $0.setTestLevel(port: port, volts: volts, now: now()) } }
  func applyOutputTrim(port: String, scale: Double, offset: Double) {
    update { $0.applyOutputTrim(port: port, scale: scale, offset: offset, now: now()) }
  }
  func applyTrim() { update { $0.applyTrim(now: now()) } }

  /// The DMM readings typed for output `port` (M4 fixes; Task 17b: by port), as stored, with the level they were read at.
  func trimReading(port: String) -> OutputTrimReadings.Pair { trimReadingsMemory.pair(port: port) }
  /// Stores one reading read at `level` (an empty text removes it) and republishes when it changed. Apply leaves the
  /// readings alone: they are the trim's source.
  func setTrimReading(port: String, _ field: OutputTrimReadings.Field, _ text: String, level: Double) {
    if trimReadingsMemory.set(port: port, field, text, level: level) { objectWillChange.send() }
  }

  /// Remembers the input (the next panel starts there), then sends it.
  func setListenInput(_ input: ListenInput) {
    listenMemory.save(input)
    update { $0.setListenInput(input, now: now()) }
  }
  func startCalibration(name: String, a4: Double, lo: Double, hi: Double) {
    update { $0.startCalibration(name: name, a4: a4, lo: lo, hi: hi, now: now()) }
  }
  func cancelCalibration() { update { $0.cancelCalibration(now: now()) } }
  func saveCalibration(use: Bool, name: String? = nil) { update { $0.saveCalibration(use: use, name: name, now: now()) } }
  func closeCalibration() { update { $0.closeCalibration(now: now()) } }
  func selectCalibration(_ name: String?) { update { $0.selectCalibration(name, now: now()) } }

  // M4
  func addRoute(_ f: RouteFields) { update { $0.addRoute(f, now: now()) } }
  /// `origin`: the route row's role, slot and state-load count (M6: an edit drawn before a state load is discarded).
  func editRoute(id: Int, _ f: RouteFields, origin: ModulatorOrigin? = nil) {
    update { $0.editRoute(id: id, f, origin: origin, now: now()) }
  }
  func removeRoute(id: Int) { update { $0.removeRoute(id: id, now: now()) } }
  func setMixerOutput(slot: Int, port: String?) { update { $0.setMixerOutput(slot: slot, port: port, now: now()) } }
  func addMixerOutput(port: String) { update { $0.addMixerOutput(port: port, now: now()) } }
  /// M5: one field (or a few) of LFO / Env `index` of the active role; `origin` is the role and slot of the row the
  /// edit comes from (a stale one is discarded: EditorCore.setModulator).
  func setModulator(kind: ModulatorKind, index: Int, _ f: ModulatorFields, origin: ModulatorOrigin? = nil) {
    update { $0.setModulator(kind: kind, index: index, f, origin: origin, now: now()) }
  }
  /// M6 (Codex plan round 1 #8): a knob drag begins or ends: its edits of one field are one undo step.
  func beginEditGesture() {
    update { $0.beginGesture(); return [] }
    onEdit?()   // ⌘Z during the drag is the editor's too
  }
  func endEditGesture() { update { $0.endGesture(); return [] } }
  /// M6 (design §10.2): ⌘Z and ⇧⌘Z in the editor; true when the editor took the key. Fix E (review 17-18 #5): false only
  /// with an empty history (nothing done, nothing undone): the key is then the host's (Live's Undo). A key that finds
  /// nothing to undo (or redo) in a history that is not empty, or comes while the editor takes no input, beeps.
  @discardableResult func undo() -> Bool { historyKey(redo: false) }

  @discardableResult func redo() -> Bool { historyKey(redo: true) }

  private func historyKey(redo: Bool) -> Bool {
    var taken = false
    var sent = false
    update { core in
      let (e, t) = core.historyKey(redo: redo, now: now())   // fix H4: judged on the history the key found
      sent = !e.isEmpty
      taken = t
      return e
    }
    #if canImport(AppKit)
    if taken && !sent { NSSound.beep() }
    #endif
    return taken
  }

  /// M6: an envelope's Trigger button pressed (on) or released.
  func triggerEnvelope(index: Int, on: Bool) { update { $0.triggerEnvelope(index: index, on: on, now: now()) } }
  /// M6 (design §7): a modulator row's line clicked; the section's title clicked; a route's source asked for (§8.3).
  func toggleModulator(_ id: String) { disclosure.toggle(id) }
  func toggleModulatorsSection(routed: Bool) { disclosure.toggleSection(routed: routed) }
  func revealModulator(_ id: String) {
    disclosure.reveal(id)
    revealSerial += 1
  }
  func setInputsAllowed(_ on: Bool) { update { $0.setInputsAllowed(on, now: now()) } }
  func requestInputs() { update { $0.requestInputs(now: now()) } }
  func startInputTrim(inputPort: String, referencePort: String) {
    update { $0.startInputTrim(inputPort: inputPort, referencePort: referencePort, now: now()) }
  }
  func cancelInputTrim() { update { $0.cancelInputTrim(now: now()) } }

  // MARK: - M7 Task 18: the Hardware page

  /// One edit of the draft, then its check after the debounce.
  func editHardware(_ f: (inout HardwareDraft) -> Void) {
    hardware.edit(f)
    scheduleHardwareCheck()
  }
  /// Phase G: a module added (`f` returns its id): its Edit form opens at once (`HardwarePage.add`), and the check is due.
  func addHardware(_ f: (inout HardwareDraft) -> String?) {
    hardware.add(f)
    scheduleHardwareCheck()
  }
  func setDeviceTrim(_ device: String, ms: Double) {
    hardware.edit(trim: device, ms: ms)
    scheduleHardwareCheck()
  }
  /// The timing trim field's text: committed (Return, focus lost) for the interface it was typed for.
  func commitDeviceTrimText() {
    guard let s = snapshot else { return }
    if hardware.commitTrim(s) { scheduleHardwareCheck() }
  }
  /// Text typed into the timing trim field: a valid value counts as a change at once, so its check is due.
  func typeDeviceTrim(_ device: String, _ text: String) {
    guard let s = snapshot else { return }
    hardware.typeTrim(device, text, s)
    scheduleHardwareCheck()
  }
  /// ↑ / ↓ in the timing trim field: from the typed value when it parses, else from the committed trim.
  func stepDeviceTrim(_ device: String, by n: Int) {
    guard let s = snapshot else { return }
    hardware.stepTrim(device, by: n, s)
    scheduleHardwareCheck()
  }
  func setDeviceBuffer(_ device: String, frames: Int?) {
    hardware.edit(buffer: device, frames: frames)
    scheduleHardwareCheck()
  }
  /// The Rack bar (instance-and-rack §2.3): the setup draft not applied, or the applied setup changed under it; nil
  /// otherwise (and before the first snapshot). The instance header's Rack button carries its mark on the same condition.
  var rackBar: RackBar? { snapshot.flatMap { RackBar(hardware, $0) } }
  /// The page's view state (open fields, the removal awaiting its confirmation, the generic form).
  func setHardwareView(_ f: (inout HardwarePage) -> Void) {
    var h = hardware
    f(&h)
    if h != hardware { hardware = h }
  }
  func commitGenericForm() {
    if hardware.commitGeneric() { scheduleHardwareCheck() }
  }
  func revertHardware() {
    guard let s = snapshot else { return }
    hardwareCheck?.cancel()
    hardware.revert(s)
  }
  /// Apply setup (the Rack bar): only a changed draft the plug-in's latest check accepted (the button is disabled
  /// otherwise). A restarting command: the place's cleanups go first (`EditorCore.send`).
  func applyHardware() {
    guard let s = snapshot, editable else { return }
    hardware.commitBeforeApply(s)   // review of 0.2.1, finding 1: a pending trim text first (an invalid one dropped)
    guard hardware.canApply(s) else { return }
    let command = hardware.applyCommand(s)
    hardware.applied()
    send(command)
  }
  /// T18-1, "Continue with my changes": the draft now edits the studio another instance applied; checked again before Apply.
  func rebaseHardware() {
    guard let s = snapshot else { return }
    hardwareCheck?.cancel()
    send(hardware.rebase(s))
  }
  /// "Start from a working setup": the recovery draft opens when the snapshot carries it; nothing once the setup is no
  /// longer refused (`HardwarePage.askRecovery`).
  func recoverStudio() {
    guard let s = snapshot, let command = hardware.askRecovery(s) else { return }
    send(command)
  }

  private func scheduleHardwareCheck() {
    hardwareCheck?.cancel()
    hardwareCheck = Task { @MainActor [weak self] in
      try? await Task.sleep(for: .seconds(RackBridgeState.hardwareCheckDelay))
      guard let self, !Task.isCancelled else { return }
      // A restart in flight refuses plain commands too (EditorCore.send): the check waits for its end.
      if self.core.busy != nil { self.scheduleHardwareCheck(); return }
      self.send(self.hardware.nextCheck())
    }
  }
  func closeInputTrim() { update { $0.closeInputTrim(now: now()) } }

  /// Runs one event on a copy of the core, stores it (only when it changed), then carries out the effects in
  /// order. Storing first matters: a sent command's answering snapshot re-enters `applySnapshot` inside `perform`.
  private func update(_ event: (inout EditorCore) -> [EditorCore.Effect]) {
    var next = core
    let effects = event(&next)
    if next != core {
      let leaves = next.place != core.place
      core = next
      if leaves { pageLeft() }
    }
    perform(effects)
  }

  // MARK: - Phase E: whose jump (confirmation of the plan)

  /// A rack page's delayed jump (`RowJump.focus`, `JumpRequests`): the activation it took and the page it was taken for.
  struct JumpTicket: Equatable {
    let token: Int
    let generation: Int
  }
  /// This editor's latest jump; per editor, so another instance's editor never cancels or takes this one's.
  private var jumpActivations = 0
  /// The shown page's lifetime: advanced at every change of place (`pageLeft`).
  private var pageGeneration = 0

  /// A new jump on the page shown; every older one of this editor is now stale.
  func beginJump() -> JumpTicket {
    jumpActivations += 1
    return JumpTicket(token: jumpActivations, generation: pageGeneration)
  }
  /// The jump may land: still this editor's latest, on the page it was taken for (`ContentView`'s `.id(place)` replaced
  /// the page at every change of place, even back to the same place).
  func isCurrent(_ t: JumpTicket) -> Bool { t.token == jumpActivations && t.generation == pageGeneration }

  /// The one point where a new place is stored (`update`: a navigation, a forced exit by `settle`, a role change): the
  /// page left takes its pending jump request with it.
  private func pageLeft() {
    pageGeneration += 1
    if hardware.scrollTarget != nil { hardware.scrollTarget = nil }
  }

  private func perform(_ effects: [EditorCore.Effect]) {
    for effect in effects {
      switch effect {
      case .send(let command):
        sendCommand(command.payload(stamp: core.editStamp))   // M6: an edit carries the state it was made against
        if command.takesStamp { onEdit?() }
      case .schedule(let serial, let delay):
        Task { @MainActor [weak self] in
          try? await Task.sleep(for: .seconds(delay))
          guard let self else { return }
          self.update { $0.tick(serial: serial, now: self.now()) }
        }
      case .requestSnapshot:
        requestSnapshot()
      case .log(let text):
        NSLog("%@", text)
      }
    }
  }
}
