import XCTest
@testable import RackBridgeUICore

/// Phase G (setup for anyone's rig): what adding a module assumes, said in plain words and changeable at once. Nothing
/// depends on an interface's name; an ES-5 or an ESX can sit on any host that can take it; the ES-5's pair starts on the
/// standard one (review round 1: how it is connected, which no software sees), and the instances whose jacks it takes are
/// listed before Apply; an interface chosen with Change… that cannot hold the modules says so in one sentence; "Start this
/// interface empty" removes only that interface's modules.
final class AddModuleTests: XCTestCase {
  private func usb() -> HardwareDraft {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8")]
    d.addBase("es8", device: "dev1")
    return d
  }

  /// No interface's name decides channels: an ES-8 over ADAT takes the next free channels behind any interface, and
  /// has no "ordinary" channels to be custom against (they are the interface's own).
  func testNoInterfaceNameDecidesChannels() {
    for name in ["Clarett 8Pre", "MOTU UltraLite-mk5", "Babyface Pro"] {
      var d = HardwareDraft()
      d.devices = [DraftDevice(id: "dev1", uid: "u", name: name)]
      d.addBase("es8", device: "dev1", link: "adat")
      XCTAssertEqual(d.modules[0].outs, Array(1...8), name)
      XCTAssertEqual(d.modules[0].ins, Array(1...4), name)
      XCTAssertNil(d.ordinaryChannels("es8"), name)
      d.setFirstChannel("es8", inputs: false, first: 11)
      XCTAssertTrue(d.customChannels().isEmpty, "\(name): an ADAT map is never marked custom")
    }
    XCTAssertNil(HardwareDraft.defaultChannels(type: "es8", link: "adat"))
    XCTAssertEqual(HardwareDraft.defaultChannels(type: "es8", link: "usb")?.outs, Array(1...8))
  }

  /// An ES-8 added on an interface that is not an Expert Sleepers USB device can only be reached over ADAT: it takes the
  /// interface's next free channels, so after an ES-3 on outputs 1-8 it sits on 9-16 with no clash; on its own USB device
  /// it keeps outs 1-8 / ins 1-4.
  func testEs8OnAnotherInterfaceIsOverAdat() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "cl", name: "Clarett 8Pre")]
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(d.modules[0].outs, Array(1...8))
    d.addBase("es8", device: "dev1")
    let es8 = d.modules[1]
    XCTAssertEqual(es8.link, "adat")
    XCTAssertEqual(es8.outs, Array(9...16))
    XCTAssertEqual(es8.ins, Array(1...4))
    XCTAssertTrue(Set(d.modules[0].outs ?? []).isDisjoint(with: es8.outs ?? []), "no output mapped twice")
    var second = d
    second.addBase("es8", device: "dev1")
    XCTAssertEqual(second.modules[2].outs, Array(17...24), "the next free ones again")
    XCTAssertEqual(second.modules[2].ins, Array(9...12), "Phase H: a whole input bank: the first ES-8's lightpipe holds 1–8")
    // Its own USB device (or one with no name yet): unchanged.
    for name in ["ES-8", "ES-8 (2)", ""] {
      var u = HardwareDraft()
      u.devices = [DraftDevice(id: "dev1", uid: "u", name: name)]
      u.addBase("es8", device: "dev1")
      XCTAssertEqual(u.modules[0].link, "usb", name)
      XCTAssertEqual(u.modules[0].outs, Array(1...8), name)
      XCTAssertEqual(u.modules[0].ins, Array(1...4), name)
    }
    // An explicit link still wins.
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "cl", name: "Clarett 8Pre")]
    e.addBase("es8", device: "dev1", link: "usb")
    XCTAssertEqual(e.modules[0].link, "usb")
  }

  /// The ES-3's line states its channels only: RackBridge cannot know how it is wired (owner, 2026-11-14: "How does it
  /// know that?").
  func testTheEs3LineStatesOnlyItsChannels() {
    var d = usb()
    d.addBase("es3", device: "dev1")
    XCTAssertEqual(HardwareDraft.moduleLine(d.modules[1], in: d), "8 outputs · channels 9–16")
    XCTAssertFalse(HardwareDraft.moduleLine(d.modules[1], in: d).contains("ADAT"))
  }

  /// An ES-8's outputs, each held by an instance ("I<n> (cv n)"), as the applied setup's snapshot lists them.
  private func heldOutputs(_ held: ClosedRange<Int>) -> [StudioPort] {
    (1...8).map { n in
      var p = StudioPort(name: "es8.out\(n)", label: "ES-8 out \(n)", kind: "level", module: "es8", device: "dev1", channel: n, voltsFs: 10)
      if held.contains(n) { p.owner = PortOwner(instanceId: n, label: "I\(n)", role: "cv", signal: "cv \(n)") }
      return p
    }
  }

  /// Review round 1: the ES-5's pair starts on the standard one (4: the host's outputs 7 and 8), never chosen from what
  /// instances hold (the pair is how the ES-5 is connected); the instances whose jacks it then takes are losses, listed
  /// before Apply: its pair's first output, the second too with an expander on header 4–6, a pair moved, an output set
  /// to "off".
  func testAnEs5StartsOnTheStandardPairAndItsReservedJacksAreLosses() {
    var d = usb()
    d.addExpander("es5", host: "es8")
    XCTAssertEqual(d.modules[1].pair, 4)
    XCTAssertNil(d.modules[1].dataChannels)
    let all = heldOutputs(1...8)   // every pair held
    XCTAssertEqual(d.reservation("es8.out7"), "ES-5 data")
    XCTAssertNil(d.reservation("es8.out8"), "the right output only with a header 4–6")
    XCTAssertEqual(d.losses(ports: all), ["I7 (cv 7)"])
    d.addExpander("esx8cv", host: "es5", header: 4)
    XCTAssertEqual(d.losses(ports: all), ["I7 (cv 7)", "I8 (cv 8)"])
    d.setPair("es5", 2)
    XCTAssertEqual(d.losses(ports: all), ["I3 (cv 3)", "I4 (cv 4)"], "the pair moved: its jacks")
    d.setChannel("es8", inputs: false, jack: 1, channel: 0)
    XCTAssertEqual(d.reservation("es8.out1"), "not mapped")
    XCTAssertEqual(d.losses(ports: all), ["I1 (cv 1)", "I3 (cv 3)", "I4 (cv 4)"], "an output set to off")
    XCTAssertEqual(d.losses(ports: heldOutputs(5...6)), [], "jacks the draft leaves alone")
    XCTAssertEqual(HardwareDraft.lossLine(d.losses(ports: all)), "I1 (cv 1), I3 (cv 3), I4 (cv 4) lose their ports")
  }

  /// Review round 1: an ES-5 on an ES-9 takes the ES-9's USB channels 7 and 8, shifted with the ES-9's outputs (an
  /// aggregate whose first channels are another interface's); both are set in its Edit form.
  func testAnEs5OnAnEs9FollowsItsChannelsAndTakesBothDataChannels() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "agg", name: "Aggregate")]
    d.addBase("es9", device: "dev1")
    d.addExpander("es5", host: "es9")
    XCTAssertEqual(d.modules[1].dataChannels, [7, 8])
    d.remove("es5")
    d.setFirstChannel("es9", inputs: false, first: 17)   // eight channels of another interface come first
    d.addExpander("es5", host: "es9")
    XCTAssertEqual(d.modules[1].dataChannels, [15, 16])
    d.setDataChannels("es5", left: 23, right: 24)
    XCTAssertEqual(d.modules[1].dataChannels, [23, 24])
    d.setDataChannels("es5", left: -1, right: 0)
    XCTAssertEqual(d.modules[1].dataChannels, [0, 0], "0 = not mapped, never below")
    d.setDataChannels("es9", left: 1, right: 2)
    XCTAssertNil(d.modules[0].dataChannels, "only an ES-5 on an ES-9 has them")
  }

  /// An ES-5 can sit on any ES-8, ES-3 or ES-9 that hosts no other ES-5; its expanders go with it. An ESX on any ES-5
  /// with a free header.
  func testTheHostIsAnyModuleThatCanTakeIt() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8"), DraftDevice(id: "dev2", uid: "es9-uid", name: "ES-9")]
    d.addBase("es3", device: "dev1")
    d.addBase("es8", device: "dev1")
    d.addBase("es9", device: "dev2")
    d.addExpander("es5", host: "es8")
    d.addExpander("esx8gt", host: "es5")
    XCTAssertEqual(d.hostChoices("es5").map(\.id), ["es3", "es8", "es9"], "its own host and every free one")
    d.setHost("es5", "es3")
    XCTAssertEqual(d.modules.first { $0.id == "es5" }?.host, "es3")
    XCTAssertEqual(d.modules.first { $0.id == "es5" }?.pair, 4)
    XCTAssertEqual(d.modules.first { $0.id == "esx8gt" }?.host, "es5", "its expander stays on it")
    d.setHost("es5", "es9")
    XCTAssertNil(d.modules.first { $0.id == "es5" }?.pair)
    XCTAssertEqual(d.modules.first { $0.id == "es5" }?.dataChannels, [7, 8])
    d.setHost("es5", "es8")
    XCTAssertEqual(d.modules.first { $0.id == "es5" }?.pair, 4)
    XCTAssertNil(d.modules.first { $0.id == "es5" }?.dataChannels)
    d.addExpander("es5", host: "es3")
    XCTAssertEqual(d.hostChoices("es5-2").map(\.id), ["es3", "es9"], "the ES-8 hosts the first ES-5")
    // An ESX: any ES-5 with a free header, keeping its header when it is free there.
    XCTAssertEqual(d.hostChoices("esx8gt").map(\.id), ["es5", "es5-2"])
    d.setHost("esx8gt", "es5-2")
    XCTAssertEqual(d.modules.first { $0.id == "esx8gt" }?.header, 2)
    for _ in 2...6 { d.addExpander("esx8cv", host: "es5") }
    XCTAssertEqual(d.hostChoices("esx8gt").map(\.id), ["es5-2"], "a full ES-5 is not offered")
    XCTAssertEqual(d.hostChoices("es8").map(\.id), [], "a base module has no host")
  }

  /// Moving an ES-5 (with its expander) to a host on another interface record: the plug-in's bridge drops the claims of
  /// ports that are not on the interface the instance plays on, so the instances holding them are losses, listed before Apply.
  func testMovingAnEs5ToAnotherInterfaceLosesItsGatesAndExpanderOutputs() {
    var d = HardwareDraft()
    d.devices = [DraftDevice(id: "dev1", uid: "es8-uid", name: "ES-8"), DraftDevice(id: "dev2", uid: "es9-uid", name: "ES-9")]
    d.addBase("es8", device: "dev1")
    d.addBase("es9", device: "dev2")
    d.addExpander("es5", host: "es8")
    d.addExpander("esx8cv", host: "es5", header: 3)
    func port(_ name: String, _ module: String, _ id: Int, _ label: String, _ signal: String) -> StudioPort {
      var p = StudioPort(name: name, label: name, kind: "gate", module: module, device: "dev1", channel: 0)
      p.owner = PortOwner(instanceId: id, label: label, role: "cv", signal: signal)
      return p
    }
    let held = [port("es5.gate1", "es5", 1, "Gates", "gate 1"), port("esx8cv.out1", "esx8cv", 2, "Mod", "cv 1")]
    XCTAssertEqual(d.losses(ports: held), [], "on the ES-8 the instance plays on: kept")
    d.setHost("es5", "es9")
    XCTAssertEqual(d.losses(ports: held), ["Gates (gate 1)", "Mod (cv 1)"])
    XCTAssertEqual(HardwareDraft.lossLine(d.losses(ports: held)), "Gates (gate 1), Mod (cv 1) lose their ports")
    d.setHost("es5", "es8")
    XCTAssertEqual(d.losses(ports: held), [], "moved back")
  }

  /// The sentence the Edit form opens with: what the module uses, in the user's words.
  func testThePlacementSentence() {
    var d = usb()
    d.addBase("es3", device: "dev1")
    d.addExpander("es5", host: "es3")
    d.addExpander("esx8cv", host: "es5", header: 3)
    func say(_ id: String) -> String { HardwareDraft.placement(d.modules.first { $0.id == id }!, in: d) }
    XCTAssertEqual(say("es8"), "ES-8 uses outputs 1–8 and inputs 1–4 of ES-8.")
    XCTAssertEqual(say("es3"), "ES-3 on the ADAT out of ES-8, using its outputs 9–16.")
    XCTAssertEqual(say("es5"), "ES-5 on ES-3, using its output 7 (and 8 once an expander sits on header 4, 5 or 6).")
    d.setHeader("esx8cv", 4)
    XCTAssertEqual(say("es5"), "ES-5 on ES-3, using its outputs 7 and 8.")
    XCTAssertEqual(say("esx8cv"), "ESX-8CV on ES-5, header 4.")
    d.addBase("es6", device: "dev1")
    XCTAssertEqual(say("es6"), "ES-6 on the header of ES-8, using inputs 5–10 of ES-8.")
    var n = HardwareDraft()
    n.devices = [DraftDevice(id: "dev1", uid: "es9", name: "ES-9")]
    n.addBase("es9", device: "dev1")
    n.addExpander("es5", host: "es9")
    XCTAssertEqual(HardwareDraft.placement(n.modules[1], in: n), "ES-5 on ES-9, using its channel 7 (and 8 once an expander sits on header 4, 5 or 6).")
  }

  /// Change… under existing modules: an interface that cannot hold them as mapped says so in one sentence; one that can,
  /// or one that is not connected (its counts unknown), says nothing.
  func testAnInterfaceThatCannotHoldTheModules() {
    var d = usb()
    d.addBase("es3", device: "dev1")
    let speakers = DetectedDevice(uid: "mb", name: "MacBook Pro Speakers", outputs: 2, inputs: 0)
    d.replaceDevice("dev1", uid: "mb", name: "MacBook Pro Speakers")
    XCTAssertEqual(d.misfit(device: "dev1", detected: [speakers]),
                   "MacBook Pro Speakers has 2 outputs; the modules below use outputs up to 16: Apply setup waits until they fit. "
                   + "It has no inputs, so theirs will not arrive.")
    let mic = DetectedDevice(uid: "mb", name: "MacBook Pro Speakers", outputs: 16, inputs: 1)
    XCTAssertEqual(d.misfit(device: "dev1", detected: [mic]),
                   "MacBook Pro Speakers has 1 input; the modules below read inputs up to 4: those above 1 will not arrive (Apply "
                   + "setup still works).", "the engine accepts inputs beyond the device (test_first_run.cpp)")
    let noInputs = DetectedDevice(uid: "mb", name: "MacBook Pro Speakers", outputs: 16, inputs: 0)
    XCTAssertEqual(d.misfit(device: "dev1", detected: [noInputs]),
                   "MacBook Pro Speakers has no inputs; the modules' inputs will not arrive (Apply setup still works).")
    let twoIn = DetectedDevice(uid: "mb", name: "MacBook Pro Speakers", outputs: 8, inputs: 2)
    XCTAssertEqual(d.misfit(device: "dev1", detected: [twoIn]),
                   "MacBook Pro Speakers has 8 outputs; the modules below use outputs up to 16: Apply setup waits until they fit. "
                   + "It has 2 inputs, so theirs above 2 will not arrive.")
    let big = DetectedDevice(uid: "mb", name: "MacBook Pro Speakers", outputs: 16, inputs: 12)
    XCTAssertNil(d.misfit(device: "dev1", detected: [big]))
    XCTAssertNil(d.misfit(device: "dev1", detected: []), "not connected: its counts are not known")
    var e = HardwareDraft()
    e.devices = [DraftDevice(id: "dev1", uid: "es9-uid", name: "ES-9")]
    e.addBase("es9", device: "dev1")
    e.addExpander("es5", host: "es9")
    e.setFirstChannel("es9", inputs: false, first: 1)
    let es9 = DetectedDevice(uid: "es9-uid", name: "ES-9", outputs: 16, inputs: 14)
    e.modules[1].dataChannels = [17, 18]
    XCTAssertEqual(e.misfit(device: "dev1", detected: [es9]),
                   "ES-9 has 16 outputs; the modules below use outputs up to 18: Apply setup waits until they fit.",
                   "the ES-5's data channels count")
    e.modules[1].dataChannels = [7, 17]
    XCTAssertEqual(e.misfit(device: "dev1", detected: [es9]),
                   "ES-9 has 16 outputs; the modules below use outputs up to 17: Apply setup waits until they fit.",
                   "review round 1: the second data channel too, as the engine range-checks both")
  }

  /// "Start this interface empty": its modules (and what they host) go; the interface, Live plays on and every other
  /// interface's modules stay.
  func testStartAnInterfaceEmpty() {
    var d = usb()
    d.addExpander("es5", host: "es8")
    d.addExpander("esx8gt", host: "es5")
    d.devices.append(DraftDevice(id: "dev2", uid: "m", name: "MOTU"))
    _ = d.addGeneric(device: "dev2", outs: 2, ins: 0, outVolts: 10, inVolts: nil)
    d.liveDevice = DraftLiveDevice(uid: "cl", name: "Clarett 8Pre", channel: 1)
    d.emptyDevice("dev1")
    XCTAssertEqual(d.modules.map(\.id), ["generic"])
    XCTAssertEqual(d.devices.map(\.id), ["dev1", "dev2"])
    XCTAssertEqual(d.liveDevice.name, "Clarett 8Pre")
  }

  /// The check's error beside a module's fields: only one that names this module by its label (not a longer label that
  /// starts with it).
  func testACheckErrorNamesItsModule() {
    XCTAssertTrue(HardwareDraft.mentions("ES-5: its data output (ES-8 out 7) is not mapped", label: "ES-5"))
    XCTAssertTrue(HardwareDraft.mentions("ES-5: its data output (ES-8 out 7) is not mapped", label: "ES-8"))
    XCTAssertTrue(HardwareDraft.mentions("device output 3 is mapped twice (ES-8 out 3 and ES-3 out 1)", label: "ES-3"))
    XCTAssertTrue(HardwareDraft.mentions("ES-3 needs 8 output channels", label: "ES-3"))
    XCTAssertTrue(HardwareDraft.mentions("ES-3's data channel 18 is beyond the device's 16 outputs", label: "ES-3"))
    XCTAssertFalse(HardwareDraft.mentions("ES-8 2 out 1 is mapped to device output 17, but the device has 16 outputs", label: "ES-8"))
    XCTAssertTrue(HardwareDraft.mentions("ES-8 2 out 1 is mapped to device output 17, but the device has 16 outputs", label: "ES-8 2"))
    XCTAssertFalse(HardwareDraft.mentions("ES-3 needs 8 output channels", label: "ES-5"))
  }
}
