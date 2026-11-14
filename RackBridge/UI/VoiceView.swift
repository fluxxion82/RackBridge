import SwiftUI
#if os(macOS)
import AppKit
#endif

/// The Voice role: mode, voice count and legato; per voice the pitch, gate and (M5) Aux ports and the calibration
/// table; the velocity and mod outputs; the three pitch parameters; the producer's counters; the modulators and routes.
struct VoiceView: View {
  @EnvironmentObject var state: RackBridgeState

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let v = s.instance.voice
    let octave = Int(kParamOctave)
    let bend = Int(kParamBendRange)
    ModulatorScroll { Form {
      Section("Voices") {
        Picker("Mode", selection: Binding(get: { v.mode }, set: { setVoice(mode: $0) })) {
          ForEach(Choices.voiceModes) { Text($0.title).tag($0.id) }
        }
        .pickerStyle(.segmented)
        Stepper("Voices: \(v.voices)", value: Binding(get: { v.voices }, set: { setVoice(voices: $0) }),
                in: 1...VoiceSettings.maxVoices)
        if v.mode == "mono" {
          Toggle("Legato", isOn: Binding(get: { v.legato }, set: { setVoice(legato: $0) }))
            .help("A new note while one is held changes the pitch without a new gate. Off: the gate drops for 1 ms and rises again (retrigger).")
        }
      }

      Section {
        ForEach(1...v.voices, id: \.self) { n in
          // Fix F (gate E): one row of three plain lines. As a LabeledContent (the name and the readout beside the
          // Pitch and Gate menus) Live laid it out on one line at its full width, which at 420 pt widened the page past
          // the window (Gate at x = 421, the labels clipped at the left); this harness's Form stacked it instead. Each
          // line keeps more than 6 % of 420 pt free (Live's wider text; the layout harness's every-page check).
          VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline, spacing: 8) {
              Text("Voice \(n)").fixedSize()
              // M6 (design §11, review B1): what the voice's pitch and Aux outputs carry.
              if let line = OutputVolts.voiceLine(n, s) {
                Text(line)
                  .font(.caption)
                  .monospacedDigit()
                  .foregroundStyle(.secondary)
                  .fitsWidth(ideal: 120, lines: 1, alignment: .trailing)
              }
            }
            HStack(spacing: 8) {
              Text("Pitch").foregroundStyle(.secondary)
              PortMenu(signal: Signal.pitch(n), snapshot: s)
              Text("Gate").foregroundStyle(.secondary)
              PortMenu(signal: Signal.gate(n), snapshot: s)
            }
            .frame(maxWidth: .infinity, alignment: .trailing)
            // The table and Calibrate… on a line of their own: beside the pitch and gate menus the button clipped (and
            // a long table name pushed the row's labels out) at both editor sizes. M5: the Aux port leads that line
            // (beside pitch and gate it pushed the row past 420 pt). The table menu gives way (capped, shortened).
            HStack(spacing: 8) {
              Text("Aux").foregroundStyle(.secondary)
              PortMenu(signal: Signal.aux(n), snapshot: s)
                .help("The voice's Aux output: the Voice aux route destination, in volts (0 V when no route reaches it)")
              TableMenu(voice: n, chosen: v.slots[n - 1].table, names: s.calibrations)
              CalibrateButton(voice: n, snapshot: s)
            }
            .frame(maxWidth: .infinity, alignment: .trailing)
          }
          // The pitch port's own error line (below) says why; the caption would repeat it.
          if s.portErrors[Signal.pitch(n)] == nil, let caption = VoiceCalibration.button(s, voice: n).caption {
            Text("Calibrate voice \(n): \(caption)")
              .font(.caption)
              .foregroundStyle(.secondary)
              .fitsWidth()
          }
          if let note = VoiceCalibration.tableOutputNote(v.slots[n - 1], ports: s.studio.ports) {
            Label(note, systemImage: "exclamationmark.triangle")
              .font(.caption)
              .foregroundStyle(.orange)
              .fitsWidth()
          }
          // Task 17b: the table measured on this port at other volts than the port's now.
          if let note = VoiceCalibration.tableVoltsNote(v.slots[n - 1], ports: s.studio.ports) {
            Label("Voice \(n) table: \(note)", systemImage: "exclamationmark.triangle")
              .font(.caption)
              .foregroundStyle(.orange)
              .fitsWidth()
          }
          PortErrorLine(signal: Signal.pitch(n), snapshot: s)
          PortErrorLine(signal: Signal.gate(n), snapshot: s)
          PortErrorLine(signal: Signal.aux(n), snapshot: s)
          if let e = s.portErrors[Signal.table(n)] {
            Label("Table \(n): \(StatusText.plain(e)); the voice plays Linear", systemImage: "exclamationmark.circle")
              .font(.caption)
              .foregroundStyle(.red)
              .fitsWidth()
          }
        }
        // Fix F: plain rows (the name in what the line leaves, the controls at their size), not LabeledContents: the
        // layout that holds in Live (memory note: live-swiftui-layout-debugging).
        HStack(spacing: 8) {
          Text("Velocity").frame(maxWidth: .infinity, alignment: .leading)
          PortMenu(signal: Signal.velocity, snapshot: s)
          Picker("Range", selection: Binding(get: { v.velocityRange }, set: { setVoice(velocityRange: $0) })) {
            ForEach(Choices.velocityRanges) { Text($0.title).tag($0.id) }
          }
          .labelsHidden()
          .fixedSize()
        }
        PortErrorLine(signal: Signal.velocity, snapshot: s)
        HStack(spacing: 8) {
          Text("Mod").frame(maxWidth: .infinity, alignment: .leading)
          PortMenu(signal: Signal.mod, snapshot: s)
          Picker("Source", selection: Binding(get: { v.modSource }, set: { setVoice(modSource: $0) })) {
            ForEach(Choices.modSources) { Text($0.title).tag($0.id) }
          }
          .labelsHidden()
          .fixedSize()
        }
        PortErrorLine(signal: Signal.mod, snapshot: s)
      } header: {
        Text("Outputs")
      } footer: {
        if s.instanceId == 0 {
          Text("This instance has no slot in the bridge and drives nothing.").sectionFooter()
        }
      }
      .disabled(s.instanceId == 0)

      Section("Pitch") {
        Stepper("Octave: \(Int(state.value(octave)))",
                value: Binding(get: { state.value(octave) }, set: { state.setParam(octave, $0) }),
                in: state.scale(octave).min...state.scale(octave).max, step: 1)
        ParamSlider(param: Int(kParamFine), title: "Fine", readout: .fine)
        Stepper("Bend range: \(Int(state.value(bend))) st",
                value: Binding(get: { state.value(bend) }, set: { state.setParam(bend, $0) }),
                in: state.scale(bend).min...state.scale(bend).max, step: 1)
        Text("Note 60 = 0 V, 1 V per octave (Linear) · notes sounding \(s.producer.activeVoices) · dropped events \(StatusText.count(s.producer.overflow))")
          .font(.caption)
          .foregroundStyle(s.producer.overflow > 0 ? Color.red : Color.secondary)
          .fitsWidth()
      }

      ModulatorsSectionView(snapshot: s, page: "voice")   // M5: the LFOs and envelopes, above the routes that read them
      ModSectionView(snapshot: s)   // M4: the routes from the inputs (M5: and the modulators)
    }
    .formStyle(.grouped) }
  }

  /// One `setVoice` key; the core sends only what differs from the snapshot.
  private func setVoice(mode: String? = nil, legato: Bool? = nil, voices: Int? = nil, velocityRange: String? = nil,
                        modSource: String? = nil) {
    state.setVoice(mode: mode, legato: legato, voices: voices, velocityRange: velocityRange, modSource: modSource)
  }
}

/// The calibration-table menu of one voice: Linear, the library's names, and a chosen name the library does not
/// list (marked missing, disabled; the plug-in's table error shows under the row); last, Manage tables…, which opens
/// the tables page (`Place.tables`).
struct TableMenu: View {
  @EnvironmentObject var state: RackBridgeState
  let voice: Int
  let chosen: String
  let names: [String]

  private static let maxWidth: CGFloat = 220

  /// The menu's pop-up button truncates its title at the end, so the title arrives already shortened in the middle
  /// (C28). The button's chevron and insets take about 36 pt of the frame.
  static func shortened(_ title: String) -> String {
    #if os(macOS)
    let font = NSFont.systemFont(ofSize: NSFont.systemFontSize)
    return MiddleTruncation.fit(title, maxWidth: Double(maxWidth) - 36) { s in
      Double((s as NSString).size(withAttributes: [.font: font]).width)
    }
    #else
    return title
    #endif
  }

  var body: some View {
    let choice = TableChoice.options(names: names, chosen: chosen)
    let current = choice.options.first { $0.id == choice.selected }?.title ?? "Linear"
    Menu {
      ForEach(choice.options) { o in
        Button { state.setTable(voice: voice, name: o.id) } label: {
          MenuChoiceLabel(title: o.title, marked: o.id == choice.selected)
        }
        .disabled(!o.found)
      }
      Divider()
      Button("Manage tables…") { state.go(.tables) }   // instance-and-rack §2.1: the library as a page with Back
    } label: {
      Text(Self.shortened(current)).lineLimit(1)
    }
    // Not fixedSize: a table name may be 64 bytes, wider than the card at 420 pt. Capped and shortened in the
    // middle (the date or run number at a default name's end stays); the full name is the accessibility value and
    // the tooltip.
    // Fix G: with no width proposed it asks for 80 pt, not its title's width (Live laid the line out at that width).
    .frame(minWidth: 0, idealWidth: 80, maxWidth: Self.maxWidth, alignment: .trailing)
    .help(current)
    .accessibilityLabel("Table \(voice)")
    .accessibilityValue(current)
  }
}

/// Calibrate… (design §6). On a Voice row (`opensPage`, the default) it opens the legacy Calibrate page for the voice
/// through `state.go`, which sends `openCalibration`: opening and navigating are one action, and a declined open
/// changes nothing. On that page's own "Calibrate a voice" list (`opensPage` false) it opens the panel in place, as
/// today. Enabled by `VoiceCalibration.button` (UI/Core), which follows the plug-in's own refusals.
struct CalibrateButton: View {
  @EnvironmentObject var state: RackBridgeState
  let voice: Int
  let snapshot: Snapshot
  var opensPage = true

  var body: some View {
    let b = VoiceCalibration.button(snapshot, voice: voice)
    Button("Calibrate…") {
      if opensPage {
        state.go(.calibrate(voice: voice))
      } else {
        state.openCalibration(voice: voice)   // already on the page; a no-op when the panel is open for this voice
      }
    }
    .controlSize(.small)
    .fixedSize()
    .disabled(!b.enabled)
    .help(b.caption ?? "Sweep this voice's pitch output, listen to the oscillator and make a table")
    .accessibilityLabel("Calibrate voice \(voice)")
  }
}
