import SwiftUI

/// The calibration page of one voice (instance-and-rack §2.1, §4.1): opened by Calibrate… on its voice row, under the
/// instance header and the Back row. Three states (`CalibratePage`, UI/Core): the panel while the snapshot shows this
/// voice's (`CalibrationPanelView`, every stage, an aborted run with its message included); the plug-in's refusal once
/// one came (latched in `EditorCore.calibrationRequest`); "Opening…" until either. Leaving the page closes the panel
/// (`EditorCore.depart`, run by `go`, `setRole` and `settle`): this view has no cleanup of its own. The panel's Save,
/// Discard and Close end the panel, and the page then goes back to the Voice page (`EditorCore.settle`).
struct CalibratePageView: View {
  @EnvironmentObject var state: RackBridgeState
  let voice: Int
  /// `RackBridgeState.calibrationRequest` (the harness passes each state).
  let request: CalibrationRequest?

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    Form {
      switch CalibratePage.of(voice: voice, request: request, snapshot: s) {
      case .panel:
        if let panel = state.calibrationPanel, panel.stage != .closed {
          CalibrationPanelView(model: panel, snapshot: s)
        }
      case .opening(let text):
        Section {
          HStack(spacing: 8) {
            ProgressView().controlSize(.small)
            Text(text).fitsWidth()
          }
        }
      case .refused(let text):
        Section {
          Label(text, systemImage: "exclamationmark.circle")
            .foregroundStyle(.red)
            .fitsWidth()
        } footer: {
          Text("Calibrate… on the voice's row tries again.").sectionFooter()
        }
      }
    }
    .formStyle(.grouped)
  }
}
