import AppKit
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
          Text(m.collapsedLine).foregroundStyle(.secondary).fitsWidth().contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help("Show the modulators")
      }
    } header: {
      DisclosureHeader(title: m.title, open: open) { state.toggleModulatorsSection(routed: m.routed) }
    } footer: {
      if open { Text(m.footer).sectionFooter() }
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
/// Fix E (review 17-18 (a)(iv), (b)3): the line is a plain row, not a Button's label (the layout that worked in Live,
/// commit 3fdce20), and the button that opens and closes the row is a clear overlay of exactly the line's laid-out frame:
/// the row's body (the panel, the menus, the knobs, the Trigger button, the gaps between them) is outside it, so no press
/// there reaches the disclosure. VoiceOver sees the line as one button.
struct ModulatorLineView<Thumbnail: View>: View {
  /// Fix H5: the layout harness's seam (`textDrawScale`); 1 in the plug-in.
  @Environment(\.textDrawScale) private var drawScale
  let title: String
  let summary: String
  let routedTo: String
  let routed: Bool
  let expanded: Bool
  let toggle: () -> Void
  @ViewBuilder let thumbnail: Thumbnail

  var body: some View {
    HStack(spacing: 6) {
      Image(systemName: expanded ? "chevron.down" : "chevron.right")
        .font(.caption2)
        .foregroundStyle(.secondary)
        .frame(width: 10)
      Text(title).frame(width: 44, alignment: .leading)
      thumbnail.frame(width: 40, height: 16)
      // Fix G (gate F): in Live the collapsed Env line's summary and routing ran into the right edge. The summary asks
      // for little with no width proposed; the routing is sized first and is never `fixedSize`. Fix H5 (the Live
      // checklist, Note 3): both are clipped to their frames: Live draws text wider than it lays it out, and at 420 pt the
      // Env summary ran over "not routed".
      Text(summary)
        .font(.caption)
        .foregroundStyle(.secondary)
        .scaleEffect(x: drawScale, y: 1, anchor: .leading)
        .fitsWidth(ideal: 60, lines: 1)
        .clipped()
      Text(routedTo)
        .font(.caption)
        .foregroundStyle(routed ? .primary : .tertiary)
        .lineLimit(1)
        .truncationMode(.middle)
        .scaleEffect(x: drawScale, y: 1, anchor: .leading)
        .clipped()
        .layoutPriority(1)   // where it goes stays whole at 420 pt; the summary gives way (fable round 1 #12)
    }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel(title)
    .accessibilityValue("\(summary), \(ModulatorLineView.spoken(routedTo))")
    .accessibilityHint(expanded ? "Collapses the row" : "Expands the row")
    .accessibilityAddTraits(.isButton)
    .accessibilityAction { toggle() }
    .overlay {
      // A button so the click that activates a plug-in window that is not key opens the row (review 1-5 #2).
      Button(action: toggle) { Color.clear.contentShape(Rectangle()) }
        .buttonStyle(.plain)
        .accessibilityHidden(true)
    }
    .help("\(title): \(summary) \(routedTo)")
  }

  /// Review 13-14 #8: the routing as VoiceOver says it: "→ Fine · all voices +1" → "routed to Fine, all voices, and 1 more".
  static func spoken(_ routedTo: String) -> String {
    var t = routedTo
    if t.hasPrefix("→ ") { t = "routed to " + t.dropFirst(2) }
    t = t.replacingOccurrences(of: " · ", with: ", ")
    if let r = t.range(of: #" \+(\d+)$"#, options: .regularExpression) {
      t.replaceSubrange(r, with: ", and \(t[r].dropFirst(2)) more")
    }
    return t
  }
}

/// A menu of named choices with the current one marked: `Menu` buttons, not a menu `Picker` (PortMenu's reason:
/// a disabled option stays disabled inside Live's window). An id the editor does not know shows as is. A disabled choice
/// stays disabled when it is the current one (a hand-edited Gate envelope outside a Voice: decision 24), still marked.
struct ChoiceMenu: View {
  @Environment(\.menusInert) private var inert
  let title: String
  let choices: [(choice: Choice, enabled: Bool)]
  let selected: String
  /// Fix E: the menu's own label by choice id, shorter than the item's title (the polarity's range); VoiceOver and the
  /// items keep the full title.
  var labels: [String: String] = [:]
  let pick: (String) -> Void

  init(_ title: String, _ choices: [Choice], selected: String, labels: [String: String] = [:], pick: @escaping (String) -> Void) {
    self.init(title, choices.map { ($0, true) }, selected: selected, labels: labels, pick: pick)
  }

  init(_ title: String, _ choices: [(choice: Choice, enabled: Bool)], selected: String, labels: [String: String] = [:],
       pick: @escaping (String) -> Void) {
    self.title = title
    self.choices = choices
    self.selected = selected
    self.labels = labels
    self.pick = pick
  }

  var body: some View {
    let current = choices.first { $0.choice.id == selected }?.choice.title ?? selected
    Menu(labels[selected] ?? current) {
      ForEach(choices, id: \.choice.id) { c in
        Button { pick(c.choice.id) } label: { MenuChoiceLabel(title: c.choice.title, marked: c.choice.id == selected) }
          .disabled(!c.enabled)
      }
    }
    .fixedSize()
    .allowsHitTesting(!inert)
    .accessibilityLabel(title)
    .accessibilityValue(current)
  }
}

/// Fix E: the layout harness's seam. A click there would open a real menu from its offscreen window, which AppKit pops
/// up at the edge of the owner's screen; with `menusInert` the modulator rows' menus take no click (it falls to what is
/// under them). Never set in the plug-in.
private struct MenusInertKey: EnvironmentKey {
  static let defaultValue = false
}

extension EnvironmentValues {
  var menusInert: Bool {
    get { self[MenusInertKey.self] }
    set { self[MenusInertKey.self] = newValue }
  }
}

/// Fix H5: the layout harness's seam. Live draws text about 6 % wider than SwiftUI measures it offscreen (memory note:
/// live-swiftui-layout-debugging); with `textDrawScale` 1.06 the collapsed line's texts are drawn that much wider than
/// laid out, so a bitmap check sees what Live would paint past their frames. Never set in the plug-in.
private struct TextDrawScaleKey: EnvironmentKey {
  static let defaultValue: CGFloat = 1
}

extension EnvironmentValues {
  var textDrawScale: CGFloat {
    get { self[TextDrawScaleKey.self] }
    set { self[TextDrawScaleKey.self] = newValue }
  }
}

/// M6 (design §9.1): the one division menu in Live's notation (`1/8`, `1/8.`, `1/8T`), straight, dotted and triplet
/// each a group; it sets both saved keys.
struct DivisionMenu: View {
  @Environment(\.menusInert) private var inert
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
    .allowsHitTesting(!inert)
    .help("Synced to Live's song position (bars of four beats)")
    .accessibilityLabel(title)
    .accessibilityValue(current)
  }
}

/// The height of a knob row (name, face, readout): a line holding a knob only sometimes keeps it (design §9.2: no jump).
/// The knob's own height: the name's line, 2, the 36 pt face, 2, the 11 pt readout's line (fix A's readout font). The
/// LFO row no longer needs it (fix D: its knobs are always laid out, hidden when not shown).
let knobRowHeight: CGFloat = 67

extension View {
  /// Fix D (review 13-14 #5): laid out whether shown or not, so a line keeps its height and its controls' places whatever
  /// the fonts (design §9.2: no jump); hidden, it is invisible, disabled and out of VoiceOver's and the mouse's way.
  func shown(_ on: Bool) -> some View {
    opacity(on ? 1 : 0)
      .disabled(!on)
      .accessibilityHidden(!on)
      .allowsHitTesting(on)
  }
}

/// Fix D (review 13-14 #5): reserves a menu's widest title beside the menu, so the controls after it stay put whatever
/// the current choice (the same control measures it, so Live's fonts measure it too).
struct MenuWidthReserve: View {
  let titles: [String]

  var body: some View {
    ZStack(alignment: .leading) {
      ForEach(titles, id: \.self) { Menu($0) {}.fixedSize() }
    }
    .hidden()
    .accessibilityHidden(true)
  }
}

/// One LFO (design §7, §9): its line; open, the waveform panel, then shape, polarity and (Square) Width; Free or Sync with
/// the Rate knob or the division menu in the same place, and Phase; the resets. Fix D (review 13-14 #5): Width, the Rate
/// knob and the division menu are always laid out (one hidden), and the Shape and division menus reserve their widest
/// title, so neither line's height nor any control's place moves with the shape, the timing or the division. Fix E
/// (review 17-18 #1): the polarity menu shows the range alone ("±5 V", "0–10 V") and reserves the wider, so Width stays
/// put too, and the Shape line keeps more than 6 % of its width free at 420 pt (Live's wider text; the layout harness
/// checks every row state at 396 pt).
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
            ZStack(alignment: .leading) {
              MenuWidthReserve(titles: ModulatorChoices.shapes.map(\.title))
              ChoiceMenu("\(row.title) shape", ModulatorChoices.shapes, selected: l.shape) { set(ModulatorFields(shape: $0)) }
            }
          }
          FieldCaption("Polarity") {
            ZStack(alignment: .leading) {
              MenuWidthReserve(titles: ModulatorChoices.polarities.compactMap { ModulatorChoices.polarityLabels[$0.id] })
              ChoiceMenu("\(row.title) polarity", ModulatorChoices.polarities, selected: l.polarity,
                         labels: ModulatorChoices.polarityLabels) { set(ModulatorFields(polarity: $0)) }
            }
          }
          KnobControl(title: "Width", value: l.width, scale: .width(default: row.defaults.width), format: .percent,
                      help: "Square: the high part of the cycle.") { set(ModulatorFields(width: $0)) }
            .shown(row.widthShown)
        }
        // Timing: free or synced; the rate knob and the division menu swap in place (design §9.2).
        HStack(alignment: .center, spacing: 10) {
          Picker("\(row.title) timing", selection: Binding(get: { l.rateMode }, set: { set(ModulatorFields(rateMode: $0)) })) {
            ForEach(ModulatorChoices.rateModes) { Text($0.title).tag($0.id) }
          }
          .labelsHidden()
          .pickerStyle(.segmented)
          .fixedSize()
          ZStack(alignment: .leading) {
            KnobControl(title: "Rate", value: l.rateHz, scale: .lfoRate(default: row.defaults.rateHz), format: .hertz,
                        help: "Free rate.") { set(ModulatorFields(rateHz: $0)) }
              .shown(row.free)
            FieldCaption("Sync") {
              ZStack(alignment: .leading) {
                MenuWidthReserve(titles: DivisionChoice.widest)
                DivisionMenu(title: "\(row.title) division", division: l.division, kind: l.divisionKind) { d, k in
                  set(ModulatorFields(division: d, divisionKind: k))
                }
              }
            }
            .shown(!row.free)
          }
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
    .accessibilityElement(children: .contain)   // fix E: the row is no one element whose default action is its line's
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

  /// T17b-1: an input's label as the closed Input menu shows it, measured in the menu's font: at most as wide as
  /// "ES-8 in 12" (`PortTable.fitLabel`).
  static func inputLabel(_ label: String) -> String {
    #if os(macOS)
    let font = NSFont.systemFont(ofSize: NSFont.systemFontSize(for: .small))
    let width: (String) -> Double = { Double(($0 as NSString).size(withAttributes: [.font: font]).width) }
    return PortTable.fitLabel(label, maxWidth: width("ES-8 in 12"), width: width)
    #else
    return label
    #endif
  }

  var body: some View {
    let e = row.settings
    VStack(alignment: .leading, spacing: 6) {
      ModulatorLineView(title: row.title, summary: row.summary, routedTo: row.routedTo, routed: row.routed, expanded: expanded,
                        toggle: { state.toggleModulator(row.id) }) {
        EnvPanelView(index: row.index, settings: e, compact: true)
      }
      if expanded {
        // Fix G: 4 pt apart: the Input line (trigger, input, "above", threshold, Trigger) at its ideal width was 338 pt,
        // past the 336 pt a 396 pt page leaves a row.
        HStack(spacing: 4) {
          ChoiceMenu("\(row.title) trigger", row.triggers, selected: e.trigger) { set(ModulatorFields(trigger: $0)) }
            .help("Loop: cycles attack and decay. Gate: each voice's gate (Voice only). Input: an input above a threshold. Grid: Live's song position.")
          switch row.extra {
          case .input:
            // Task 17b: by port (the instance device's inputs; an unresolved one red with its reason, as routes).
            // T17b-1: the closed label no wider than "ES-8 in 12" (the line was sized for ES-8 labels): a generic
            // interface's label loses its module's middle, keeps its jack ("MOTU…ck1 in 12"); the items, the help and
            // VoiceOver keep the full label.
            ChoiceMenu("\(row.title) input", row.inputs, selected: e.inputName ?? "",
                       labels: Dictionary(row.inputs.map { ($0.choice.id, Self.inputLabel(PortTable.displayName($0.choice.id))) },
                                          uniquingKeysWith: { a, _ in a })
                         .merging(["": "No input"]) { a, _ in a }) { set(ModulatorFields(inputPort: $0)) }
              .foregroundStyle(row.inputUnresolved == nil ? Color.primary : Color.red)
              .help(row.inputUnresolved.map { "\(e.inputName ?? ""): \($0)" }
                    ?? e.inputName.map { "\(PortTable.displayName($0)): the input the envelope listens to" } ?? "The input the envelope listens to")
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
        // Fix E: 8 pt apart, five 60 pt columns (332 pt) leave the line 6 % free at 420 pt like the text lines (the harness's 396 pt check).
        HStack(alignment: .top, spacing: 8) {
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
              .frame(width: 110, height: knobRowHeight, alignment: .leading)   // fix G: wraps in the frame, no fixedSize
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
            .fitsWidth()
        }
      }
    }
    .padding(.vertical, 2)
    .accessibilityElement(children: .contain)   // fix E: the row is no one element whose default action is its line's
  }
}

/// M6 (design §10.1): the Trigger button, momentary. Pressed, the envelope reads high (a Gate envelope's every voice
/// copy, an Input envelope whatever its input); released, low. Fix D (Codex gate 3 #1, review 13-14 #3): one press for
/// the mouse and VoiceOver (`TriggerPress`, kept by `TriggerPressBox`): the mouse holds it until it lets go, inside the
/// button or not; VoiceOver presses it for half a second (a cancellable timer that releases only its own press).
/// Disabled or gone while held (the row collapses, the trigger changes, the page changes), it releases. A state load
/// (`editEpoch`) releases it too (Codex confirmation of fix D #1): the plug-in lets its buttons go at a load, so a press
/// kept here would make the next activation (VoiceOver's, or the pointer taking over a pulse) send nothing while the
/// envelope stays released. The release it sends is harmless where the plug-in let go already, and lets go of a press
/// made after the load whose snapshot had not arrived yet; a hand still on the button presses again as it moves.
/// Fix F (gate E: in Live a hold never fired, three builds running, and its mouse-up collapsed the row): the pointer is
/// AppKit's, not a SwiftUI gesture's. `TriggerMouseArea`, a clear view over the drawn button (the panel dot's pattern),
/// takes the mouse-down itself (also the click that activates a window not key), so nothing in Live's window can cancel
/// the press or hand its mouse-up to the row's line.
struct TriggerButton: View {
  @EnvironmentObject var state: RackBridgeState
  let index: Int
  let title: String
  @Environment(\.isEnabled) private var enabled
  @Environment(\.editEpoch) private var epoch
  @StateObject private var press = TriggerPressBox()

  var body: some View {
    let _ = { press.send = { [weak state, index] on in state?.triggerEnvelope(index: index, on: on) } }()
    let pressed = press.held != nil
    Text("Trigger")
      .padding(.horizontal, 10)
      .padding(.vertical, 2)
      .background(RoundedRectangle(cornerRadius: 5).fill(pressed ? Color.accentColor : Color.secondary.opacity(0.2)))
      .foregroundStyle(pressed ? Color.white : (enabled ? Color.primary : Color.secondary))
      .overlay {
        TriggerMouseArea(help: "Hold to hold the envelope's trigger high: hear and tune it without playing",
                         down: { [enabled, press] in if enabled, press.held != .pointer { press.press(.pointer) } },
                         up: { [press] in press.release() })
      }
      .onChange(of: enabled) { _, on in if !on { press.release() } }
      .onChange(of: epoch) { _, _ in press.release() }   // a state load: the plug-in let it go
      .onDisappear { press.release() }
      .accessibilityElement()
      .accessibilityLabel("\(title) trigger")
      .accessibilityHint("Holds the trigger for half a second")
      .accessibilityAddTraits(.isButton)
      .accessibilityRespondsToUserInteraction(enabled)
      .accessibilityAction { if enabled { press.pulse() } }
  }
}

/// Fix F: the Trigger button's pointer, an AppKit view over it. `down` runs at the mouse-down and again at each drag
/// (a hand still on the button after a state load presses again); `up` at the mouse-up wherever it lands, or when the
/// view leaves its window while held.
struct TriggerMouseArea: NSViewRepresentable {
  let help: String
  let down: () -> Void
  let up: () -> Void

  func makeNSView(context: Context) -> TriggerMouseNSView {
    let v = TriggerMouseNSView()
    updateNSView(v, context: context)
    return v
  }

  func updateNSView(_ v: TriggerMouseNSView, context: Context) {
    v.down = down
    v.up = up
    v.toolTip = help
  }

  static func dismantleNSView(_ v: TriggerMouseNSView, coordinator: ()) { v.letGo() }
}

/// `TriggerMouseArea`'s view: clear, the whole button's hit area, out of VoiceOver's way (the SwiftUI button is the
/// element). It handles its mouse events itself and passes none on. AppKit sends the drags and the mouse-up to the view
/// that took the mouse-down; a local monitor catches a mouse-up delivered elsewhere all the same.
final class TriggerMouseNSView: NSView {
  var down: () -> Void = {}
  var up: () -> Void = {}
  /// The left button went down here and has not come up (the layout harness's check).
  private(set) var holding = false
  private var monitor: Any?

  override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
  override var mouseDownCanMoveWindow: Bool { false }
  override func isAccessibilityElement() -> Bool { false }

  override func mouseDown(with event: NSEvent) {
    holding = true
    if monitor == nil {
      monitor = NSEvent.addLocalMonitorForEvents(matching: .leftMouseUp) { [weak self] e in
        MainActor.assumeIsolated { self?.letGo() }
        return e
      }
    }
    down()
  }

  override func mouseDragged(with event: NSEvent) {
    if holding { down() }
  }

  override func mouseUp(with event: NSEvent) { letGo() }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if window == nil { letGo() }
  }

  /// The hold ends: `up`, once.
  func letGo() {
    if let m = monitor { NSEvent.removeMonitor(m) }
    monitor = nil
    guard holding else { return }
    holding = false
    up()
  }
}

/// The Trigger button's press (`TriggerPress`) and VoiceOver's pulse timer, outliving the view's value copies; `send`
/// is refreshed at each render (the envelope's index, the state). Main thread only.
@MainActor final class TriggerPressBox: ObservableObject {
  @Published private var model = TriggerPress()
  var held: TriggerPress.By? { model.held }
  var send: (Bool) -> Void = { _ in }
  private var pulseTimer: DispatchWorkItem?
  static let pulse: TimeInterval = 0.5

  func press(_ by: TriggerPress.By) {
    pulseTimer?.cancel()
    pulseTimer = nil
    if model.press(by) { send(true) }
  }

  /// VoiceOver's press: high for `pulse`, then low unless released or pressed again meanwhile.
  func pulse() {
    if model.press(.accessibility) { send(true) }
    guard model.held == .accessibility else { return }
    pulseTimer?.cancel()
    let g = model.generation
    let item = DispatchWorkItem { [weak self] in
      MainActor.assumeIsolated {
        guard let self, self.model.timerFired(g) else { return }
        self.pulseTimer = nil
        self.send(false)
      }
    }
    pulseTimer = item
    DispatchQueue.main.asyncAfter(deadline: .now() + TriggerPressBox.pulse, execute: item)
  }

  func release() {
    pulseTimer?.cancel()
    pulseTimer = nil
    if model.release() { send(false) }
  }
}

extension View {
  /// Fix E (review 17-18 (b)3), fix G (gate F): a section's footer text, wrapped in the section's width (two lines at
  /// 420 pt). In Live the Routes and Modulators footers were drawn on one line, clipped at both ends, the page laid out
  /// wider than the window.
  func sectionFooter() -> some View {
    font(.caption)
      .foregroundStyle(.secondary)
      .multilineTextAlignment(.leading)   // Live drew wrapped footer lines flush right without it
      .fitsWidth()
  }

  /// Fix G (gate F): a text in a page takes the width its row gives it and never asks for more. It wraps (or, with
  /// `lines`, truncates after that many lines), and with no width proposed it asks for `ideal` points, not its one-line
  /// width: Live laid lines out at that width and widened the page past the window. No `fixedSize`, no Spacer beside
  /// it. The layout harness requires every page's ideal width to stay within 396 pt.
  func fitsWidth(ideal: CGFloat = TextWidth.ideal, lines: Int? = nil, truncation: Text.TruncationMode = .tail,
                 alignment: Alignment = .leading) -> some View {
    lineLimit(lines)
      .truncationMode(truncation)
      .frame(minWidth: 0, idealWidth: ideal, maxWidth: .infinity, alignment: alignment)
  }
}

/// 0.3.0 Live pass: a `ForEach`'s rows keyed by their section as well as their own id. A grouped Form mixes up two
/// sections whose first rows carry the same explicit id (seen offscreen and in Live, macOS 15+; Audio and timing's Playing
/// now and Part of the setup both began with rows keyed by the interface's id, "dev1"): the earlier section's last row is
/// drawn below its box with the footer beside or under it, and the later section's footer is drawn inside its box as a
/// row; and focusing a field in such a row scrolls the page (the Form brings a newly focused row into view, and lands
/// elsewhere: a click into Part of the setup's last Timing trim field moved the page up, the field away from the pointer).
/// A `.id` on the row or on the Section does not help; ids that differ do. So a section that begins with a `ForEach`
/// whose ids another section of the same page can also use (a device id, a 1-based number) keys it here.
struct SectionRow<Value: Identifiable>: Identifiable {
  struct ID: Hashable {
    let section: String
    let value: Value.ID
  }
  let section: String
  let value: Value
  var id: ID { ID(section: section, value: value.id) }
}

extension Array where Element: Identifiable {
  /// The elements as `ForEach` rows of the section named `section` (`SectionRow`).
  func rows(in section: String) -> [SectionRow<Element>] { map { SectionRow(section: section, value: $0) } }
}

/// A line with no id of its own (a status or result line), keyed by its section and its place in the list rather than
/// by the bare offset, which every other list of lines on the page also starts at 0 with (`SectionRow`).
struct SectionLine<Value>: Identifiable {
  struct ID: Hashable {
    let section: String
    let offset: Int
  }
  let id: ID
  let value: Value
}

extension Array {
  /// The elements as `ForEach` rows of the section named `section`, keyed by position (`SectionLine`).
  func lines(in section: String) -> [SectionLine<Element>] {
    enumerated().map { SectionLine(id: SectionLine.ID(section: section, offset: $0.offset), value: $0.element) }
  }
}

/// Fix G: the width a page's text asks for when nothing is proposed (`fitsWidth`): a Form row keeps about 60 pt of
/// margins and insets, so a line of its own within 240 pt leaves room under 396 pt.
enum TextWidth {
  static let ideal: CGFloat = 240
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

/// M6 (design §6): an LFO's panel: its wave over one cycle from the reset point (the phase offset), the zero line, and a
/// cursor at the live phase moving on between snapshots. Random and Smooth random draw the values the last snapshots
/// showed (steps or a line), the newest at the right. `compact`: the collapsed line's thumbnail. Fix D (review 13-14 #1):
/// the drawing and a thumbnail's dot redraw per snapshot only; the open panel's moving cursor is `PanelDot`'s.
struct LfoPanelView: View {
  @EnvironmentObject var state: RackBridgeState
  let index: Int
  let settings: LfoSettings
  let volts: Double?
  var compact = false

  var body: some View {
    let motion = state.motion
    let now = Date()
    let wave = LfoWave.points(settings, n: compact ? 32 : 96)
    let track = motion.tracks.indices.contains(index - 1) ? motion.tracks[index - 1] : []
    let moving = !compact && wave != nil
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
        if !moving, let phase = motion.lfoPhase(index, settings, now: now) { dot = LfoWave.cursor(settings, phase: phase) }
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
      if let dot { panelDot(g, panelPoint(dot, size, inset), compact: compact) }
    }
    .overlay {
      if moving {
        PanelDot(until: motion.lfoMovesUntil(index, settings)) { [settings] t in
          motion.lfoPhase(index, settings, now: t).flatMap { LfoWave.cursor(settings, phase: $0) }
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
/// `compact`: the collapsed line's thumbnail. Fix D (review 13-14 #1): as the LFO's, the open panel's dot is `PanelDot`'s.
struct EnvPanelView: View {
  @EnvironmentObject var state: RackBridgeState
  let index: Int
  let settings: EnvSettings
  var compact = false

  var body: some View {
    let motion = state.motion
    let now = Date()
    let shape = EnvShape(settings)
    let points = shape.points(perStage: compact ? 8 : 24)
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
      if compact, let p = motion.envPosition(index, settings, now: now) {
        panelDot(g, panelPoint(shape.dot(stage: p.stage, u: p.u), size, inset), compact: true)
      }
    }
    .overlay {
      if !compact {
        PanelDot(until: motion.envMovesUntil(index, settings)) { [settings] t in
          motion.envPosition(index, settings, now: t).map { shape.dot(stage: $0.stage, u: $0.u) }
        }
      }
    }
    .accessibilityElement(children: .ignore)
    .accessibilityLabel("Env \(index) shape")
    .accessibilityValue(motion.envPosition(index, settings, now: now).map { "\($0.stage), \(CvVolts.text(10 * EnvShape.level($0.u, curve: shape.curve)))" } ?? "no value")
  }
}

/// A panel's dot (`compact`: the thumbnail's, smaller) centred on `c`.
private func panelDot(_ g: GraphicsContext, _ c: CGPoint, compact: Bool) {
  let r: CGFloat = compact ? 2 : 3.5
  g.fill(Path(ellipseIn: CGRect(x: c.x - r, y: c.y - r, width: 2 * r, height: 2 * r)), with: .color(.primary))
}

/// Fix D (review 13-14 #1): the open panel's moving dot, an AppKit view over the panel's Canvas. A SwiftUI
/// `TimelineView` tick updated the whole page (about 6 % of a core on the dense Voice page, whatever the panel's size);
/// this view's timer only moves a small dot view (its layer: nothing is redrawn), at 25 Hz, and only while the dot moves
/// (until `until`: its sample's horizon, `ModulatorMotion.lfoMovesUntil` / `envMovesUntil`) and its window is on screen
/// and not occluded. Each snapshot hands it a new `position` (unit coordinates at a time) and `until`.
struct PanelDot: NSViewRepresentable {
  let until: Date?
  let position: (Date) -> ShapePoint?

  func makeNSView(context: Context) -> PanelDotNSView {
    let v = PanelDotNSView()
    v.update(until: until, position: position)
    return v
  }

  func updateNSView(_ v: PanelDotNSView, context: Context) { v.update(until: until, position: position) }

  static func dismantleNSView(_ v: PanelDotNSView, coordinator: ()) { v.update(until: nil, position: { _ in nil }) }
}

/// `PanelDot`'s view: transparent, takes no clicks, holds the dot; the layout harness finds it to check where the panels
/// animate. Fix H7 (the Live checklist, Note 2: the moving dot cost 8–9 % of a core): the dot is a sublayer of this
/// layer-backed view, never redrawn, its moves without implicit animation and without frame notifications, so a tick
/// changes one layer's position (offscreen, each tick had redrawn the dot's NSView: `scratchpad/m6/fixh/h7-before.log`).
final class PanelDotNSView: NSView {
  private var position: (Date) -> ShapePoint? = { _ in nil }
  private var until: Date?
  private var timer: Timer?
  private var occlusion: NSObjectProtocol?
  private let dot = CALayer()
  static let interval: TimeInterval = 1.0 / 25
  static let radius: CGFloat = 3.5
  /// Its timer is running (the layout harness's check).
  var animating: Bool { timer != nil }
  /// Where the dot is drawn, in this view's coordinates; nil while hidden (the layout harness's check).
  var dotFrame: NSRect? { dot.isHidden ? nil : dot.frame }

  override init(frame: NSRect) {
    super.init(frame: frame)
    wantsLayer = true
    layerContentsRedrawPolicy = .never
    postsFrameChangedNotifications = false
    postsBoundsChangedNotifications = false
    let r = PanelDotNSView.radius
    dot.bounds = CGRect(x: 0, y: 0, width: 2 * r, height: 2 * r)
    dot.cornerRadius = r
    dot.isHidden = true
    dot.actions = ["position": NSNull(), "bounds": NSNull(), "hidden": NSNull(), "backgroundColor": NSNull(), "contents": NSNull()]
    layer?.addSublayer(dot)
    colourDot()
  }

  required init?(coder: NSCoder) { fatalError("not used") }

  override var isFlipped: Bool { true }
  override func hitTest(_ point: NSPoint) -> NSView? { nil }
  override var wantsUpdateLayer: Bool { true }
  override func updateLayer() { colourDot() }

  override func viewDidChangeEffectiveAppearance() {
    super.viewDidChangeEffectiveAppearance()
    colourDot()
  }

  /// The label colour of the view's appearance (light or dark).
  private func colourDot() {
    var c = NSColor.labelColor.cgColor
    effectiveAppearance.performAsCurrentDrawingAppearance { c = NSColor.labelColor.cgColor }
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    dot.backgroundColor = c
    CATransaction.commit()
  }

  func update(until: Date?, position: @escaping (Date) -> ShapePoint?) {
    self.until = until
    self.position = position
    tick()
    reschedule()
  }

  override func setFrameSize(_ newSize: NSSize) {
    super.setFrameSize(newSize)
    tick()
  }

  /// Puts the dot where it is now (hidden without a position); past `until`, stops the timer.
  func tick() {
    CATransaction.begin()
    CATransaction.setDisableActions(true)
    if let p = position(Date()) {
      let c = panelPoint(p, bounds.size, 4)
      dot.position = c   // the backing layer of a flipped view is geometry-flipped: view coordinates (harness-checked)
      dot.isHidden = false
    } else {
      dot.isHidden = true
    }
    CATransaction.commit()
    if timer != nil, !(until.map { $0 > Date() } ?? false) { reschedule() }   // past the horizon: this was the last frame
  }

  override func viewDidMoveToWindow() {
    super.viewDidMoveToWindow()
    if let o = occlusion { NotificationCenter.default.removeObserver(o) }
    occlusion = nil
    if let w = window {
      occlusion = NotificationCenter.default.addObserver(forName: NSWindow.didChangeOcclusionStateNotification, object: w,
                                                         queue: .main) { [weak self] _ in
        MainActor.assumeIsolated { self?.shownChanged() }
      }
    }
    shownChanged()
  }

  /// The window came or went, or was covered or uncovered: the dot goes where it is now before the timer is decided
  /// (Codex confirmation of fix D #2: uncovered after its horizon, no timer runs and the dot stayed where the cover
  /// found it).
  private func shownChanged() {
    tick()
    reschedule()
  }

  /// Runs the timer while the dot moves and the window shows; stops it otherwise.
  private func reschedule() {
    let visible = window.map { $0.isVisible && $0.occlusionState.contains(.visible) } ?? false
    let moving = until.map { $0 > Date() } ?? false
    if visible && moving {
      guard timer == nil else { return }
      let t = Timer(timeInterval: PanelDotNSView.interval, repeats: true) { [weak self] _ in
        MainActor.assumeIsolated { self?.tick() }
      }
      RunLoop.main.add(t, forMode: .common)
      timer = t
    } else {
      timer?.invalidate()
      timer = nil
    }
  }
}

