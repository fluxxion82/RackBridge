import Foundation

/// One jack's page (instance-and-rack §2.2, §4.2), from a snapshot and a port name: who holds or reads it, or why it is
/// reserved; for an output its range and the volts it sends now (`mod.outputVolts`; "not shown" where the snapshot has
/// none: a Cv12 output, a stopped interface, never "0 V") and its DMM trim (`OutputTrimTarget`); for an input its meter
/// row and lines (`InputsModel`), Turn inputs on while they are switched off, and whether the input trim is offered (the inputs today's Trim inputs section listed:
/// `TrimPanelModel.inputs`); a gate: its holder only. Test levels, trims and meters are bound to the interface this
/// instance plays on (`Snapshot.instanceDevice`); a jack of another interface shows its holder and says so. Previous
/// and Next walk the jacks of its module in the setup's order. Nil when the setup in use has no such port.
struct JackDetail: Equatable {
  let port: String
  /// "ES-8 out 3" ("ESX-8CV 2 out 3" where the overview's card says so: `PortTable.jackTitle`).
  let label: String
  let kind: RackOverview.Kind
  /// "Held by Lead · Voice · Pitch 1" ("Held by Drums · Clock": a signal named as the role is said once), "Free: no
  /// instance uses it.", "Read by Bass, Lead." …
  let holder: String
  /// "±10 V" for a level output or an input with a range; nil otherwise.
  let range: String?
  /// What an output of the instance's interface sends now: "+2.37 V", or `notShown`; nil for gates, inputs and jacks of
  /// another interface.
  let volts: String?
  /// A jack of another interface: why it has no test level, trim or meter here; nil otherwise.
  let elsewhere: String?
  /// The output's test level and DMM trim (a level or Cv12 output of the instance's interface that is not reserved).
  let trim: OutputTrimTarget?
  /// The input's meter row (an input of the instance's interface).
  let meter: InputsModel.Row?
  /// The inputs' state lines (off, waiting for the permission, not read …) shown with an input's meter.
  let inputLines: [PanelLine]
  /// Retry and Turn on (`InputsModel`: `requestInputs`), shown with an input's meter.
  let retry: Bool
  let turnOn: Bool
  /// The inputs are switched off (`inputs.allowed` false): Turn inputs on sends what Audio and timing's switch sends
  /// (`setInputs(true)`, which saves the switch and restarts nothing); then the input shows `turnOn` as above.
  let allowInputs: Bool
  /// The input trim procedure is offered for this input.
  let trimsInput: Bool
  let previous: String?
  let next: String?

  static let notShown = "not shown"

  init?(_ s: Snapshot, port: String) {
    guard let p = s.studio.ports.first(where: { $0.name == port }) else { return nil }
    self.port = port
    label = PortTable.jackTitle(p, in: s.studio.ports)
    kind = RackOverview.Kind(p)
    let here = p.device == s.instanceDevice
    let why = PortTable.reserved(port, in: s.studio.ports)
    switch kind {
    case .input:
      let inputs = InputsModel(s)
      let readers = s.inputs.port(named: port)?.meter.readers ?? []
      if let why { holder = "Cannot be read: \(why)." }
      else if !readers.isEmpty { holder = "Read by \(readers.joined(separator: ", "))." }
      else { holder = here ? "No route reads it." : "An input of another interface." }
      range = p.voltsFs.flatMap { $0.isFinite && $0 > 0 ? PortTable.voltsText($0) : nil }
      volts = nil
      trim = nil
      let index = s.inputs.ports.firstIndex { $0.name == port }
      meter = here ? index.flatMap { inputs.rows.indices.contains($0) ? inputs.rows[$0] : nil } : nil
      inputLines = here ? inputs.lines : []
      retry = here && inputs.retry
      turnOn = here && inputs.turnOn
      allowInputs = here && !s.inputs.allowed && s.instanceId != 0
      trimsInput = here && ModSection.inputSources(s).contains { $0.id == port }
    case .output, .gate:
      let owner = why == nil ? p.owner : nil
      if why == "ES-5 data" { holder = "Carries the ES-5's data while the ES-5 is on; nothing else can use it." }
      else if let why { holder = "Reserved: \(why)." }
      else if let o = owner { holder = JackDetail.holderLine(o, thisInstance: s.instanceId) }
      else { holder = "Free: no instance uses it." }
      range = kind == .output ? PortTable.detail(p) : nil
      if kind == .output && here {
        let v = s.bridge.state == .running ? s.mod.outputVolts[port] : nil
        if let t = s.test, t.port == port {
          volts = "\(OutputTrimFit.levelText(t.volts)) (test level\(t.pending ? ", pending" : ""))"   // what a test sends is no reading
        } else {
          volts = v.map { CvVolts.text($0) } ?? JackDetail.notShown
        }
        // A reserved output can never be tested or trimmed: its reason is the holder line, said once.
        trim = why != nil ? nil : OutputTrimTarget(port: port, title: PortTable.title(p, note: nil),
                                testVolts: OutputTrimFit.testVolts(voltsFs: p.voltsFs), reserved: why)
      } else {
        volts = nil
        trim = nil
      }
      meter = nil
      inputLines = []
      retry = false
      turnOn = false
      allowInputs = false
      trimsInput = false
    }
    if here || kind == .gate {
      elsewhere = nil
    } else {
      let name: (String) -> String = { id in s.studio.devices.first { $0.id == id }.map { $0.name.isEmpty ? id : $0.name } ?? id }
      elsewhere = "On \(name(p.device)): test levels, trims and meters work on the interface this instance plays on "
        + "(\(name(s.instanceDevice)))."
    }
    var seen = Set<String>()
    let module = s.studio.ports.filter { $0.module == p.module && $0.device == p.device && seen.insert($0.name).inserted }.map(\.name)
    let i = module.firstIndex(of: port) ?? 0
    previous = i > 0 ? module[i - 1] : nil
    next = i + 1 < module.count ? module[i + 1] : nil
  }

  /// Who holds an output or gate: "Held by Lead · Voice · Pitch 1"; this instance's: "Held by Lead (this instance) · …";
  /// a test level or an input trim's reference (role "calibrate") in words.
  static func holderLine(_ o: PortOwner, thisInstance: Int) -> String {
    let who = o.instanceId == thisInstance && thisInstance != 0 ? "\(o.label) (this instance)" : o.label
    if o.role == "calibrate" {
      return o.signal == Signal.test ? "Held by \(who) for a test level." : "Held by \(who) as an input trim's reference."
    }
    let role = Choices.title(of: o.role, in: Choices.roles), signal = PortTable.signalTitle(o.signal)
    return signal == role ? "Held by \(who) · \(role)" : "Held by \(who) · \(role) · \(signal)"
  }
}
