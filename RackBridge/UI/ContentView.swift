import SwiftUI

/// The editor's root, created by `RackBridgeViewController`: it observes the state object and hands it to the
/// views below through the environment.
struct RackBridgeRootView: View {
  @ObservedObject var state: RackBridgeState

  var body: some View {
    ContentView().environmentObject(state)
  }
}

/// The pages under the header: the active role's page (titled with the role), the port table, the device, the
/// calibration.
enum EditorPage: String, CaseIterable, Identifiable {
  case role, ports = "Ports", device = "Device", calibrate = "Calibrate"
  var id: String { rawValue }
  func title(role: String) -> String { self == .role ? Choices.title(of: role, in: Choices.roles) : rawValue }
}

/// Header (label, role, status, notices) over one of four pages: the active role's (Clock: ports, rate, pulse
/// width; Voice: voices, ports, tables, pitch parameters; CV: the eight slots), Ports (who holds what), Device
/// (audio device, ES-5, trim, restart, statistics) and Calibrate (tables, output trim, test level). Sized for
/// PLUG_WIDTH x PLUG_HEIGHT (520 x 420, config.h); the pages scroll, so PLUG_MIN_WIDTH x PLUG_MIN_HEIGHT
/// (420 x 320) still works.
struct ContentView: View {
  @EnvironmentObject var state: RackBridgeState
  @State private var page: EditorPage = .role

  var body: some View {
    VStack(spacing: 0) {
      HeaderView(page: $page)
      Divider()
      Group {
        switch page {
        case .role:
          switch state.snapshot?.instance.role {
          case "voice": VoiceView()
          case "cv": PlaceholderPage(text: "CV page: Task 20")
          default: ClockView()
          }
        case .ports: PlaceholderPage(text: "Ports page: Task 20")
        case .device: SettingsView()
        case .calibrate: PlaceholderPage(text: "Calibrate page: Task 21")
        }
      }
      .disabled(!state.editable)
    }
    .frame(minWidth: 420, idealWidth: 520, maxWidth: .infinity, minHeight: 320, idealHeight: 420, maxHeight: .infinity)
    .background(.windowBackground)   // the plug-in view is transparent; hosts differ in what shows through
    .overlay {
      if let text = state.busy { BusyOverlay(text: text) }
    }
  }
}

/// A page that has not landed yet (Tasks 20 and 21 replace these).
struct PlaceholderPage: View {
  let text: String

  var body: some View {
    Text(text)
      .foregroundStyle(.secondary)
      .frame(maxWidth: .infinity, maxHeight: .infinity)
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
