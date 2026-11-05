import SwiftUI

/// The Modulators section of the Voice, CV and Mixer pages (M5 design §8), above the routes: LFO 1, LFO 2, Env 1 and
/// Env 2, each with its settings and a live value bar. What each row shows, enables and greys comes from
/// `ModulatorsSection` (UI/Core); every edit goes through EditorCore.setModulator, which sends only what changes.
struct ModulatorsSectionView: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  /// The page's role ("voice", "cv", "mixer"): the rows' edits carry it (ModulatorOrigin), so a draft that commits
  /// after the role changed under the page is discarded.
  let page: String

  var body: some View {
    let m = ModulatorsSection(snapshot, page: page)
    Section {
      ForEach(m.lfos) { LfoRowView(row: $0) }
      ForEach(m.envs) { EnvRowView(row: $0) }
    } header: {
      Text("Modulators")
    } footer: {
      Text(m.footer).font(.caption).foregroundStyle(.secondary)
    }
    .disabled(!m.editable)
  }
}

/// A menu of named choices with the current one marked: `Menu` buttons, not a menu `Picker` (PortMenu's reason:
/// a disabled option stays disabled inside Live's window). An id the editor does not know shows as is. A disabled choice
/// stays disabled when it is the current one (a hand-edited Gate envelope outside a Voice: decision 24), still marked.
struct ChoiceMenu: View {
  let title: String
  let choices: [(choice: Choice, enabled: Bool)]
  let selected: String
  let pick: (String) -> Void

  init(_ title: String, _ choices: [Choice], selected: String, pick: @escaping (String) -> Void) {
    self.init(title, choices.map { ($0, true) }, selected: selected, pick: pick)
  }

  init(_ title: String, _ choices: [(choice: Choice, enabled: Bool)], selected: String, pick: @escaping (String) -> Void) {
    self.title = title
    self.choices = choices
    self.selected = selected
    self.pick = pick
  }

  var body: some View {
    let current = choices.first { $0.choice.id == selected }?.choice.title ?? selected
    Menu(current) {
      ForEach(choices, id: \.choice.id) { c in
        Button { pick(c.choice.id) } label: { MenuChoiceLabel(title: c.choice.title, marked: c.choice.id == selected) }
          .disabled(!c.enabled)
      }
    }
    .fixedSize()
    .accessibilityLabel(title)
    .accessibilityValue(current)
  }
}

/// One LFO: shape and the value bar on the first line; free or synced, the rate (free) and the division (synced) on the
/// second, the one that does not apply greyed; phase, polarity, width (square) and the resets on the third.
struct LfoRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: LfoRow

  private func set(_ f: ModulatorFields) { state.setModulator(kind: .lfo, index: row.index, f, origin: row.origin) }

  var body: some View {
    let l = row.settings
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 6) {
        Text(row.title).frame(width: 44, alignment: .leading)
        ChoiceMenu("\(row.title) shape", ModulatorChoices.shapes, selected: l.shape) { set(ModulatorFields(shape: $0)) }
        // The bar in a frame as wide as the line allows, not after a Spacer (HeaderView's NoticeRow: in Live an HStack
        // with a Spacer laid its other children out at their ideal width and pushed the last one out of view).
        ModulatorValueBarView(bar: row.bar, title: row.title)
          .frame(maxWidth: .infinity, alignment: .trailing)
      }
      // Free or synced leads the rate line (beside "Smooth random" and the bar it pushed the row past 420 pt).
      // Each box with its name above it (FieldCaption, the route rows' M4 fix: a prompt shows only while a box is empty).
      HStack(alignment: .lastTextBaseline, spacing: 6) {
        Picker("\(row.title) timing", selection: Binding(get: { l.rateMode }, set: { set(ModulatorFields(rateMode: $0)) })) {
          ForEach(ModulatorChoices.rateModes) { Text($0.title).tag($0.id) }
        }
        .labelsHidden()
        .pickerStyle(.segmented)
        .fixedSize()
        FieldCaption("Rate") {
          NumberField(title: "Hz", accessibilityTitle: "\(row.title) rate", value: l.rateHz, width: 48) { set(ModulatorFields(rateHz: $0)) }
        }
        .disabled(!row.rateEnabled)
        .help("Free rate, 0.01–100 Hz")
        UnitLabel("Hz").disabled(!row.rateEnabled)
        // Small, as the menus of the other secondary lines (line 3, the envelopes' trigger lines).
        ChoiceMenu("\(row.title) division", ModulatorChoices.divisions, selected: l.division) { set(ModulatorFields(division: $0)) }
          .controlSize(.small)
          .disabled(!row.divisionEnabled)
          .help("Synced to Live's song position (bars of four beats)")
        ChoiceMenu("\(row.title) division kind", ModulatorChoices.divisionKinds, selected: l.divisionKind) {
          set(ModulatorFields(divisionKind: $0))
        }
        .controlSize(.small)
        .disabled(!row.divisionEnabled)
      }
      .font(.callout)
      HStack(alignment: .lastTextBaseline, spacing: 6) {
        FieldCaption("Phase") {
          NumberField(title: "Phase", accessibilityTitle: "\(row.title) phase", value: l.phase, width: 44) { set(ModulatorFields(phase: $0)) }
        }
        .help("Phase offset, 0–360°: where a reset (free) or the bar line (synced) starts the cycle")
        UnitLabel("°")
        ChoiceMenu("\(row.title) polarity", ModulatorChoices.polarities, selected: l.polarity) { set(ModulatorFields(polarity: $0)) }
        FieldCaption("Width") {
          NumberField(title: "Width", accessibilityTitle: "\(row.title) width", value: l.width, width: 40) { set(ModulatorFields(width: $0)) }
        }
        .disabled(!row.widthEnabled)
        .help("Square: the high part of the cycle, 5–95 %")
        UnitLabel("%").disabled(!row.widthEnabled)
        Toggle("Start", isOn: Binding(get: { l.resetOnTransport }, set: { set(ModulatorFields(resetOnTransport: $0)) }))
          .toggleStyle(.checkbox)
          .disabled(!row.resetOnTransportEnabled)
          .accessibilityLabel("\(row.title) restart when Live starts")
          .help("Free: the phase restarts when Live starts")
        if row.resetOnNoteShown {
          Toggle("Note", isOn: Binding(get: { l.resetOnNote }, set: { set(ModulatorFields(resetOnNote: $0)) }))
            .toggleStyle(.checkbox)
            .disabled(!row.resetOnNoteEnabled)
            .accessibilityLabel("\(row.title) restart on a note")
            .help("Free: a note that raises a gate restarts the phase (legato notes do not)")
        }
      }
      .font(.callout)
      .controlSize(.small)
    }
    .padding(.vertical, 2)
  }
}

/// One envelope: trigger and the value bar on the first line; attack, decay, sustain and release (sustain and release
/// greyed for Loop and Grid) and the curve on the second; the trigger's own fields on the third (Input: the input and
/// its threshold; Grid: the division; Loop: restart when Live starts).
struct EnvRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: EnvRow

  private func set(_ f: ModulatorFields) { state.setModulator(kind: .env, index: row.index, f, origin: row.origin) }

  var body: some View {
    let e = row.settings
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 6) {
        Text(row.title).frame(width: 44, alignment: .leading)
        ChoiceMenu("\(row.title) trigger", row.triggers, selected: e.trigger) { set(ModulatorFields(trigger: $0)) }
          .help("Loop: cycles attack and decay. Gate: each voice's gate (Voice only). Input: an ES-8 input above a threshold. Grid: Live's song position.")
        // The bar in a frame as wide as the line allows, not after a Spacer (HeaderView's NoticeRow: in Live an HStack
        // with a Spacer laid its other children out at their ideal width and pushed the last one out of view).
        ModulatorValueBarView(bar: row.bar, title: row.title)
          .frame(maxWidth: .infinity, alignment: .trailing)
      }
      // Each box with its name above it (FieldCaption), as on the LFO rows.
      HStack(alignment: .lastTextBaseline, spacing: 4) {
        FieldCaption("Attack") {
          NumberField(title: "A", accessibilityTitle: "\(row.title) attack", value: e.attackMs, width: 50) { set(ModulatorFields(attackMs: $0)) }
        }
        .help("Attack, 0.5 ms – 30 s")
        FieldCaption("Decay") {
          NumberField(title: "D", accessibilityTitle: "\(row.title) decay", value: e.decayMs, width: 50) { set(ModulatorFields(decayMs: $0)) }
        }
        .help("Decay, 0.5 ms – 30 s")
        FieldCaption("Sustain") {
          NumberField(title: "S", accessibilityTitle: "\(row.title) sustain", value: e.sustain, width: 40) { set(ModulatorFields(sustain: $0)) }
        }
        .disabled(!row.sustainEnabled)
        .help("Sustain, percent of 10 V (Gate and Input)")
        FieldCaption("Release") {
          NumberField(title: "R", accessibilityTitle: "\(row.title) release", value: e.releaseMs, width: 50) { set(ModulatorFields(releaseMs: $0)) }
        }
        .disabled(!row.releaseEnabled)
        .help("Release, 0.5 ms – 30 s (Gate and Input)")
        UnitLabel("ms")
        FieldCaption("Curve") {
          NumberField(title: "Curve", accessibilityTitle: "\(row.title) curve", value: e.curve, width: 40) { set(ModulatorFields(curve: $0)) }
        }
        .help("Curve, −1 (log) … 0 (linear) … +1 (exp), every stage alike")
      }
      .font(.callout)
      switch row.extra {
      case .input:
        HStack(alignment: .lastTextBaseline, spacing: 6) {
          ChoiceMenu("\(row.title) input", (1...RouteLimits.inputs).map { Choice(id: String($0), title: "ES-8 in \($0)") },
                     selected: String(e.input)) { if let n = Int($0) { set(ModulatorFields(input: n)) } }
          UnitLabel("above")
          FieldCaption("Threshold") {
            NumberField(title: "V", accessibilityTitle: "\(row.title) threshold", value: e.thresholdV, width: 48) {
              set(ModulatorFields(thresholdV: $0))
            }
          }
          .help("Threshold, −10…+10 V; it falls 0.2 V below")
          UnitLabel("V")
        }
        .font(.callout)
        .controlSize(.small)
      case .grid:
        HStack(spacing: 6) {
          UnitLabel("Every")
          ChoiceMenu("\(row.title) division", ModulatorChoices.divisions, selected: e.division) { set(ModulatorFields(division: $0)) }
          ChoiceMenu("\(row.title) division kind", ModulatorChoices.divisionKinds, selected: e.divisionKind) {
            set(ModulatorFields(divisionKind: $0))
          }
        }
        .font(.callout)
        .controlSize(.small)
      case .loop:
        Toggle("Restart when Live starts", isOn: Binding(get: { e.resetOnTransport }, set: { set(ModulatorFields(resetOnTransport: $0)) }))
          .toggleStyle(.checkbox)
          .accessibilityLabel("\(row.title) restart when Live starts")
          .font(.callout)
          .controlSize(.small)
      case .none:
        EmptyView()
      }
      if let note = row.note {
        // Wraps in the row's width (NoticeRow's lesson: the text in a frame as wide as the row allows).
        Text(note)
          .font(.caption)
          .foregroundStyle(.orange)
          .fixedSize(horizontal: false, vertical: true)
          .frame(maxWidth: .infinity, alignment: .leading)
      }
    }
    .padding(.vertical, 2)
  }
}

/// A field's unit beside it ("Hz", "%"), secondary, dimmed with the field when it is disabled (a Text does not dim on
/// its own; task 13 review).
struct UnitLabel: View {
  let text: String
  @Environment(\.isEnabled) private var enabled

  init(_ text: String) { self.text = text }

  var body: some View {
    Text(text).foregroundStyle(enabled ? .secondary : .tertiary).fixedSize()
  }
}

/// A generator's live value: a bar over its span growing from 0 V, and the volts beside it.
struct ModulatorValueBarView: View {
  let bar: ModulatorValueBar
  let title: String

  var body: some View {
    HStack(spacing: 4) {
      GeometryReader { g in
        ZStack(alignment: .leading) {
          Capsule().fill(Color.secondary.opacity(0.2))
          if let f = bar.fraction {
            let lo = min(f, bar.zero), hi = max(f, bar.zero)
            Rectangle()
              .fill(Color.accentColor)
              .frame(width: max(1, (hi - lo) * g.size.width))
              .offset(x: lo * g.size.width)
          }
        }
      }
      .frame(width: 56, height: 4)
      Text(bar.text)
        .font(.caption)
        .monospacedDigit()
        .frame(width: 52, alignment: .trailing)
    }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("\(title) value")
    .accessibilityValue(bar.text)
  }
}
