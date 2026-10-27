import SwiftUI

/// The Clock role: the three ports (each with its claim error), the rate and the pulse width (the plug-in's two
/// host parameters), and the read-only timing line.
struct ClockView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    Form {
      Section {
        ForEach(ClockSignal.allCases) { signal in
          PortPicker(signal: signal, snapshot: s)
          if let error = s.portErrors[signal.rawValue] {
            let chosen = s.instance.clock[signal].map(PortTable.displayName) ?? "Port"
            Label("\(chosen) not claimed: \(error)", systemImage: "exclamationmark.circle")
              .font(.caption)
              .foregroundStyle(.red)
          }
        }
      } header: {
        Text("Outputs")
      } footer: {
        if s.instanceId == 0 {
          Text("This instance has no slot in the bridge and drives nothing.").font(.caption).foregroundStyle(.secondary)
        }
      }
      .disabled(s.instanceId == 0)

      Section("Clock") {
        Picker("Rate", selection: Binding(get: { state.rateIndex }, set: { state.setRate($0) })) {
          ForEach(Array(state.rateNames.enumerated()), id: \.offset) { i, name in
            Text(name).tag(i)
          }
        }
        LabeledContent("Pulse width") {
          HStack(spacing: 8) {
            Slider(value: Binding(get: { state.pulseWidthMs }, set: { state.setPulseWidth($0) }),
                   in: state.pulseWidthScale.min...state.pulseWidthScale.max) { editing in
              if editing { state.beginPulseWidthGesture() } else { state.endPulseWidthGesture() }
            }
            .labelsHidden()
            Text(String(format: "%.1f ms", state.pulseWidthMs))
              .monospacedDigit()
              .frame(width: 56, alignment: .trailing)
          }
        }
        Text(StatusText.timingLine(trimMs: s.config.trimMs, bridge: s.bridge))
          .font(.caption)
          .foregroundStyle(.secondary)
      }
    }
    .formStyle(.grouped)
  }
}

/// A port menu for one signal: None, the ES-5 gates, the ES-8 outputs. Ports this instance may not claim are
/// listed disabled with the reason (taken by another instance, reserved); the ES-5 gates are left out while the
/// ES-5 is disabled, except a gate that is still chosen.
struct PortPicker: View {
  @EnvironmentObject var state: RackBridgeState
  let signal: ClockSignal
  let snapshot: Snapshot

  var body: some View {
    let chosen = snapshot.instance.clock[signal]
    let rows = PortTable.pickerRows(
      PortTable.rows(ports: snapshot.ports, thisInstance: snapshot.instanceId,
                     es5Enabled: snapshot.config.es5Enabled, signal: signal),
      selected: chosen)
    Picker(signal.title, selection: Binding(get: { chosen }, set: { state.setPort(signal, $0) })) {
      Text("None").tag(String?.none)
      let gates = rows.filter { $0.kind == .es5Gate }
      if !gates.isEmpty {
        Section("ES-5 gates") { items(gates) }
      }
      Section("ES-8 outputs") { items(rows.filter { $0.kind == .es8Out }) }
    }
  }

  private func items(_ rows: [PortRow]) -> some View {
    ForEach(rows) { row in
      Text(row.title).tag(Optional(row.id)).disabled(!row.selectable)
    }
  }
}
