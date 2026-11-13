import Foundation

// M5's editor logic, pure (design §3-§5, §8): the Modulators section of the Voice, CV and Mixer pages: four rows (LFO 1,
// LFO 2, Env 1, Env 2), each with its settings and which fields apply. M6 (its design §7, §9): each row collapses to one
// line (its summary, where it is routed), the controls that do not apply are hidden or swapped, the section is titled
// with the role; the shape panels' parts are in ModulatorPanels.swift. Every rule follows the plug-in's: modulators.h
// (the ranges), config.cpp (the names), route_commands.h setModulator (the Gate trigger only in a Voice),
// snapshot_json.h (the values).

/// The generators' choices in the plug-in's order (config.cpp's names) with their titles.
enum ModulatorChoices {
  static let shapes = [Choice(id: "sine", title: "Sine"), Choice(id: "triangle", title: "Triangle"),
                       Choice(id: "sawUp", title: "Saw up"), Choice(id: "sawDown", title: "Saw down"),
                       Choice(id: "square", title: "Square"), Choice(id: "random", title: "Random"),
                       Choice(id: "smoothRandom", title: "Smooth random")]
  static let rateModes = [Choice(id: "free", title: "Free"), Choice(id: "sync", title: "Sync")]
  /// M6 (design §9.1): the concept and the range.
  static let polarities = [Choice(id: "bipolar", title: "Bipolar ±5 V"), Choice(id: "unipolar", title: "Unipolar 0–10 V")]
  /// Fix E (review 17-18 #1): the polarity menu's own label, the range alone (its caption says "Polarity"; the items keep
  /// the full names): the long names left the LFO's Shape line wider than the page at 420 pt.
  static let polarityLabels = ["bipolar": "±5 V", "unipolar": "0–10 V"]
  static let triggers = [Choice(id: "loop", title: "Loop"), Choice(id: "gate", title: "Gate"),
                         Choice(id: "input", title: "Input"), Choice(id: "grid", title: "Grid")]
  /// A bar is four quarter notes whatever the set's meter (part 1 decision 3, design question 2).
  static let divisions = [Choice(id: "8bars", title: "8 bars"), Choice(id: "4bars", title: "4 bars"),
                          Choice(id: "2bars", title: "2 bars"), Choice(id: "1bar", title: "1 bar"),
                          Choice(id: "1/2", title: "1/2"), Choice(id: "1/4", title: "1/4"), Choice(id: "1/8", title: "1/8"),
                          Choice(id: "1/16", title: "1/16"), Choice(id: "1/32", title: "1/32")]
  static let divisionKinds = [Choice(id: "straight", title: "Straight"), Choice(id: "dotted", title: "Dotted"),
                              Choice(id: "triplet", title: "Triplet")]
}

/// The generators' ranges (modulators.h); the plug-in clamps to them, so the editor compares clamped values.
enum ModulatorLimits {
  static let rateHz = 0.01...100.0
  static let phase = 0.0...360.0
  static let width = 5.0...95.0
  static let envMs = 0.5...30_000.0
  static let sustain = 0.0...100.0
  static let curve = -1.0...1.0
  static let thresholdV = -10.0...10.0

  /// `v` within `range`; nil for a non-finite value (the plug-in refuses it: nothing is sent).
  static func clamped(_ v: Double, _ range: ClosedRange<Double>) -> Double? {
    v.isFinite ? min(max(v, range.lowerBound), range.upperBound) : nil
  }
}

/// The role and instance slot a Modulators row was drawn for. Its edits carry it: a field's typed draft commits when
/// the field goes (M6: `NumericFieldView`'s onDisappear, or the close flush), which can be after a state load changed the role
/// or the slot, and `EditorCore.setModulator` then discards it instead of editing the new role's generator of the same
/// index (Codex gate D 4). The role is the page's (`ModulatorsSection(_:page:)`), not the snapshot's: a page reads the
/// live snapshot, and SwiftUI can draw the outgoing page once more with the new snapshot before it removes it (the
/// layout harness saw a Voice row commit with a CV origin that way). M6 (Codex plan round 1 #3): and the state-load
/// count the row was drawn at (`Snapshot.stateLoads`): a draft typed, or a drag's last value sent, after a preset or a set
/// loaded over the instance is discarded too, instead of overwriting the loaded value; route rows carry one as well
/// (`EditorCore.editRoute`).
struct ModulatorOrigin: Equatable {
  let instanceId: Int
  let role: String
  let stateLoads: Int

  init(instanceId: Int, role: String, stateLoads: Int = 0) {
    self.instanceId = instanceId
    self.role = role
    self.stateLoads = stateLoads
  }

  init(_ s: Snapshot) { self.init(instanceId: s.instanceId, role: s.instance.role, stateLoads: s.stateLoads) }
}

/// One LFO row: its settings, which controls show, the collapsed line.
struct LfoRow: Equatable, Identifiable {
  let index: Int
  let origin: ModulatorOrigin
  var id: String { "lfo\(index)" }
  var title: String { "LFO \(index)" }
  let settings: LfoSettings
  /// M6 (design §7, §9): the knobs' default ticks, the role's (`ModulatorDefaults`).
  let defaults: LfoSettings
  /// Free: the Rate knob; synced: the division menu, in the same place (design §9.2).
  let free: Bool
  /// Square only (design §9.2: shown only then).
  let widthShown: Bool
  /// Free only: a synced LFO's phase is the song position's while Live plays (part 1 decision 5).
  let resetOnPlayEnabled: Bool
  /// Shown in a Voice only (no gates elsewhere); enabled in free mode.
  let resetOnNoteShown: Bool
  let resetOnNoteEnabled: Bool
  /// The collapsed line's key values: "Sine 1.00 Hz", "Triangle 1/8." (synced, Live's notation).
  let summary: String
  /// Where it goes: "→ Aux · voice 1", "→ Fine · all voices +1", "not routed" (`ModulatorsSection.routedTo`).
  let routedTo: String
  let routed: Bool
  /// The live value in volts; nil while the plug-in sends none.
  let volts: Double?
}

/// One envelope row: its settings, which controls show, what its trigger needs, the collapsed line.
struct EnvRow: Equatable, Identifiable {
  /// The trigger's own line, of a fixed height (design §9.2): Loop: Reset on play; Input: the input, its threshold and the
  /// Trigger button; Grid: the division; Gate (in a Voice): the Trigger button; none: a Gate envelope outside a Voice.
  enum Extra: Equatable { case loop, input, grid, gate, none }

  let index: Int
  let origin: ModulatorOrigin
  var id: String { "env\(index)" }
  var title: String { "Env \(index)" }
  let settings: EnvSettings
  /// The trigger menu: Gate is offered in a Voice only (design §5, §8).
  let triggers: [(choice: Choice, enabled: Bool)]
  /// Gate and Input hold a level (design §5): sustain and release show; Loop and Grid fall to 0 V: hidden, `fallCaption`
  /// in their place (design §9.2).
  let held: Bool
  let extra: Extra
  /// Why it reads nothing (a Gate envelope outside a Voice, only from a hand-edited state); nil otherwise.
  let note: String?
  /// M6: the knobs' default ticks, the role's (`ModulatorDefaults`).
  let defaults: EnvSettings
  /// The Trigger button shows (design §10.1): a Gate envelope in a Voice, an Input envelope.
  let triggerButton: Bool
  /// "Gate · A 10.0 ms · D 300 ms · S 70 % · R 300 ms", "Loop · A 200 ms · D 800 ms", "Grid 1/16T · …", "Input 3 · …".
  let summary: String
  let routedTo: String
  let routed: Bool
  let volts: Double?
  /// Task 17b: an Input envelope's input menu: the instance device's input ports (`ModSection.inputSources`; AC-coupled and
  /// unmapped ones greyed with their reason), plus the current input when the menu lacks it ("es9.in3 — not in this
  /// studio"); the selection is `settings.inputName`.
  var inputs: [(choice: Choice, enabled: Bool)] = []
  /// Why the current input port does not resolve (`studio.unresolved`), shown red; nil when it does.
  var inputUnresolved: String? = nil

  static let fallCaption = "Loop and Grid fall to 0\u{00A0}V after the decay"   // review 13-14 #11: "0 V" never breaks

  /// The Sustain knob's help (design §9.2: a percent of the peak, the volts beside it): "70 % of the peak (7.0 V)".
  var sustainHelp: String { String(format: "%.0f %% of the peak (%.1f V).", settings.sustain, settings.sustain / 10) }

  static func == (a: EnvRow, b: EnvRow) -> Bool {
    a.index == b.index && a.origin == b.origin && a.settings == b.settings && a.triggers.map(\.choice) == b.triggers.map(\.choice)
      && a.triggers.map(\.enabled) == b.triggers.map(\.enabled) && a.held == b.held && a.extra == b.extra && a.note == b.note
      && a.defaults == b.defaults && a.triggerButton == b.triggerButton && a.summary == b.summary && a.routedTo == b.routedTo
      && a.routed == b.routed && a.volts == b.volts && a.inputs.map(\.choice) == b.inputs.map(\.choice)
      && a.inputs.map(\.enabled) == b.inputs.map(\.enabled) && a.inputUnresolved == b.inputUnresolved
  }
}

/// The Modulators section (design §8), above the Mod section of the Voice, CV and Mixer pages.
struct ModulatorsSection: Equatable {
  let lfos: [LfoRow]
  let envs: [EnvRow]
  /// The role and slot the rows were drawn for (every row's edits carry it).
  let origin: ModulatorOrigin
  /// The fields take input (an instance slot; the page disables itself otherwise).
  let editable: Bool
  let footer: String
  /// M6 (review C2): the role's own generators: "Voice modulators", "CV modulators", "Mixer modulators".
  let title: String
  /// A route of the role reads a modulator: the section's rule opens it (design §7).
  let routed: Bool

  /// The line under the section (M6, review D3: one line; the rest is in the help tags).
  static let footerText = "Drag, scroll or double-click a knob; Option-click for its default. Synced divisions count 4/4 bars."
  /// The collapsed section's one line.
  let collapsedLine: String

  /// `page`: the role of the page drawing the section ("voice", "cv", "mixer"); the snapshot's role when nil.
  init(_ s: Snapshot, page: String? = nil) {
    let voice = s.instance.role == "voice"
    let mod = RouteText.modulators(s)
    let values = s.mod.values?.count == 4 ? s.mod.values : nil
    let origin = ModulatorOrigin(instanceId: s.instanceId, role: page ?? s.instance.role, stateLoads: s.stateLoads)
    self.origin = origin
    let defaults = ModulatorDefaults.settings(role: origin.role)
    lfos = (1...ModulatorSettings.count).map { n in
      let l = mod.lfo[n - 1]
      let free = l.rateMode != "sync"
      let to = ModulatorsSection.routedTo(source: "lfo\(n)", s)
      return LfoRow(index: n, origin: origin, settings: l, defaults: defaults.lfo[n - 1], free: free, widthShown: l.shape == "square",
                    resetOnPlayEnabled: free, resetOnNoteShown: voice, resetOnNoteEnabled: free,
                    summary: ModulatorsSection.summary(l), routedTo: to.text, routed: to.routed, volts: values?[n - 1])
    }
    envs = (1...ModulatorSettings.count).map { n in
      let e = mod.env[n - 1]
      let held = e.trigger == "gate" || e.trigger == "input"
      let extra: EnvRow.Extra = switch e.trigger {
      case "loop": .loop
      case "input": .input
      case "grid": .grid
      case "gate" where voice: .gate
      default: .none
      }
      let to = ModulatorsSection.routedTo(source: "env\(n)", s)
      var inputs = ModSection.inputSources(s).map { (choice: Choice(id: $0.id, title: $0.title), enabled: $0.selectable) }
      let unresolved = e.inputName.flatMap { s.studio.unresolved[$0] }.map { StatusText.plain($0) }
      if let p = e.inputName, !inputs.contains(where: { $0.choice.id == p }) {
        inputs.append((Choice(id: p, title: "\(PortTable.displayName(p, in: s.studio.ports)) — \(unresolved ?? "unknown port")"), false))
      }
      return EnvRow(index: n, origin: origin, settings: e,
                    triggers: ModulatorChoices.triggers.map { ($0, $0.id != "gate" || voice) },
                    held: held, extra: extra,
                    note: e.trigger == "gate" && !voice ? "A Gate envelope reads 0 V outside a Voice: pick another trigger." : nil,
                    defaults: defaults.env[n - 1], triggerButton: e.trigger == "input" || (e.trigger == "gate" && voice),
                    summary: ModulatorsSection.summary(e), routedTo: to.text, routed: to.routed, volts: values?[2 + n - 1],
                    inputs: inputs, inputUnresolved: unresolved)
    }
    editable = s.instanceId != 0
    footer = ModulatorsSection.footerText
    title = "\(Choices.title(of: origin.role, in: Choices.roles)) modulators"
    routed = lfos.contains { $0.routed } || envs.contains { $0.routed }
    let n = lfos.filter(\.routed).count + envs.filter(\.routed).count
    collapsedLine = "LFO 1, LFO 2, Env 1, Env 2 · " + (n == 0 ? "none routed" : "\(n) routed")
  }

  /// M6 (review A2): where a generator ("lfo1" … "env2") goes: "→ " and the first route's destination (one that is on
  /// first), " +n" for the n others, " (off)" when every one is off; "not routed" when no route of the role reads it.
  static func routedTo(source: String, _ s: Snapshot) -> (text: String, routed: Bool) {
    let reading = RouteText.routes(s).filter { $0.source == source }
    guard let first = reading.first(where: \.on) ?? reading.first else { return ("not routed", false) }
    let more = reading.count > 1 ? " +\(reading.count - 1)" : ""
    let off = reading.contains(where: \.on) ? "" : " (off)"
    return ("→ " + RouteText.destination(dest: first.dest, index: first.index, s) + more + off, true)
  }

  /// An LFO's key values: the shape and the rate ("Sine 1.00 Hz") or, synced, the division ("Triangle 1/8.").
  static func summary(_ l: LfoSettings) -> String {
    let shape = Choices.title(of: l.shape, in: ModulatorChoices.shapes)
    let timing = l.rateMode == "sync" ? DivisionChoice.title(division: l.division, kind: l.divisionKind) : NumericFormat.hertz.text(l.rateHz)
    return "\(shape) \(timing)"
  }

  /// An envelope's trigger and times: "Gate · A 10.0 ms · D 300 ms · S 70 % · R 300 ms"; Loop and Grid end at the decay;
  /// Grid names its division, Input its input ("Input 3" for ES-8 in 3; Task 17b: another port by its label, "Input ES-9 in 3").
  static func summary(_ e: EnvSettings) -> String {
    let ms = NumericFormat.milliseconds
    var trigger = Choices.title(of: e.trigger, in: ModulatorChoices.triggers)
    if e.trigger == "grid" { trigger += " " + DivisionChoice.title(division: e.division, kind: e.divisionKind) }
    if e.trigger == "input", let p = e.inputName {
      trigger += " " + (PortTable.es8InNumber(p).map(String.init) ?? PortTable.displayName(p))
    }
    var parts = [trigger, "A " + ms.text(e.attackMs), "D " + ms.text(e.decayMs)]
    if e.trigger == "gate" || e.trigger == "input" {
      parts += ["S " + NumericFormat.percent.text(e.sustain), "R " + ms.text(e.releaseMs)]
    }
    return parts.joined(separator: " · ")
  }
}
