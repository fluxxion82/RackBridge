import Foundation

// M4's editor logic, pure (design §3, §4, §7, §8): the routes' units, labels and destinations, the Mod section of the
// Voice and CV pages, the Mixer page, the Device page's Inputs section and the Calibrate page's Trim inputs. Every
// rule here follows the plug-in's: route_commands.h (the counts, trimRefusal's order), config.cpp (the names),
// RackBridge.mm (what each command does), snapshot_json.h (what the snapshot says). M5 (its design §1, §5, §8): the
// generator sources (LFO 1-2, Env 1-2) after the inputs, the Voice aux destination, and their notes.

/// The plug-in's route limits (routes.h).
enum RouteLimits {
  /// A Voice or CV instance.
  static let perInstance = 8
  /// A Mixer, per claimed output.
  static let perMixerOutput = 4
  static let maxAmount = 2.0
  static let maxSlewMs = 10_000.0
  static let inputs = 4
  /// M5: route sources 1...8 (routes.h `kRouteSources`): the inputs, then LFO 1, LFO 2, Env 1, Env 2.
  static let sources = 8
}

/// M5: a route source by its number (routes.h `RouteSource`) and its state name (config.cpp routeSourceName).
enum RouteSourceId {
  static let names = ["es8.in1", "es8.in2", "es8.in3", "es8.in4", "lfo1", "lfo2", "env1", "env2"]

  /// 1...8 for a known name, 0 otherwise.
  static func of(_ name: String) -> Int { (names.firstIndex(of: name) ?? -1) + 1 }
  /// The generator a source names, 1-based: LFO 1-2 (5, 6), Env 1-2 (7, 8); nil otherwise.
  static func lfo(_ id: Int) -> Int? { (5...6).contains(id) ? id - 4 : nil }
  static func env(_ id: Int) -> Int? { (7...8).contains(id) ? id - 6 : nil }
}

extension RouteSettings {
  /// M5: the source's number 1...8 (`RouteFields.source`); 0 for a name this editor does not know.
  var sourceId: Int { RouteSourceId.of(source) }
}

/// A destination's unit (design §3's table; routes.h `routeUnit`): what the offset is in and how far it goes.
struct RouteUnit: Equatable {
  /// "st", "V", "ct", "%".
  let symbol: String
  let maxOffset: Double

  static let semitones = RouteUnit(symbol: "st", maxOffset: 120)
  static let volts = RouteUnit(symbol: "V", maxOffset: 10)
  static let cents = RouteUnit(symbol: "ct", maxOffset: 1200)
  static let percent = RouteUnit(symbol: "%", maxOffset: 100)

  /// Pitch calibrated: semitones; pitch raw and Mixer: volts; fine: cents; CV level: percent of the slot's range.
  static func of(dest: String, mode: String) -> RouteUnit {
    switch dest {
    case "pitch": return mode == "raw" ? .volts : .semitones
    case "fine": return .cents
    case "cvLevel": return .percent
    default: return .volts
    }
  }

  /// The plug-in's clamp (normaliseRoute); a non-finite value reads 0.
  func clampedOffset(_ v: Double) -> Double { v.isFinite ? min(max(v, -maxOffset), maxOffset) : 0 }
  static func clampedAmount(_ v: Double) -> Double { v.isFinite ? min(max(v, -RouteLimits.maxAmount), RouteLimits.maxAmount) : 1 }
  static func clampedSlew(_ v: Double) -> Double { v.isFinite ? min(max(v, 0), RouteLimits.maxSlewMs) : 0 }

  /// "+1.25 st", "−0.50 V", "+12 ct", "+25.0 %", "0 st".
  func text(_ v: Double) -> String {
    let format: String
    switch symbol {
    case "ct": format = "%+.0f"
    case "%": format = "%+.1f"
    default: format = "%+.2f"
    }
    let s = String(format: format, v)
    if Double(s) == 0 { return "0 \(symbol)" }
    return s.replacingOccurrences(of: "-", with: "\u{2212}") + " " + symbol
  }

  /// "×1.00", "×−0.50".
  static func amountText(_ a: Double) -> String {
    "×" + String(format: "%.2f", a).replacingOccurrences(of: "-", with: "\u{2212}")
  }
}

/// M6 (design §8.2, review A4): a route's amount shown and edited as a depth in its destination's unit; the stored
/// amount is unchanged. depth = amount × the source's peak × the destination's unit per volt: the peak is 5 V for a bipolar
/// LFO and 10 V for a unipolar LFO, an envelope or an ES-8 input; the unit per volt is the router's (routes.h `routeUnit`):
/// calibrated pitch 12 st, raw pitch, Aux and Mixer 1 V, fine 100 ct, a CV level 10 %. A bipolar source swings both ways
/// ("±1.20 st"; "∓1.20 st" inverted), a unipolar one from 0 to the depth ("+1.20 st", "−1.20 st").
struct RouteDepth: Equatable {
  let unit: RouteUnit
  let dest: String
  let mode: String
  /// The source's peak in volts.
  let peak: Double
  /// A bipolar LFO.
  let bipolar: Bool
  let unitPerVolt: Double
  /// The unit's step: 0.01 st, 1 ct, 0.01 V, 0.1 %; `decimals` to show it.
  let resolution: Double
  let decimals: Int

  init(dest: String, mode: String, source: Int, _ s: Snapshot) {
    unit = RouteUnit.of(dest: dest, mode: mode)
    self.dest = dest
    self.mode = mode
    let lfo = RouteSourceId.lfo(source).map { RouteText.modulators(s).lfo[$0 - 1] }
    bipolar = lfo.map { $0.polarity != "unipolar" } ?? false
    peak = bipolar ? 5 : 10
    unitPerVolt = RouteDepth.unitPerVolt(dest: dest, mode: mode)
    switch unit.symbol {
    case "ct": (resolution, decimals) = (1, 0)
    case "%": (resolution, decimals) = (0.1, 1)
    default: (resolution, decimals) = (0.01, 2)
    }
  }

  init(_ r: RouteSettings, _ s: Snapshot) { self.init(dest: r.dest, mode: r.mode, source: r.sourceId, s) }

  /// The router's unit per volt of a destination (routes.h routeUnit).
  static func unitPerVolt(dest: String, mode: String) -> Double {
    switch dest {
    case "pitch": return mode == "raw" ? 1 : 12
    case "fine": return 100
    case "cvLevel": return 10
    default: return 1
    }
  }

  /// The depth of amount ±2 (the plug-in's limit): what the type-in reaches.
  var typedLimit: Double { RouteLimits.maxAmount * peak * unitPerVolt }

  /// The depth knob's ring (round 3, planner direction 1; fable round 1 #1): a musical range per destination, whatever
  /// the source: calibrated pitch ±24 st, raw pitch ±2.4 V, fine ±200 ct, Aux and a Mixer output ±10 V, a CV level
  /// ±100 %. A stored depth beyond it draws the knob pinned, with the true readout.
  var knobLimit: Double {
    switch dest {
    case "pitch": return mode == "raw" ? 2.4 : 24
    case "fine": return 200
    case "cvLevel": return 100
    default: return 10
    }
  }

  /// Pitch depths turn on the fine taper (a vibrato of ±0.5 … 2 st would be under a tenth of a linear ring's travel).
  var fineTaper: Bool { dest == "pitch" || dest == "fine" }

  /// The depth of `amount`, on the unit's step (so a value sent reads back exactly).
  func depth(amount: Double) -> Double {
    let d = RouteUnit.clampedAmount(amount) * peak * unitPerVolt
    return (d / resolution).rounded() * resolution
  }

  /// The amount a depth stores: depth / (peak × unit per volt), within ±2.
  func amount(depth: Double) -> Double { RouteUnit.clampedAmount(depth / (peak * unitPerVolt)) }

  /// The depth knob: bipolar over ±`knobLimit` (fine for pitch), a detent at 0, the unit's step; typed up to ±`typedLimit`.
  var scale: KnobScale {
    .bipolar(limit: knobLimit, resolution: resolution, typedLimit: typedLimit, taper: fineTaper ? .bipolarFine : .bipolar)
  }
  /// The offset knob: bipolar over ± the unit's maximum offset.
  var offsetScale: KnobScale { .bipolar(limit: unit.maxOffset, resolution: resolution) }
  var offsetFormat: NumericFormat { .signed(unit: unit.symbol, decimals: decimals) }

  /// The depth's readout and what a user types: "±1.20 st" (or "∓" inverted) for a bipolar source, else signed; typed with
  /// or without the unit, "±" and "∓" read as + and −.
  var format: NumericFormat {
    let signed = NumericFormat.signed(unit: unit.symbol, decimals: decimals)
    let decimals = decimals, symbol = unit.symbol, bipolar = bipolar
    return NumericFormat(units: signed.units, text: { v in
      let k = pow(10, Double(decimals))
      let r = (v * k).rounded() / k
      if r == 0 { return String(format: "%.*f %@", decimals, 0.0, symbol) }
      let sign = bipolar ? (r > 0 ? "±" : "∓") : (r > 0 ? "+" : "\u{2212}")
      return sign + String(format: "%.*f %@", NumericFormat.shownDecimals(r, decimals), abs(r), symbol)
    }, special: { t in
      for (prefix, sign) in [("±", 1.0), ("∓", -1.0)] where t.hasPrefix(prefix) {
        return signed.parse(String(t.dropFirst())).map { sign * $0 }
      }
      return nil
    })
  }
}

/// A destination a route can name: its id (`dest` and `index`, as the plug-in reads them) and its title.
struct RouteDestination: Equatable, Hashable, Identifiable {
  let dest: String
  let index: Int
  var id: String { "\(dest).\(index)" }
  var title: String { RouteText.destination(dest: dest, index: index) }
}

enum RouteText {
  /// The hint under the Inputs section (design §8), verbatim.
  static let inputsHint = "To hear or map an input in Live: audio track, input 13-16 (enable them as mono inputs in Live's Input Config)"

  /// "ES-8 in 1 (Clarett 13)": the instance device's input `input` (its device-local number, `inputs.ports`), by its
  /// label, and the device input carrying it (its channel; 0 = not mapped), named after the instance's device
  /// (`studio.devices`: "Clarett" on the migrated studio, "ES-8 in 1 (ES-8 1)" on topology A).
  static func source(_ input: Int, _ s: Snapshot) -> String {
    guard let p = s.inputs.port(input - 1) else { return "ES-8 in \(input) (not mapped)" }
    if p.channel < 1 { return "\(p.label) (not mapped)" }
    let device = deviceName(s).trimmingCharacters(in: .whitespaces)
    return "\(p.label) (\(device.isEmpty ? "input" : device) \(p.channel))"
  }

  /// The instance's device's name (`studio.devices` by `instanceDevice`); "" when the snapshot has none.
  static func deviceName(_ s: Snapshot) -> String {
    s.studio.devices.first { $0.id == s.instanceDevice }?.name ?? ""
  }

  /// The label of the instance device's input `input` (1-based), "ES-8 in 2"; "ES-8 in <n>" when it has none.
  static func inputLabel(_ input: Int, _ s: Snapshot) -> String { s.inputs.port(input - 1)?.label ?? "ES-8 in \(input)" }

  /// "In 2": the short source name for a route row; M5: "LFO 1", "Env 2" for the generators (`sourceTitle`).
  static func shortSource(_ input: Int) -> String {
    if let n = RouteSourceId.lfo(input) { return "LFO \(n)" }
    if let n = RouteSourceId.env(input) { return "Env \(n)" }
    return "In \(input)"
  }

  /// M6 (review A2, design §8.3): a source's one-line summary for the route rows and Add route's menu: "In 1 · +1.25 V"
  /// (its volts while delivered, else "not read"), "LFO 1 · Sine 2.00 Hz", "Env 1 · Gate"; "?" for a source this editor
  /// does not know.
  static func sourceSummary(_ id: Int, _ s: Snapshot) -> String {
    let mod = modulators(s)
    if (1...RouteLimits.inputs).contains(id) {
      let m = s.inputs.port(id - 1)?.meter ?? InputMeterStatus()
      return "In \(id) · " + (m.delivered ? CvVolts.text(m.volts) : "not read")
    }
    if let n = RouteSourceId.lfo(id) { return "LFO \(n) · " + ModulatorsSection.summary(mod.lfo[n - 1]) }
    if let n = RouteSourceId.env(id) { return "Env \(n) · " + Choices.title(of: mod.env[n - 1].trigger, in: ModulatorChoices.triggers) }
    return "?"
  }

  /// M5: any source by its number: an input as `source(_:_:)`, a generator "LFO 1" … "Env 2", "?" for a source this
  /// editor does not know (0).
  static func sourceTitle(_ id: Int, _ s: Snapshot) -> String {
    if (1...RouteLimits.inputs).contains(id) { return source(id, s) }
    if RouteSourceId.lfo(id) != nil || RouteSourceId.env(id) != nil { return shortSource(id) }
    return "?"
  }

  /// "Pitch · all voices", "Pitch · voice 2", "Fine · voice 1", "Aux · voice 2", "CV 3 level", "Out 2".
  static func destination(dest: String, index: Int) -> String {
    switch dest {
    case "pitch", "fine", "aux":
      let word = dest == "pitch" ? "Pitch" : dest == "fine" ? "Fine" : "Aux"
      return index == 0 ? "\(word) · all voices" : "\(word) · voice \(index)"
    case "cvLevel": return "CV \(index) level"
    case "mixer": return "Out \(index)"
    default: return dest
    }
  }

  /// The destinations a role's routes may name (config.cpp routeDestAllowed): Voice: pitch, fine and (M5) aux, all voices
  /// or one active voice; CV: the eight slots' levels; Mixer: the outputs it claims; Clock: none.
  static func destinations(_ s: Snapshot) -> [RouteDestination] {
    switch s.instance.role {
    case "voice":
      let n = s.instance.voice.voices
      return ["pitch", "fine", "aux"].flatMap { d in (0...n).map { RouteDestination(dest: d, index: $0) } }
    case "cv":
      return (1...CvSettings.slotCount).map { RouteDestination(dest: "cvLevel", index: $0) }
    case "mixer":
      return s.instance.mixer.outputs.map { RouteDestination(dest: "mixer", index: $0) }
    default:
      return []
    }
  }

  /// The active role's routes (config.cpp roleRoutes).
  static func routes(_ s: Snapshot) -> [RouteSettings] {
    switch s.instance.role {
    case "voice": return s.instance.voice.routes
    case "cv": return s.instance.cv.routes
    case "mixer": return s.instance.mixer.routes
    default: return []
    }
  }

  /// M5: the active role's generators (config.cpp roleMod); the defaults for Clock.
  static func modulators(_ s: Snapshot) -> ModulatorSettings {
    switch s.instance.role {
    case "voice": return s.instance.voice.mod
    case "cv": return s.instance.cv.mod
    case "mixer": return s.instance.mixer.mod
    default: return ModulatorSettings()
    }
  }

  /// The ES-8 inputs 1...4 the active role's routes that are on read (config.cpp inputsReadBy): an input source, or (M5)
  /// an envelope whose trigger is Input (its input). The Mod section's inputs line is about these.
  static func inputsRead(_ s: Snapshot) -> Set<Int> {
    let mod = modulators(s)
    var read = Set<Int>()
    for r in routes(s) where r.on {
      let id = r.sourceId
      if (1...RouteLimits.inputs).contains(id) { read.insert(id) }
      if let e = RouteSourceId.env(id), mod.env[e - 1].trigger == "input" { read.insert(mod.env[e - 1].input) }
    }
    return read
  }
}

/// One route row of the Mod section or a Mixer output.
struct RouteRow: Equatable, Identifiable {
  let route: RouteSettings
  var id: Int { route.id }
  /// "ES-8 in 2 (Clarett 14)".
  let source: String
  let destination: String
  let unit: RouteUnit
  /// A pitch route: the mode menu and, Calibrated, the quantize toggle show.
  let pitch: Bool
  /// The route clamped an output within the last second (`mod.routeClips`).
  let clip: Bool
  /// Why the route adds nothing right now, if the snapshot shows it; nil otherwise.
  let note: String?
  /// M6: the depth and offset in the destination's unit (design §8.2).
  let depth: RouteDepth
  /// M6: the source's summary on the source menu (design §8.3): "LFO 1 · Sine 2.00 Hz".
  let sourceSummary: String
  /// M6: the modulator row the source is ("lfo1" … "env2"; nil for an input): the row's arrow opens it (design §8.3).
  let sourceRow: String?

  init(_ r: RouteSettings, _ s: Snapshot) {
    route = r
    depth = RouteDepth(r, s)
    sourceSummary = RouteText.sourceSummary(r.sourceId, s)
    sourceRow = RouteSourceId.lfo(r.sourceId).map { "lfo\($0)" } ?? RouteSourceId.env(r.sourceId).map { "env\($0)" }
    source = RouteText.sourceTitle(r.sourceId, s)
    destination = RouteText.destination(dest: r.dest, index: r.index)
    unit = RouteUnit.of(dest: r.dest, mode: r.mode)
    pitch = r.dest == "pitch"
    clip = s.mod.routeClips.contains(r.id)
    note = RouteRow.note(r, s)
  }

  private static func note(_ r: RouteSettings, _ s: Snapshot) -> String? {
    if !r.on { return nil }
    let id = r.sourceId
    let mod = RouteText.modulators(s)
    if (1...RouteLimits.inputs).contains(id) || id == 0 {
      let ch = (1...4).contains(r.input) ? s.inputs.port(r.input - 1)?.channel ?? 0 : 0
      if ch < 1 { return "\(RouteText.inputLabel(r.input, s)) has no device input" }
    } else if let e = RouteSourceId.env(id) {
      let env = mod.env[e - 1]
      if env.trigger == "gate", s.instance.role != "voice" { return "Env \(e) is a Gate envelope: 0 V outside a Voice" }
      if env.trigger == "input", let p = s.inputs.port(env.input - 1), p.channel < 1 {
        return "Env \(e)'s \(p.label) has no device input"
      }
    }
    switch r.dest {
    case "pitch", "fine":
      if r.index > s.instance.voice.voices { return "voice \(r.index) is not active" }
      if r.index >= 1, s.instance.voice.slots[r.index - 1].pitchPort == nil { return "voice \(r.index) has no pitch port" }
    case "aux":
      let v = s.instance.voice
      if r.index > v.voices { return "voice \(r.index) is not active" }
      if r.index >= 1, v.slots[r.index - 1].auxPort == nil { return "voice \(r.index) has no Aux port" }
      if r.index == 0, !v.slots.prefix(v.voices).contains(where: { $0.auxPort != nil }) { return "no voice has an Aux port" }
    case "cvLevel":
      if (1...CvSettings.slotCount).contains(r.index), s.instance.cv.slots[r.index - 1].port == nil {
        return "CV \(r.index) has no port"
      }
    default: break
    }
    // A Gate envelope's copy for a voice follows that voice's gate output (bv.gate): none, and it reads 0 V there.
    if let e = RouteSourceId.env(id), mod.env[e - 1].trigger == "gate", s.instance.role == "voice",
       ["pitch", "fine", "aux"].contains(r.dest) {
      let v = s.instance.voice
      if r.index >= 1, v.slots[r.index - 1].gatePort == nil { return "voice \(r.index) has no gate port: Env \(e) reads 0 V" }
      if r.index == 0, !v.slots.prefix(v.voices).contains(where: { $0.gatePort != nil }) {
        return "no voice has a gate port: Env \(e) reads 0 V"
      }
    }
    return nil
  }
}

/// The Mod section of the Voice and CV pages (design §8): the active role's routes, Add and its limit, and the line on
/// the inputs' state.
struct ModSection: Equatable {
  let rows: [RouteRow]
  let destinations: [RouteDestination]
  /// (source number, label) for the source menus: the inputs, then (M5) LFO 1, LFO 2, Env 1, Env 2.
  let sources: [Choice]
  /// The sources greyed in those menus (`disabledSources`).
  let disabledSources: Set<Int>
  let canAdd: Bool
  /// Why Add is disabled; nil when enabled.
  let addCaption: String?
  /// The inputs' state as it bears on the routes; nil while they are read.
  let inputsLine: PanelLine?
  /// M6 (review E): the count beside Add route, "6 of 8".
  let countText: String
  /// M6 (review A8): the section's name.
  static let title = "Routes"
  /// M6 (review D3): the section's one-line footers.
  static let voiceFooter = "Depth in st (Calibrated pitch), V (Raw pitch, Aux) or ct (Fine). A new route starts off."
  static let cvFooter = "Depth is a percent of the slot's range. A new route starts off."

  init(_ s: Snapshot) {
    let routes = RouteText.routes(s)
    rows = routes.map { RouteRow($0, s) }
    destinations = RouteText.destinations(s)
    sources = ModSection.sources(s)
    disabledSources = ModSection.disabledSources(s)
    countText = "\(routes.count) of \(RouteLimits.perInstance)"
    if s.instanceId == 0 {
      canAdd = false
      addCaption = "no instance slot"
    } else if routes.count >= RouteLimits.perInstance {
      canAdd = false
      addCaption = nil   // the count says it ("8 of 8")
    } else {
      canAdd = !destinations.isEmpty
      addCaption = destinations.isEmpty ? "no destination" : nil
    }
    inputsLine = RouteText.inputsRead(s).isEmpty ? nil : InputsText.routesLine(s.inputs)
  }

  /// Every route source (M5): the four inputs, then the role's generators.
  static func sources(_ s: Snapshot) -> [Choice] {
    (1...RouteLimits.sources).map { Choice(id: String($0), title: RouteText.sourceTitle($0, s)) }
  }

  /// M5 (route_commands.h admit, decision 21): the sources no route may be added on or moved onto: Env N while it is a
  /// Gate envelope outside a Voice (a hand-edited state; a route already reading it keeps it). Greyed in the menus.
  static func disabledSources(_ s: Snapshot) -> Set<Int> {
    guard s.instance.role != "voice" else { return [] }
    let mod = RouteText.modulators(s)
    return Set((1...ModulatorSettings.count).filter { mod.env[$0 - 1].trigger == "gate" }.map { $0 + 6 })
  }

  /// M6 (design §8.1, amended in round 1): Add route's menu: every source with its summary (`RouteText.sourceSummary`),
  /// the role's generators first (LFO 1, LFO 2, Env 1, Env 2), then the ES-8 inputs; the ones no route may be added on
  /// greyed (`disabledSources`).
  static func addSources(_ s: Snapshot) -> [(choice: Choice, enabled: Bool)] {
    let off = disabledSources(s)
    let order = Array(RouteLimits.inputs + 1...RouteLimits.sources) + Array(1...RouteLimits.inputs)
    return order.map { (Choice(id: String($0), title: RouteText.sourceSummary($0, s)), !off.contains($0)) }
  }

  /// Fix H2 (the Live checklist, E8): a route row's source menu, the same as Add route's (`addSources`: generators first,
  /// each with its summary, the same greying), except that the row's current source stays enabled.
  static func rowSources(_ add: [(choice: Choice, enabled: Bool)], current: Int) -> [(choice: Choice, enabled: Bool)] {
    add.map { ($0.choice, $0.enabled || Int($0.choice.id) == current) }
  }

  /// The ES-8 inputs alone (the trim panel's input menu).
  static func inputSources(_ s: Snapshot) -> [Choice] {
    (1...RouteLimits.inputs).map {
      Choice(id: String($0), title: RouteText.source($0, s))
    }
  }

  /// The route Add sends for `source` (M6, design §8.1: the source picked from Add route's menu; the plug-in's defaults
  /// for the rest: offset 0, no slew, Calibrated, and born switched off at amount 0): onto all voices' pitch (Voice), onto
  /// the first CV slot with a port (CV), onto `mixerOut` (Mixer); nil for Clock and a source outside 1...8.
  static func newRoute(_ s: Snapshot, source: Int = 1, mixerOut: Int? = nil) -> RouteFields? {
    guard (1...RouteLimits.sources).contains(source) else { return nil }
    switch s.instance.role {
    case "voice": return RouteFields(source: source, dest: "pitch", index: 0)
    case "cv":
      let slot = (s.instance.cv.slots.firstIndex { $0.port != nil } ?? 0) + 1
      return RouteFields(source: source, dest: "cvLevel", index: slot)
    case "mixer":
      guard let out = mixerOut, s.instance.mixer.outputs.contains(out) else { return nil }
      return RouteFields(source: source, dest: "mixer", index: out)
    default: return nil
    }
  }
}

/// M6 (design §11, review B1): what an ES-8 output carries, at the io thread's last cycle (`mod.outputVolts`, the trim
/// undone), beside the port a page owns: a CV slot, a voice's pitch and Aux, a Mixer output.
enum OutputVolts {
  /// The volts on `port` ("es8.out3", by name: schema 7); nil for no port, a gate, or no reading (not mapped, the ES-5
  /// word, no cycle).
  static func volts(port: String?, _ s: Snapshot) -> Double? {
    port.flatMap { s.mod.outputVolts[$0] }
  }

  /// "+2.37 V", or nil. Fix E (review 17-18 #6): nil while the plug-in refused `signal`'s claim of the port (it reports
  /// it in `portErrors`): what the port carries then is another instance's output.
  static func text(port: String?, signal: String? = nil, _ s: Snapshot) -> String? {
    if let signal, s.portErrors[signal] != nil { return nil }
    return volts(port: port, s).map { CvVolts.text($0) }
  }

  /// A voice's line under its name: "pitch +0.50 V · aux +3.00 V" (what it has a reading for); nil for neither.
  static func voiceLine(_ voice: Int, _ s: Snapshot) -> String? {
    guard (1...VoiceSettings.maxVoices).contains(voice) else { return nil }
    let slot = s.instance.voice.slots[voice - 1]
    let parts = [text(port: slot.pitchPort, signal: Signal.pitch(voice), s).map { "pitch \($0)" },
                 text(port: slot.auxPort, signal: Signal.aux(voice), s).map { "aux \($0)" }]
    let line = parts.compactMap { $0 }.joined(separator: " · ")
    return line.isEmpty ? nil : line
  }
}

/// One output of the Mixer page.
struct MixerOutputRow: Equatable, Identifiable {
  let out: Int
  var id: Int { out }
  let claimed: Bool
  /// Out 7 while the ES-5 is on carries the ES-5's data: not offered.
  let enabled: Bool
  let caption: String?
  /// The claim's error ("mix<n>" in portErrors), as a line.
  let error: String?
  /// The output's routed value clamped within the last second (`mod.outputClips`).
  let clip: Bool
  let routes: [RouteRow]
  let canAdd: Bool
  /// M6 (design §11): what the output carries while claimed ("+2.37 V"); red while it clipped (`clip`).
  let volts: String?
  /// M6: the count beside its Add route, "3 of 4".
  var countText: String { "\(routes.count) of \(RouteLimits.perMixerOutput)" }
}

extension MixerModel {
  /// Fix H1 (the Live checklist, E17 step 4a): the count and Add route beside an output show only while the Mixer holds
  /// it: claimed and the claim not refused. A refused claim's red error line is the row's only content, as for its volts
  /// (fix E); its routes' rows (and their remove buttons) stay. At full capacity both show, Add route greyed (`canAdd`).
  static func showsRouteControls(for o: MixerOutputRow) -> Bool { o.claimed && o.error == nil }
}

/// The Mixer page (design §8): the eight output slots, which the Mixer claims, and the routes onto each.
enum MixerModel {
  /// Slot `out`'s port: the one the state names, else es8.out<out> (a v0.1 state's slot n; Task 17b's slot pickers).
  static func port(_ out: Int, _ s: Snapshot) -> String {
    let ports = s.instance.mixer.outputPorts
    return (ports.indices.contains(out - 1) ? ports[out - 1] : nil) ?? "es8.out\(out)"
  }

  static func outputs(_ s: Snapshot) -> [MixerOutputRow] {
    (1...8).map { out in
      let claimed = s.instance.mixer.outputs.contains(out)
      let port = MixerModel.port(out, s)
      // The table's reservation says what the port carries (schema 7: no ES-5 rule of the editor's own).
      let es5 = PortTable.reserved(port, in: s.studio.ports) == "ES-5 data"
      let routes = s.instance.mixer.routes.filter { $0.index == out }.map { RouteRow($0, s) }
      // A refused claim (another instance holds the output) keeps the switch on, as every refused port keeps its
      // choice (the plug-in claims it once it is free), but adds no route meanwhile (M4 fixes).
      let error = s.portErrors["mix\(out)"].map { PortTable.errorLine(port: port, reason: $0, in: s.studio.ports) }
      // M6 (review E): the ES-5 said once: the claim's error says it when there is one.
      return MixerOutputRow(out: out, claimed: claimed, enabled: !es5 || claimed,
                            caption: es5 && error == nil ? "Out \(out) carries the ES-5's data while the ES-5 is on." : nil,
                            error: error,
                            clip: s.mod.outputClips.contains(port),
                            routes: routes,
                            canAdd: s.instanceId != 0 && claimed && error == nil && routes.count < RouteLimits.perMixerOutput,
                            volts: claimed && error == nil ? OutputVolts.text(port: port, s) : nil)
    }
  }
}

/// The Device page's Inputs section (design §8).
struct InputsModel: Equatable {
  struct Row: Equatable, Identifiable {
    let input: Int
    var id: Int { input }
    let label: String
    /// 0...1: the held peak against the ES-8's 10 V.
    let meter: Double
    /// "+2.25 V", or "—" while the input is not delivered.
    let volts: String
    let clip: Bool
    /// "trimmed 2026-10-30 against ES-8 out 2" or "not trimmed (10 V per full scale)".
    let trim: String
    /// "read by Bass, Lead" or "no route reads it".
    let readers: String
  }

  let rows: [Row]
  /// The switch (`inputs.allowed`).
  let allowed: Bool
  let lines: [PanelLine]
  /// Retry (after a refusal, or while the inputs are requested but not read: the plug-in restarts once per press) or
  /// Turn on (before any route reads an input): both send requestInputs.
  let retry: Bool
  let turnOn: Bool

  init(_ s: Snapshot) {
    let i = s.inputs
    allowed = i.allowed
    // Schema 7: the instance device's input ports, by device-local index.
    rows = i.ports.indices.map { k in
      let p = i.ports[k]
      let m = p.meter
      return Row(input: k + 1, label: RouteText.source(k + 1, s),
                 meter: m.peak.isFinite ? min(max(abs(m.peak) / 10, 0), 1) : 0,
                 volts: m.delivered ? CalibrationText.volts(m.volts) : "—",
                 clip: m.clip,
                 trim: InputsText.trim(p.trim, running: s.bridge.state == .running, ports: s.studio.ports),
                 readers: m.readers.isEmpty ? "no route reads it" : "read by " + m.readers.joined(separator: ", "))
    }
    var lines: [PanelLine] = []
    var retry = false
    var turnOn = false
    if let notice = i.notice {
      lines.append(PanelLine(text: "\(notice): allow it for Live in System Settings › Privacy & Security › Microphone, then Retry.",
                             tone: .error))
      retry = InputsModel.requestEligible(s)
    } else if !i.allowed {
      lines.append(PanelLine(text: "The inputs are switched off: no route reads them.", tone: .secondary))
    } else if i.asking {
      lines.append(PanelLine(text: "Waiting for the microphone permission…", tone: .secondary))
    } else if !i.enabled {
      lines.append(PanelLine(text: "Off until a route reads an input (turning them on restarts the audio once).",
                             tone: .secondary))
      turnOn = s.instanceId != 0
    } else if !i.on {
      // Requested is not active (Codex round 1 #8): the device runs without them and says why; Retry restarts once.
      lines.append(PanelLine(text: i.error.map { "On, but not read: \($0). Retry restarts the audio once." }
                               ?? "On; read once the audio device runs.",
                             tone: i.error == nil ? .secondary : .error))
      retry = InputsModel.retriesFailedStart(s)
    }
    if let skipped = StatusText.inputsSkipped(i) {   // v9.12 (T15-1): an input the device cannot carry, under the meters
      lines.append(PanelLine(text: skipped, tone: .warning))
    }
    if i.lost > 0 || i.nonFinite > 0 {
      lines.append(PanelLine(text: "Cycles without the inputs: \(StatusText.count(i.lost)) · samples replaced: \(StatusText.count(i.nonFinite))",
                             tone: .warning))
    }
    self.lines = lines
    self.retry = retry
    self.turnOn = turnOn
  }
}

extension InputsModel {
  /// Requested but not active (Codex rounds 1 and 2, #8 and #2): the latch is on, the running device reads no input
  /// and the plug-in says why; Retry restarts once. One rule for the button (`retry`) and EditorCore's guard.
  static func retriesFailedStart(_ s: Snapshot) -> Bool {
    s.instanceId != 0 && s.inputs.allowed && !s.inputs.asking && s.inputs.enabled && !s.inputs.on && s.inputs.error != nil
  }

  /// Whether Retry or Turn on may send requestInputs: a refusal notice, the inputs off, or a failed start (above);
  /// never while the switch is off, the prompt is up, or the inputs are read. EditorCore.requestInputs uses it.
  static func requestEligible(_ s: Snapshot) -> Bool {
    s.instanceId != 0 && s.inputs.allowed && !s.inputs.asking
      && (s.inputs.notice != nil || !s.inputs.enabled || retriesFailedStart(s))
  }
}

enum InputsText {
  /// The plug-in reads the stored trims for the running device only: while the audio is stopped none shows, which
  /// says nothing about config.json (fable review, v7).
  static func trim(_ t: InputTrimStatus?, running: Bool = true, ports: [StudioPort]? = nil) -> String {
    guard let t else { return running ? "not trimmed (10 V per full scale)" : "trim not shown while the audio is stopped" }
    let date = t.date.prefix(10)
    let ref = t.reference.isEmpty ? "" : " against \(PortTable.displayName(t.reference, in: ports))"
    return "trimmed \(date)\(ref)"
  }

  /// The Mod section's line on the inputs, while a route is on: why its input reads nothing; nil while they are read.
  static func routesLine(_ i: InputsStatus) -> PanelLine? {
    if let n = i.notice { return PanelLine(text: "\(n): Retry on the Device page.", tone: .error) }
    if !i.allowed { return PanelLine(text: "The inputs are switched off on the Device page: routes add nothing.", tone: .warning) }
    if i.asking { return PanelLine(text: "Waiting for the microphone permission…", tone: .secondary) }
    if !i.enabled { return PanelLine(text: "Turning the inputs on (the audio restarts once)…", tone: .secondary) }
    if !i.on, let e = i.error { return PanelLine(text: "The inputs are not read: \(e)", tone: .error) }
    return nil
  }
}

/// The Calibrate page's Trim inputs (design §7).
struct TrimPanelModel: Equatable {
  let inputs: [Choice]
  /// ES-8 outs 1...8; a port the studio reserves (out 7 carrying the ES-5's data) is disabled.
  let references: [(out: Int, enabled: Bool)]
  let startEnabled: Bool
  /// Why Start is disabled; nil when enabled.
  let startCaption: String?
  /// The inputs are off: the panel offers Turn on (requestInputs).
  let turnOn: Bool
  let running: Bool
  let patchLine: String
  /// "Step 3 of 7 · +2.00 V", "Waiting for ES-8 out 2…"; nil while idle or ended.
  let progress: String?
  let lines: [PanelLine]

  static func == (a: TrimPanelModel, b: TrimPanelModel) -> Bool {
    a.inputs == b.inputs && a.references.map(\.out) == b.references.map(\.out)
      && a.references.map(\.enabled) == b.references.map(\.enabled) && a.startEnabled == b.startEnabled
      && a.startCaption == b.startCaption && a.turnOn == b.turnOn && a.running == b.running && a.patchLine == b.patchLine
      && a.progress == b.progress && a.lines == b.lines
  }

  init(_ s: Snapshot, input: Int, reference: Int) {
    let t = s.trim
    inputs = ModSection.inputSources(s)
    references = (1...8).map { ($0, PortTable.reserved("es8.out\($0)", in: s.studio.ports) == nil) }
    running = [.waiting, .measuring].contains(t.phase)
    let refName = PortTable.displayName("es8.out\(reference)", in: s.studio.ports)
    // An ES-8 output's level depends on its load: the reference's DMM trim holds only if it was measured with the
    // output loaded exactly as now (the input, and a scope probe if one stays on it).
    let into = RouteText.source(input, s)
    patchLine = TrimPanelModel.referenceTrimmed(s, reference)
      ? "Patch \(refName) (trimmed with the DMM) into \(into), loaded exactly as when it was trimmed."
      : "Patch \(refName) into \(into), loaded exactly as when it is trimmed."
    let refusal = TrimPanelModel.refusal(s, input: input, reference: reference)
    startEnabled = refusal == nil
    startCaption = refusal
    turnOn = InputsModel.requestEligible(s) && !s.inputs.enabled
    switch t.phase {
    case .waiting:
      progress = "Waiting for \(PortTable.displayName(t.referencePort ?? "es8.out\(reference)", in: s.studio.ports))…"
    case .measuring:
      progress = t.step > 0 ? "Step \(t.step) of \(t.of) · \(CalibrationText.volts(t.volts))" : "Starting…"
    default:
      progress = nil
    }
    lines = TrimPanelModel.lines(t, ports: s.studio.ports)
  }

  /// Whether the reference has a DMM trim (route_commands.h `referenceUntrimmed`: the identity trim is "none").
  static func referenceTrimmed(_ s: Snapshot, _ reference: Int) -> Bool {
    guard (1...8).contains(reference) else { return false }
    return s.config.outputTrim("es8.out\(reference)") != .identity   // by name (schema 7)
  }

  /// route_commands.h `trimRefusal`, in its order, for what the snapshot shows (it lacks the device-disabled and the
  /// deactivated checks: the plug-in's refusal then shows as the command error).
  static func refusal(_ s: Snapshot, input: Int, reference: Int) -> String? {
    if s.instanceId == 0 { return "no instance slot" }
    if s.bridge.state != .running { return "bridge stopped" }
    if !s.inputs.on { return "the inputs are off" }
    if !(1...4).contains(input) || (s.inputs.port(input - 1)?.channel ?? 0) < 1 { return "the input has no device channel" }
    let ref = "es8.out\(reference)"
    if PortTable.reserved(ref, in: s.studio.ports) == "ES-5 data" {
      return "\(PortTable.displayName(ref, in: s.studio.ports)) carries the ES-5's data"
    }
    if (1...8).contains(reference) && !referenceTrimmed(s, reference) {
      return "ES-8 out \(reference) has no DMM trim (docs/testing/m2-output-trim.md)"
    }
    if s.calibration.voice != nil { return "close the calibration panel first" }
    if [.waiting, .measuring].contains(s.trim.phase) { return "an input trim is running" }
    if let h = s.calibration.holder { return CalibrationText.holder(h) }
    return nil
  }

  /// The ended run's lines: the result, or why it stopped. Schema 7: the input and the reference by name, shown by their
  /// labels in `ports` (the snapshot's `studio.ports`).
  static func lines(_ t: TrimRunStatus, ports: [StudioPort]? = nil) -> [PanelLine] {
    let input = t.inputPort.map { PortTable.displayName($0, in: ports) } ?? "The input"
    let ref = t.referencePort.map { PortTable.displayName($0, in: ports) } ?? "the reference"
    switch t.phase {
    case .result:
      guard let r = t.result else { return [] }
      let checks = r.checkMv.count == 2 ? r.checkMv : [0, 0]
      return [
        PanelLine(text: String(format: "%@ trimmed: %.3f V per full scale, offset %@ (saved).", input, r.gain,
                               mv(r.offset * 1000)), tone: .normal),
        PanelLine(text: "Checks: −3 V off by \(mv(checks[0])), +3 V off by \(mv(checks[1])).", tone: .secondary),
      ]
    case .refused, .aborted:
      return [PanelLine(text: error(t, input: input, reference: ref, ports: ports), tone: t.error == "cancelled" ? .secondary : .error)]
    default:
      return []
    }
  }

  /// "+0.8 mV", "−12.0 mV".
  static func mv(_ v: Double) -> String {
    String(format: "%+.1f mV", v).replacingOccurrences(of: "-", with: "\u{2212}")
  }

  /// The text of each trim.error code (route_commands.h, input_trim.h trimRefusalName, calibration_commands.h).
  static func error(_ t: TrimRunStatus, input: String, reference: String, ports: [StudioPort]? = nil) -> String {
    let at = CalibrationText.volts(t.atVolts)
    switch t.error ?? "" {
    case "clipping": return "Refused at \(at): the input clipped (is a gain before it, or the wrong output patched?)."
    case "unstable": return "Refused at \(at): the reading did not settle (check the cable)."
    case "noSignal": return "No signal: is \(reference) patched into \(input)?"
    case "checkFailed":
      return "The check at \(at) was off by \(mv(t.residualMv)) (more than 5 mV): nothing stored."
    case "inputLost": return "\(input) was lost during the run."
    case "sinkFailed": return "The reference level could not be sent\(t.errorDetail.map { ": \($0)" } ?? "")."
    case "cancelled": return "Cancelled; nothing stored."
    case "referenceLost":
      if let d = t.errorDetail, !d.isEmpty, let port = t.referencePort {
        return PortTable.errorLine(port: port, reason: d, in: ports) + "."
      }
      return "\(reference) could not be held for the run."
    case "saveFailed": return "Measured, but not saved\(t.errorDetail.map { ": \($0)" } ?? ""); it applies until Live quits."
    case "deviceRestarted": return "The audio device restarted; nothing stored."
    case "bridgeStopped": return "The audio device stopped; nothing stored."
    case "suspended": return "The instance was deactivated or bypassed; nothing stored."
    case "renderedOffline": return "Live rendered offline (export or freeze); nothing stored."
    case "timelineLost": return "Live's timing was lost (its device stopped or dropped out); nothing stored."
    case "stateLoaded": return "A preset or the set was loaded; nothing stored."
    case "roleChanged": return "The role changed; nothing stored."
    case "voicesChanged", "portLost": return "The instance's ports changed; nothing stored."
    case "": return "Stopped; nothing stored."
    default: return "Stopped (\(t.error ?? "")); nothing stored."
    }
  }
}
