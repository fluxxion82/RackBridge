#if os(macOS)
import AppKit

// Fix E: moved out of RackBridgeViewController.swift (which needs the plug-in) so the layout harness builds it and checks
// where ⌘Z goes (tests/layout/main.swift).
/// The editor's root view. Calls `onDetach` when it leaves its superview (removeFromSuperview, as iPlug2's views
/// watch) or its window; the AUv2 host gives no other sign that the editor closed. Main thread (AppKit).
///
/// A detach is leaving a superview or a window the view actually had: a host that re-parents an off-screen
/// container before showing it must not close the editor at open, so a nil window or superview before the first
/// real one is ignored. That is all the gating does: a host that moves the view between containers after that
/// still fires a detach, and it is the queued close's `window != nil` check in RackBridge::OnMessage that keeps the
/// editor open.
///
/// It also answers Cmd-X, C, V, A, Z and Shift-Cmd-Z for its text fields (`EditKeyAction`, UI/Core/EditKeys.swift):
/// the host's menu, not ours, gets the key equivalents a field editor would take from an Edit menu, and Live's does
/// not send them on (C24: paste did nothing in the Name field). While the view is in a window a local event monitor
/// sees every key-down of the application before the host dispatches it. While an editable text view inside this view
/// (a SwiftUI TextField's field editor) is first responder of this window, Cmd-X, V and A are performed on it and
/// Cmd-Z / Shift-Cmd-Z are consumed and do nothing: the field editor's undo manager comes through the text field from
/// the window (the host's, and its delegate's), so it may be the host's own history, and neither the field editor's
/// delegate nor the window's is ours to give it a private one. M6 (design §10.2): while no editable field of ours is
/// edited, Cmd-Z / Shift-Cmd-Z in the editor's window go to `onUndo` (the editor's own history of modulator and route
/// edits), through the same monitor that takes Escape; when it has nothing to send they pass on to the host. Fix E: only
/// while the focus is this editor's, or nobody's in a window holding this editor alone (`EditFocus`): an editable text
/// of the host or of a sibling view, or another editor in the same window, keeps its own Cmd-Z. The key goes to the key
/// window, and a click in Live's plug-in window does not make it key, so the window is made key whenever the editor
/// sends an edit (`editorEdited`, from the state's `onEdit` and a knob's drag): Cmd-Z right after a drag, a scroll or a
/// menu choice is the editor's, not Live's (review 17-18 #2). Cmd-C is
/// performed on any selectable text view inside this view (read-only selectable text included; copying edits nothing).
/// Every other event passes on untouched, so the host's shortcuts work when no field of ours is edited. Fix I1: Escape
/// outside a box frees a knob's focus of ours first (`EditKeyAction.escapeFreesFocus`), then passes on.
///
/// A mouse-down inside this view that lands outside every text field ends the edit of a field of ours (T37: a click
/// on an empty part of the editor left the slew draft focused and uncommitted): the window's first responder is
/// cleared before the click is dispatched, so the field's focus loss applies its draft. The click itself passes on.
/// This is a click gesture recognizer on this view (it sees clicks on every subview): inside Live neither a local
/// mouse-down monitor nor `NSApp.currentEvent` in `hitTest` sees the click (checked 2026-11-04). The recognizer
/// fires at mouse-up; a click into another field has given it the focus by then and is left alone.
/// Fix H round 3 (Codex confirmation H2): a recognizer that never recognizes: it notes each press (left or right button)
/// on the editor's views, where and when, then fails, so the press reaches its view untouched. A gesture recognizer sees
/// the editor's clicks inside Live, where a local monitor and `NSApp.currentEvent` do not (see `EditorRootView`).
final class PointerDownRecorder: NSGestureRecognizer {
  struct Press {
    let time: TimeInterval
    weak var window: NSWindow?
    let location: NSPoint
  }
  /// The last press on any editor (main thread only).
  @MainActor static var last: Press?
  /// Fix I2: the press before `last`.
  @MainActor static var previous: Press?

  override init(target: Any?, action: Selector?) {
    super.init(target: target, action: action)
    delaysPrimaryMouseButtonEvents = false
    delaysSecondaryMouseButtonEvents = false
  }

  required init?(coder: NSCoder) { fatalError("not used") }
  convenience init() { self.init(target: nil, action: nil) }

  override func mouseDown(with event: NSEvent) { note(event) }
  override func rightMouseDown(with event: NSEvent) { note(event) }
  override func otherMouseDown(with event: NSEvent) { note(event) }

  private func note(_ event: NSEvent) {
    PointerDownRecorder.previous = PointerDownRecorder.last
    PointerDownRecorder.last = Press(time: ProcessInfo.processInfo.systemUptime, window: view?.window, location: event.locationInWindow)
    state = .failed
  }

  /// A press in `view`'s window, outside `view`, since `since` (system uptime).
  @MainActor static func pressOutside(_ view: NSView, since: TimeInterval) -> Bool {
    guard let p = last, let w = view.window, p.window === w, p.time >= since else { return false }
    return !view.convert(view.bounds, to: nil).contains(p.location)
  }

  /// Fix I2 (recheck of fix H): whether the press before the one being handled in `view`'s window (`last`) landed on
  /// `view` within the double-click interval; nil when no editor noted a press in that window (no `EditorRootView`
  /// above `view`). AppKit counts clicks across views, so a click on another knob right after one on this knob arrives
  /// as click 2: only this tells a double-click on one knob from quick clicks on two.
  @MainActor static func pressBeforeWasOn(_ view: NSView) -> Bool? {
    guard let w = view.window, let now = last, now.window === w else { return nil }
    guard let before = previous, before.window === w, now.time - before.time <= NSEvent.doubleClickInterval else { return false }
    return view.convert(view.bounds, to: nil).contains(before.location)
  }
}

final class EditorRootView: NSView {
  var onDetach: (() -> Void)?
  /// M6: ⌘Z (false) or ⇧⌘Z (true) outside a field; true when the editor's history took the key.
  var onUndo: ((Bool) -> Bool)?
  /// Fix H round 3 (Codex confirmation H2): records every press in the editor, so a type-in can tell a user's click
  /// elsewhere from SwiftUI's own focus pass (`PointerDownRecorder`).
  private let pressRecorder = PointerDownRecorder()
  private lazy var clickRecognizer: NSClickGestureRecognizer = {
    let r = NSClickGestureRecognizer(target: self, action: #selector(clicked(_:)))
    r.delaysPrimaryMouseButtonEvents = false   // the click still reaches the view under it, as before
    return r
  }()
  private var wasInSuperview = false
  private var wasInWindow = false
  private var keyMonitor: Any?
  /// An Escape keyDown this view took for a field (`performEditKey`): its keyUp is taken too, so Live sees neither.
  private var escapeTaken = false
  /// While an Escape taken for a field is being handed to its field editor (`cancelOperation`).
  private var deliveringEscape = false

  override func viewDidMoveToSuperview() {
    super.viewDidMoveToSuperview()
    if superview != nil {
      wasInSuperview = true
    } else if wasInSuperview {
      onDetach?()
    }
  }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if window != nil {
      wasInWindow = true
      startKeyMonitor()
      if !gestureRecognizers.contains(clickRecognizer) { addGestureRecognizer(clickRecognizer) }
      if !gestureRecognizers.contains(pressRecorder) { addGestureRecognizer(pressRecorder) }
    } else {
      stopKeyMonitor()
      if wasInWindow { onDetach?() }
    }
  }

  private func startKeyMonitor() {
    guard keyMonitor == nil else { return }
    // Key events do reach a local monitor inside Live (C24's Cmd-V; only clicks never do, hence the recognizer),
    // and a monitor runs as the app dispatches the event, before the window and its key handling see it.
    keyMonitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp]) { [weak self] event in
      guard let self else { return event }
      return self.monitored(event) ? nil : event
    }
  }

  /// What the key monitor does with a key-down or key-up: true when the editor took it (the layout harness drives it:
  /// a local monitor cannot be driven offscreen).
  func monitored(_ event: NSEvent) -> Bool {
    event.type == .keyUp ? takeEscapeUp(event) : performEditKey(event)
  }

  private func stopKeyMonitor() {
    if let keyMonitor { NSEvent.removeMonitor(keyMonitor) }
    keyMonitor = nil
  }

  /// Clears the first responder when a field of ours is being edited and the click hit this view outside any text
  /// field or text view (a click into another field moves the focus by itself).
  @objc private func clicked(_ recognizer: NSClickGestureRecognizer) {
    let hit = superview.flatMap { hitTest(convert(recognizer.location(in: self), to: $0)) }
    guard let hit, let window, let text = window.firstResponder as? NSTextView, text.isEditable,
          text.isDescendant(of: self) else { return }
    var v: NSView? = hit
    while let view = v, view !== self {
      if view is NSTextField || view is NSTextView { return }
      v = view.superview
    }
    window.makeFirstResponder(nil)
  }

  /// The keyUp of an Escape taken for a field (the type-in has closed by now, so the field is no test).
  private func takeEscapeUp(_ event: NSEvent) -> Bool {
    guard escapeTaken, event.charactersIgnoringModifiers == "\u{1B}" else { return false }
    escapeTaken = false
    return true
  }

  /// M6 gate A #7: Escape handed to one of our fields (`performEditKey`) that nothing below took (a field without an
  /// `onExitCommand`) stops here instead of reaching Live's window, which closes on it. Any other cancel goes on up
  /// the responder chain as before.
  override func cancelOperation(_ sender: Any?) {   // not super: forwarded as an unanswered action would be
    if deliveringEscape { return }
    nextResponder?.doCommand(by: #selector(NSResponder.cancelOperation(_:)))
  }

  /// Fix E (review 17-18 #2): the editor sent an edit; its window becomes key (without activating the host's other
  /// windows), so the next Cmd-Z reaches this view's monitor.
  func editorEdited() {
    if let w = window, !w.isKeyWindow { w.makeKey() }
  }

  /// Fix E (Codex gate 5 #2): where the window's keyboard focus is, from its first responder.
  func focus() -> EditFocus {
    guard let window else { return .nobody(soleEditor: true) }
    let responder = window.firstResponder
    if let view = responder as? NSView {
      if view.isDescendant(of: self) {
        if let text = view as? NSTextView { return .ownField(editable: text.isEditable) }
        return .own
      }
      // A field editor of a field elsewhere is the window's: it is inside that field's view tree while it edits.
      var v: NSView? = view
      while let up = v {
        if up is EditorRootView { return .otherEditor }
        v = up.superview
      }
      if let text = view as? NSTextView, text.isEditable { return .foreignText }
      if let field = view as? NSTextField, field.isEditable { return .foreignText }
    }
    let roots = window.contentView.map { [$0] + EditorRootView.subviewsDeep($0) }?.filter { $0 is EditorRootView }.count ?? 1
    return .nobody(soleEditor: roots <= 1)
  }

  private static func subviewsDeep(_ v: NSView) -> [NSView] { v.subviews + v.subviews.flatMap { subviewsDeep($0) } }

  /// True when `event` was an editing shortcut for a text view of this view and was consumed (the layout harness calls it:
  /// a local monitor cannot be driven offscreen).
  func performEditKey(_ event: NSEvent) -> Bool {
    guard let window, event.window === window else { return false }
    let flags = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
    guard let action = EditKeyAction.action(characters: event.charactersIgnoringModifiers,
                                            command: flags.contains(.command), shift: flags.contains(.shift),
                                            option: flags.contains(.option), control: flags.contains(.control))
    else { return false }
    let field = (window.firstResponder as? NSTextView).flatMap { $0.isDescendant(of: self) ? $0 : nil }
    if action == .undo || action == .redo {
      guard EditKeyAction.goesToHistory(action, focus: focus()) else {
        return field?.isEditable ?? false   // a field of ours: consumed (its undo would be the host's); elsewhere: theirs
      }
      return onUndo?(action == .redo) ?? false   // false (an empty history): the host's, as before
    }
    if action == .cancel, !(field?.isEditable ?? false) {
      // Fix I1 (Codex gate I1): a type-in of ours still open while its keyboard is away (SwiftUI's focus pass, a retake
      // pending) takes Escape as if it had the keyboard: cancelled, both phases consumed, never the host's. Codex gate I2:
      // only while the focus is ours or nobody's; a host field or another editor that holds it keeps its Escape (our box
      // then closes through its own blur path).
      let where_ = focus()
      if case .foreignText = where_ { return false }
      if case .otherEditor = where_ { return false }
      // Hardware page 0.2.1: an info text of ours is open (inline, under its title): Escape closes it first, both phases
      // consumed, so Live does not close the plug-in window.
      if InfoHelp.shared.closeAll(owner: self) {   // this editor's texts only (review: two editors)
        escapeTaken = true
        return true
      }
      let open = EditorRootView.subviewsDeep(self).compactMap { $0 as? KnobTypeInNSTextField }.filter(\.isOpen)
      if !open.isEmpty {
        open.forEach { $0.cancelOpen() }
        escapeTaken = true
        return true
      }
      // Fix I1: no box of ours is open, so Escape is the host's. A knob's focus (or selected text) of ours goes first, so
      // the window dispatches the key as it does with nothing of ours focused (Live closes on it).
      if EditKeyAction.escapeFreesFocus(where_) { window.makeFirstResponder(nil) }
      return false
    }
    guard let text = field else { return false }
    if action == .copy {
      guard text.isSelectable else { return false }
      text.copy(nil)
      return true
    }
    // Read-only text (status lines, notices, the Ports page): everything but Copy is the host's.
    guard text.isEditable else { return false }
    switch action {
    case .cut: text.cut(nil)
    case .paste: text.paste(nil)
    case .selectAll: text.selectAll(nil)
    case .undo, .redo: break   // consumed: a field's own undo would be the host's (see the type's comment)
    case .copy: break
    case .cancel:
      // The field editor gets the key as the window would give it (an input method's composition is cancelled
      // first), so the field's `onExitCommand` runs (a knob's type-in drops the draft and closes); the event never
      // reaches the window, the host's key handling or its responders.
      deliveringEscape = true
      text.keyDown(with: event)
      deliveringEscape = false
      escapeTaken = true
    }
    return true
  }
}
#endif
