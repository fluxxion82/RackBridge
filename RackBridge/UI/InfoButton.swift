import SwiftUI

/// Hardware page 0.2.1: a small "i" button beside a section's or a field's title. Review in Live: it no longer opens a
/// popover (in an editor this narrow any popover covered the row it explained); it shows or hides the explanation
/// inline, under the title (`InfoHelpText`), pushing the content down. A real button: it takes the keyboard focus as any
/// button does, and VoiceOver reads it as "About <title>" with "shown" or "hidden". Its state is the page's
/// (`HardwarePage.helpOpen`, view state). Escape closes every open text first: the editor's key monitor
/// (`EditorRootView.performEditKey`) asks `InfoHelp.shared.closeAll(owner:)` for its own editor and consumes the key, so it never reaches Live, which closes
/// the plug-in window on Escape (M6).
struct InfoButton: View {
  @EnvironmentObject var state: RackBridgeState
  let title: String
  let key: String
  /// Review: this button's own token in the editor's registrations (its retired state with it), and the editor that
  /// owns it.
  @State private var token = HelpToken()
  @State private var owner = OwnerBox()

  /// `key`: the text's key in `HardwarePage.helpOpen` (the section's title when omitted).
  init(_ title: String, key: String? = nil) {
    self.title = title
    self.key = key ?? title
  }

  var body: some View {
    let open = state.hardware.helpOpen.contains(key)
    Button { state.setHardwareView { $0.toggleHelp(key) } } label: {
      Image(systemName: open ? "info.circle.fill" : "info.circle")
    }
    .buttonStyle(.borderless)
    .accessibilityLabel("About \(title)")
    .accessibilityValue(open ? "shown" : "hidden")
    .help("About \(title)")
    .background(OwnerProbe { found in
      owner.object = found
      register(state.hardware.helpOpen.contains(key))
    })
    .onChange(of: open) { _, now in register(now) }
    .onAppear {
      InfoHelp.shared.revive(token)
      register(open)
    }
    .onDisappear { InfoHelp.shared.retire(token) }   // a late probe callback cannot register it again
  }

  /// Registered under its own id with its editor while open (never under the title: review, two editors).
  private func register(_ open: Bool) {
    guard open, let o = owner.object else { InfoHelp.shared.closed(token); return }
    let st = state, k = key
    InfoHelp.shared.opened(token, owner: o) { [weak st] in st?.setHardwareView { $0.helpOpen.remove(k) } }
  }
}

/// The editor a button belongs to, found once it is in a window.
private final class OwnerBox {
  weak var object: AnyObject?
}

/// Finds the owning editor's root view (`EditorRootView`) above it, else its window (the layout harness has no root).
private struct OwnerProbe: NSViewRepresentable {
  let found: (AnyObject?) -> Void

  func makeNSView(context: Context) -> ProbeView {
    let v = ProbeView()
    v.found = found
    return v
  }

  func updateNSView(_ v: ProbeView, context: Context) { v.found = found }

  /// Dismantled: no callback any more.
  static func dismantleNSView(_ v: ProbeView, coordinator: ()) { v.found = nil }

  final class ProbeView: NSView {
    var found: ((AnyObject?) -> Void)?

    override func viewDidMoveToWindow() {
      super.viewDidMoveToWindow()
      // Detached: no owner (checked before the ancestor walk, which still finds the editor's root while detaching).
      guard window != nil else { found?(nil); return }
      var up = superview
      while let v = up {
        if v is EditorRootView { found?(v); return }
        up = v.superview
      }
      found?(window)
    }
  }
}

/// The explanation an `InfoButton` shows: wrapped secondary text under its title, while it is open.
struct InfoHelpText: View {
  @EnvironmentObject var state: RackBridgeState
  let key: String
  let text: String

  var body: some View {
    if state.hardware.helpOpen.contains(key) {
      Text(text)
        .font(.caption)
        .foregroundStyle(.secondary)
        .multilineTextAlignment(.leading)
        .fitsWidth()
        .frame(maxWidth: .infinity, alignment: .leading)
    }
  }
}

/// The process's registrations of open info texts, each scoped to its editor (`HelpClosers`, UI/Core).
@MainActor
enum InfoHelp {
  static let shared = HelpClosers()
}
