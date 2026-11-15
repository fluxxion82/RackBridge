import SwiftUI

/// The calibration tables (instance-and-rack §2.1): opened by "Manage tables…" in a voice row's table menu, under the
/// instance header and the Back row ("Calibration tables"). Import, delete, rescan; a selected table's curve and summary.
/// The 0.2.1 Calibrate page's "Calibration tables" section, moved with its delete confirmation; leaving sends nothing.
struct TablesView: View {
  @EnvironmentObject var state: RackBridgeState
  /// The table whose Delete was pressed, while its confirmation is up.
  @State private var deleting: String?
  /// The name shown in the dialog's title; kept after `deleting` clears so the title never empties while it animates out.
  @State private var deleteName = ""

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    Form {
      Section {
        if s.calibrations.isEmpty {
          Text("No calibration tables. Import a Silent Way calibration file, or copy files into the folder and press Rescan.")
            .font(.caption)
            .foregroundStyle(.secondary)
            .fitsWidth()
        }
        ForEach(s.calibrations, id: \.self) { name in
          let selected = s.calibration.library?.name == name
          // A plain row (fix F): the name takes what the line leaves, shortened in the middle (a name may be 64 bytes,
          // wider than 420 pt); Delete at its size. As a LabeledContent (0.2.1) a long name pushed the row past 420 pt.
          HStack(spacing: 8) {
            // Selecting shows the table's curve and summary below the list, or "imported" (design §6).
            Button { state.selectCalibration(selected ? nil : name) } label: {
              MenuChoiceLabel(title: name, marked: selected)
                .lineLimit(1)
                .truncationMode(.middle)
                .frame(minWidth: 0, idealWidth: TextWidth.ideal, maxWidth: .infinity, alignment: .leading)
            }
            .buttonStyle(.plain)
            .help(name)
            Button("Delete") { deleteName = name; deleting = name }
              .controlSize(.small)
              .fixedSize()
          }
        }
        if let table = s.calibration.library {
          let detail = LibraryTableModel(table, ports: s.studio.ports)
          if !detail.imported, !detail.curve.isEmpty { CalibrationCurveView(points: detail.curve) }
          // By offset: two equal lines would repeat an id.
          ForEach(Array(detail.lines.enumerated()), id: \.offset) {
            Text($0.element).font(.caption).foregroundStyle(.secondary).fitsWidth()
          }
        }
        HStack {
          // The prompt runs modally on the main thread: never open it while a restart is running.
          Button("Import…") {
            if let file = CalibrationImportPrompt.run() { state.send(.importCalibration(path: file.path, name: file.name)) }
          }
          .disabled(!state.editable)
          Button("Rescan") { state.send(.rescanCalibrations) }
        }
      } footer: {
        Text("Silent Way format, one line per MIDI note. Each voice plays the calibration table chosen in its row's menu; Calibrate… on a voice row makes one. Select a table to see its curve.")
          .sectionFooter()
      }
    }
    .formStyle(.grouped)
    // On the Form, not the Section: a modifier on a Section inside a Form applies per row, so the dialog sits on the Form.
    .confirmationDialog("Delete \"\(deleteName)\"?",
                        isPresented: Binding(get: { deleting != nil }, set: { if !$0 { deleting = nil } })) {
      Button("Delete", role: .destructive) {
        if let n = deleting { state.send(.deleteCalibration(n)) }
        deleting = nil
      }
    } message: {
      Text("Voices using it play Linear until another calibration table is chosen.")
    }
  }
}
