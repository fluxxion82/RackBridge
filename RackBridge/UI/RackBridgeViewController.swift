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
    // Fix E (review 17-18 #2): an edit makes the plug-in window key (Live's clicks do not), so ⌘Z comes here.
    state.onEdit = { [weak root] in root?.editorEdited() }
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
