import SwiftUI

/// The editor's root, created by `RackBridgeViewController`: it observes the state object and hands it to the
/// views below through the environment.
struct RackBridgeRootView: View {
  @ObservedObject var state: RackBridgeState

  var body: some View {
    ContentView().environmentObject(state)
  }
}

/// Two levels in one window (instance-and-rack §2): the instance (its header over the role page, or with its Back row
/// over a voice's calibration page or the calibration tables) and the rack (its header over the hub or a legacy page
/// opened from it). Sized for PLUG_WIDTH x PLUG_HEIGHT (600 x 560); every page scrolls, so 420 x 320 works.
struct ContentView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let place = state.place
    VStack(spacing: 0) {
      if place.isRack {
        RackHeader(place: place)
      } else {
        InstanceHeader()
        if place != .role { InstanceBackRow(place: place) }
      }
      Divider()
      Group {
        switch place {
        case .role:
          switch state.snapshot?.instance.role {
          case "voice": VoiceView()
          case "cv": CvView()
          case "mixer": MixerView()
          default: ClockView()
          }
        case .calibrate(let v): CalibratePageView(voice: v, request: state.calibrationRequest)
        case .tables: TablesView()
        case .rack: RackHubView()
        case .jack: RackHubView()   // phase C Task 3 gives the jack its page; nothing opens it before
        case .legacy(.device, _): SettingsView()
        case .legacy(.hardware, _): HardwareView()
        }
      }
      .id(place)   // §4.1 step 4: no view state carried from one place to the next
      .disabled(!state.editable)
      .environment(\.editEpoch, state.snapshot?.stateLoads ?? 0)   // M6: a state load drops the knobs' and fields' drafts
      .environment(\.restoreEpoch, state.snapshot?.restoreSerial ?? 0)   // fix E: an applied undo drops the knobs' held values
    }
    .frame(minWidth: 420, idealWidth: 600, maxWidth: .infinity, minHeight: 320, idealHeight: 560, maxHeight: .infinity)
    .background(.windowBackground)   // the plug-in view is transparent; hosts differ in what shows through
    .overlay {
      if let text = state.busy { BusyOverlay(text: text) }   // over both levels, headers included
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
