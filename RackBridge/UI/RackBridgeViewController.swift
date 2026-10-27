import SwiftUI

// Placeholder controller (Task 14): hosts ContentView and asks for one snapshot. Task 15 adds the state
// object, the snapshot decoding and the parameter views.
@objc class RackBridgeViewController: IPlugCocoaViewController {
  private var hostingController: PlatformHostingController<ContentView>?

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
    self.view = NSView()
  }
  #endif

  override func viewDidLoad() {
    super.viewDidLoad()
    BundleLocator.shared.initialize(with: getBundleID())

    let hosting = PlatformHostingController(rootView: ContentView())
    hostingController = hosting
    view.addSubview(hosting.view)
    hosting.view.pinToSuperviewEdges()

    sendArbitraryMsgFromUI(msgTag: kMsgTagRequestSnapshot, ctrlTag: kNoCtrlTag, msg: nil)
  }

  override func onMessage(_ msgTag: Int, _ ctrlTag: Int, _ msg: Data!) -> Bool {
    return false
  }
}
