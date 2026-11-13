import SwiftUI

/// Hardware page 0.2.1: a small "i" button beside a section's or a field's title that opens a popover with a short text
/// (`HardwareInfo`). A real button: it takes the keyboard focus as any button does (Full Keyboard Access, Tab), and
/// VoiceOver reads it as "About <title>"; hover help alone is neither discoverable nor there for the keyboard. The text
/// wraps at a fixed width. A click outside closes the popover (SwiftUI's popover is transient on macOS), and so does
/// Escape: inside the popover (`onExitCommand`, when it holds the keyboard) and, when the plug-in's window keeps the
/// keyboard, through the editor's key monitor (`EditorRootView.performEditKey` asks `InfoPopovers.closeAll`), which
/// consumes the key so it never reaches Live (Live closes the plug-in window on Escape, M6). The offscreen layout
/// harness never opens it: with `menusInert` it takes no click.
struct InfoButton: View {
  let title: String
  let text: String
  @State private var shown = false
  @State private var id = UUID()
  @Environment(\.menusInert) private var inert

  init(_ title: String, _ text: String) {
    self.title = title
    self.text = text
  }

  var body: some View {
    Button { shown.toggle() } label: {
      Image(systemName: "info.circle")
    }
    .buttonStyle(.borderless)
    .accessibilityLabel("About \(title)")
    .help("About \(title)")
    .allowsHitTesting(!inert)
    .popover(isPresented: $shown, arrowEdge: .bottom) {
      Text(text)
        .font(.callout)
        .multilineTextAlignment(.leading)
        .fixedSize(horizontal: false, vertical: true)
        .frame(width: 280, alignment: .leading)
        .padding(12)
        .onExitCommand { shown = false }
    }
    .onChange(of: shown) { _, open in
      if open { InfoPopovers.opened(id) { shown = false } } else { InfoPopovers.closed(id) }
    }
    .onDisappear {
      shown = false
      InfoPopovers.closed(id)
    }
  }
}

/// The info popovers open now, each with what closes it: Escape in the editor's window closes them (`EditorRootView`).
@MainActor
enum InfoPopovers {
  private static var open: [UUID: () -> Void] = [:]

  static func opened(_ id: UUID, close: @escaping () -> Void) { open[id] = close }
  static func closed(_ id: UUID) { open[id] = nil }

  /// Closes every open info popover; true when one was open (the Escape that closed it is consumed).
  static func closeAll() -> Bool {
    guard !open.isEmpty else { return false }
    let closers = Array(open.values)
    open = [:]
    closers.forEach { $0() }
    return true
  }
}
