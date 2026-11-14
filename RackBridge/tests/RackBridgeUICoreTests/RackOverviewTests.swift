import XCTest
@testable import RackBridgeUICore

/// Instance and Rack, phase C (design §2.2, §4.2): the rack overview from a snapshot. Fixtures: topology A (two
/// interfaces, holders of this and another instance, the ES-5's data jack, an AC-coupled input), one interface with
/// inputs read and a test level, a 16- and a 32-output module, a long chain with modules the setup's text does not list,
/// a refused setup, an empty one.
final class RackOverviewTests: XCTestCase {
  private func card(_ o: RackOverview, _ module: String) throws -> RackOverview.Card {
    try XCTUnwrap(o.cards.first { $0.module == module }, module)
  }

  private func jack(_ c: RackOverview.Card, _ port: String) throws -> RackOverview.Jack {
    try XCTUnwrap(c.rows.flatMap(\.jacks).first { $0.port == port }, port)
  }

  /// Topology A: the ES-8 on USB with the ES-5 and the ES-3 on dev1 (running), a MOTU on dev2 (offline); this instance is
  /// 4 "Mod", which holds ES-3 out 2; "Drums é" (2) holds ES-3 out 1; the inputs are off.
  func testTopologyA() throws {
    let o = RackOverview(try Fixture.snapshot(Fixture.studioA))
    XCTAssertEqual(o.interfaces, ["ES-8 · playing", "UltraLite-mk5 · not connected"])
    XCTAssertEqual(o.live, "Live plays on Clarett 8Pre")
    XCTAssertNil(o.recovery, "playing: the MOTU offline is not the instance's interface")
    XCTAssertNil(o.empty)
    XCTAssertEqual(o.cards.map(\.module), ["es8", "es5", "es3", "generic"], "the setup's order: a module, then what it hosts")
    XCTAssertEqual(o.cards.map(\.heading), ["On ES-8", nil, nil, "On UltraLite-mk5"], "two interfaces: headed")
    XCTAssertEqual(o.cards.map(\.title), ["ES-8", "ES-5", "ES-3", "MOTU UltraLite"])
    XCTAssertEqual(o.cards.map(\.line), ["8 outputs, 4 inputs · USB", "8 gates · on ES-8 (uses its output 7)",
                                         "8 outputs · channels 9–16", "2 outputs, 1 input · channels 1–2 / 1"])

    let es8 = try card(o, "es8")
    XCTAssertEqual(es8.rows.map(\.lead), ["out", "in"])
    XCTAssertEqual(es8.rows.map { $0.jacks.map(\.number) }, [Array(1...8), Array(1...4)])
    XCTAssertEqual(try jack(es8, "es8.out7").tint, .reserved)
    XCTAssertEqual(try jack(es8, "es8.out7").accessibility, "ES-8 out 7, reserved: ES-5 data")
    XCTAssertEqual(try jack(es8, "es8.out1").tint, .none)
    XCTAssertEqual(try jack(es8, "es8.out1").accessibility, "ES-8 out 1, free")
    XCTAssertEqual(try jack(es8, "es8.in1").accessibility, "ES-8 in 1, not read", "the inputs are off: nobody reads them")
    XCTAssertFalse(try jack(es8, "es8.in1").read)
    XCTAssertEqual(es8.inUse.map(\.text), ["out 7 · ES-5 data"])
    XCTAssertEqual(es8.free, "7 outputs free", "outputs and gates only; the reserved jack is not free")

    let es3 = try card(o, "es3")
    let out1 = try jack(es3, "es3.out1"), out2 = try jack(es3, "es3.out2")
    XCTAssertEqual(out1.tint, .clock)
    XCTAssertFalse(out1.mine)
    XCTAssertEqual(out1.accessibility, "ES-3 out 1, Drums é, Clock")
    XCTAssertEqual(out2.tint, .cv)
    XCTAssertTrue(out2.mine, "this instance's: ringed")
    XCTAssertEqual(out2.accessibility, "ES-3 out 2, Mod (this instance), CV 1")
    XCTAssertEqual(es3.inUse, [RackOverview.Line(port: "es3.out1", text: "out 1 · Drums é · Clock"),
                               RackOverview.Line(port: "es3.out2", text: "out 2 · Mod (this instance) · CV 1")])
    XCTAssertEqual(es3.free, "6 outputs free")

    let es5 = try card(o, "es5")
    XCTAssertEqual(es5.rows.map(\.lead), ["gate"])
    XCTAssertEqual(es5.free, "8 gates free")
    XCTAssertEqual(es5.inUse, [])

    let motu = try card(o, "generic")
    XCTAssertEqual(motu.rows.map(\.lead), ["out", "in"])
    XCTAssertEqual(try jack(motu, "generic.in1").tint, .reserved)
    XCTAssertEqual(try jack(motu, "generic.in1").accessibility, "MOTU UltraLite in 1, AC-coupled: cannot carry CV")
    XCTAssertEqual(motu.inUse, [], "a reserved input has no In-use line")
    XCTAssertEqual(motu.free, "2 outputs free")
  }

  /// One interface: no heading. Inputs read by routes are marked, with an In-use line each; this instance's gates and a
  /// test level (role "calibrate") are ringed and tinted.
  func testOneInterfaceWithInputsReadAndATestLevel() throws {
    var s = try Fixture.snapshot(Fixture.running)   // instance 7 "Clock A"
    let i = try XCTUnwrap(s.studio.ports.firstIndex { $0.name == "es8.out3" })
    s.studio.ports[i].owner = PortOwner(instanceId: 7, label: "Clock A", role: "calibrate", signal: "test")
    let o = RackOverview(s)
    XCTAssertEqual(o.interfaces, ["Clarett · playing"])
    XCTAssertEqual(o.live, "Live plays on Clarett")
    XCTAssertEqual(o.cards.map(\.module), ["es8", "es5"])
    XCTAssertEqual(o.cards.map(\.heading), [nil, nil], "one interface: no heading")
    let es8 = try card(o, "es8")
    XCTAssertEqual(es8.line, "8 outputs, 4 inputs · ADAT, channels 11–18 / 13–16")
    let test = try jack(es8, "es8.out3")
    XCTAssertEqual(test.tint, .test)
    XCTAssertTrue(test.mine)
    let in1 = try jack(es8, "es8.in1")
    XCTAssertTrue(in1.read)
    XCTAssertEqual(in1.accessibility, "ES-8 in 1, read by Bass, Lead é")
    XCTAssertFalse(try jack(es8, "es8.in3").read)
    XCTAssertEqual(es8.inUse.map(\.text), ["out 1 · Drums é · Clock", "out 3 · Clock A (this instance) · Test",
                                          "out 7 · ES-5 data", "in 1 · read by Bass, Lead é", "in 2 · read by Bass"])
    XCTAssertEqual(es8.free, "5 outputs free")
    let es5 = try card(o, "es5")
    XCTAssertEqual(try jack(es5, "es5.gate1").tint, .clock)
    XCTAssertTrue(try jack(es5, "es5.gate1").mine)
    XCTAssertEqual(es5.inUse.map(\.text), ["gate 1 · Clock A (this instance) · Clock", "gate 2 · Clock A (this instance) · Run"])
    XCTAssertEqual(es5.free, "6 gates free")
  }

  /// A row holds eight jacks at most (a 16-jack module wraps to two rows rather than shrinking its buttons); only a
  /// kind's first row is led by its kind word.
  func testRowsOfEight() throws {
    for count in [16, 32] {
      var s = try Fixture.snapshot(Fixture.studioA)
      for n in 1...count {
        s.studio.ports.append(StudioPort(name: "generic-2.out\(n)", label: "Interface 2 out \(n)", kind: "level",
                                         module: "generic-2", device: "dev1", channel: 20 + n, voltsFs: 10))
      }
      let c = try card(RackOverview(s), "generic-2")
      XCTAssertEqual(c.rows.count, count / 8, "\(count) outputs")
      XCTAssertEqual(c.rows.map(\.jacks.count), Array(repeating: 8, count: count / 8))
      XCTAssertEqual(c.rows.map(\.lead), ["out"] + Array(repeating: "", count: count / 8 - 1))
      XCTAssertEqual(c.rows.flatMap(\.jacks).map(\.number), Array(1...count))
      XCTAssertEqual(c.free, "\(count) outputs free")
      XCTAssertEqual(Set(c.rows.map(\.id)).count, c.rows.count, "row ids are unique")
    }
  }

  /// Modules only the ports name (the setup's text lacks them): after the setup's modules of their interface, in the
  /// table's order, titled from their labels, with no connection line. Cv12 outputs are outputs.
  func testModulesTheSetupTextDoesNotList() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    for n in 1...12 {
      s.studio.ports.append(StudioPort(name: "generic-2.out\(n)", label: "MOTU UltraLite-mk5 Rack1 out \(n)", kind: "level",
                                       module: "generic-2", device: "dev1", channel: 20 + n, voltsFs: 8.5))
    }
    for m in ["esx8cv", "esx8cv-2"] {
      for n in 1...8 {
        s.studio.ports.append(StudioPort(name: "\(m).out\(n)", label: "ESX-8CV out \(n)", kind: "cv12", module: m, device: "dev1"))
      }
    }
    let o = RackOverview(s)
    XCTAssertEqual(o.cards.map(\.module), ["es8", "es5", "es3", "generic-2", "esx8cv", "esx8cv-2", "generic"])
    XCTAssertEqual(try card(o, "generic-2").title, "MOTU UltraLite-mk5 Rack1")
    XCTAssertNil(try card(o, "generic-2").line)
    XCTAssertEqual(try card(o, "esx8cv").title, "ESX-8CV 1", "same title under one interface: the position among them")
    XCTAssertEqual(try card(o, "esx8cv-2").title, "ESX-8CV 2")
    XCTAssertEqual(try card(o, "es8").title, "ES-8", "a title of its own stays as it is")
    XCTAssertEqual(PortTable.jackTitle(try XCTUnwrap(s.studio.ports.first { $0.name == "esx8cv-2.out3" }), in: s.studio.ports),
                   "ESX-8CV 2 out 3", "the jack page's title carries the card's name")
    XCTAssertEqual(PortTable.jackTitle(try XCTUnwrap(s.studio.ports.first { $0.name == "es8.out3" }), in: s.studio.ports),
                   "ES-8 out 3")
    XCTAssertEqual(Place.jack(port: "esx8cv.out1").title(ports: s.studio.ports), "ESX-8CV 1 out 1")
    XCTAssertEqual(try XCTUnwrap(JackDetail(s, port: "esx8cv-2.out3")).label, "ESX-8CV 2 out 3")
    XCTAssertEqual(try card(o, "esx8cv-2").rows.map(\.lead), ["out"])
    XCTAssertEqual(try card(o, "esx8cv-2").free, "8 outputs free")
    XCTAssertEqual(Set(o.cards.map(\.id)).count, o.cards.count, "card ids are unique when titles are not")
  }

  /// A refused setup: its reason at the top; the cards show the setup in use (its ports), titled from their labels where
  /// the refused text does not list the module; a module of the refused text without ports has no card.
  func testARefusedSetup() throws {
    let o = RackOverview(try Fixture.snapshot(Fixture.studioRefused))
    XCTAssertEqual(o.recovery, RackOverview.Recovery(text: "config.json: setup refused: modules[1]: unknown type 'esx8md'",
                                                     level: .error, button: "Start a new draft",
                                                     action: .show(.setup(focus: .refused)), startsRecovery: true))
    XCTAssertEqual(o.interfaces, ["Clarett · stopped"])
    XCTAssertEqual(o.cards.map(\.module), ["es8", "es5"])
    XCTAssertEqual(o.cards.map(\.title), ["ES-8", "ES-5"])
    XCTAssertNil(try card(o, "es5").line)
  }

  /// A refused setup's text may repeat an id and host a module on itself (a base "es8" and a refused child "es8" hosted
  /// by "es8"); the snapshot keeps that text while it is refused. The setup's order is walked once per module: the
  /// overview is built (without the guard in `HardwareDraft.tree` this test never returns), each module placed once.
  func testARefusedSetupThatHostsAModuleOnItselfEnds() throws {
    var s = try Fixture.snapshot(Fixture.studioRefused)
    var d = HardwareDraft.decode(s.studio.json)
    d.modules.append(DraftModule(id: "es8", type: "esx8md", label: "ESX-8MD", host: "es8", header: 2))
    s.studio.json = d.json()
    XCTAssertEqual(d.tree(device: "dev1").map(\.module.label), ["ES-8", "ESX-8MD", "ESX-8MD"], "each module once, by position")
    XCTAssertEqual(d.tree(device: "dev1").map(\.depth), [0, 1, 1])
    let o = RackOverview(s)
    XCTAssertEqual(o.cards.map(\.module), ["es8", "es5"], "the cards: the modules of the setup in use, each once")
  }

  /// A refused setup may repeat a device record (the snapshot keeps both, `studio.cpp`): the device is walked once, the
  /// first record wins, so no card and no jack shows twice (duplicate SwiftUI identities otherwise).
  func testARefusedSetupThatRepeatsADeviceShowsItOnce() throws {
    var s = try Fixture.snapshot(Fixture.studioRefused)
    let first = try XCTUnwrap(s.studio.devices.first)
    s.studio.devices.append(StudioDeviceStatus(id: first.id, uid: "", name: "Repeated", status: "offline"))
    let o = RackOverview(s)
    XCTAssertEqual(o.cards.map(\.module), ["es8", "es5"])
    XCTAssertEqual(Set(o.cards.map(\.id)).count, o.cards.count, "card ids are unique")
    let jacks = o.cards.flatMap { $0.rows.flatMap(\.jacks) }.map(\.id)
    XCTAssertEqual(Set(jacks).count, jacks.count, "no jack twice")
    XCTAssertEqual(o.interfaces, ["Clarett · stopped"], "the first record wins")
    XCTAssertEqual(o.cards.map(\.heading), [nil, nil], "one interface: no heading")
  }

  func testAnEmptyRackAndTheStateWords() {
    let o = RackOverview(Snapshot())
    XCTAssertEqual(o.interfaces, [])
    XCTAssertNil(o.live)
    XCTAssertEqual(o.cards, [])
    XCTAssertEqual(o.empty, "No modules yet. Edit setup adds your audio interface and its modules.")
    var s = Snapshot()
    s.studio.devices = [StudioDeviceStatus(id: "dev1", uid: "", name: "ES-8", status: "error", error: "device 'ES-8' not found"),
                        StudioDeviceStatus(id: "dev2", uid: "", name: "", status: "starting")]
    XCTAssertEqual(RackOverview(s).interfaces, ["ES-8 · error: device 'ES-8' not found", "dev2 · stopped"])
    XCTAssertEqual(RackOverview(s).live, "Live plays on the same interface", "an empty Live record")
    XCTAssertEqual(RackOverview.number("es3.out12", fallback: 1), 12)
    XCTAssertEqual(RackOverview.number("odd", fallback: 3), 3)
  }
}
