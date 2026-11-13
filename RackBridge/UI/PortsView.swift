import SwiftUI

/// Every output port of the studio and who holds it (schema 7's `studio.ports`; read-only: the pickers on the role pages
/// change claims), by module (Task 17b: `PortTable.pages`; 0.2.1: under "On <interface>" only with several interfaces),
/// each level port with its range.
/// A test level armed on the Calibrate page shows as role "calibrate", signal "Test" while it is held.
struct PortsView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let pages = PortTable.pages(ports: s.studio.ports, devices: s.studio.devices, thisInstance: s.instanceId)
    Form {
      Section {
        // Hardware page 0.2.1: the page is read-only; one line says where jacks and hardware are changed.
        Text(HardwareInfo.portsLine).font(.caption).foregroundStyle(.secondary).fitsWidth()
        // No spacing between cells: each cell paints its part of the row's band, rounded at the row's ends.
        Grid(alignment: .leading, horizontalSpacing: 0, verticalSpacing: 2) {
          GridRow {
            Text("Port").cell(.none, at: .first); Text("Held by").cell(.none)
            Text("Role").cell(.none); Text("Signal").cell(.none, at: .last)
          }
          .font(.caption)
          .foregroundStyle(.secondary)
          ForEach(Array(pages.enumerated()), id: \.offset) { _, page in
            // 0.2.1: no interface heading with one interface; "On <interface>" in the secondary style with several.
            if let heading = page.heading {
              GridRow {
                // Unsized: a heading spans the row without widening the columns (a device's name widened the page).
                Text(heading).font(.caption).foregroundStyle(.secondary).padding(.top, 6).lineLimit(1)
                  .frame(maxWidth: .infinity, alignment: .leading).gridCellColumns(4).gridCellUnsizedAxes(.horizontal)
              }
            }
            ForEach(Array(page.modules.enumerated()), id: \.offset) { _, module in
              GridRow {
                // 0.2.1: the module headings are the groups' headings now (the interface's is gone or secondary).
                Text(module.module).font(.subheadline).fontWeight(.semibold).padding(.top, 4).lineLimit(1)
                  .frame(maxWidth: .infinity, alignment: .leading).gridCellColumns(4).gridCellUnsizedAxes(.horizontal)
              }
              ForEach(module.rows) { r in
                let tint = PortTable.tint(for: r)
                GridRow {
                  // The jack under its module's heading ("out 1" under "ES-3"), its range under it in small type: the
                  // full label and range on one line widened the page past 420 pt with a generic interface's labels.
                  let parts = r.name.components(separatedBy: " · ")
                  let jack = parts[0].hasPrefix(r.group + " ") ? String(parts[0].dropFirst(r.group.count + 1)) : parts[0]
                  VStack(alignment: .leading, spacing: 0) {
                    Text(jack).fontWeight(r.mine ? .semibold : .regular)
                    if parts.count > 1 { Text(parts.dropFirst().joined(separator: " · ")).font(.caption2).foregroundStyle(.secondary) }
                  }
                  .cell(tint, at: .first)
                  Text(r.note ?? r.holder).foregroundStyle(r.note == nil ? .primary : .secondary).cell(tint)
                  Text(Choices.title(of: r.role, in: Choices.roles + [Choice(id: "calibrate", title: "Calibrate")]))
                    .cell(tint)
                  Text(r.signal).cell(tint, at: .last)
                }
              }
            }
          }
        }
        .textSelection(.enabled)
        // Fix G: the legend on two lines of three; on one line it asked for 345 pt, past what 420 pt leaves in Live.
        let legend = PortTable.Tint.legend
        VStack(alignment: .leading, spacing: 4) {
          ForEach([Array(legend.prefix(3)), Array(legend.dropFirst(3))], id: \.self) { line in
            HStack(spacing: 12) {
              ForEach(line, id: \.self) { t in
                HStack(spacing: 4) {
                  RoundedRectangle(cornerRadius: 3).fill(t.color).frame(width: 12, height: 12)
                  Text(t.title)
                }
              }
            }
          }
        }
        .font(.caption)
        .foregroundStyle(.secondary)
      } header: {
        Text("Ports")
      } footer: {
        Text("Every output of the setup, by interface and module, across every RackBridge instance in this process. Bold: held by this instance. Rows are tinted by what holds the port; free ports stay plain.")
          .sectionFooter()
      }
    }
    .formStyle(.grouped)
  }
}

extension PortTable.Tint {
  /// System colours, which adapt to light and dark mode, kept faint so the text stays readable.
  var color: Color {
    switch self {
    case .none: return .clear
    case .voice: return Color.blue.opacity(0.18)
    case .clock: return Color.orange.opacity(0.22)
    case .cv: return Color.green.opacity(0.18)
    case .test: return Color.purple.opacity(0.20)
    case .reserved: return Color.gray.opacity(0.22)
    case .other: return Color.teal.opacity(0.18)
    }
  }
}

/// Where a cell sits in its row: the first and last cells round the band's ends.
private enum CellEdge { case first, middle, last }

private extension View {
  /// One cell of a tinted Ports row: padded, filling its column, painted with the row's tint.
  func cell(_ tint: PortTable.Tint, at edge: CellEdge = .middle) -> some View {
    let r: CGFloat = 4
    return padding(.vertical, 2)
      .padding(.leading, edge == .first ? 6 : 0)
      .padding(.trailing, 12)
      .frame(maxWidth: .infinity, alignment: .leading)
      .background(
        UnevenRoundedRectangle(topLeadingRadius: edge == .first ? r : 0, bottomLeadingRadius: edge == .first ? r : 0,
                               bottomTrailingRadius: edge == .last ? r : 0, topTrailingRadius: edge == .last ? r : 0)
          .fill(tint.color)
      )
  }
}
