import SwiftUI

/// M6 (review D1): the editor's one numeric field. A value's readout with its unit (`NumericFormat`); type a value, with
/// or without a unit, and press Return (leaving the field and the editor closing apply it too; text that is not a number
/// restores the value); ↑ / ↓ step it when `step` is given (Shift: ten steps; held, they repeat; a step while typing steps
/// from the typed value); Escape drops the typed text. Text typed and not applied yet shows under an accent tint, not
/// orange (review B3: orange is for warnings). An optional caption sits above the field. The close flush applies a typed
/// value before the plug-in drops the editor's delegate (`PendingDrafts`). A state load drops the typed text unapplied
/// (`editEpoch`: it was typed against the settings before the load).
/// M6 (Codex plan round 2 #2): a callback registered once (the close flush) that runs the view's current closure: a
/// SwiftUI view's closure keeps the view value it was made from, so the view refreshes `run` when what it sends with
/// changes (a state load's new edit origin). Main thread only.
final class LatestCallback {
  var run: (() -> Void)?
  /// Test hook (the layout harness only; nil otherwise): told of each box made, so the harness can hold it weakly and
  /// check that none outlives an unmounted page (Codex plan round 3 #4: `run` captures the view, whose state holds the
  /// box, so the view clears it on disappear).
  @MainActor static var made: ((LatestCallback) -> Void)?

  @MainActor init() { LatestCallback.made?(self) }
}

struct NumericFieldView: View {
  @EnvironmentObject var state: RackBridgeState
  /// What VoiceOver says, and the prompt of an empty field.
  let title: String
  var caption: String? = nil
  let value: Double
  let format: NumericFormat
  var width: CGFloat = 64
  /// `n` steps from a value (a knob's scale: `KnobScale.stepped`); nil: no arrow keys.
  var step: ((Double, Int) -> Double)? = nil
  /// Focus the field when it appears (a knob's type-in).
  var autofocus = false
  let commit: (Double) -> Void
  /// Return applied the value, the field lost focus or Escape was pressed (a knob's type-in closes).
  var onEnd: (() -> Void)? = nil

  @Environment(\.editEpoch) private var epoch
  @State private var draft: String?
  @State private var draftToken: Int?
  /// The close flush's apply (Codex plan round 2 #2): refreshed when the state-load count moves, so a draft typed after
  /// a same-role recall (the field stays) is applied through the current `commit`, whose origin the editor accepts.
  @State private var flush = LatestCallback()
  @FocusState private var focused: Bool

  var body: some View {
    VStack(alignment: .leading, spacing: 1) {
      if let caption {
        Text(caption).font(.caption2).foregroundStyle(.secondary).fixedSize()
      }
      TextField(title, text: Binding(get: { draft ?? format.text(value) },
                                     set: { draft = NumericDraft.edited($0, value: value, format: format) }),
                prompt: Text(title))
        .labelsHidden()
        .textFieldStyle(.roundedBorder)
        .monospacedDigit()
        .multilineTextAlignment(.trailing)
        .frame(width: width)
        .overlay(RoundedRectangle(cornerRadius: 5).fill(Color.accentColor.opacity(draft == nil ? 0 : 0.18))
          .allowsHitTesting(false))   // fix A, review 1-5 #4: over the field (a rounded-border field paints its own fill)
        .focused($focused)
        .onSubmit {
          apply()
          onEnd?()   // fix A, Codex gate 1 #3: Return closes a knob's type-in
        }
        .onExitCommand {
          draft = nil
          onEnd?()
        }
        .onChange(of: focused) { _, f in
          if !f {
            apply()
            onEnd?()
          }
        }
        .onKeyPress(.upArrow, phases: [.down, .repeat]) { press in
          guard step != nil else { return .ignored }
          stepBy(press.modifiers.contains(.shift) ? 10 : 1)
          return .handled
        }
        .onKeyPress(.downArrow, phases: [.down, .repeat]) { press in
          guard step != nil else { return .ignored }
          stepBy(press.modifiers.contains(.shift) ? -10 : -1)
          return .handled
        }
        .accessibilityLabel(title)
        .accessibilityValue(format.text(value))
    }
    .onAppear {
      flush.run = { apply() }
      if draftToken == nil {
        let box = flush
        draftToken = state.pendingDrafts.register { box.run?() }
      }
      if autofocus { focused = true }
    }
    .onChange(of: epoch) { _, _ in
      draft = nil
      flush.run = { apply() }
    }
    .onDisappear {
      apply()
      if let token = draftToken { state.pendingDrafts.unregister(token) }
      draftToken = nil
      flush.run = nil   // the closure holds this view, whose state holds the box: break the cycle (Codex plan round 3 #4)
    }
  }

  private func apply() {
    guard draft != nil else { return }
    let v = NumericDraft.committed(draft, format: format)
    draft = nil
    if let v { commit(v) }
  }

  private func stepBy(_ n: Int) {
    guard let step else { return }
    let from = NumericDraft.committed(draft, format: format) ?? value
    draft = nil
    commit(step(from, n))
  }
}

/// Fix H6 (the Live checklist, Note 1): a knob's type-in, an AppKit field that takes the keyboard itself. In Live the
/// SwiftUI field's focus request (`NumericFieldView`'s autofocus) lost the race with the knob's own focus on the same
/// double-click, and the keys went to the instance name field, the Fine field or nowhere. This field makes its window
/// key and itself first responder as it enters the window, and again whenever the window becomes key while it is open.
/// Otherwise it behaves as `NumericFieldView`: Return applies and closes, Escape drops the text and closes (the editor's
/// key monitor hands Escape to its field editor, `EditorRootView`), leaving it applies and closes, ↑ / ↓ step (Shift: ten
/// steps) from the typed value, text that is not a number restores the value, the typed text shows under an accent tint,
/// the editor's close flush applies it (`PendingDrafts`), and a state load drops it (`editEpoch`).
struct KnobTypeInField: View {
  @EnvironmentObject var state: RackBridgeState
  let title: String
  let value: Double
  let format: NumericFormat
  var width: CGFloat = 64
  let step: (Double, Int) -> Double
  let commit: (Double) -> Void
  /// Return applied the value, the field lost the keyboard or Escape was pressed: the type-in closes.
  let onEnd: () -> Void

  @Environment(\.editEpoch) private var epoch
  @State private var model = KnobTypeInModel()
  @State private var drafting = false
  @State private var draftToken: Int?
  /// The close flush's apply, refreshed with the closures (as `NumericFieldView`'s).
  @State private var flush = LatestCallback()

  var body: some View {
    let _ = refresh()
    KnobTypeInRepresentable(model: model, title: title)
      .frame(width: width, height: 19)
      .overlay(RoundedRectangle(cornerRadius: 4).fill(Color.accentColor.opacity(drafting ? 0.18 : 0)).allowsHitTesting(false))
      .accessibilityLabel(title)
      .accessibilityValue(format.text(value))
      .onAppear {
        model.onDraft = { d in if drafting != d { drafting = d } }
        flush.run = { [model] in model.apply() }
        if draftToken == nil {
          let box = flush
          draftToken = state.pendingDrafts.register { box.run?() }
        }
      }
      .onChange(of: epoch) { _, _ in model.discard() }
      .onDisappear {
        model.apply()
        model.onDraft = nil
        if let token = draftToken { state.pendingDrafts.unregister(token) }
        draftToken = nil
        flush.run = nil
      }
  }

  /// The model reads the view's current inputs (a closure made earlier keeps the view value it was made from).
  private func refresh() {
    model.value = value
    model.format = format
    model.step = step
    model.commit = commit
    model.onEnd = onEnd
  }
}

/// The type-in's state and actions, shared by the SwiftUI view and its AppKit field. Main thread only.
final class KnobTypeInModel {
  var value = 0.0
  var format = NumericFormat.percent
  var step: (Double, Int) -> Double = { v, _ in v }
  var commit: (Double) -> Void = { _ in }
  var onEnd: () -> Void = {}
  /// The draft tint's switch (the SwiftUI view's state).
  var onDraft: ((Bool) -> Void)?
  /// The typed text; nil while the field shows the value.
  private(set) var draft: String? {
    didSet { if (draft == nil) != (oldValue == nil) { onDraft?(draft != nil) } }
  }
  private var ended = false
  weak var field: NSTextField?

  /// What the field shows when nothing is typed.
  var text: String { format.text(value) }

  func edited(_ text: String) { draft = NumericDraft.edited(text, value: value, format: format) }

  /// Sends the typed value, if any (text that is not a number sends nothing: the field restores).
  func apply() {
    guard draft != nil else { return }
    let v = NumericDraft.committed(draft, format: format)
    draft = nil
    if let v { commit(v) }
  }

  /// A state load: the typed text belongs to the settings before it.
  func discard() {
    draft = nil
    field?.stringValue = text
    field?.currentEditor()?.selectAll(nil)
  }

  func stepBy(_ n: Int) {
    let from = NumericDraft.committed(draft, format: format) ?? value
    draft = nil
    let v = step(from, n)
    commit(v)
    field?.stringValue = format.text(v)
    field?.currentEditor()?.selectAll(nil)
  }

  func cancel() {
    draft = nil
    end()
  }

  /// Return or a lost keyboard: apply, then close (once).
  func finish() {
    apply()
    end()
  }

  private func end() {
    guard !ended else { return }
    ended = true
    onEnd()
  }
}

private struct KnobTypeInRepresentable: NSViewRepresentable {
  let model: KnobTypeInModel
  let title: String

  func makeNSView(context: Context) -> KnobTypeInNSTextField {
    let f = KnobTypeInNSTextField()
    f.model = model
    f.delegate = f
    f.isBordered = true
    f.isBezeled = true
    f.bezelStyle = .roundedBezel
    f.alignment = .right
    f.font = .monospacedDigitSystemFont(ofSize: NSFont.smallSystemFontSize - 1, weight: .regular)
    f.controlSize = .mini
    f.cell?.isScrollable = true
    f.cell?.wraps = false
    f.cell?.usesSingleLineMode = true
    f.placeholderString = title
    f.stringValue = model.text
    f.setAccessibilityLabel(title)
    model.field = f
    return f
  }

  func updateNSView(_ f: KnobTypeInNSTextField, context: Context) {
    f.model = model
    model.field = f
    f.placeholderString = title
    if model.draft == nil, f.stringValue != model.text {   // a new value while nothing is typed (a step, a snapshot)
      f.stringValue = model.text
      f.currentEditor()?.selectAll(nil)
    }
  }
}

/// The type-in's AppKit field: takes its window's keyboard as it enters the window, and again when the window becomes key.
final class KnobTypeInNSTextField: NSTextField, NSTextFieldDelegate {
  var model: KnobTypeInModel?
  private var keyObserver: NSObjectProtocol?

  deinit {
    if let keyObserver { NotificationCenter.default.removeObserver(keyObserver) }
  }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if let keyObserver { NotificationCenter.default.removeObserver(keyObserver) }
    keyObserver = nil
    guard let w = window else { return }
    takeKeyboard()
    // Once more after SwiftUI's own focus pass for this update (the knob's focus going), which runs after this.
    DispatchQueue.main.async { [weak self] in self?.takeKeyboard() }
    keyObserver = NotificationCenter.default.addObserver(forName: NSWindow.didBecomeKeyNotification, object: w, queue: .main) {
      [weak self] _ in MainActor.assumeIsolated { self?.takeKeyboard() }
    }
  }

  /// The window key, this field first responder (its text selected), unless it is already being edited.
  func takeKeyboard() {
    guard let w = window else { return }
    if !w.isKeyWindow { w.makeKey() }
    if currentEditor() == nil || w.firstResponder !== currentEditor() { w.makeFirstResponder(self) }
  }

  func controlTextDidChange(_ obj: Notification) { model?.edited(stringValue) }

  /// The field editor resigned: a click elsewhere, the window closing. Applies and closes.
  func controlTextDidEndEditing(_ obj: Notification) { model?.finish() }

  func control(_ control: NSControl, textView: NSTextView, doCommandBy selector: Selector) -> Bool {
    guard let model else { return false }
    switch selector {
    case #selector(NSResponder.insertNewline(_:)), #selector(NSResponder.insertLineBreak(_:)):
      model.finish()
    case #selector(NSResponder.cancelOperation(_:)):
      model.cancel()
    case #selector(NSResponder.moveUp(_:)): model.stepBy(1)
    case #selector(NSResponder.moveDown(_:)): model.stepBy(-1)
    case #selector(NSResponder.moveUpAndModifySelection(_:)): model.stepBy(10)
    case #selector(NSResponder.moveDownAndModifySelection(_:)): model.stepBy(-10)
    default: return false
    }
    return true
  }
}
