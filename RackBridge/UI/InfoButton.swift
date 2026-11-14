import SwiftUI

/// Hardware page 0.2.1: a small "i" button beside a section's or a field's title. Review in Live: it no longer opens a
/// popover (in an editor this narrow any popover covered the row it explained); it shows or hides the explanation
/// inline, under the title (`InfoHelpText`), pushing the content down. A real button: it takes the keyboard focus as any
/// button does, and VoiceOver reads it as "About <title>" with "shown" or "hidden". Its state is the page's
/// (`HardwarePage.helpOpen`, view state). Escape closes every open text first: the editor's key monitor
/// (`EditorRootView.performEditKey`) asks `InfoHelp.closeAll` and consumes the key, so it never reaches Live, which closes
/// the plug-in window on Escape (M6).
struct InfoButton: View {
  @EnvironmentObject var state: RackBridgeState
  let title: String
  let key: String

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
    .onChange(of: open) { _, now in register(now) }
    .onAppear { register(open) }
    .onDisappear { InfoHelp.closed(key) }
  }

  private func register(_ open: Bool) {
    let st = state, k = key
    if open { InfoHelp.opened(k) { [weak st] in st?.setHardwareView { $0.helpOpen.remove(k) } } } else { InfoHelp.closed(k) }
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

/// The info texts open now, each with what closes it: Escape in the editor's window closes them (`EditorRootView`).
@MainActor
enum InfoHelp {
  private static var open: [String: () -> Void] = [:]

  static func opened(_ key: String, close: @escaping () -> Void) { open[key] = close }
  static func closed(_ key: String) { open[key] = nil }

  /// Closes every open info text; true when one was open (the Escape that closed it is consumed).
  static func closeAll() -> Bool {
    guard !open.isEmpty else { return false }
    let closers = Array(open.values)
    open = [:]
    closers.forEach { $0() }
    return true
  }
}
