import SwiftUI

/// The editor's root, created by `RackBridgeViewController`: it observes the state object and hands it to the
/// views below through the environment.
struct RackBridgeRootView: View {
  @ObservedObject var state: RackBridgeState

  var body: some View {
    ContentView().environmentObject(state)
  }
}

/// The pages under the header: the active role's page (titled with the role), the port table, the device, the studio's
/// hardware (M7 Task 18), the calibration.
enum EditorPage: String, CaseIterable, Identifiable {
  case role, ports = "Ports", device = "Device", hardware = "Hardware", calibrate = "Calibrate"
  var id: String { rawValue }
  func title(role: String) -> String { self == .role ? Choices.title(of: role, in: Choices.roles) : rawValue }
}

/// Header (label, role, status, notices) over one of five pages: the active role's (Clock: ports, rate, pulse
/// width; Voice: voices, ports, tables, pitch parameters, routes; CV: the eight slots, routes; Mixer: its outputs and
/// their routes), Ports (who holds what), Device (trim, restart, the inputs, statistics), Hardware (M7 Task 18: the
/// studio's devices, modules and Live's device) and Calibrate (tables, output trim, test level, input trim). Sized for
/// PLUG_WIDTH x PLUG_HEIGHT (600 x 560, config.h; M6); the pages scroll, so PLUG_MIN_WIDTH x PLUG_MIN_HEIGHT
/// (420 x 320) still works.
struct ContentView: View {
  @EnvironmentObject var state: RackBridgeState
  @State private var page: EditorPage = .role

  /// The page, switched with the typed drafts applied first.
  private var pageSwitch: Binding<EditorPage> {
    Binding(get: { page }, set: { p in
      if p != page { state.pendingDrafts.flush() }
      page = p
    })
  }

  var body: some View {
    VStack(spacing: 0) {
      // Typed drafts are applied before the page changes, while their fields still exist (T37: a slew typed and
      // left by switching to Ports was lost).
      HeaderView(page: pageSwitch)
      Divider()
      Group {
        switch page {
        case .role:
          switch state.snapshot?.instance.role {
          case "voice": VoiceView(page: pageSwitch)
          case "cv": CvView()
          case "mixer": MixerView()
          default: ClockView()
          }
        case .ports: PortsView()
        case .device: SettingsView()
        case .hardware: HardwareView()
        case .calibrate: CalibrateView()
        }
      }
      .disabled(!state.editable)
      .environment(\.editEpoch, state.snapshot?.stateLoads ?? 0)   // M6: a state load drops the knobs' and fields' drafts
      .environment(\.restoreEpoch, state.snapshot?.restoreSerial ?? 0)   // fix E: an applied undo drops the knobs' held values
    }
    .frame(minWidth: 420, idealWidth: 600, maxWidth: .infinity, minHeight: 320, idealHeight: 560, maxHeight: .infinity)
    .background(.windowBackground)   // the plug-in view is transparent; hosts differ in what shows through
    .overlay {
      if let text = state.busy { BusyOverlay(text: text) }
    }
  }
}

/// Shown while a command that restarts the audio device runs (the plug-in's main thread blocks meanwhile).
struct BusyOverlay: View {
  let text: String

  var body: some View {
    ZStack {
      Rectangle().fill(.background.opacity(0.5))
      HStack(spacing: 8) {
        ProgressView().controlSize(.small)
        Text(text)
      }
      .padding(.horizontal, 14)
      .padding(.vertical, 10)
      .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 8))
    }
    .accessibilityElement(children: .combine)
  }
}
