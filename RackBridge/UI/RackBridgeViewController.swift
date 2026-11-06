import SwiftUI

/// Hosts the SwiftUI editor. iPlug2 calls `onMessage` and `onParamChangeUI` on the main thread, except AU state
/// restores, which `onParamChangeUI` hops to main: snapshots (`kMsgTagSnapshot`) go into `state`, parameter changes
/// too; commands go back as `kMsgTagCommand`, parameter gestures through iPlug2's begin/send/end calls.
@objc class RackBridgeViewController: IPlugCocoaViewController {
  // The callbacks capture `self` weakly: the controller owns the state, and the state owns the closures. They send
  // through `delegated`, so neither a released controller nor one whose delegate was dropped sends anything.
  lazy var state = RackBridgeState(
    beginEdit: { [weak self] idx in self?.delegated?.beginInformHostOfParamChangeFromUI(paramIdx: idx) },
    doEdit: { [weak self] idx, value in
      self?.delegated?.sendParameterValueFromUI(paramIdx: idx, normalizedValue: value)
    },
    endEdit: { [weak self] idx in self?.delegated?.endInformHostOfParamChangeFromUI(paramIdx: idx) },
    sendCommand: { [weak self] data in
      self?.delegated?.sendArbitraryMsgFromUI(msgTag: kMsgTagCommand, ctrlTag: kNoCtrlTag, msg: data)
    },
    requestSnapshot: { [weak self] in
      self?.delegated?.sendArbitraryMsgFromUI(msgTag: kMsgTagRequestSnapshot, ctrlTag: kNoCtrlTag, msg: nil)
    })

  // Set by dropEditorDelegate. iPlug2's send calls dereference the delegate unchecked, so every send goes through
  // `delegated`, which is nil once it is set. Main thread.
  private var delegateGone = false
  private var delegated: RackBridgeViewController? { delegateGone ? nil : self }

  /// Main thread. The plug-in is about to close this editor (RackBridge::CloseEditor, before dropEditorDelegate):
  /// a slider's typed draft still in its field is applied, and an open drag ended, while the sends still reach the
  /// host. Not on the off-main disposal's close (the plug-in is going away).
  @objc func flushPendingEdits() {
    state.flushPendingEdits()
  }

  /// Main thread. The plug-in is done with this editor: forget it, so the view's detach and the state's sends reach
  /// nothing. Runs on every close, right before the plug-in releases the controller (RackBridge::CloseWindow), so a
  /// controller something else keeps alive never sends into a freed plug-in; the plug-in deleted off main with the
  /// editor open (RackBridge::~RackBridge, which queues it to main) is one of those closes.
  @objc func dropEditorDelegate() {
    delegateGone = true
    setEditorDelegate(nil)
  }

  private var hostingController: PlatformHostingController<RackBridgeRootView>?

  override init(nibName nibNameOrNil: PlatformNibName?, bundle nibBundleOrNil: Bundle?) {
    super.init(nibName: nibNameOrNil, bundle: nibBundleOrNil)
  }

  required init?(coder: NSCoder) {
    super.init(coder: coder)
  }

  override init!(editorDelegateAndBundleID editorDelegate: UnsafeMutableRawPointer!, _ bundleID: UnsafePointer<CChar>!) {
    super.init(editorDelegateAndBundleID: editorDelegate, bundleID)
  }

  #if os(macOS)
  override func loadView() {
    // The root view reports leaving its superview or window as kMsgTagEditorDetached; the plug-in decides what it
    // means (the AUv2 closes the editor on it: RackBridge::OnMessage). Weak, and through `delegated`: a released
    // controller, or one whose delegate was dropped, sends nothing.
    let root = EditorRootView()
    root.onDetach = { [weak self] in
      self?.delegated?.sendArbitraryMsgFromUI(msgTag: kMsgTagEditorDetached, ctrlTag: kNoCtrlTag, msg: nil)
    }
    // M6 (design §10.2): ⌘Z / ⇧⌘Z outside a field: the editor's own history (nothing once the delegate is dropped).
    root.onUndo = { [weak self] redo in
      guard let self, self.delegated != nil else { return false }
      return redo ? self.state.redo() : self.state.undo()
    }
    self.view = root
  }
  #endif

  override func viewDidLoad() {
    super.viewDidLoad()
    BundleLocator.shared.initialize(with: getBundleID())

    // The rate's choices as the plug-in names them (InitEnum's display texts), else the built-in list.
    let rate = Int(kParamRate)
    let n = getParameterNumDisplayTexts(rate)
    if n == ClockRateNames.fallback.count {
      state.rateNames = (0..<n).map { getParameterDisplayText(rate, index: $0) }
    }
    // Every parameter's range and step as the plug-in declares them; a degenerate range keeps the built-in scale
    // (the views build slider and stepper ranges from min...max).
    for i in 0..<Int(kNumParams) {
      let scale = ParamScale(min: getParameterMin(i), max: getParameterMax(i), step: getParameterStep(i))
      if scale.max > scale.min { state.scales[i] = scale }
    }

    let hosting = PlatformHostingController(rootView: RackBridgeRootView(state: state))
    #if os(macOS)
    // The host sizes the editor (GetEditorWidth/Height, OnParentWindowResize); the SwiftUI content must not push
    // its own size onto the plug-in view.
    hosting.sizingOptions = []
    #endif
    hostingController = hosting
    view.addSubview(hosting.view)
    hosting.view.pinToSuperviewEdges()

    // OpenWindow marks the editor open before the view loads, so this request is answered; OnUIOpen then sends
    // the parameter values and another snapshot.
    state.requestSnapshot()
  }

  override func onMessage(_ msgTag: Int, _ ctrlTag: Int, _ msg: Data!) -> Bool {
    guard msgTag == kMsgTagSnapshot else { return false }
    if let msg { state.applySnapshot(msg) }
    return true
  }

  // Main, except an AU state restore: IPlugAU::SetState runs on the host's state thread and its OnRestoreState
  // (SendCurrentParamValuesFromDelegate) reaches here there (IPlugAU.cpp:1510, IPlugEditorDelegate.h:152,167-172,
  // IPlugCocoaEditorDelegate.mm:48-54). `state` is main-actor state, so that case hops.
  override func onParamChangeUI(_ paramIdx: Int, _ value: Double) {
    if Thread.isMainThread {
      state.paramChanged(paramIdx, normalized: value)
    } else {
      DispatchQueue.main.async { [weak self] in self?.state.paramChanged(paramIdx, normalized: value) }
    }
  }

  // Deliberately empty. The base forwards `value` to onParamChangeUI as if normalised, but on the AU an automation
  // step arrives plain (SetParamProc -> SendParameterValueFromAPI(plain, false), IPlugAU.cpp:1577; OnTimer ->
  // SendParameterValueFromDelegate(idx, plain, false), IPlugAPIBase.cpp:175). CocoaEditorDelegate always follows
  // this call with IEditorDelegate::SendParameterValueFromDelegate -> OnParamChangeUI(GetNormalized())
  // (IPlugCocoaEditorDelegate.mm:80-84, IPlugEditorDelegate.h:226), on every path (AU timer, state restore,
  // OnUIOpen, IPlugVST3_ControllerBase.h:225-226), so onParamChangeUI still gets the right value.
  override func sendParameterValueFromDelegate(paramIdx: Int, value: Double, isNormalized: Bool) {}

  #if os(macOS)
  /// One line of `key=value` pairs describing the editor's view hierarchy and window, for the diagnostic log.
  /// Read only: no layout is forced. Main thread.
  @objc func layoutReport() -> String {
    func rect(_ r: NSRect) -> String {
      String(format: "%.1f,%.1f,%.1f,%.1f", Double(r.origin.x), Double(r.origin.y), Double(r.size.width), Double(r.size.height))
    }
    func size(_ s: NSSize) -> String {
      String(format: "%.1f,%.1f", Double(s.width), Double(s.height))
    }
    var parts: [String] = []
    parts.append("view=" + rect(view.frame))
    parts.append("viewBounds=" + rect(view.bounds))
    parts.append("viewTAMIC=\(view.translatesAutoresizingMaskIntoConstraints)")
    parts.append("viewMask=\(view.autoresizingMask.rawValue)")
    if let hosting = hostingController {
      parts.append("hosting=" + rect(hosting.view.frame))
      parts.append("hostingFit=" + size(hosting.view.fittingSize))
      parts.append("hostingIntrinsic=" + size(hosting.view.intrinsicContentSize))
      parts.append("hostingSizing=\(hosting.sizingOptions.rawValue)")
    } else {
      parts.append("hosting=none")
    }
    var current = view.superview
    var depth = 1
    while let v = current, depth <= 8 {
      parts.append("super\(depth)=\(String(describing: type(of: v))):" + rect(v.frame))
      current = v.superview
      depth += 1
    }
    if let w = view.window {
      parts.append("window=" + rect(w.frame))
      parts.append("content=" + rect(w.contentView?.frame ?? .zero))
      parts.append("styleMask=\(w.styleMask.rawValue)")
      parts.append("resizable=\(w.styleMask.contains(.resizable))")
      parts.append("minSize=" + size(w.contentMinSize))
      parts.append("maxSize=" + size(w.contentMaxSize))
      parts.append(String(format: "backing=%.1f", Double(w.backingScaleFactor)))
    } else {
      parts.append("window=none")
    }
    return parts.joined(separator: " ")
  }
  #endif
}

#if os(macOS)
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
/// edits), through the same monitor that takes Escape; when it has nothing to send they pass on to the host. Cmd-C is
/// performed on any selectable text view inside this view (read-only selectable text included; copying edits nothing).
/// Every other event passes on untouched, so the host's shortcuts work when no field of ours is edited.
///
/// A mouse-down inside this view that lands outside every text field ends the edit of a field of ours (T37: a click
/// on an empty part of the editor left the slew draft focused and uncommitted): the window's first responder is
/// cleared before the click is dispatched, so the field's focus loss applies its draft. The click itself passes on.
/// This is a click gesture recognizer on this view (it sees clicks on every subview): inside Live neither a local
/// mouse-down monitor nor `NSApp.currentEvent` in `hitTest` sees the click (checked 2026-11-04). The recognizer
/// fires at mouse-up; a click into another field has given it the focus by then and is left alone.
final class EditorRootView: NSView {
  var onDetach: (() -> Void)?
  /// M6: ⌘Z (false) or ⇧⌘Z (true) outside a field; true when the editor's history took the key.
  var onUndo: ((Bool) -> Bool)?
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
      let taken = event.type == .keyUp ? self.takeEscapeUp(event) : self.performEditKey(event)
      return taken ? nil : event
    }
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

  /// True when `event` was an editing shortcut for a text view of this view and was consumed.
  private func performEditKey(_ event: NSEvent) -> Bool {
    guard let window, event.window === window else { return false }
    let flags = event.modifierFlags.intersection(.deviceIndependentFlagsMask)
    guard let action = EditKeyAction.action(characters: event.charactersIgnoringModifiers,
                                            command: flags.contains(.command), shift: flags.contains(.shift),
                                            option: flags.contains(.option), control: flags.contains(.control))
    else { return false }
    let field = (window.firstResponder as? NSTextView).flatMap { $0.isDescendant(of: self) ? $0 : nil }
    if EditKeyAction.goesToHistory(action, editingField: field?.isEditable ?? false) {
      return onUndo?(action == .redo) ?? false   // false (nothing to undo): the host's, as before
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
