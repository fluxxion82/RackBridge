import SwiftUI

/// The Rack bar (instance-and-rack §2.3): under the rack header on every rack page while the setup draft is not applied
/// (`RackBar`, UI/Core): the check's line, a refused Apply's text, the instances that lose a port; Revert setup and
/// Apply setup, or in `moved` Use the applied setup and Continue with my changes. Fixed under the header (it does not scroll with
/// the page), plain rows: the lines wrap in the width the buttons leave, at most three lines each (the tooltip has the
/// whole text). Return presses Apply setup only on Edit setup; elsewhere Return in a field commits that field only.
struct RackBarView: View {
  @EnvironmentObject var state: RackBridgeState
  let bar: RackBar
  let place: Place

  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      ForEach(Array(bar.lines.enumerated()), id: \.offset) { _, line in
        Text(line.text)
          .font(.caption)
          .foregroundStyle(RackBarView.color(line.tone))
          .fitsWidth(lines: 3, truncation: .middle)
          .help(line.text)
      }
      HStack(spacing: 8) {
        Spacer(minLength: 0)
        if bar.moved {
          Button(RackBar.useApplied) { state.revertHardware() }
            .fixedSize()
            .help("Drops your unapplied setup changes: the setup the other RackBridge applied is what you edit again.")
          Button(RackBar.keep) { state.rebaseHardware() }
            .fixedSize()
            .help("Keeps your unapplied setup changes. Apply setup then replaces the modules and interfaces the other RackBridge applied.")
        } else {
          Button(RackBar.revert) { state.revertHardware() }
            .fixedSize()
            .disabled(!bar.canRevert)
          Button(RackBar.apply) { state.applyHardware() }
            .fixedSize()
            .disabled(!bar.canApply)
            .keyboardShortcut(place.isSetup ? .defaultAction : nil)
        }
      }
    }
    .padding(.horizontal, 12)
    .padding(.vertical, 6)
    .frame(maxWidth: .infinity, alignment: .leading)
    .background(Color.accentColor.opacity(0.08))
    .disabled(!state.editable)
    .accessibilityElement(children: .contain)
    .accessibilityLabel("Your unapplied setup changes")
  }

  static func color(_ tone: PanelLine.Tone) -> Color {
    switch tone {
    case .normal: return .primary
    case .secondary: return .secondary
    case .warning: return .orange
    case .error: return .red
    }
  }
}
