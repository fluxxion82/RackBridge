import SwiftUI

/// The rack's first page in phases A and B (instance-and-rack §5): one row per page the rack holds for now, each opening
/// today's page unchanged (a legacy place entered from the rack; its Back returns here). Plain rows: the title, one line
/// under it, a chevron.
struct RackHubView: View {
  @EnvironmentObject var state: RackBridgeState

  struct Row: Identifiable {
    let page: Place.LegacyPage
    let line: String
    var id: Place.LegacyPage { page }
  }

  static let rows = [
    Row(page: .ports, line: "Which instance holds each output."),
    Row(page: .hardware, line: "The audio interface, its modules and the interface Live plays on."),
    Row(page: .device, line: "Timing trim, the inputs, Restart audio and the bridge's status."),
    Row(page: .calibrate, line: "A DMM trim per output, and the inputs' trim against a trimmed output."),
  ]

  var body: some View {
    Form {
      Section {
        ForEach(Self.rows) { row in
          Button { state.go(.legacy(row.page, from: .rack)) } label: {
            HStack(spacing: 8) {
              VStack(alignment: .leading, spacing: 2) {
                Text(row.page.title)
                Text(row.line)
                  .font(.caption)
                  .foregroundStyle(.secondary)
                  .fixedSize(horizontal: false, vertical: true)
              }
              // Fix G's rule: asked with nothing proposed, the line wraps rather than reporting its one-line width.
              .frame(minWidth: 0, idealWidth: 240, maxWidth: .infinity, alignment: .leading)
              Image(systemName: "chevron.right").foregroundStyle(.secondary)
            }
            .contentShape(Rectangle())
          }
          .buttonStyle(.plain)
          .accessibilityLabel(row.page.title)
          .accessibilityHint(row.line)
        }
      }
    }
    .formStyle(.grouped)
  }
}
