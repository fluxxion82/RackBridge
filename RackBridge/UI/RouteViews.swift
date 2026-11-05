import SwiftUI

/// The Mod section of the Voice and CV pages (M4 design §8): the active role's routes from the ES-8 inputs and (M5) the
/// role's LFOs and envelopes, Add, and a line on the inputs' state while a route reads one. Everything it shows and
/// enables comes from `ModSection` (UI/Core).
struct ModSectionView: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot

  var body: some View {
    let m = ModSection(snapshot)
    Section {
      ForEach(m.rows) { row in
        RouteRowView(row: row, destinations: m.destinations, sources: m.sources, disabledSources: m.disabledSources)
      }
      HStack(spacing: 8) {
        Button("Add route") {
          if let f = ModSection.newRoute(snapshot) { state.addRoute(f) }
        }
        .controlSize(.small)
        .disabled(!m.canAdd)
        if let c = m.addCaption, !m.rows.isEmpty || c != "no destination" {
          Text(c).font(.caption).foregroundStyle(.secondary)
        }
      }
      if let line = m.inputsLine {
        PanelLineView(line: line).font(.caption)
      }
    } header: {
      Text("Mod")
    } footer: {
      Text(snapshot.instance.role == "cv"
           ? "Each route adds an ES-8 input or a modulator to a slot's level: 1 V in = 10 % of the slot's range x amount, plus the offset; the sum stays within the range."
           : "Each route adds an ES-8 input or a modulator to a voice's pitch (Calibrated: 1 V in = 12 semitones x amount, through the voice's table; Raw: volts after it), its fine tune (1 V = 100 cents) or its Aux output (volts). Switch a route off for a 10 ms fade.")
        .font(.caption)
        .foregroundStyle(.secondary)
    }
    .disabled(snapshot.instanceId == 0)
  }
}

/// One route: on, source, destination, clip light and remove on the first line; amount, offset and slew on the second;
/// a pitch route's mode and quantize on a third (both lines fit 420 pt this way). A note says why it adds nothing.
struct RouteRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: RouteRow
  let destinations: [RouteDestination]
  let sources: [Choice]
  /// Greyed in the source menu (ModSection.disabledSources: a Gate envelope outside a Voice), even when current.
  let disabledSources: Set<Int>

  var body: some View {
    let r = row.route
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 6) {
        Toggle("On", isOn: Binding(get: { r.on }, set: { state.editRoute(id: r.id, RouteFields(on: $0)) }))
          .labelsHidden()
          .toggleStyle(.checkbox)
          .accessibilityLabel("Route \(r.id) on")
          .help("Off: the route's contribution fades out over 10 ms (and in again when switched on).")
        Menu {
          ForEach(sources) { c in
            Button { state.editRoute(id: r.id, RouteFields(source: Int(c.id))) } label: {
              MenuChoiceLabel(title: c.title, marked: Int(c.id) == r.sourceId)
            }
            .disabled(disabledSources.contains(Int(c.id) ?? 0))
          }
        } label: {
          Text(RouteText.shortSource(r.sourceId))
        }
        .fixedSize()
        .help(row.source)
        .accessibilityLabel("Route \(r.id) source")
        .accessibilityValue(row.source)
        Image(systemName: "arrow.right").foregroundStyle(.secondary)
        Menu {
          ForEach(destinations) { d in
            Button { state.editRoute(id: r.id, RouteFields(dest: d.dest, index: d.index)) } label: {
              MenuChoiceLabel(title: d.title, marked: d.dest == r.dest && d.index == r.index)
            }
          }
        } label: {
          Text(row.destination).lineLimit(1)
        }
        .frame(maxWidth: 170, alignment: .leading)
        .accessibilityLabel("Route \(r.id) destination")
        .accessibilityValue(row.destination)
        Spacer(minLength: 4)
        ClipLight(on: row.clip)
        Button { state.removeRoute(id: r.id) } label: { Image(systemName: "minus.circle") }
          .buttonStyle(.borderless)
          .help("Remove the route (its contribution leaves at once; switch it off first for a fade)")
          .accessibilityLabel("Remove route \(r.id)")
      }
      // Each box with its name above it (M4 fixes: the prompt showed only while a box was empty).
      HStack(alignment: .lastTextBaseline, spacing: 6) {
        FieldCaption("Amount") {
          NumberField(title: "Amount", accessibilityTitle: "Route \(r.id) amount", value: r.amount, width: 52) { state.editRoute(id: r.id, RouteFields(amount: $0)) }
        }
        .help("x amount, −2 to +2")
        Text("x").foregroundStyle(.secondary)
        FieldCaption("Offset") {
          NumberField(title: "Offset", accessibilityTitle: "Route \(r.id) offset", value: r.offset, width: 60) { state.editRoute(id: r.id, RouteFields(offset: $0)) }
        }
        .help("Offset in \(row.unit.symbol), within ±\(String(format: "%g", row.unit.maxOffset))")
        Text(row.unit.symbol).foregroundStyle(.secondary)
        FieldCaption("Slew") {
          NumberField(title: "Slew", accessibilityTitle: "Route \(r.id) slew", value: r.slewMs, width: 56) { state.editRoute(id: r.id, RouteFields(slewMs: $0)) }
        }
        .help("Slew in milliseconds, 0–\(Int(RouteLimits.maxSlewMs)); 0 follows the input at once")
        Text("ms").foregroundStyle(.secondary)
      }
      .font(.callout)
      if row.pitch {
        HStack(spacing: 8) {
          Picker("Mode", selection: Binding(get: { r.mode }, set: { state.editRoute(id: r.id, RouteFields(mode: $0)) })) {
            ForEach(Choices.pitchModes) { Text($0.title).tag($0.id) }
          }
          .labelsHidden()
          .fixedSize()
          .help("Calibrated: semitones before the voice's table. Raw: volts after it.")
          Toggle("Quantize", isOn: Binding(get: { r.quantize }, set: { state.editRoute(id: r.id, RouteFields(quantize: $0)) }))
            .toggleStyle(.checkbox)
            .disabled(r.mode == "raw")
            .help("Whole semitones, with hysteresis (Calibrated only)")
        }
        .controlSize(.small)
      }
      if let note = row.note {
        Text(note).font(.caption).foregroundStyle(.orange)
      }
    }
    .padding(.vertical, 2)
  }
}

/// A route's or an output's clip light: red while it clamped within the last second.
struct ClipLight: View {
  let on: Bool

  var body: some View {
    Circle()
      .fill(on ? Color.red : Color.secondary.opacity(0.25))
      .frame(width: 8, height: 8)
      .help(on ? "Clipped: the sum hit the output's limit" : "No clipping")
      .accessibilityLabel(on ? "Clipping" : "Not clipping")
  }
}

/// A route box's name in small type above it (M4 fixes). VoiceOver reads the field's own label, not this.
struct FieldCaption<Content: View>: View {
  let caption: String
  let content: Content
  /// M5 fixes: a disabled field's caption dims with its value (a Text does not on its own).
  @Environment(\.isEnabled) private var enabled

  init(_ caption: String, @ViewBuilder content: () -> Content) {
    self.caption = caption
    self.content = content()
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 1) {
      Text(caption).font(.caption2).foregroundStyle(enabled ? .secondary : .tertiary).accessibilityHidden(true)
      content
    }
  }
}

/// A number typed into a field: Return or leaving the field sends it; anything that is not a number restores the
/// field (OutputTrimFit.reading). The core sends nothing when the value does not change.
struct NumberField: View {
  @EnvironmentObject var state: RackBridgeState
  let title: String
  /// What VoiceOver says; the title when nil.
  var accessibilityTitle: String? = nil
  let value: Double
  let width: CGFloat
  let commit: (Double) -> Void
  @State private var draft: String?
  @State private var draftToken: Int?
  @FocusState private var focused: Bool

  var body: some View {
    // The committed value's own text is no draft (the field editor writes it back after a refused entry, T37).
    TextField(title, text: Binding(get: { draft ?? String(format: "%g", value) },
                                   set: { draft = $0 == String(format: "%g", value) ? nil : $0 }), prompt: Text(title))
      .labelsHidden()
      .textFieldStyle(.roundedBorder)
      .frame(width: width)
      .multilineTextAlignment(.trailing)
      .foregroundStyle(draft == nil ? .primary : Color.orange)
      .focused($focused)
      .onSubmit { commitDraft() }
      .onChange(of: focused) { _, f in if !f { commitDraft() } }
      .onAppear {
        if draftToken == nil { draftToken = state.pendingDrafts.register { commitDraft() } }
      }
      .onDisappear {
        commitDraft()
        if let token = draftToken { state.pendingDrafts.unregister(token) }
        draftToken = nil
      }
      .accessibilityLabel(accessibilityTitle ?? title)
  }

  private func commitDraft() {
    guard let d = draft else { return }
    draft = nil
    if let v = OutputTrimFit.reading(d) { commit(v) }
  }
}

/// The Mixer role (M4 design §1, §8): the eight ES-8 outputs, which ones the Mixer claims, and the routes onto each
/// (four at most). Each claimed output carries the sum of its routes.
struct MixerView: View {
  @EnvironmentObject var state: RackBridgeState
  @State private var releasing: Int?

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let outputs = MixerModel.outputs(s)
    let sources = ModSection.sources(s)
    let disabledSources = ModSection.disabledSources(s)
    let destinations = RouteText.destinations(s)
    Form {
      ModulatorsSectionView(snapshot: s, page: "mixer")   // M5: the Mixer's LFOs and envelopes, above its outputs and their routes
      Section {
        ForEach(outputs) { o in
          HStack(spacing: 8) {
            Toggle("Out \(o.out)", isOn: Binding(get: { o.claimed }, set: { on in
              if !on, !o.routes.isEmpty { releasing = o.out } else { state.setMixerOutput(out: o.out, on: on) }
            }))
            .disabled(!o.enabled)
            Spacer(minLength: 4)
            if o.claimed {
              ClipLight(on: o.clip)
              Button("Add route") {
                if let f = ModSection.newRoute(s, mixerOut: o.out) { state.addRoute(f) }
              }
              .controlSize(.small)
              .disabled(!o.canAdd)
            }
          }
          if let c = o.caption { Text(c).font(.caption).foregroundStyle(.secondary) }
          if let e = o.error {
            Label(e, systemImage: "exclamationmark.circle").font(.caption).foregroundStyle(.red)
          }
          ForEach(o.routes) { row in
            RouteRowView(row: row, destinations: destinations, sources: sources, disabledSources: disabledSources)
              .padding(.leading, 16)
          }
        }
        if let line = ModSection(s).inputsLine {
          PanelLineView(line: line).font(.caption)
        }
      } header: {
        Text("Outputs")
      } footer: {
        VStack(alignment: .leading, spacing: 4) {
          if s.instanceId == 0 {
            Text("This instance has no slot in the bridge and drives nothing.")
          }
          Text("Each output is the sum of its routes in volts (1 V in, or 1 V of a modulator, = 1 V x amount, plus the offset), through the output's trim, within ±10 V.")
        }
        .font(.caption)
        .foregroundStyle(.secondary)
      }
      .disabled(s.instanceId == 0)
    }
    .formStyle(.grouped)
    .confirmationDialog("Release Out \(releasing ?? 0)?",
                        isPresented: Binding(get: { releasing != nil }, set: { if !$0 { releasing = nil } })) {
      Button("Release and remove its routes", role: .destructive) {
        if let o = releasing { state.setMixerOutput(out: o, on: false) }
        releasing = nil
      }
    } message: {
      Text("Its routes are removed with it.")
    }
  }
}

/// The Device page's Inputs section (M4 design §8): the switch, per input its meter, volts, clip light, trim and
/// readers, the notices with Retry or Turn on, and the hint for Live.
struct InputsSectionView: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot

  var body: some View {
    let m = InputsModel(snapshot)
    Section {
      Toggle("ES-8 inputs", isOn: Binding(get: { m.allowed }, set: { state.setInputsAllowed($0) }))
        .help("Off: no route reads the inputs and the audio device opens without them. On: the first route that reads an input turns them on (the audio restarts once; Live may ask for microphone access).")
      ForEach(m.rows) { row in
        VStack(alignment: .leading, spacing: 2) {
          HStack(spacing: 6) {
            Text(row.label).lineLimit(1)
            Spacer(minLength: 4)
            ClipLight(on: row.clip)
            Text(row.volts)
              .monospacedDigit()
              .frame(width: 70, alignment: .trailing)
          }
          InputMeterBar(fraction: row.meter, clip: row.clip)
          Text("\(row.trim) · \(row.readers)")
            .font(.caption)
            .foregroundStyle(.secondary)
            .lineLimit(2)
        }
        .accessibilityElement(children: .combine)
      }
      ForEach(Array(m.lines.enumerated()), id: \.offset) { _, line in
        PanelLineView(line: line).font(.caption)
      }
      if m.retry || m.turnOn {
        HStack {
          if m.retry { Button("Retry") { state.requestInputs() } }
          if m.turnOn { Button("Turn on") { state.requestInputs() } }
        }
        .controlSize(.small)
      }
    } header: {
      Text("Inputs")
    } footer: {
      Text(RouteText.inputsHint)
        .font(.caption)
        .foregroundStyle(.secondary)
    }
  }
}

/// An input's held peak against the ES-8's 10 V.
struct InputMeterBar: View {
  let fraction: Double
  let clip: Bool

  var body: some View {
    GeometryReader { g in
      ZStack(alignment: .leading) {
        Capsule().fill(Color.secondary.opacity(0.2))
        Capsule()
          .fill(clip ? Color.red : Color.accentColor)
          .frame(width: max(0, min(1, fraction)) * g.size.width)
      }
    }
    .frame(height: 4)
    .accessibilityHidden(true)
  }
}

/// The Calibrate page's Trim inputs (M4 design §7): pick the input and the trimmed reference output patched into it,
/// Start (the plug-in sends −4…+4 V, fits and checks at ±3 V, then stores the trim), Cancel; the progress and the
/// result or why it stopped. Start's enabled state and caption follow the plug-in's refusals (`TrimPanelModel`).
struct TrimInputsSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  @State private var input = 1
  @State private var reference = 2

  var body: some View {
    let m = TrimPanelModel(snapshot, input: input, reference: reference)
    Section {
      // One picker per row: side by side, "ES-8 in 1 (Clarett 13)" and the output widened the page past 420 pt.
      Picker("Input", selection: $input) {
        ForEach(m.inputs) { Text($0.title).tag(Int($0.id) ?? 1) }
      }
      .disabled(m.running)
      Picker("Reference", selection: $reference) {
        ForEach(m.references, id: \.out) { r in
          Text("ES-8 out \(r.out)").tag(r.out).selectionDisabled(!r.enabled)
        }
      }
      .disabled(m.running)
      Text(m.patchLine).font(.caption).foregroundStyle(.secondary)
      HStack(spacing: 8) {
        if m.running {
          Button("Cancel") { state.cancelInputTrim() }
        } else {
          Button("Start") { state.startInputTrim(input: input, reference: reference) }
            .disabled(!m.startEnabled)
        }
        if let p = m.progress { Text(p).monospacedDigit() }
        if !m.running, m.turnOn { Button("Turn inputs on") { state.requestInputs() } }
      }
      .controlSize(.small)
      if !m.running, let c = m.startCaption {
        Text("Start: \(c)").font(.caption).foregroundStyle(.secondary)
      }
      ForEach(Array(m.lines.enumerated()), id: \.offset) { _, line in
        PanelLineView(line: line).font(.caption)
      }
    } header: {
      Text("Trim inputs")
    } footer: {
      Text("Patch a DMM-trimmed ES-8 output into the input; RackBridge holds that output for the run (about 5 s) and the routes reading the input at zero. An untrimmed input reads 10 V per full scale.")
        .font(.caption)
        .foregroundStyle(.secondary)
    }
    .disabled(snapshot.instanceId == 0)
    .onAppear {
      // A run started before the page was left and shown again: show its input and output.
      if let i = snapshot.trim.input { input = i }
      if let r = snapshot.trim.reference { reference = r }
    }
  }
}
