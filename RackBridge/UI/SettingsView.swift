import SwiftUI

/// The process-wide bridge: audio device, ES-5, trim, Restart audio, and the statistics. Every change here stops
/// and restarts the audio device on the plug-in's main thread (about half a second; the editor shows it busy).
struct SettingsView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let choice = DeviceChoice.options(devices: s.devices, configured: s.config.deviceName)
    Form {
      Section {
        Picker("Device", selection: Binding(get: { choice.selected },
                                            set: { if $0 != choice.selected { state.send(.setDevice($0)) } })) {
          ForEach(Array(choice.options.enumerated()), id: \.offset) { _, o in
            Text(o.title).tag(o.name)
          }
        }
        .disabled(s.devices.isEmpty)
        Toggle("ES-5 on ES-8 out 7", isOn: Binding(get: { s.config.es5Enabled },
                                                   set: { state.send(.setEs5($0)) }))
        LabeledContent("Trim") {
          HStack(spacing: 8) {
            Text(StatusText.trim(state.trimShown))
              .monospacedDigit()
              .foregroundStyle(state.trimDraft == nil ? .primary : Color.orange)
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
        Text("Shared by every RackBridge instance in this process. Live must use the same device.")
          .font(.caption)
          .foregroundStyle(.secondary)
      }

      Section("Status") {
        LabeledContent("Bridge", value: StatusText.statusLine(s.bridge))
        LabeledContent("Live", value: hostLine(s))
        if s.bridge.restartRequested || s.bridge.rewinds > 0 {
          LabeledContent("Rewinds", value: "\(s.bridge.rewinds)\(s.bridge.restartRequested ? " · restart requested" : "")")
        }
        if let e = s.bridge.lastEviction {
          LabeledContent("Last eviction", value: "\(PortTable.displayName(e.port)) from \(e.label): \(e.reason)")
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
      }
    }
    .formStyle(.grouped)
  }

  private func hostLine(_ s: Snapshot) -> String {
    "\(StatusText.sampleRate(s.hostSampleRate)) · block \(s.hostBlockSize) · last \(s.lastBlockFrames) frames"
  }
}
