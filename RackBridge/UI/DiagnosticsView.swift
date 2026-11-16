import SwiftUI

/// Rack › Diagnostics (instance-and-rack §2.2): the 0.2.1 Device page's Status, read-only and selectable (what a user
/// copies into a report): the bridge's line, Live's line, the alignment, the device lines, the blocks, the rewinds and the
/// last eviction, the counters, the timeline lines, the last restart.
struct DiagnosticsView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let timing = StatusText.timing(s.bridge, s.timeline)
    Form {
      Section {
        StatusRow("Bridge", StatusText.statusLine(s.bridge, refused: s.studio.refused))
        // T16-1: Live's device (its rate and buffer while foreign), then, while foreign, Δ, the Live blocks held and the
        // engine's buffer; the residuals, the device's notices and the tap's error in any state while the bridge reports them.
        StatusRow("Live", StatusText.liveRow(s))
        if let timing {   // v8 (review F9, F1): while the engine runs on another device than Live's
          StatusRow("Aligned", timing.aligned)
        }
        ForEach(Array(StatusText.deviceLines(s.bridge).enumerated()), id: \.offset) { _, line in
          PanelLineView(line: line)
        }
        StatusRow("Blocks", StatusText.blockLine(s))
        if s.bridge.restartRequested || s.bridge.rewinds > 0 {
          StatusRow("Rewinds", "\(s.bridge.rewinds)\(s.bridge.restartRequested ? " · restart requested" : "")")
        }
        if let e = s.bridge.lastEviction {
          StatusRow("Last eviction", "\(PortTable.displayName(e.port, in: s.studio.ports)) from \(e.label): \(e.reason)")
        }
        LazyVGrid(columns: Array(repeating: GridItem(.flexible(), alignment: .leading), count: 4), alignment: .leading, spacing: 8) {
          ForEach(StatusText.counters(s.bridge)) { c in
            VStack(alignment: .leading, spacing: 1) {
              Text(c.value)
                .monospacedDigit()
                .foregroundStyle(c.alarming ? Color.red : Color.primary)
              Text(c.name)
                .font(.caption2)
                .foregroundStyle(.secondary)
            }
          }
        }
        if let timing {   // under the counters: the Live timeline's locks, losses and blocks per cycle (Gate D reads it)
          Text(timing.timeline)
            .font(.caption)
            .foregroundStyle(.secondary)
            .fitsWidth()
            .accessibilityLabel(timing.timeline)
          Text(timing.counters)   // T16-1: losses by reason, Live breaks, outliers (what a user reports)
            .font(.caption)
            .foregroundStyle(.secondary)
            .fitsWidth()
            .accessibilityLabel("Timing counters: \(timing.counters)")
        }
        if let restart = StatusText.lastRestart(s.bridge) {   // Task 15c (GD-3): why the engine last restarted
          Text(restart)
            .font(.caption)
            .foregroundStyle(.secondary)
            .fitsWidth()
            .accessibilityLabel(restart)
        }
      } header: {
        Text("Status")
      } footer: {
        Text("Counts since the last device start; Restart audio (Rack › Audio and timing) clears them. Rewinds and evictions count since the plug-in loaded.")
          .sectionFooter()
      }
    }
    .formStyle(.grouped)
    .textSelection(.enabled)
  }
}

/// Fix F (gate E): a status line, its name and its value. Not a LabeledContent: Live lays one out on a single line at its
/// full width, and the bridge's status line then widened the page past a 420 pt window. The value wraps in what the
/// name leaves (the layout that holds in Live: memory note live-swiftui-layout-debugging).
struct StatusRow: View {
  let title: String
  let value: String

  init(_ title: String, _ value: String) {
    self.title = title
    self.value = value
  }

  var body: some View {
    HStack(alignment: .firstTextBaseline, spacing: 8) {
      Text(title).fixedSize()
      Text(value)
        .foregroundStyle(.secondary)
        .multilineTextAlignment(.trailing)
        .fitsWidth(alignment: .trailing)   // fix G: wraps, asks for no more than the row leaves
    }
    .accessibilityElement(children: .combine)
  }
}
