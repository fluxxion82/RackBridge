import SwiftUI

/// The Routes section of the Voice and CV pages (M4 design §8; M6 design §8): the active role's routes from the ES-8
/// inputs and the role's LFOs and envelopes, Add route (a menu of sources, M6) with the count, and a line on the inputs'
/// state while a route reads one. Everything it shows and enables comes from `ModSection` (UI/Core).
struct ModSectionView: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot

  var body: some View {
    let m = ModSection(snapshot)
    let sources = ModSection.addSources(snapshot)
    Section {
      ForEach(m.rows) { row in
        RouteRowView(row: row, origin: ModulatorOrigin(snapshot), destinations: m.destinations, sources: sources)
      }
      HStack(spacing: 8) {
        AddRouteMenu(snapshot: snapshot, enabled: m.canAdd, mixerSlot: nil)
        Text(m.countText).font(.caption).foregroundStyle(.secondary).monospacedDigit()
        if let c = m.addCaption, !m.rows.isEmpty || c != "no destination" {
          Text(c).font(.caption).foregroundStyle(.secondary).fitsWidth(ideal: 120, lines: 1)
        }
      }
      if let line = m.inputsLine {
        PanelLineView(line: line).font(.caption)
      }
    } header: {
      Text(ModSection.title)
    } footer: {
      Text(snapshot.instance.role == "cv" ? ModSection.cvFooter : ModSection.voiceFooter).sectionFooter()
    }
    .disabled(snapshot.instanceId == 0)
  }
}

/// M6 (design §8.1): Add route as a menu of the role's sources, each with its summary ("LFO 1 · Sine 2.00 Hz"). The route
/// is born pointing at that source, onto the role's first destination (`mixerSlot` on the Mixer page), switched off.
struct AddRouteMenu: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  let enabled: Bool
  let mixerSlot: Int?

  var body: some View {
    Menu("Add route") {
      ForEach(ModSection.addSources(snapshot), id: \.choice.id) { c in
        Button(c.choice.title) {
          if let f = ModSection.newRoute(snapshot, source: c.choice.id, mixerSlot: mixerSlot) { state.addRoute(f) }
        }
        .disabled(!c.enabled)
      }
    }
    .controlSize(.small)
    .fixedSize()
    .disabled(!enabled)
    .help("A new route starts switched off: set its depth, then switch it on")
  }
}

/// One route (M6 design §8): on, the source (its summary, and for a modulator an arrow that opens its row), the
/// destination and remove on the first line; the Depth and Offset knobs in the destination's unit and the slew on the
/// second (the depth's readout red while the route clipped within the last second); a pitch route's mode and quantize
/// on a third. A note says why it adds nothing.
struct RouteRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: RouteRow
  /// The page's role, the slot and the state-load count the row was drawn at: its edits carry it (M6: a draft committed
  /// after a state load is discarded, Codex plan round 1 #3).
  let origin: ModulatorOrigin
  let destinations: [RouteDestination]
  /// Fix H2: Add route's menu (`ModSection.addSources`: generators first, with their summaries, greyed as there); the
  /// row's own source stays enabled (`ModSection.rowSources`).
  let sources: [(choice: Choice, enabled: Bool)]

  var body: some View {
    let r = row.route
    let d = row.depth
    // Fix D (Codex gate 4 #1): the knobs' unit: a change drops what they hold in the old one.
    let unit = "\(r.dest) \(r.mode) \(r.source) \(d.bipolar)"
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 6) {
        Toggle("On", isOn: Binding(get: { r.on }, set: { state.editRoute(id: r.id, RouteFields(on: $0), origin: origin) }))
          .labelsHidden()
          .toggleStyle(.checkbox)
          .accessibilityLabel("Route \(r.id) on")
          .help("Off: the route fades out over 10 ms (and in again when switched on). A new route starts off.")
        Menu {
          // T17b-2: with the snapshot, so a current source the menu lacks reads the studio's reason.
          ForEach(ModSection.rowSources(sources, current: r.source, state.snapshot), id: \.choice.id) { item in
            let c = item.choice
            Button { state.editRoute(id: r.id, RouteFields(source: c.id), origin: origin) } label: {
              MenuChoiceLabel(title: c.title, marked: c.id == r.source)
            }
            .disabled(!item.enabled)
          }
        } label: {
          // Task 17b: an unresolved source red (its reason in the row's note).
          Text(row.sourceSummary).lineLimit(1).foregroundStyle(row.unresolved ? Color.red : Color.primary)
        }
        // Fix G: with no width proposed the menus ask for 110 and 100 pt, not their titles' widths: the line at its ideal
        // width stays inside 396 pt (Live laid lines out at that width).
        .frame(minWidth: 0, idealWidth: 110, maxWidth: 190, alignment: .leading)
        .clipped()   // fix H5: nothing drawn past its frame (Live draws text wider than it lays it out)
        .help(row.source)
        .accessibilityLabel("Route \(r.id) source")
        .accessibilityValue(row.sourceSummary)
        if let id = row.sourceRow {
          Button { state.revealModulator(id) } label: { Image(systemName: "arrow.up.forward.circle") }
            .buttonStyle(.borderless)
            .help("Show \(RouteText.shortSource(r.source)) in the modulators")
            .accessibilityLabel("Show \(RouteText.shortSource(r.source))")
        }
        Image(systemName: "arrow.right").foregroundStyle(.secondary)
        Menu {
          ForEach(destinations) { dest in
            Button { state.editRoute(id: r.id, RouteFields(dest: dest.dest, index: dest.index), origin: origin) } label: {
              MenuChoiceLabel(title: dest.title, marked: dest.dest == r.dest && dest.index == r.index)
            }
          }
        } label: {
          Text(row.destination).lineLimit(1)
        }
        .frame(minWidth: 0, idealWidth: 100, maxWidth: 150, alignment: .leading)
        .accessibilityLabel("Route \(r.id) destination")
        .accessibilityValue(row.destination)
        Button { state.removeRoute(id: r.id) } label: { Image(systemName: "minus.circle") }
          .buttonStyle(.borderless)
          .help("Remove the route: it fades out over 10 ms")
          .accessibilityLabel("Remove route \(r.id)")
      }
      HStack(alignment: .top, spacing: 12) {
        KnobControl(title: "Depth", value: d.depth(amount: r.amount), scale: d.scale, format: d.format,
                    help: "Amount \(RouteUnit.amountText(r.amount)) of the source's \(Int(d.peak)) V peak.\(row.clip ? " Clipped within the last second." : "")",
                    alert: row.clip, context: unit) { state.editRoute(id: r.id, RouteFields(amount: d.amount(depth: $0)), origin: origin) }
        KnobControl(title: "Offset", value: r.offset, scale: d.offsetScale, format: d.offsetFormat, context: unit) {
          state.editRoute(id: r.id, RouteFields(offset: $0), origin: origin)
        }
        NumericFieldView(title: "Route \(r.id) slew", caption: "Slew", value: r.slewMs, format: .milliseconds, width: 72,
                         step: { RouteRowView.slewScale.stepped($0, by: $1) },
                         commit: { state.editRoute(id: r.id, RouteFields(slewMs: $0), origin: origin) })
          .help("Slew, 0–\(Int(RouteLimits.maxSlewMs)) ms; 0 follows the source at once")
      }
      if row.pitch {
        HStack(spacing: 8) {
          Picker("Mode", selection: Binding(get: { r.mode }, set: { state.editRoute(id: r.id, RouteFields(mode: $0), origin: origin) })) {
            ForEach(Choices.pitchModes) { Text($0.title).tag($0.id) }
          }
          .labelsHidden()
          .fixedSize()
          .help("Calibrated: semitones before the voice's table. Raw: volts after it.")
          Toggle("Quantize", isOn: Binding(get: { r.quantize }, set: { state.editRoute(id: r.id, RouteFields(quantize: $0), origin: origin) }))
            .toggleStyle(.checkbox)
            .disabled(r.mode == "raw")
            .help("Whole semitones, with hysteresis (Calibrated only)")
        }
        .controlSize(.small)
      }
      if let note = row.note {
        Text(note).font(.caption).foregroundStyle(.orange).fitsWidth()
      }
    }
    .padding(.vertical, 2)
  }

  /// The slew field's ↑ / ↓: 0…10 s, 100 ms a step (Shift: 1 s).
  static let slewScale = KnobScale(0...RouteLimits.maxSlewMs, default: 0, resolution: 1)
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

/// The Mixer role (M4 design §1, §8; Task 17b: slots): up to eight slots, each claiming a level output of the
/// instance's device ("Add output" offers the free ones, each with its range), and the routes onto each (four at most).
/// Each slot's output carries the sum of its routes.
struct MixerView: View {
  @EnvironmentObject var state: RackBridgeState
  @State private var releasing: Int?

  var body: some View {
    let s = state.snapshot ?? Snapshot()
    let outputs = MixerModel.outputs(s)
    let sources = ModSection.addSources(s)
    let destinations = RouteText.destinations(s)
    let choices = MixerModel.addChoices(s)
    ModulatorScroll { Form {
      ModulatorsSectionView(snapshot: s, page: "mixer")   // M5: the Mixer's LFOs and envelopes, above its outputs and their routes
      Section {
        ForEach(outputs) { o in
          HStack(spacing: 8) {
            Text(o.title).fitsWidth(ideal: 140, lines: 1)
            Spacer(minLength: 4)
            // M6 (design §11, review B1, B3): what the output carries, red while it clipped (the dot went).
            if let v = o.volts {
              Text(v).monospacedDigit().foregroundStyle(o.clip ? Color.red : Color.secondary)
                .help(o.clip ? "Clipped: the sum hit the output's limit" : "What the output carries")
            }
            if MixerModel.showsRouteControls(for: o) {   // fix H1: not beside a refused claim's error
              Text(o.countText).font(.caption).foregroundStyle(.secondary).monospacedDigit()
              AddRouteMenu(snapshot: s, enabled: o.canAdd, mixerSlot: o.slot)
            }
            Button {
              if o.routes.isEmpty { state.setMixerOutput(slot: o.slot, port: nil) } else { releasing = o.slot }
            } label: { Image(systemName: "minus.circle") }
              .buttonStyle(.borderless)
              .help("Remove the output (and its routes); the other slots keep theirs")
              .accessibilityLabel("Remove \(o.title)")
          }
          if let c = o.caption { Text(c).font(.caption).foregroundStyle(.secondary).fitsWidth() }
          if let e = o.error {
            Label(e, systemImage: "exclamationmark.circle").font(.caption).foregroundStyle(.red).fitsWidth()
          }
          ForEach(o.routes) { row in
            RouteRowView(row: row, origin: ModulatorOrigin(instanceId: s.instanceId, role: "mixer", stateLoads: s.stateLoads),
                         destinations: destinations, sources: sources)
              .padding(.leading, 16)
          }
        }
        HStack(spacing: 8) {
          Menu("Add output") {
            ForEach(PortTable.grouped(choices), id: \.module) { g in
              Section(g.module) {
                ForEach(g.rows) { r in Button(r.title) { state.addMixerOutput(port: r.id) } }
              }
            }
          }
          .controlSize(.small)
          .fixedSize()
          .disabled(!MixerModel.canAddOutput(s))
          Text("\(outputs.count) of \(MixerModel.maxSlots)").font(.caption).foregroundStyle(.secondary).monospacedDigit()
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
          Text("Each output is the sum of its routes' depths and offsets in volts, through the output's trim, within the output's range.")
        }
        .sectionFooter()
      }
      .disabled(s.instanceId == 0)
    }
    .formStyle(.grouped) }
    .confirmationDialog("Remove \(outputs.first { $0.slot == releasing }?.title ?? "the output")?",
                        isPresented: Binding(get: { releasing != nil }, set: { if !$0 { releasing = nil } })) {
      Button("Remove it and its routes", role: .destructive) {
        if let slot = releasing { state.setMixerOutput(slot: slot, port: nil) }
        releasing = nil
      }
    } message: {
      Text("Its routes are removed with it; the other outputs keep theirs.")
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
            Text(row.label).fitsWidth(ideal: 120, lines: 1)
            ClipLight(on: row.clip)
            Text(row.volts)
              .monospacedDigit()
              .frame(width: 70, alignment: .trailing)
          }
          InputMeterBar(fraction: row.meter, clip: row.clip)
          Text("\(row.trim) · \(row.readers)")
            .font(.caption)
            .foregroundStyle(.secondary)
            .fitsWidth(lines: 2)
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
      if let hint = RouteText.inputsHint(snapshot) { Text(hint).sectionFooter() }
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

/// The Calibrate page's Trim inputs (M4 design §7; Task 17b: by port): pick the input and the trimmed reference output
/// patched into it, Start (the plug-in sends −4…+4 V at the ports' volts, fits and checks at ±3 V, then stores the
/// trim), Cancel; the progress and the result or why it stopped. Start's enabled state and caption follow the plug-in's
/// refusals (`TrimPanelModel`). An AC-coupled or unmapped input is listed greyed with its reason.
struct TrimInputsSection: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  /// The user's picks, by name; nil: the model's default (a running run's, else the first usable).
  @State private var input: String?
  @State private var reference: String?

  var body: some View {
    let m = TrimPanelModel(snapshot, inputPort: input, referencePort: reference)
    Section {
      // One picker per row: side by side, "ES-8 in 1 (Clarett 13)" and the output widened the page past 420 pt.
      Picker("Input", selection: Binding(get: { m.input ?? "" }, set: { input = $0 })) {
        ForEach(m.inputs) { r in
          Text(r.note == nil ? RouteText.source(r.id, snapshot) : r.title).tag(r.id).selectionDisabled(!r.selectable)
        }
      }
      .disabled(m.running)
      Picker("Reference", selection: Binding(get: { m.reference ?? "" }, set: { reference = $0 })) {
        ForEach(m.references) { r in
          Text(r.title).tag(r.id).selectionDisabled(!r.selectable)
        }
      }
      .disabled(m.running)
      Text(m.patchLine).font(.caption).foregroundStyle(.secondary).fitsWidth()
      HStack(spacing: 8) {
        if m.running {
          Button("Cancel") { state.cancelInputTrim() }
        } else {
          Button("Start") {
            if let i = m.input, let r = m.reference { state.startInputTrim(inputPort: i, referencePort: r) }
          }
          .disabled(!m.startEnabled)
        }
        if let p = m.progress { Text(p).monospacedDigit() }
        if !m.running, m.turnOn { Button("Turn inputs on") { state.requestInputs() } }
      }
      .controlSize(.small)
      if !m.running, let c = m.startCaption {
        Text("Start: \(c)").font(.caption).foregroundStyle(.secondary).fitsWidth()
      }
      ForEach(Array(m.lines.enumerated()), id: \.offset) { _, line in
        PanelLineView(line: line).font(.caption)
      }
    } header: {
      Text("Trim inputs")
    } footer: {
      Text("Patch a DMM-trimmed output into the input; RackBridge holds that output for the run (about 5 s) and the routes reading the input at zero. An untrimmed input reads its full scale (10 V on Expert Sleepers inputs).")
        .sectionFooter()
    }
    .disabled(snapshot.instanceId == 0)
    .onAppear {
      // A run started before the page was left and shown again: show its input and output, by name (T16-3: the
      // input's device-local index is its position in `inputs.ports`, never its ES-8 number).
      if let i = snapshot.trim.inputPort { input = i }
      if let r = snapshot.trim.referencePort { reference = r }
    }
  }
}
