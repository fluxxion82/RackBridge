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
  /// Return, Escape or a lost keyboard closed the type-in: nothing may take the keyboard for it any more.
  private(set) var ended = false
  /// A key or a click reached the box (a later loss of the keyboard is the user's: it applies and closes).
  var touched = false
  /// Fix H round 5 (Codex confirmation H4): the opening has happened (its one request for the key window made). It lives
  /// on the model, so a field that re-enters a window (a re-parent) never asks again.
  var activated = false
  /// The window resigned key or a press landed elsewhere in it since the opening: the keyboard is the user's to move.
  /// Kept across re-entries.
  var interrupted = false
  /// The opening's times (wall clock; system uptime, the press recorder's clock).
  var openedAt = Date.distantPast
  var openedUptime: TimeInterval = 0
  weak var field: NSTextField?

  /// What the field shows when nothing is typed.
  var text: String { format.text(value) }

  func edited(_ text: String) {
    touched = true
    draft = NumericDraft.edited(text, value: value, format: format)
  }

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
    show(text)
  }

  /// Puts `t` in the field, through its editor while it is being edited (the field keeps the keyboard), all selected.
  private func show(_ t: String) {
    if let editor = field?.currentEditor() {
      editor.string = t
      editor.selectAll(nil)
    } else {
      field?.stringValue = t
    }
  }

  func stepBy(_ n: Int) {
    touched = true
    let from = NumericDraft.committed(draft, format: format) ?? value
    draft = nil
    let v = step(from, n)
    commit(v)
    show(format.text(v))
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
    if model.draft == nil, (f.currentEditor()?.string ?? f.stringValue) != model.text {   // a new value, nothing typed
      if let editor = f.currentEditor() {
        editor.string = model.text
        editor.selectAll(nil)
      } else {
        f.stringValue = model.text
      }
    }
  }
}

/// The type-in's AppKit field. Fix H6, simplified in fix H round 4 (Codex confirmations H2, H3): it asks for its window to
/// become key once, as it opens (the double-click was the user's), and takes the keyboard. After that it may only take
/// the keyboard back (never ask for the key window again), and only while all of these hold: the window is key, the box
/// is still open in this opening (`generation`), the window has not resigned key since, and no press has landed
/// anywhere in the window other than on the field since (a local monitor on the window's mouse-downs, which sees the
/// host's own controls too, and the editor's `PointerDownRecorder`, which sees the editor's clicks inside Live). A
/// resignation or such a press cancels every pending request. That covers SwiftUI's own focus pass right after the
/// opening (the knob's focus going), which takes the keyboard away before any key or click reached the box: within
/// `grace`, not to another text field, the box takes it back; any other loss applies and closes.
final class KnobTypeInNSTextField: NSTextField, NSTextFieldDelegate {
  var model: KnobTypeInModel?
  /// How the field asks for its window to become key, once, at the opening (the layout harness records it: its panels
  /// never become key).
  @MainActor static var requestKey: (NSWindow) -> Void = { $0.makeKey() }
  static let grace: TimeInterval = 0.4
  private var keyObserver: NSObjectProtocol?
  private var resignObserver: NSObjectProtocol?
  private var closeObserver: NSObjectProtocol?
  private var pressMonitor: Any?
  /// Observers or the press monitor are installed (the layout harness's check).
  var watching: Bool { pressMonitor != nil || keyObserver != nil || resignObserver != nil || closeObserver != nil }
  /// The opening (moves at each window entry) and every cancellation (moves too): a pending request runs only while its
  /// value holds.
  private var generation = 0

  deinit {
    if let keyObserver { NotificationCenter.default.removeObserver(keyObserver) }
    if let resignObserver { NotificationCenter.default.removeObserver(resignObserver) }
    if let closeObserver { NotificationCenter.default.removeObserver(closeObserver) }
    if let pressMonitor { NSEvent.removeMonitor(pressMonitor) }
  }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    generation += 1
    stopWatching()
    // An ended box asks for nothing and watches nothing, wherever it goes.
    guard let w = window, let model, !model.ended else { return }
    resignObserver = NotificationCenter.default.addObserver(forName: NSWindow.didResignKeyNotification, object: w, queue: .main) {
      [weak self] _ in MainActor.assumeIsolated { self?.interrupt() }
    }
    // A window closed while something still holds it and this field (no detach follows): the close ends the box as the
    // editor's close does, its typed value applied (Codex confirmation H4).
    closeObserver = NotificationCenter.default.addObserver(forName: NSWindow.willCloseNotification, object: w, queue: .main) {
      [weak self] _ in MainActor.assumeIsolated { self?.windowClosing() }
    }
    keyObserver = NotificationCenter.default.addObserver(forName: NSWindow.didBecomeKeyNotification, object: w, queue: .main) {
      [weak self] _ in MainActor.assumeIsolated { self?.retake() }
    }
    pressMonitor = NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown, .otherMouseDown]) { [weak self] e in
      MainActor.assumeIsolated { self?.pressed(e) }
      return e
    }
    if !model.activated {
      // The opening: the one request for the key window in the box's life, and the keyboard.
      model.activated = true
      model.openedAt = Date()
      model.openedUptime = ProcessInfo.processInfo.systemUptime
      if !w.isKeyWindow { KnobTypeInNSTextField.requestKey(w) }
      w.makeFirstResponder(self)
    }
    // Once more after SwiftUI's own focus pass for this update (the knob's focus going); after a re-entry, the only way
    // back to the keyboard, under the strict rules (`mayRetake`), never the key window.
    retakeSoon()
  }

  /// The field's window is closing: nothing pending runs, the box ends with its typed value applied, nothing watched.
  private func windowClosing() {
    generation += 1
    stopWatching()
    guard let model, !model.ended else { return }
    model.finish()
    abortEditing()   // the field editor goes; its end of editing finds the box ended
  }

  override func mouseDown(with event: NSEvent) {
    model?.touched = true
    super.mouseDown(with: event)
  }

  /// A press in this field's window: on the field, the box is touched; elsewhere, the keyboard is the user's to move.
  private func pressed(_ e: NSEvent) {
    guard let w = window, e.window === w else { return }
    if convert(bounds, to: nil).contains(e.locationInWindow) { model?.touched = true } else { interrupt() }
  }

  /// Cancels every pending request; nothing takes the keyboard back for this opening any more.
  private func interrupt() {
    model?.interrupted = true
    generation += 1
  }

  private func stopWatching() {
    if let keyObserver { NotificationCenter.default.removeObserver(keyObserver) }
    if let resignObserver { NotificationCenter.default.removeObserver(resignObserver) }
    if let closeObserver { NotificationCenter.default.removeObserver(closeObserver) }
    if let pressMonitor { NSEvent.removeMonitor(pressMonitor) }
    keyObserver = nil
    resignObserver = nil
    closeObserver = nil
    pressMonitor = nil
  }

  /// Taking the keyboard back is allowed: the window key, the box open, nothing the user did elsewhere since the opening.
  private var mayRetake: Bool {
    guard let w = window, w.isKeyWindow, let model, !model.ended, model.activated else { return false }
    return !model.interrupted && !PointerDownRecorder.pressOutside(self, since: model.openedUptime)
  }

  /// The keyboard back to this field (never the key window), when allowed and it is not already being edited here.
  private func retake() {
    guard mayRetake, let w = window else { return }
    if currentEditor() == nil || w.firstResponder !== currentEditor() { w.makeFirstResponder(self) }
  }

  /// A retake on the next main-queue turn, for this opening only, unless cancelled meanwhile.
  private func retakeSoon() {
    let g = generation
    DispatchQueue.main.async { [weak self] in
      MainActor.assumeIsolated {
        guard let self, self.generation == g else { return }
        self.retake()
      }
    }
  }

  func controlTextDidChange(_ obj: Notification) { model?.edited(stringValue) }

  /// The field editor resigned: the user's blur (applies and closes), the window closing, or SwiftUI's focus pass right
  /// after the opening (the box takes the keyboard back, when allowed).
  func controlTextDidEndEditing(_ obj: Notification) {
    guard let model, !model.ended else { return }
    if !model.touched, Date().timeIntervalSince(model.openedAt) < KnobTypeInNSTextField.grace, mayRetake {
      // Where the keyboard went is known only after the resignation (the field editor is still first responder here):
      // decided a main-queue turn later.
      let g = generation
      DispatchQueue.main.async { [weak self] in
        MainActor.assumeIsolated {
          guard let self, let model = self.model, !model.ended else { return }
          if self.generation == g, self.mayRetake, let w = self.window, !(w.firstResponder is NSText) {
            self.retake()       // SwiftUI's focus pass, not the user
          } else if self.currentEditor() == nil {
            self.end(model)     // the user moved the keyboard, another field took it, or the field left its window
          }
        }
      }
      return
    }
    end(model)
  }

  /// Fix I1 (Codex gate I1): the box is open (its keyboard possibly away for a moment, SwiftUI's focus pass with a retake
  /// pending).
  var isOpen: Bool { model.map { !$0.ended } ?? false }

  /// Escape while the box is open but its field editor is not first responder (`EditorRootView`): drops the draft and
  /// closes, as Escape in the box does; nothing pending takes the keyboard back.
  func cancelOpen() {
    guard let model, !model.ended else { return }
    generation += 1
    stopWatching()
    model.cancel()
  }

  /// Applies and closes; nothing pending for this opening takes the keyboard back afterwards.
  private func end(_ model: KnobTypeInModel) {
    generation += 1
    stopWatching()
    model.finish()
  }

  func control(_ control: NSControl, textView: NSTextView, doCommandBy selector: Selector) -> Bool {
    guard let model else { return false }
    switch selector {
    case #selector(NSResponder.insertNewline(_:)), #selector(NSResponder.insertLineBreak(_:)):
      end(model)
    case #selector(NSResponder.cancelOperation(_:)):
      generation += 1
      stopWatching()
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
