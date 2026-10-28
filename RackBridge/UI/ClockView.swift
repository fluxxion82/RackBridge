import SwiftUI

/// The Clock role: the three ports (each with its claim error), the rate and the pulse width (the role's two host
/// parameters), and the read-only timing line.
struct ClockView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let rate = Int(kParamRate)
    let width = Int(kParamPulseWidthMs)
    Form {
      Section {
        ForEach(ClockSignal.allCases) { signal in
          PortPicker(signal: signal.rawValue, snapshot: s)
          PortErrorLine(signal: signal.rawValue, snapshot: s)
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
        Picker("Rate", selection: Binding(get: { Int(state.value(rate)) }, set: { state.setParam(rate, Double($0)) })) {
          ForEach(Array(state.rateNames.enumerated()), id: \.offset) { i, name in
            Text(name).tag(i)
          }
        }
        ParamSlider(param: width, title: "Pulse width") { String(format: "%.1f ms", $0) }
        Text(StatusText.timingLine(trimMs: s.config.trimMs, bridge: s.bridge))
          .font(.caption)
          .foregroundStyle(.secondary)
      }
    }
    .formStyle(.grouped)
  }
}
