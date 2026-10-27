import SwiftUI

/// UI-side state. The plug-in owns everything; this object mirrors what it pushes (the snapshot, the two
/// parameters) and forwards the user's intent back (commands, parameter gestures). Main thread only: iPlug2 calls
/// the view controller's `onMessage` / `onParamChangeUI` there, and the views call the methods below.
final class RackBridgeState: ObservableObject {
  /// The last snapshot that decoded; nil until the first one arrives.
  @Published private(set) var snapshot: Snapshot?
  /// Why the last payload could not be read (unknown schema, not JSON); nil after a good one.
  @Published private(set) var decodeError: String?
  /// kParamRate's choice index.
  @Published private(set) var rateIndex = 4
  /// kParamPulseWidthMs in ms.
  @Published private(set) var pulseWidthMs = 5.0
  /// What the plug-in is doing while a command that restarts the audio device blocks its main thread; nil
  /// otherwise. Cleared by the first snapshot after the command ran (or after `busyTimeout`).
  @Published private(set) var busy: String?
  /// The label being typed, not yet sent; nil while the field shows the snapshot's label.
  @Published var labelDraft: String?
  /// The trim being dialled in, not yet applied (each apply restarts the audio device); nil = the config's value.
  @Published var trimDraft: Double?

  /// The rate parameter's display texts (from the plug-in, falling back to `ClockRateNames.fallback`).
  var rateNames = ClockRateNames.fallback
  var rateScale = ParamScale.rate
  var pulseWidthScale = ParamScale.pulseWidthMs

  private let beginEdit: (Int) -> Void
  private let doEdit: (Int, Double) -> Void
  private let endEdit: (Int) -> Void
  private let sendCommand: (Data) -> Void
  /// Asks the plug-in for a snapshot (kMsgTagRequestSnapshot).
  let requestSnapshot: () -> Void
  private var pulseWidthGesture = false
  private var busySerial = 0
  private var busyCommandSent = false
  /// How long the editor waits after a restarting command before giving up on the busy state.
  static let busyTimeout: TimeInterval = 3

  init(beginEdit: @escaping (Int) -> Void = { _ in },
       doEdit: @escaping (Int, Double) -> Void = { _, _ in },
       endEdit: @escaping (Int) -> Void = { _ in },
       sendCommand: @escaping (Data) -> Void = { _ in },
       requestSnapshot: @escaping () -> Void = {}) {
    self.beginEdit = beginEdit
    self.doEdit = doEdit
    self.endEdit = endEdit
    self.sendCommand = sendCommand
    self.requestSnapshot = requestSnapshot
  }

  // MARK: - From the plug-in

  func applySnapshot(_ data: Data) {
    do {
      let s = try Snapshot.decode(data)
      if s != snapshot { snapshot = s }
      if decodeError != nil { decodeError = nil }
      if busy != nil && busyCommandSent {   // a periodic snapshot before the deferred send does not count
        busy = nil
        busyCommandSent = false
      }
    } catch {
      decodeError = (error as? SnapshotError)?.description ?? "the snapshot could not be read: \(error)"
    }
  }

  /// iPlug2 reports parameters normalised (`CocoaEditorDelegate::OnParamChangeUI`).
  func paramChanged(_ index: Int, normalized: Double) {
    switch index {
    case Int(kParamRate):
      let i = Int(rateScale.value(fromNormalized: normalized))
      if i != rateIndex { rateIndex = i }
    case Int(kParamPulseWidthMs):
      if !pulseWidthGesture { pulseWidthMs = pulseWidthScale.value(fromNormalized: normalized) }
    default:
      break
    }
  }

  // MARK: - Parameters

  func setRate(_ index: Int) {
    let i = Int(rateScale.constrain(Double(index)))
    guard i != rateIndex else { return }
    rateIndex = i
    let p = Int(kParamRate)
    beginEdit(p)
    doEdit(p, rateScale.normalized(Double(i)))
    endEdit(p)
  }

  /// The slider's drag: `beginPulseWidthGesture` when it starts, `setPulseWidth` per change,
  /// `endPulseWidthGesture` when it ends. A change outside a drag (keyboard, accessibility) is a gesture of its own.
  func beginPulseWidthGesture() {
    guard !pulseWidthGesture else { return }
    pulseWidthGesture = true
    beginEdit(Int(kParamPulseWidthMs))
  }

  func setPulseWidth(_ ms: Double) {
    let v = pulseWidthScale.constrain(ms)
    guard v != pulseWidthMs else { return }
    pulseWidthMs = v
    let p = Int(kParamPulseWidthMs)
    if pulseWidthGesture {
      doEdit(p, pulseWidthScale.normalized(v))
    } else {
      beginEdit(p)
      doEdit(p, pulseWidthScale.normalized(v))
      endEdit(p)
    }
  }

  func endPulseWidthGesture() {
    guard pulseWidthGesture else { return }
    pulseWidthGesture = false
    endEdit(Int(kParamPulseWidthMs))
  }

  // MARK: - Commands

  /// Sends `command`. A command that restarts the audio device blocks the plug-in's main thread (and with it this
  /// editor) for up to about 600 ms, and the snapshot it answers with arrives inside that call: the busy state is
  /// raised first and the command goes out on the next run-loop pass, so the busy state is drawn before the wait.
  func send(_ command: EditorCommand) {
    guard busy == nil else { return }
    guard command.restartsAudio else {
      sendCommand(command.payload)
      return
    }
    busySerial += 1
    let serial = busySerial
    busy = command.busyText
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { [weak self] in
      guard let self else { return }
      self.busyCommandSent = true
      self.sendCommand(command.payload)
      // Normally the answering snapshot cleared it already; this covers an editor that got none.
      DispatchQueue.main.asyncAfter(deadline: .now() + RackBridgeState.busyTimeout) { [weak self] in
        guard let self, self.busySerial == serial, self.busy != nil else { return }
        self.busy = nil
        self.busyCommandSent = false
        self.requestSnapshot()
      }
    }
  }

  /// Sends the typed label when it differs from the current one: a non-empty label pins it, an empty one hands
  /// the label back to the track name. Called on Return and when the field loses focus.
  func commitLabel() {
    guard let draft = labelDraft else { return }
    labelDraft = nil
    let typed = draft.trimmingCharacters(in: .whitespacesAndNewlines)
    guard let s = snapshot else { return }
    if typed.isEmpty {
      if !s.instance.labelFollowsTrack { send(.setLabel("")) }
    } else if typed != s.instance.label {
      send(.setLabel(typed))
    }
  }

  func followTrackName() {
    labelDraft = nil
    send(.setLabel(""))
  }

  func setPort(_ signal: ClockSignal, _ port: String?) {
    guard let s = snapshot, s.instance.clock[signal] != port else { return }
    send(.setPort(signal, port))
  }

  func applyTrim() {
    guard let t = trimDraft else { return }
    trimDraft = nil
    let v = TrimMs.clamped(t)
    if let s = snapshot, TrimMs.clamped(s.config.trimMs) == v { return }
    send(.setTrimMs(v))
  }

  /// The trim the stepper shows: the draft, else the config's.
  var trimShown: Double { trimDraft ?? snapshot?.config.trimMs ?? 0 }
}
