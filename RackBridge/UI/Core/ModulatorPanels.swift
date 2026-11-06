import Foundation

// M6 Phase C (design §6, §7, §9): the modulator rows' pure parts: the roles' defaults as the plug-in has them, the one
// division menu in Live's notation, the shape panels' drawings, the live position between snapshots, and which rows are
// open. The views (ModulatorViews.swift) draw what these say.

/// The roles' generator defaults (engine config.h `defaultModSettings`, design §9.3): what a new instance has, and the
/// knobs' default ticks. The Clock role (no generators) and an unknown role: the settings' own defaults.
enum ModulatorDefaults {
  static func settings(role: String) -> ModulatorSettings {
    var m = ModulatorSettings()
    guard ["voice", "cv", "mixer"].contains(role) else { return m }
    m.lfo[1].shape = "triangle"
    m.lfo[1].rateHz = 0.25
    func loop(_ e: inout EnvSettings, _ attackMs: Double, _ decayMs: Double) {
      e.trigger = "loop"
      e.attackMs = attackMs
      e.decayMs = decayMs
    }
    if role == "voice" {
      m.env[0].trigger = "gate"
      loop(&m.env[1], 200, 800)
    } else {
      loop(&m.env[0], 200, 800)
      loop(&m.env[1], 500, 2000)
    }
    return m
  }
}

/// One entry of the division menu in Live's notation (design §9.1): the two saved keys (`division`, `divisionKind`) as
/// one choice. Used by the LFO's sync and the Grid trigger.
struct DivisionChoice: Equatable, Identifiable {
  /// "8bars" … "1/32" (ModulatorChoices.divisions).
  let division: String
  /// "straight", "dotted" or "triplet".
  let kind: String
  var id: String { "\(division)|\(kind)" }
  var title: String { DivisionChoice.title(division: division, kind: kind) }

  static let kinds = ["straight", "dotted", "triplet"]
  /// Straight, then dotted, then triplet, each from 8 bars to 1/32 (the menu draws a divider between the groups).
  static let all: [DivisionChoice] = kinds.flatMap { k in ModulatorChoices.divisions.map { DivisionChoice(division: $0.id, kind: k) } }
  /// The longest titles ("8 bars T", "8 bars." …): the LFO row reserves the menu's width for them (fix D).
  static let widest: [String] = {
    let titles = all.map(\.title)
    let longest = titles.map(\.count).max() ?? 0
    return titles.filter { $0.count >= longest - 1 }
  }()

  /// "1/8", "1/8." (dotted), "1/8T" (triplet); "2 bars", "2 bars.", "2 bars T". A division or kind this editor does not
  /// know shows as sent.
  static func title(division: String, kind: String) -> String {
    let base = Choices.title(of: division, in: ModulatorChoices.divisions)
    switch kind {
    case "straight": return base
    case "dotted": return base + "."
    case "triplet": return base.hasSuffix("bar") || base.hasSuffix("bars") ? base + " T" : base + "T"
    default: return "\(base) \(kind)"
    }
  }
}

/// A point of a shape panel's drawing in a unit box: x 0…1 left to right, y 0…1 bottom to top (the generator's span).
struct ShapePoint: Equatable {
  let x: Double
  let y: Double
}

/// An envelope's drawing (design §6): its stages side by side on a compressed time scale (`width(ms:)`: 0.5 ms and 30 s
/// both visible), the curve applied as the plug-in applies it (y = envCurve(u, curve), 0…10 V), and where a stage and a
/// linear position u put the dot. Loop and Grid draw the attack and the decay to 0 V; Gate and Input add a sustain of
/// fixed width at the sustain level and the release.
struct EnvShape: Equatable {
  let attack: ClosedRange<Double>
  let decay: ClosedRange<Double>
  /// Gate and Input only.
  let sustain: ClosedRange<Double>?
  let release: ClosedRange<Double>?
  let curve: Double
  /// The sustain position u (Gate, Input): envCurveInverse(sustain / 100); 0 for Loop and Grid (they fall to 0 V).
  let end: Double

  /// The sustain segment's width, in `width(ms:)`'s units (as wide as a 30 ms stage).
  static let sustainWidth = 1.5
  /// The narrowest a stage is drawn.
  static let minWidth = 0.15

  /// A stage's drawn width: log10(1 + ms): 0.5 ms 0.18, 10 ms 1.04, 300 ms 2.48, 30 s 4.48.
  static func width(ms: Double) -> Double { max(log10(1 + (ms.isFinite ? max(ms, 0) : 0)), minWidth) }

  /// modulators.cpp envCurve: (e^(k u) − 1) / (e^k − 1), k = 5 × curve; u at curve 0.
  static func level(_ u: Double, curve: Double) -> Double {
    let x = min(max(u, 0), 1)
    let k = 5 * curve
    return abs(k) > 1e-6 ? expm1(k * x) / expm1(k) : x
  }

  /// modulators.cpp envCurveInverse: the u whose level is `v`.
  static func position(_ v: Double, curve: Double) -> Double {
    let x = min(max(v, 0), 1)
    let k = 5 * curve
    return abs(k) > 1e-6 ? min(max(log1p(x * expm1(k)) / k, 0), 1) : x
  }

  init(_ e: EnvSettings) {
    let held = e.trigger == "gate" || e.trigger == "input"
    let c = e.curve.isFinite ? min(max(e.curve, -1), 1) : 0
    let a = EnvShape.width(ms: e.attackMs), d = EnvShape.width(ms: e.decayMs)
    let s = held ? EnvShape.sustainWidth : 0, r = held ? EnvShape.width(ms: e.releaseMs) : 0
    let total = a + d + s + r
    attack = 0...(a / total)
    decay = (a / total)...((a + d) / total)
    sustain = held ? ((a + d) / total)...((a + d + s) / total) : nil
    release = held ? ((a + d + s) / total)...1 : nil
    curve = c
    end = held ? EnvShape.position((e.sustain.isFinite ? min(max(e.sustain, 0), 100) : 70) / 100, curve: c) : 0
  }

  /// The drawing, `n` points per stage, left to right.
  func points(perStage n: Int = 24) -> [ShapePoint] {
    func stage(_ r: ClosedRange<Double>, _ u: (Double) -> Double) -> [ShapePoint] {
      (0...n).map { i in
        let t = Double(i) / Double(n)
        return ShapePoint(x: r.lowerBound + t * (r.upperBound - r.lowerBound), y: EnvShape.level(u(t), curve: curve))
      }
    }
    var p = stage(attack) { $0 } + stage(decay) { 1 - $0 * (1 - end) }
    if let s = sustain { p += stage(s) { _ in end } }
    if let r = release { p += stage(r) { end * (1 - $0) } }
    return p
  }

  /// Where the dot sits for a stage name ("idle", "attack", "decay", "sustain", "release") and a linear position u: the
  /// level is the curve at u; along the stage by how far u has come (the sustain's middle while sustaining; idle at the
  /// drawing's end, at 0 V).
  func dot(stage: String, u: Double) -> ShapePoint {
    let x = min(max(u, 0), 1)
    let y = EnvShape.level(x, curve: curve)
    func along(_ r: ClosedRange<Double>, _ f: Double) -> Double { r.lowerBound + min(max(f, 0), 1) * (r.upperBound - r.lowerBound) }
    switch stage {
    case "attack": return ShapePoint(x: along(attack, x), y: y)
    case "decay": return ShapePoint(x: along(decay, end < 1 ? (1 - x) / (1 - end) : 1), y: y)
    case "sustain":
      guard let s = sustain else { return ShapePoint(x: decay.upperBound, y: y) }
      return ShapePoint(x: (s.lowerBound + s.upperBound) / 2, y: y)
    case "release":
      guard let r = release else { return ShapePoint(x: decay.upperBound, y: y) }
      return ShapePoint(x: along(r, end > 0 ? 1 - x / end : 1), y: y)
    default: return ShapePoint(x: 1, y: 0)
    }
  }
}

/// An LFO's drawing (design §6): one cycle from its reset point (x 0 is where a reset starts it: the phase offset), the
/// plug-in's wave (modulators.cpp lfoWave), y 0…1 within its span (bipolar −5…+5 V, unipolar 0…+10 V). Random and
/// Smooth random have no fixed wave: their panel draws the values the snapshots showed (`ModulatorMotion.tracks`).
enum LfoWave {
  /// The wave at output phase `y` (0…1), −1…+1; nil for Random and Smooth random.
  static func value(shape: String, phase y: Double, width: Double) -> Double? {
    switch shape {
    case "sine": return sin(2 * .pi * y)
    case "triangle": return y < 0.25 ? 4 * y : (y < 0.75 ? 2 - 4 * y : 4 * y - 4)
    case "sawUp": return 2 * y - 1
    case "sawDown": return 1 - 2 * y
    case "square": return y < width / 100 ? 1 : -1
    default: return nil
    }
  }

  /// The phase offset as the plug-in reads it: degrees / 360, 0 for 360°.
  static func offset(_ l: LfoSettings) -> Double {
    let o = (l.phase.isFinite ? l.phase : 0) / 360
    return o >= 1 || o < 0 ? 0 : o
  }

  /// One cycle from the reset point, `n` + 1 points; nil for Random and Smooth random.
  static func points(_ l: LfoSettings, n: Int = 96) -> [ShapePoint]? {
    guard value(shape: l.shape, phase: 0, width: l.width) != nil else { return nil }
    let o = offset(l)
    return (0...n).map { i in
      let x = Double(i) / Double(n)
      var y = x + o
      if y >= 1 { y -= 1 }
      return ShapePoint(x: x, y: (value(shape: l.shape, phase: y, width: l.width)! + 1) / 2)
    }
  }

  /// The cursor for an output phase (offset included, as `mod.phases` has it): x along the drawn cycle, y the wave there.
  static func cursor(_ l: LfoSettings, phase: Double) -> ShapePoint? {
    guard let v = value(shape: l.shape, phase: phase, width: l.width) else { return nil }
    var x = phase - offset(l)
    if x < 0 { x += 1 }
    return ShapePoint(x: min(max(x, 0), 1), y: (v + 1) / 2)
  }

  /// Volts as a fraction of the LFO's span (bipolar −5…+5 V, unipolar 0…+10 V), clamped.
  static func spanFraction(volts: Double, polarity: String) -> Double {
    let f = polarity == "unipolar" ? volts / 10 : (volts + 5) / 10
    return f.isFinite ? min(max(f, 0), 1) : 0
  }
}

/// The generators' live positions between the 4 Hz snapshots (design §6). Each snapshot's positions are kept with the
/// time they arrived; the panels move on from there: an LFO at the rate the snapshot gives (`mod.rates`: free, the rate;
/// synced, the tempo's, which the editor does not know; Codex plan round 1 #6: a synced LFO can run whole cycles between
/// two snapshots, which two phases cannot show), an envelope along its stage at the settings' rate, stopped at the
/// stage's end. Without rates (an older plug-in) an LFO moves at its free rate, or synced at the speed its last two
/// snapshots show. An LFO sample is new when the snapshot's publication (`mod.seq`) moved on (Codex plan round 2 #5: a
/// stalled io thread repeats the same publication, and the cursor then stops at the horizon); without one, by the rule
/// below. Drawing only: nothing is sent. An envelope sample is new when the publication moved on too (Codex gate 3 #2),
/// else when its position changed (a position a snapshot repeats keeps its time: it stands still); an LFO phase a
/// snapshot repeats is a new sample when at least half a cycle passed (whole cycles went by), and keeps its time otherwise
/// (the same publication again).
struct ModulatorMotion: Equatable {
  struct LfoSample: Equatable {
    var phase: Double
    var at: Date
    /// Cycles per second at this sample (nil: the snapshot gave none).
    var rate: Double? = nil
    /// The publication it came from (`mod.seq`; nil: the snapshot gave none).
    var seq: Int? = nil
  }

  struct EnvSample: Equatable {
    var stage: String
    var u: Double
    var at: Date
    /// The publication it came from (`mod.seq`; nil: the snapshot gave none).
    var seq: Int? = nil
  }

  private(set) var lfo: [LfoSample?] = [nil, nil]
  private(set) var lfoPrevious: [LfoSample?] = [nil, nil]
  private(set) var env: [EnvSample?] = [nil, nil]
  /// Each envelope's sample before the last (Codex gate 3 #3: the slope of an upward settle).
  private(set) var envPrevious: [EnvSample?] = [nil, nil]
  /// Each LFO's values (volts) as the snapshots showed them, oldest first, at most `trackLength`: Random and Smooth random
  /// draw these.
  private(set) var tracks: [[Double]] = [[], []]
  static let trackLength = 16
  /// The furthest a position moves on past its snapshot (two snapshots' worth): a stalled plug-in does not run away.
  static let horizon: TimeInterval = 0.5

  /// A snapshot's mod status, arrived at `now`. No values (no bank): everything is forgotten.
  mutating func observe(_ m: ModStatus, now: Date) {
    guard let values = m.values, values.count == 4, let phases = m.phases, phases.count == 4 else {
      self = ModulatorMotion()
      return
    }
    let rates = m.rates?.count == 2 ? m.rates : nil
    for i in 0..<2 {
      let rate = rates.map { $0[i].isFinite ? max($0[i], 0) : 0 }
      let fresh: Bool
      if let last = lfo[i], let a = last.seq, let b = m.seq {
        fresh = a != b   // Codex plan round 2 #5: the publication's identity decides (a stalled io thread repeats it)
      } else if let last = lfo[i], last.phase == phases[i] {
        fresh = (rate ?? 0) * now.timeIntervalSince(last.at) >= 0.5   // whole cycles went by, or the same publication
      } else {
        fresh = true
      }
      if fresh {
        lfoPrevious[i] = lfo[i]
        lfo[i] = LfoSample(phase: phases[i], at: now, rate: rate, seq: m.seq)
        tracks[i] = Array((tracks[i] + [values[i]]).suffix(ModulatorMotion.trackLength))
      } else {
        lfo[i]?.rate = rate
      }
      let stage = m.stages.map { $0.count == 2 ? $0[i] : "idle" } ?? "idle"
      // Codex gate 3 #2: a new publication is a fresh sample even where it repeats the position (a looping or
      // retriggered envelope); the same publication again keeps its time. Without one, a repeated position does.
      let envFresh: Bool
      if let last = env[i], let a = last.seq, let b = m.seq {
        envFresh = a != b
      } else {
        envFresh = env[i]?.stage != stage || env[i]?.u != phases[2 + i]
      }
      if envFresh {
        envPrevious[i] = env[i]
        env[i] = EnvSample(stage: stage, u: phases[2 + i], at: now, seq: m.seq)
      }
    }
  }

  private static func elapsed(_ since: Date, _ now: Date) -> Double { min(max(now.timeIntervalSince(since), 0), horizon) }

  /// LFO `index` (1…2)'s speed in cycles per second from its sample `s`: the published rate; without one, the free rate,
  /// or synced the speed its last two samples show.
  private func lfoSpeed(_ index: Int, _ s: LfoSample, _ l: LfoSettings) -> Double {
    if let r = s.rate { return r }
    if l.rateMode == "sync" {
      guard let p = lfoPrevious[index - 1], s.at > p.at else { return 0 }
      var d = s.phase - p.phase
      if d < 0 { d += 1 }
      return d / s.at.timeIntervalSince(p.at)
    }
    return l.rateHz.isFinite ? min(max(l.rateHz, ModulatorLimits.rateHz.lowerBound), ModulatorLimits.rateHz.upperBound) : 0
  }

  /// LFO `index` (1…2)'s output phase at `now`; nil before a snapshot with values.
  func lfoPhase(_ index: Int, _ l: LfoSettings, now: Date) -> Double? {
    guard (1...2).contains(index), let s = lfo[index - 1] else { return nil }
    let y = s.phase + lfoSpeed(index, s, l) * ModulatorMotion.elapsed(s.at, now)
    return y - floor(y)
  }

  /// Review 13-14 #1: until when LFO `index`'s cursor moves (its sample's time plus the horizon; it may be past); nil when
  /// it stands (no sample, no speed). The open panel redraws only until then.
  func lfoMovesUntil(_ index: Int, _ l: LfoSettings) -> Date? {
    guard (1...2).contains(index), let s = lfo[index - 1], lfoSpeed(index, s, l) != 0 else { return nil }
    return s.at.addingTimeInterval(ModulatorMotion.horizon)
  }

  /// Review 13-14 #1: until when envelope `index`'s dot moves (its sample's time plus the horizon); nil when it stands (no
  /// sample, sustain or idle, a stage at its end).
  func envMovesUntil(_ index: Int, _ e: EnvSettings) -> Date? {
    guard (1...2).contains(index), let s = env[index - 1] else { return nil }
    let until = s.at.addingTimeInterval(ModulatorMotion.horizon)
    return envPosition(index, e, now: s.at)?.u != envPosition(index, e, now: until)?.u ? until : nil
  }

  /// Envelope `index` (1…2)'s stage and linear position at `now`, moved on along its stage (attack: 1 / attack; decay: to
  /// the sustain level, or 0 for Loop and Grid, in the decay time; release: from the sustain level to 0 in the release
  /// time) and held at the stage's end; nil before a snapshot with values. Codex gate 3 #3: a decay below the sustain
  /// level (the level was raised) settles upwards as the engine does (modulators.cpp: from where it is to the level in the
  /// decay time, at a constant step): at the slope its last two samples show while both rise in the decay, else at
  /// (level − u) / decay from this sample (the engine's step if the settle began here; never 0).
  func envPosition(_ index: Int, _ e: EnvSettings, now: Date) -> (stage: String, u: Double)? {
    guard (1...2).contains(index), let s = env[index - 1] else { return nil }
    let dt = ModulatorMotion.elapsed(s.at, now)
    let end = EnvShape(e).end
    func seconds(_ ms: Double) -> Double { (ms.isFinite ? min(max(ms, ModulatorLimits.envMs.lowerBound), ModulatorLimits.envMs.upperBound) : 1) / 1000 }
    switch s.stage {
    case "attack": return (s.stage, min(s.u + dt / seconds(e.attackMs), 1))
    case "decay":
      if s.u > end { return (s.stage, max(s.u - dt * (1 - end) / seconds(e.decayMs), end)) }
      var up = (end - s.u) / seconds(e.decayMs)
      if let p = envPrevious[index - 1], p.stage == "decay", p.u < s.u, s.at > p.at {
        up = (s.u - p.u) / s.at.timeIntervalSince(p.at)
      }
      return (s.stage, min(s.u + dt * up, end))
    case "release": return (s.stage, max(s.u - dt * max(end, s.u) / seconds(e.releaseMs), 0))
    default: return (s.stage, s.u)
    }
  }
}

/// Which modulator row is open, and whether the section is (design §7): one row at a time; the section follows its rule
/// (open once a route of the role reads a modulator) until the user opens or closes it, and then the user's choice holds
/// for the editor's session. Editor state (RackBridgeState), not the plug-in's.
struct ModulatorDisclosure: Equatable {
  /// The open row's id ("lfo1" … "env2"); nil: all collapsed.
  private(set) var expanded: String?
  /// The user's choice for the section; nil: the rule.
  private(set) var sectionChoice: Bool?

  func sectionOpen(routed: Bool) -> Bool { sectionChoice ?? routed }

  mutating func toggleSection(routed: Bool) { sectionChoice = !sectionOpen(routed: routed) }

  /// A row's line was clicked: it opens (the open one closes) or, open, it closes.
  mutating func toggle(_ row: String) { expanded = expanded == row ? nil : row }

  /// A route row's source was asked for (design §8.3): that generator's row opens, and the section with it.
  mutating func reveal(_ row: String) {
    expanded = row
    sectionChoice = true
  }
}

/// M6 (design §10.1; Codex gate 3 #1, review 13-14 #3): the Trigger button's one press, whoever presses it: the pointer
/// (held until the mouse lets go or the gesture is cancelled) or VoiceOver (a half-second pulse its timer ends). Any
/// release ends either (the row collapsing, the view going). Each change of press moves `generation`; a pulse's timer
/// carries the generation it was set for and releases only that press, so an early release or a newer press is never
/// cut short by an older timer. The view sends `on` for a press that returns true and `off` for a release that does.
struct TriggerPress: Equatable {
  enum By: Equatable { case pointer, accessibility }
  /// Who holds it; nil: released.
  private(set) var held: By?
  private(set) var generation = 0

  /// A press: true when the trigger goes high now. VoiceOver while the pointer holds it changes nothing; VoiceOver again
  /// during its pulse restarts the pulse (a new generation, the trigger still high); the pointer takes over a pulse.
  mutating func press(_ by: By) -> Bool {
    if held == .pointer && by == .accessibility { return false }
    let wasHeld = held != nil
    held = by
    generation += 1
    return !wasHeld
  }

  /// A release: true when the trigger goes low now (it was held).
  mutating func release() -> Bool {
    guard held != nil else { return false }
    held = nil
    generation += 1
    return true
  }

  /// The pulse's timer for generation `g` fired: true when it releases (VoiceOver's press of that generation still holds).
  mutating func timerFired(_ g: Int) -> Bool {
    guard g == generation, held == .accessibility else { return false }
    return release()
  }
}
