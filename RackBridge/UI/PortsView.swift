import SwiftUI

/// Every logical port and who holds it, in registry order (read-only; the pickers on the role pages change claims).
/// A test level armed on the Calibrate page shows as role "calibrate", signal "Test" while it is held.
struct PortsView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let rows = PortTable.listing(ports: s.ports, thisInstance: s.instanceId, es5Enabled: s.config.es5Enabled)
    Form {
      Section {
        Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 4) {
          GridRow {
            Text("Port"); Text("Held by"); Text("Role"); Text("Signal")
          }
          .font(.caption)
          .foregroundStyle(.secondary)
          ForEach(rows) { r in
            GridRow {
              Text(r.name).fontWeight(r.mine ? .semibold : .regular)
              Text(r.note ?? r.holder).foregroundStyle(r.note == nil ? .primary : .secondary)
              Text(Choices.title(of: r.role, in: Choices.roles + [Choice(id: "calibrate", title: "Calibrate")]))
              Text(r.signal)
            }
          }
        }
        .textSelection(.enabled)
      } header: {
        Text("Ports")
      } footer: {
        Text("ES-8 outputs 1–8 and ES-5 gates 1–8 across every RackBridge instance in this process. Bold: held by this instance.")
          .font(.caption)
          .foregroundStyle(.secondary)
      }
    }
    .formStyle(.grouped)
  }
}
