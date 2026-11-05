import Foundation

// M5's editor logic, pure (design §3-§5, §8): the Modulators section of the Voice, CV and Mixer pages: four rows (LFO 1,
// LFO 2, Env 1, Env 2), each with its settings, which fields apply (the rest are greyed) and a live value bar. Every
// rule follows the plug-in's: modulators.h (the ranges), config.cpp (the names), route_commands.h setModulator (the
// Gate trigger only in a Voice), snapshot_json.h (the values).

/// The generators' choices in the plug-in's order (config.cpp's names) with their titles.
enum ModulatorChoices {
  static let shapes = [Choice(id: "sine", title: "Sine"), Choice(id: "triangle", title: "Triangle"),
                       Choice(id: "sawUp", title: "Saw up"), Choice(id: "sawDown", title: "Saw down"),
                       Choice(id: "square", title: "Square"), Choice(id: "random", title: "Random"),
                       Choice(id: "smoothRandom", title: "Smooth random")]
  static let rateModes = [Choice(id: "free", title: "Free"), Choice(id: "sync", title: "Sync")]
  static let polarities = [Choice(id: "bipolar", title: "±5 V"), Choice(id: "unipolar", title: "0–10 V")]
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

/// A generator's live value as a bar (design §8): where the value sits in the generator's span (an LFO −5…+5 V bipolar
/// or 0…+10 V unipolar, an envelope 0…+10 V) and the text beside it.
struct ModulatorValueBar: Equatable {
  /// 0...1 within the span; nil while the plug-in sends no values (no bank).
  let fraction: Double?
  /// Where 0 V sits (0.5 for a bipolar LFO, else 0): the bar grows from there.
  let zero: Double
  /// "+2.50 V", or "—" without a value.
  let text: String

  init(volts: Double?, low: Double, high: Double) {
    zero = low < 0 ? (0 - low) / (high - low) : 0
    if let v = volts, v.isFinite {
      fraction = min(max((v - low) / (high - low), 0), 1)
      text = CvVolts.text(v)
    } else {
      fraction = nil
      text = "—"
    }
  }
}

/// The role and instance slot a Modulators row was drawn for. Its edits carry it: a field's typed draft commits when
/// the field goes (`NumberField`'s onDisappear, or the close flush), which can be after a state load changed the role
/// or the slot, and `EditorCore.setModulator` then discards it instead of editing the new role's generator of the same
/// index (Codex gate D 4). The role is the page's (`ModulatorsSection(_:page:)`), not the snapshot's: a page reads the
/// live snapshot, and SwiftUI can draw the outgoing page once more with the new snapshot before it removes it (the
/// layout harness saw a Voice row commit with a CV origin that way).
struct ModulatorOrigin: Equatable {
  let instanceId: Int
  let role: String

  init(instanceId: Int, role: String) {
    self.instanceId = instanceId
    self.role = role
  }

  init(_ s: Snapshot) { self.init(instanceId: s.instanceId, role: s.instance.role) }
}

/// One LFO row: its settings and which fields apply.
struct LfoRow: Equatable, Identifiable {
  let index: Int
  let origin: ModulatorOrigin
  var id: String { "lfo\(index)" }
  var title: String { "LFO \(index)" }
  let settings: LfoSettings
  /// Free: the rate in Hz applies; synced: the division and its kind (design §8: the other is greyed).
  let rateEnabled: Bool
  let divisionEnabled: Bool
  /// Square only.
  let widthEnabled: Bool
  /// Free only: a synced LFO's phase is the song position's while Live plays (part 1 decision 5).
  let resetOnTransportEnabled: Bool
  /// Shown in a Voice only (no gates elsewhere); enabled in free mode.
  let resetOnNoteShown: Bool
  let resetOnNoteEnabled: Bool
  let bar: ModulatorValueBar
}

/// One envelope row: its settings, which fields apply and what its trigger needs.
struct EnvRow: Equatable, Identifiable {
  /// The line under the times: the trigger's own fields.
  enum Extra: Equatable { case loop, input, grid, none }

  let index: Int
  let origin: ModulatorOrigin
  var id: String { "env\(index)" }
  var title: String { "Env \(index)" }
  let settings: EnvSettings
  /// The trigger menu: Gate is offered in a Voice only (design §5, §8).
  let triggers: [(choice: Choice, enabled: Bool)]
  /// Gate and Input: a held level (design §5); Loop and Grid decay to 0 V (greyed).
  let sustainEnabled: Bool
  let releaseEnabled: Bool
  let extra: Extra
  /// Why it reads nothing (a Gate envelope outside a Voice, only from a hand-edited state); nil otherwise.
  let note: String?
  let bar: ModulatorValueBar

  static func == (a: EnvRow, b: EnvRow) -> Bool {
    a.index == b.index && a.origin == b.origin && a.settings == b.settings && a.triggers.map(\.choice) == b.triggers.map(\.choice)
      && a.triggers.map(\.enabled) == b.triggers.map(\.enabled) && a.sustainEnabled == b.sustainEnabled
      && a.releaseEnabled == b.releaseEnabled && a.extra == b.extra && a.note == b.note && a.bar == b.bar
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

  /// The help text under the section (the units of design §3, vibrato's amounts, 4/4 bars).
  static let footerText = "LFOs give −5…+5 V (bipolar) or 0…+10 V, envelopes 0…+10 V: route them in the Mod section like an input (onto calibrated pitch 1 V is 12 semitones, so vibrato is amount 0.01–0.05). Synced divisions count 4/4 bars."

  /// `page`: the role of the page drawing the section ("voice", "cv", "mixer"); the snapshot's role when nil.
  init(_ s: Snapshot, page: String? = nil) {
    let voice = s.instance.role == "voice"
    let mod = RouteText.modulators(s)
    let values = s.mod.values?.count == 4 ? s.mod.values : nil
    let origin = ModulatorOrigin(instanceId: s.instanceId, role: page ?? s.instance.role)
    self.origin = origin
    lfos = (1...ModulatorSettings.count).map { n in
      let l = mod.lfo[n - 1]
      let free = l.rateMode != "sync"
      let uni = l.polarity == "unipolar"
      return LfoRow(index: n, origin: origin, settings: l, rateEnabled: free, divisionEnabled: !free, widthEnabled: l.shape == "square",
                    resetOnTransportEnabled: free, resetOnNoteShown: voice, resetOnNoteEnabled: free,
                    bar: ModulatorValueBar(volts: values?[n - 1], low: uni ? 0 : -5, high: uni ? 10 : 5))
    }
    envs = (1...ModulatorSettings.count).map { n in
      let e = mod.env[n - 1]
      let held = e.trigger == "gate" || e.trigger == "input"
      let extra: EnvRow.Extra = e.trigger == "loop" ? .loop : e.trigger == "input" ? .input : e.trigger == "grid" ? .grid : .none
      return EnvRow(index: n, origin: origin, settings: e,
                    triggers: ModulatorChoices.triggers.map { ($0, $0.id != "gate" || voice) },
                    sustainEnabled: held, releaseEnabled: held, extra: extra,
                    note: e.trigger == "gate" && !voice ? "A Gate envelope reads 0 V outside a Voice: pick another trigger." : nil,
                    bar: ModulatorValueBar(volts: values?[2 + n - 1], low: 0, high: 10))
    }
    editable = s.instanceId != 0
    footer = ModulatorsSection.footerText
  }
}
