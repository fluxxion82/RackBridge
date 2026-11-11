import SwiftUI

/// The process-wide bridge: audio device, ES-5, trim, Restart audio, the ES-8 inputs (M4), and the statistics. Every change here stops
/// and restarts the audio device on the plug-in's main thread (about half a second; the editor shows it busy).
struct SettingsView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    // Schema 7: the picker and the ES-5 switch stay until the Hardware page (Task 18): the detected devices' names, the
    // studio's first device, and whether the studio has an ES-5 module.
    let choice = DeviceChoice.options(devices: s.devices.map(\.name), configured: s.studio.devices.first?.name ?? "")
    let timing = StatusText.timing(s.bridge, s.timeline)
    Form {
      Section {
        Picker("Device", selection: Binding(get: { choice.selected },
                                            set: { if $0 != choice.selected { state.send(.setDevice($0)) } })) {
          ForEach(Array(choice.options.enumerated()), id: \.offset) { _, o in
            Text(o.title).tag(o.name)
          }
        }
        .disabled(s.devices.isEmpty)
        Toggle("ES-5 on ES-8 out 7", isOn: Binding(get: { s.hasEs5 },
                                                   set: { state.send(.setEs5($0)) }))
          .help("Encodes the ES-5's eight gates in the signal on ES-8 out 7. Off: out 7 is a plain CV/gate output, and an ES-5 still cabled to it reacts to whatever is sent there (unplug it, or expect its LEDs to follow the signal).")
        LabeledContent("Trim") {
          HStack(spacing: 8) {
            Text(StatusText.trim(state.trimShown))
              .monospacedDigit()
              .padding(.horizontal, 3)
              // M6 (review B3): a trim not yet applied is tinted, as a typed draft; orange is for warnings.
              .background(RoundedRectangle(cornerRadius: 4).fill(Color.accentColor.opacity(state.trimDraft == nil ? 0 : 0.18)))
            Stepper("Trim", value: Binding(get: { state.trimShown }, set: { state.trimDraft = TrimMs.clamped($0) }),
                    in: -TrimMs.limit...TrimMs.limit, step: TrimMs.step)
              .labelsHidden()
            Button("Apply") { state.applyTrim() }
              .disabled(state.trimDraft == nil)
          }
        }
        LabeledContent("Audio") {
          Button("Restart audio") { state.send(.restart) }
        }
      } header: {
        Text("Audio device")
      } footer: {
        Text("Shared by every RackBridge instance in this process. Live must use the same device.").sectionFooter()
      }

      InputsSectionView(snapshot: s)   // M4: the ES-8 inputs

      Section {
        StatusRow("Bridge", StatusText.statusLine(s.bridge))
        if let timing {   // v8 (review F9, F1): while the engine runs on another device than Live's
          StatusRow("Aligned", timing.aligned)
        }
        StatusRow("Live", StatusText.sampleRate(s.hostSampleRate))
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
        }
      } header: {
        Text("Status")
      } footer: {
        Text("Counts since the last device start; Restart audio clears them. Rewinds and evictions count since the plug-in loaded.")
          .sectionFooter()
      }
    }
    .formStyle(.grouped)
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
