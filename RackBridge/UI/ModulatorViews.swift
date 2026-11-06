import SwiftUI

/// The modulators section of the Voice, CV and Mixer pages (M5 design §8; M6 design §6, §7, §9), above the routes. Titled
/// with the role ("Voice modulators": each role's generators are its own). LFO 1, LFO 2, Env 1 and Env 2 are one line
/// each (name, a thumbnail with the live dot, the key values, where it is routed); a click opens a row (the open one
/// closes) with its shape panel, knobs and menus. The section starts collapsed while no route of the role reads a
/// modulator; once the user opens or closes it, that holds for the editor's session (`ModulatorDisclosure`). What each row
/// shows comes from `ModulatorsSection` (UI/Core); every edit goes through EditorCore.setModulator, which sends only what
/// changes.
struct ModulatorsSectionView: View {
  @EnvironmentObject var state: RackBridgeState
  let snapshot: Snapshot
  /// The page's role ("voice", "cv", "mixer"): the rows' edits carry it (ModulatorOrigin), so a draft that commits
  /// after the role changed under the page is discarded.
  let page: String

  var body: some View {
    let m = ModulatorsSection(snapshot, page: page)
    let open = state.disclosure.sectionOpen(routed: m.routed)
    Section {
      if open {
        ForEach(m.lfos) { LfoRowView(row: $0, expanded: state.disclosure.expanded == $0.id).id($0.id) }
        ForEach(m.envs) { EnvRowView(row: $0, expanded: state.disclosure.expanded == $0.id).id($0.id) }
      } else {
        Button { state.toggleModulatorsSection(routed: m.routed) } label: {
          Text(m.collapsedLine).foregroundStyle(.secondary).frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help("Show the modulators")
      }
    } header: {
      DisclosureHeader(title: m.title, open: open) { state.toggleModulatorsSection(routed: m.routed) }
    } footer: {
      if open { Text(m.footer).font(.caption).foregroundStyle(.secondary) }
    }
    .disabled(!m.editable)
  }
}

/// M6 (design §8.3): a page whose route rows can ask for their modulator: on `revealSerial` it scrolls to the row that
/// opened (each row carries its id: "lfo1" … "env2").
struct ModulatorScroll<Content: View>: View {
  @EnvironmentObject var state: RackBridgeState
  @ViewBuilder let content: Content

  var body: some View {
    ScrollViewReader { proxy in
      content.onChange(of: state.revealSerial) { _, _ in
        if let id = state.disclosure.expanded { withAnimation { proxy.scrollTo(id, anchor: .top) } }
      }
    }
  }
}

/// A section title that opens and closes its section (a chevron before it).
struct DisclosureHeader: View {
  let title: String
  let open: Bool
  let toggle: () -> Void

  var body: some View {
    Button(action: toggle) {
      HStack(spacing: 4) {
        Image(systemName: open ? "chevron.down" : "chevron.right").font(.caption2)
        Text(title)
      }
      .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .accessibilityLabel(title)
    .accessibilityValue(open ? "expanded" : "collapsed")
  }
}

/// A modulator row's one line (design §7): a chevron, the name, a thumbnail of its shape with the live dot, the key values
/// and where it is routed. A click opens or closes the row. Laid out without a Spacer (in Live an HStack with a Spacer laid
/// its children out at their ideal width: HeaderView's NoticeRow): the summary takes what the line leaves and truncates; the routing never does.
struct ModulatorLineView<Thumbnail: View>: View {
  let title: String
  let summary: String
  let routedTo: String
  let routed: Bool
  let expanded: Bool
  let toggle: () -> Void
  @ViewBuilder let thumbnail: Thumbnail

  var body: some View {
    Button(action: toggle) {
      HStack(spacing: 6) {
        Image(systemName: expanded ? "chevron.down" : "chevron.right")
          .font(.caption2)
          .foregroundStyle(.secondary)
          .frame(width: 10)
        Text(title).frame(width: 44, alignment: .leading)
        thumbnail.frame(width: 40, height: 16)
        Text(summary)
          .font(.caption)
          .foregroundStyle(.secondary)
          .lineLimit(1)
          .truncationMode(.tail)
          .frame(maxWidth: .infinity, alignment: .leading)
        Text(routedTo)
          .font(.caption)
          .foregroundStyle(routed ? .primary : .tertiary)
          .lineLimit(1)
          .fixedSize()
          .layoutPriority(1)   // where it goes stays whole at 420 pt; the summary gives way (fable round 1 #12)
      }
      .contentShape(Rectangle())
    }
    .buttonStyle(.plain)
    .help("\(title): \(summary) \(routedTo)")
    .accessibilityLabel(title)
    .accessibilityValue("\(summary), \(routedTo)")
    .accessibilityHint(expanded ? "Collapses the row" : "Expands the row")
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

/// M6 (design §9.1): the one division menu in Live's notation (`1/8`, `1/8.`, `1/8T`), straight, dotted and triplet
/// each a group; it sets both saved keys.
struct DivisionMenu: View {
  let title: String
  let division: String
  let kind: String
  let pick: (_ division: String, _ kind: String) -> Void

  var body: some View {
    let current = DivisionChoice.title(division: division, kind: kind)
    Menu(current) {
      ForEach(DivisionChoice.kinds, id: \.self) { k in
        Section {
          ForEach(DivisionChoice.all.filter { $0.kind == k }) { c in
            Button { pick(c.division, c.kind) } label: {
              MenuChoiceLabel(title: c.title, marked: c.division == division && c.kind == kind)
            }
          }
        }
      }
    }
    .fixedSize()
    .help("Synced to Live's song position (bars of four beats)")
    .accessibilityLabel(title)
    .accessibilityValue(current)
  }
}

/// The height of a knob row (name, face, readout): a line holding a knob only sometimes keeps it (design §9.2: no jump).
/// The knob's own height: the name's line, 2, the 36 pt face, 2, the 11 pt readout's line (fix A's readout font; the
/// layout harness checks that Width appearing does not move LFO 1's timing line).
let knobRowHeight: CGFloat = 67

/// One LFO (design §7, §9): its line; open, the waveform panel, then shape, polarity and (Square) Width; Free or Sync with
/// the Rate knob or the division menu in the same place, and Phase; the resets.
struct LfoRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: LfoRow
  let expanded: Bool

  private func set(_ f: ModulatorFields) { state.setModulator(kind: .lfo, index: row.index, f, origin: row.origin) }

  var body: some View {
    let l = row.settings
    VStack(alignment: .leading, spacing: 6) {
      ModulatorLineView(title: row.title, summary: row.summary, routedTo: row.routedTo, routed: row.routed, expanded: expanded,
                        toggle: { state.toggleModulator(row.id) }) {
        LfoPanelView(index: row.index, settings: l, volts: row.volts, compact: true)
      }
      if expanded {
        LfoPanelView(index: row.index, settings: l, volts: row.volts).frame(height: 56)
        // Shape: what the wave is. Width shows for Square only; the line keeps a knob's height either way.
        HStack(alignment: .center, spacing: 10) {
          FieldCaption("Shape") {
            ChoiceMenu("\(row.title) shape", ModulatorChoices.shapes, selected: l.shape) { set(ModulatorFields(shape: $0)) }
          }
          FieldCaption("Polarity") {
            ChoiceMenu("\(row.title) polarity", ModulatorChoices.polarities, selected: l.polarity) { set(ModulatorFields(polarity: $0)) }
          }
          if row.widthShown {
            KnobControl(title: "Width", value: l.width, scale: .width(default: row.defaults.width), format: .percent,
                        help: "Square: the high part of the cycle.") { set(ModulatorFields(width: $0)) }
          }
        }
        .frame(minHeight: knobRowHeight)
        // Timing: free or synced; the rate knob and the division menu swap in place (design §9.2).
        HStack(alignment: .center, spacing: 10) {
          Picker("\(row.title) timing", selection: Binding(get: { l.rateMode }, set: { set(ModulatorFields(rateMode: $0)) })) {
            ForEach(ModulatorChoices.rateModes) { Text($0.title).tag($0.id) }
          }
          .labelsHidden()
          .pickerStyle(.segmented)
          .fixedSize()
          Group {
            if row.free {
              KnobControl(title: "Rate", value: l.rateHz, scale: .lfoRate(default: row.defaults.rateHz), format: .hertz,
                          help: "Free rate.") { set(ModulatorFields(rateHz: $0)) }
            } else {
              FieldCaption("Sync") {
                DivisionMenu(title: "\(row.title) division", division: l.division, kind: l.divisionKind) { d, k in
                  set(ModulatorFields(division: d, divisionKind: k))
                }
              }
            }
          }
          .frame(minWidth: 64, minHeight: knobRowHeight)
          KnobControl(title: "Phase", value: l.phase, scale: .phase(default: row.defaults.phase), format: .degrees,
                      help: "Where a reset (free) or the bar line (synced) starts the cycle.") { set(ModulatorFields(phase: $0)) }
        }
        // Resets.
        HStack(spacing: 12) {
          Toggle("Reset on play", isOn: Binding(get: { l.resetOnTransport }, set: { set(ModulatorFields(resetOnTransport: $0)) }))
            .toggleStyle(.checkbox)
            .disabled(!row.resetOnPlayEnabled)
            .accessibilityLabel("\(row.title) reset on play")
            .help("Free: the phase restarts when Live starts")
          if row.resetOnNoteShown {
            Toggle("Reset on note", isOn: Binding(get: { l.resetOnNote }, set: { set(ModulatorFields(resetOnNote: $0)) }))
              .toggleStyle(.checkbox)
              .disabled(!row.resetOnNoteEnabled)
              .accessibilityLabel("\(row.title) reset on note")
              .help("Free: a note that raises a gate restarts the phase (legato notes do not)")
          }
        }
        .font(.callout)
        .controlSize(.small)
      }
    }
    .padding(.vertical, 2)
  }
}

/// One envelope (design §7, §9, §10.1): its line; open, the trigger with its own line of a fixed height (Loop: Reset on
/// play; Gate: the Trigger button; Input: the input, the threshold and the Trigger button; Grid: the division), the ADSR
/// panel, then Attack, Decay, Sustain, Release and Curve (Sustain and Release only for Gate and Input).
struct EnvRowView: View {
  @EnvironmentObject var state: RackBridgeState
  let row: EnvRow
  let expanded: Bool

  private func set(_ f: ModulatorFields) { state.setModulator(kind: .env, index: row.index, f, origin: row.origin) }

  var body: some View {
    let e = row.settings
    VStack(alignment: .leading, spacing: 6) {
      ModulatorLineView(title: row.title, summary: row.summary, routedTo: row.routedTo, routed: row.routed, expanded: expanded,
                        toggle: { state.toggleModulator(row.id) }) {
        EnvPanelView(index: row.index, settings: e, compact: true)
      }
      if expanded {
        HStack(spacing: 6) {
          ChoiceMenu("\(row.title) trigger", row.triggers, selected: e.trigger) { set(ModulatorFields(trigger: $0)) }
            .help("Loop: cycles attack and decay. Gate: each voice's gate (Voice only). Input: an ES-8 input above a threshold. Grid: Live's song position.")
          switch row.extra {
          case .input:
            ChoiceMenu("\(row.title) input", (1...RouteLimits.inputs).map { Choice(id: String($0), title: "ES-8 in \($0)") },
                       selected: String(e.input)) { if let n = Int($0) { set(ModulatorFields(input: n)) } }
            UnitLabel("above")
            NumericFieldView(title: "Threshold", value: e.thresholdV, format: .volts(decimals: 2), width: 64,
                             step: { KnobScale(ModulatorLimits.thresholdV, default: 1, resolution: 0.01).stepped($0, by: $1) },
                             commit: { set(ModulatorFields(thresholdV: $0)) })
              .help("Threshold, −10…+10 V; it falls 0.2 V below")
            TriggerButton(index: row.index, title: row.title)
          case .gate:
            TriggerButton(index: row.index, title: row.title)
          case .grid:
            UnitLabel("Every")
            DivisionMenu(title: "\(row.title) division", division: e.division, kind: e.divisionKind) { d, k in
              set(ModulatorFields(division: d, divisionKind: k))
            }
          case .loop:
            Toggle("Reset on play", isOn: Binding(get: { e.resetOnTransport }, set: { set(ModulatorFields(resetOnTransport: $0)) }))
              .toggleStyle(.checkbox)
              .accessibilityLabel("\(row.title) reset on play")
              .help("The attack restarts when Live starts")
          case .none:
            EmptyView()
          }
        }
        .font(.callout)
        .controlSize(.small)
        .frame(height: 24, alignment: .leading)
        EnvPanelView(index: row.index, settings: e).frame(height: 56)
        HStack(alignment: .top, spacing: 10) {
          KnobControl(title: "Attack", value: e.attackMs, scale: .envTime(default: row.defaults.attackMs), format: .milliseconds) {
            set(ModulatorFields(attackMs: $0))
          }
          KnobControl(title: "Decay", value: e.decayMs, scale: .envTime(default: row.defaults.decayMs), format: .milliseconds) {
            set(ModulatorFields(decayMs: $0))
          }
          if row.held {
            KnobControl(title: "Sustain", value: e.sustain, scale: .sustain(default: row.defaults.sustain), format: .percent,
                        help: row.sustainHelp) { set(ModulatorFields(sustain: $0)) }
            KnobControl(title: "Release", value: e.releaseMs, scale: .envTime(default: row.defaults.releaseMs), format: .milliseconds) {
              set(ModulatorFields(releaseMs: $0))
            }
          } else {
            Text(EnvRow.fallCaption)
              .font(.caption)
              .foregroundStyle(.secondary)
              .fixedSize(horizontal: false, vertical: true)
              .frame(width: 110, height: knobRowHeight, alignment: .leading)
          }
          KnobControl(title: "Curve", value: e.curve, scale: .curve, format: .curve, help: "Every stage alike.") {
            set(ModulatorFields(curve: $0))
          }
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
    }
    .padding(.vertical, 2)
  }
}

/// M6 (design §10.1): the Trigger button, momentary. Pressed, the envelope reads high (a Gate envelope's every voice
/// copy, an Input envelope whatever its input); released, low. Gone while held (the row collapses, the trigger changes,
/// the page changes), it releases. VoiceOver presses it for half a second.
struct TriggerButton: View {
  @EnvironmentObject var state: RackBridgeState
  let index: Int
  let title: String
  @Environment(\.isEnabled) private var enabled
  @State private var pressed = false

  var body: some View {
    // A button drawn as its label (the knob's reason, review 1-5 #2): the click that activates a plug-in window that is
    // not key reaches the gesture, which a plain gesture on a Text loses.
    Button(action: {}) {
      Text("Trigger")
        .padding(.horizontal, 10)
        .padding(.vertical, 2)
        .background(RoundedRectangle(cornerRadius: 5).fill(pressed ? Color.accentColor : Color.secondary.opacity(0.2)))
        .foregroundStyle(pressed ? Color.white : (enabled ? Color.primary : Color.secondary))
        .contentShape(Rectangle())
    }
    .buttonStyle(LabelOnlyButtonStyle())
    .simultaneousGesture(DragGesture(minimumDistance: 0)
      .onChanged { _ in
        guard enabled, !pressed else { return }
        pressed = true
        state.triggerEnvelope(index: index, on: true)
      }
      .onEnded { _ in release() })
    .onDisappear { release() }
    .help("Hold to hold the envelope's trigger high: hear and tune it without playing")
    .accessibilityElement()
    .accessibilityLabel("\(title) trigger")
    .accessibilityAddTraits(.isButton)
    .accessibilityAction {
      state.triggerEnvelope(index: index, on: true)
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { state.triggerEnvelope(index: index, on: false) }
    }
  }

  private func release() {
    guard pressed else { return }
    pressed = false
    state.triggerEnvelope(index: index, on: false)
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

/// Maps a shape panel's unit point (x 0…1, y 0…1 upwards) into a canvas of `size` with `inset` on every side.
private func panelPoint(_ p: ShapePoint, _ size: CGSize, _ inset: CGFloat) -> CGPoint {
  CGPoint(x: inset + CGFloat(p.x) * (size.width - 2 * inset), y: inset + CGFloat(1 - p.y) * (size.height - 2 * inset))
}

/// The panels' timeline: redrawn at 30 Hz to move the dot between snapshots (`ModulatorMotion`).
private let panelTimeline = AnimationTimelineSchedule(minimumInterval: 1.0 / 30)

/// M6 (design §6): an LFO's panel: its wave over one cycle from the reset point (the phase offset), the zero line, and a
/// cursor at the live phase moving on between snapshots. Random and Smooth random draw the values the last snapshots
/// showed (steps or a line), the newest at the right. `compact`: the collapsed line's thumbnail.
struct LfoPanelView: View {
  @EnvironmentObject var state: RackBridgeState
  let index: Int
  let settings: LfoSettings
  let volts: Double?
  var compact = false

  var body: some View {
    let motion = state.motion
    let wave = LfoWave.points(settings, n: compact ? 32 : 96)
    let track = motion.tracks.indices.contains(index - 1) ? motion.tracks[index - 1] : []
    TimelineView(panelTimeline) { t in
      Canvas { g, size in
        let inset: CGFloat = compact ? 2 : 4
        if !compact {
          g.fill(Path(roundedRect: CGRect(origin: .zero, size: size), cornerRadius: 4), with: .color(.secondary.opacity(0.08)))
        }
        let zero = settings.polarity == "unipolar" ? 0.0 : 0.5
        var axis = Path()
        axis.move(to: panelPoint(ShapePoint(x: 0, y: zero), size, inset))
        axis.addLine(to: panelPoint(ShapePoint(x: 1, y: zero), size, inset))
        g.stroke(axis, with: .color(.secondary.opacity(0.35)), lineWidth: 0.5)
        var line = Path()
        var dot: ShapePoint?
        if let wave {
          line.addLines(wave.map { panelPoint($0, size, inset) })
          if let phase = motion.lfoPhase(index, settings, now: t.date) { dot = LfoWave.cursor(settings, phase: phase) }
        } else if track.count > 1 {
          let ys = track.map { LfoWave.spanFraction(volts: $0, polarity: settings.polarity) }
          let step = 1.0 / Double(ModulatorMotion.trackLength - 1)
          let x0 = 1 - Double(ys.count - 1) * step
          for (i, y) in ys.enumerated() {
            let p = panelPoint(ShapePoint(x: x0 + Double(i) * step, y: y), size, inset)
            if i == 0 { line.move(to: p) } else if settings.shape == "random" {
              line.addLine(to: CGPoint(x: p.x, y: line.currentPoint?.y ?? p.y))
              line.addLine(to: p)
            } else {
              line.addLine(to: p)
            }
          }
          dot = ShapePoint(x: 1, y: ys.last!)
        } else if let v = volts {
          dot = ShapePoint(x: 1, y: LfoWave.spanFraction(volts: v, polarity: settings.polarity))
        }
        g.stroke(line, with: .color(.accentColor), lineWidth: compact ? 1 : 1.5)
        if let dot {
          let c = panelPoint(dot, size, inset)
          let r: CGFloat = compact ? 2 : 3.5
          g.fill(Path(ellipseIn: CGRect(x: c.x - r, y: c.y - r, width: 2 * r, height: 2 * r)), with: .color(.primary))
        }
      }
    }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("LFO \(index) shape")
    .accessibilityValue(volts.map { CvVolts.text($0) } ?? "no value")
  }
}

/// M6 (design §6): an envelope's panel: its stages from the settings on a compressed time scale (0.5 ms and 30 s both
/// visible), the curve applied, a dot at the live stage and level moving on between snapshots along its stage.
/// `compact`: the collapsed line's thumbnail.
struct EnvPanelView: View {
  @EnvironmentObject var state: RackBridgeState
  let index: Int
  let settings: EnvSettings
  var compact = false

  var body: some View {
    let motion = state.motion
    let shape = EnvShape(settings)
    let points = shape.points(perStage: compact ? 8 : 24)
    TimelineView(panelTimeline) { t in
      Canvas { g, size in
        let inset: CGFloat = compact ? 2 : 4
        if !compact {
          g.fill(Path(roundedRect: CGRect(origin: .zero, size: size), cornerRadius: 4), with: .color(.secondary.opacity(0.08)))
          for r in [shape.attack, shape.decay] + [shape.sustain, shape.release].compactMap({ $0 }) where r.lowerBound > 0 {
            var tick = Path()
            tick.move(to: panelPoint(ShapePoint(x: r.lowerBound, y: 0), size, inset))
            tick.addLine(to: panelPoint(ShapePoint(x: r.lowerBound, y: 1), size, inset))
            g.stroke(tick, with: .color(.secondary.opacity(0.2)), lineWidth: 0.5)
          }
        }
        var line = Path()
        line.addLines(points.map { panelPoint($0, size, inset) })
        g.stroke(line, with: .color(.accentColor), lineWidth: compact ? 1 : 1.5)
        if let p = motion.envPosition(index, settings, now: t.date) {
          let c = panelPoint(shape.dot(stage: p.stage, u: p.u), size, inset)
          let r: CGFloat = compact ? 2 : 3.5
          g.fill(Path(ellipseIn: CGRect(x: c.x - r, y: c.y - r, width: 2 * r, height: 2 * r)), with: .color(.primary))
        }
      }
    }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("Env \(index) shape")
    .accessibilityValue(motion.envPosition(index, settings, now: Date()).map { "\($0.stage), \(CvVolts.text(10 * EnvShape.level($0.u, curve: shape.curve)))" } ?? "no value")
  }
}
