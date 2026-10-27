import SwiftUI

/// The editor's root, created by `RackBridgeViewController`: it observes the state object and hands it to the
/// views below through the environment.
struct RackBridgeRootView: View {
  @ObservedObject var state: RackBridgeState

  var body: some View {
    ContentView().environmentObject(state)
  }
}

/// The two pages under the header.
enum EditorPage: String, CaseIterable, Identifiable {
  case clock = "Clock"
  case device = "Device"
  var id: String { rawValue }
}

/// Header (label, role, status, notices) over the Clock page (ports, rate, pulse width) or the Device page
/// (audio device, ES-5, trim, restart, statistics). Sized for PLUG_WIDTH x PLUG_HEIGHT (520 x 420, config.h); the
/// pages scroll, so PLUG_MIN_WIDTH x PLUG_MIN_HEIGHT (420 x 320) still works.
struct ContentView: View {
  @EnvironmentObject var state: RackBridgeState
  @State private var page: EditorPage = .clock

  var body: some View {
    VStack(spacing: 0) {
      HeaderView(page: $page)
      Divider()
      Group {
        switch page {
        case .clock: ClockView()
        case .device: SettingsView()
        }
      }
      .disabled(state.snapshot == nil || state.busy != nil)
    }
    .frame(minWidth: 420, idealWidth: 520, maxWidth: .infinity, minHeight: 320, idealHeight: 420, maxHeight: .infinity)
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
