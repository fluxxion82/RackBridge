import SwiftUI

/// UI-side state. The plug-in owns everything; this object mirrors what it pushes (the snapshot, the two
/// parameters) and forwards the user's intent back (commands, parameter gestures). Main thread only: iPlug2 calls
/// the view controller's `onMessage` / `onParamChangeUI` there, and the views call the methods below. The rules
/// (busy state, label commit, no-op commands) live in `EditorCore` (UI/Core, unit-tested); this object feeds it
/// events with the current time and carries out the effects it returns.
@MainActor
final class RackBridgeState: ObservableObject {
  /// Snapshot, decode error, busy state and drafts. Republished only when it changes (the plug-in pushes an
  /// identical snapshot every 250 ms).
  @Published private(set) var core = EditorCore()
  /// kParamRate's choice index.
  @Published private(set) var rateIndex = 4
  /// kParamPulseWidthMs in ms.
  @Published private(set) var pulseWidthMs = 5.0

  /// The rate parameter's display texts (from the plug-in, falling back to `ClockRateNames.fallback`).
  var rateNames = ClockRateNames.fallback
  var rateScale = ParamScale.rate
  var pulseWidthScale = ParamScale.pulseWidthMs

  private let beginEdit: @MainActor (Int) -> Void
  private let doEdit: @MainActor (Int, Double) -> Void
  private let endEdit: @MainActor (Int) -> Void
  private let sendCommand: @MainActor (Data) -> Void
  /// Asks the plug-in for a snapshot (kMsgTagRequestSnapshot).
  let requestSnapshot: @MainActor () -> Void
  private let now: () -> Date
  private var pulseWidthGesture = false

  init(beginEdit: @escaping @MainActor (Int) -> Void = { _ in },
       doEdit: @escaping @MainActor (Int, Double) -> Void = { _, _ in },
       endEdit: @escaping @MainActor (Int) -> Void = { _ in },
       sendCommand: @escaping @MainActor (Data) -> Void = { _ in },
       requestSnapshot: @escaping @MainActor () -> Void = {},
       now: @escaping () -> Date = Date.init) {
    self.beginEdit = beginEdit
    self.doEdit = doEdit
    self.endEdit = endEdit
    self.sendCommand = sendCommand
    self.requestSnapshot = requestSnapshot
    self.now = now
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

  // MARK: - From the plug-in

  func applySnapshot(_ data: Data) {
    update { $0.receive(data) }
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

  func send(_ command: EditorCommand) { update { $0.send(command, now: now()) } }
  func commitLabel() { update { $0.commitLabel() } }
  func followTrackName() { update { $0.followTrackName(now: now()) } }
  func setPort(_ signal: ClockSignal, _ port: String?) { update { $0.setPort(signal, port, now: now()) } }
  func applyTrim() { update { $0.applyTrim(now: now()) } }

  /// Runs one event on a copy of the core, stores it (only when it changed), then carries out the effects in
  /// order. Storing first matters: a sent command's answering snapshot re-enters `applySnapshot` inside `perform`.
  private func update(_ event: (inout EditorCore) -> [EditorCore.Effect]) {
    var next = core
    let effects = event(&next)
    if next != core { core = next }
    perform(effects)
  }

  private func perform(_ effects: [EditorCore.Effect]) {
    for effect in effects {
      switch effect {
      case .send(let command):
        sendCommand(command.payload)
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
