import XCTest
@testable import RackBridgeUICore

/// Schema 7 (Task 16): the pickers and the Ports page from the snapshot's `studio.ports`, by name, filtered to the
/// instance's device; the table's reservations say what a port carries (no ES-5 rule of the editor's own).
final class PortTableTests: XCTestCase {
  /// The migrated studio's ports (the no-device fixture: ES-8 outs 1-8, ES-5 gates 1-8, ES-8 ins 1-4; out 7 reserved for
  /// the ES-5's data), with `owners` by port name.
  private func migrated(_ owners: [String: PortOwner] = [:]) throws -> [StudioPort] {
    try Fixture.snapshot(Fixture.noDevice).studio.ports.map { p in
      var q = p
      q.owner = owners[p.name]
      return q
    }
  }

  func testNamesLabelsAndWireNumbers() throws {
    let ports = try migrated()
    XCTAssertEqual(PortTable.displayName("es8.out7", in: ports), "ES-8 out 7")
    XCTAssertEqual(PortTable.displayName("es5.gate3", in: ports), "ES-5 gate 3")
    XCTAssertEqual(PortTable.displayName("weird", in: ports), "weird")
    XCTAssertEqual(PortTable.displayName("es3.out2", in: try Fixture.snapshot(Fixture.studioA).studio.ports), "ES-3 out 2")
    XCTAssertEqual(PortTable.es8OutNumber("es8.out1"), 1)
    XCTAssertEqual(PortTable.es8OutNumber("es8.out8"), 8)
    XCTAssertEqual(PortTable.es8InNumber("es8.in4"), 4)
    for bad in ["es8.out0", "es8.out9", "es8.out01", "es8.out", "es8.out+1", "ES8.out1", "", "es3.out1", "es8.out١"] {
      XCTAssertNil(PortTable.es8OutNumber(bad), bad)
    }
    XCTAssertNil(PortTable.es8InNumber("es8.out1"))
  }

  func testAvailabilityForThisInstance() throws {
    let ports = try migrated([
      "es5.gate1": PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "clock"),
      "es5.gate2": PortOwner(instanceId: 2, label: "Drums", role: "triggers", signal: "gate 1"),
    ])
    let rows = PortTable.rows(ports: ports, thisInstance: 1, device: "dev1")
    XCTAssertEqual(rows.count, 16, "the outputs only: the inputs are not claimable")
    XCTAssertEqual(rows.map(\.id), (1...8).map { "es8.out\($0)" } + (1...8).map { "es5.gate\($0)" }, "ordinal order")
    let byId = Dictionary(uniqueKeysWithValues: rows.map { ($0.id, $0) })
    XCTAssertEqual(byId["es5.gate1"]?.title, "ES-5 gate 1 — Clock")
    XCTAssertEqual(byId["es5.gate1"]?.selectable, true)
    XCTAssertEqual(byId["es5.gate1"]?.kind, "gate")
    XCTAssertEqual(byId["es5.gate2"]?.title, "ES-5 gate 2 — taken by Drums (gate 1)")
    XCTAssertEqual(byId["es5.gate2"]?.selectable, false)
    XCTAssertEqual(byId["es8.out7"]?.title, "ES-8 out 7 · ±10 V — ES-5 data", "the table's reservation")
    XCTAssertEqual(byId["es8.out7"]?.selectable, false)
    XCTAssertEqual(byId["es8.out1"]?.title, "ES-8 out 1 · ±10 V")
    XCTAssertEqual(byId["es8.out1"]?.note, nil)
    XCTAssertEqual(byId["es8.out1"]?.selectable, true)
    XCTAssertEqual(byId["es8.out1"]?.kind, "level")
  }

  /// Topology A (snapshot-studio-a.json): the instance's device's outputs only; an unavailable port carries its reason.
  func testOnlyTheInstanceDevicesPortsAndTheirReasons() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    let rows = PortTable.rows(ports: s.studio.ports, thisInstance: s.instanceId, device: s.instanceDevice, signal: "cv1")
    XCTAssertEqual(rows.count, 16, "ES-8 outs, ES-3 outs on dev1 (Task 17b: no gate for a CV); not the MOTU on dev2")
    XCTAssertFalse(rows.contains { $0.id.hasPrefix("generic") })
    XCTAssertEqual(PortTable.rows(ports: s.studio.ports, thisInstance: s.instanceId, device: s.instanceDevice, signal: "gate1").count, 24,
                   "a gate picker offers the ES-5 gates too")
    XCTAssertEqual(rows.first { $0.id == "es3.out2" }?.title, "ES-3 out 2 · ±10 V", "held for this picker's signal")
    XCTAssertEqual(rows.first { $0.id == "es3.out1" }?.title, "ES-3 out 1 · ±10 V — taken by Drums é (Clock)")
    // Every device's ports with no device given.
    XCTAssertEqual(PortTable.rows(ports: s.studio.ports, thisInstance: 4).count, 26)
    var unavailable = s.studio.ports
    let i = unavailable.firstIndex { $0.name == "es3.out8" }!
    unavailable[i].available = false
    unavailable[i].reserved = nil
    XCTAssertEqual(PortTable.rows(ports: unavailable, thisInstance: 4).first { $0.id == "es3.out8" }?.title,
                   "ES-3 out 8 · ±10 V — not mapped")
  }

  func testOwnPortReadsItsSignalOnlyInOtherPickers() throws {
    let ports = try migrated(["es5.gate1": PortOwner(instanceId: 5, label: "Clock", role: "clock", signal: "clock")])
    let clockRows = PortTable.rows(ports: ports, thisInstance: 5, signal: "clock")
    XCTAssertEqual(clockRows.first { $0.id == "es5.gate1" }?.title, "ES-5 gate 1")
    let runRows = PortTable.rows(ports: ports, thisInstance: 5, signal: "run")
    XCTAssertEqual(runRows.first { $0.id == "es5.gate1" }?.title, "ES-5 gate 1 — Clock")
    XCTAssertEqual(runRows.first { $0.id == "es5.gate1" }?.selectable, false)
    XCTAssertEqual(clockRows.first { $0.id == "es5.gate1" }?.selectable, true)
  }

  /// A port this instance holds for a voice signal reads that signal's title in another signal's picker.
  func testVoiceSignalsInThePickers() throws {
    let ports = try migrated(["es8.out3": PortOwner(instanceId: 4, label: "Bass", role: "voice", signal: "pitch1")])
    let gateRow = PortTable.rows(ports: ports, thisInstance: 4, signal: "gate1").first { $0.id == "es8.out3" }
    XCTAssertEqual(gateRow?.title, "ES-8 out 3 · ±10 V — Pitch 1")
    XCTAssertEqual(gateRow?.selectable, false)
    let pitchRow = PortTable.rows(ports: ports, thisInstance: 4, signal: "pitch1").first { $0.id == "es8.out3" }
    XCTAssertEqual(pitchRow?.title, "ES-8 out 3 · ±10 V")
    XCTAssertEqual(pitchRow?.selectable, true)
  }

  func testSignalTitlesInNotes() throws {
    let ports = try migrated([
      "es5.gate1": PortOwner(instanceId: 5, label: "Me", role: "clock", signal: "reset"),
      "es5.gate2": PortOwner(instanceId: 6, label: "Other", role: "clock", signal: "run"),
      "es5.gate3": PortOwner(instanceId: 5, label: "Me", role: "triggers", signal: "gate 1"),
    ])
    let rows = PortTable.rows(ports: ports, thisInstance: 5, signal: "reset")
    let byId = Dictionary(uniqueKeysWithValues: rows.map { ($0.id, $0) })
    XCTAssertEqual(byId["es5.gate1"]?.title, "ES-5 gate 1")
    XCTAssertEqual(byId["es5.gate1"]?.selectable, true)
    XCTAssertEqual(byId["es5.gate2"]?.title, "ES-5 gate 2 — taken by Other (Run)")
    XCTAssertEqual(byId["es5.gate2"]?.selectable, false)
    XCTAssertEqual(byId["es5.gate3"]?.title, "ES-5 gate 3 — gate 1")
    XCTAssertEqual(byId["es5.gate3"]?.selectable, false)
  }

  /// No ES-5 module: no gates at all (the table has none), and ES-8 out 7 is a plain output.
  func testWithoutAnEs5TheTableHasNoGatesAndOut7IsFree() throws {
    let ports = try migrated().filter { $0.module != "es5" }.map { p -> StudioPort in
      var q = p
      if q.name == "es8.out7" { q.reserved = nil }
      return q
    }
    let rows = PortTable.rows(ports: ports, thisInstance: 1)
    XCTAssertEqual(rows.count, 8)
    XCTAssertFalse(rows.contains { $0.kind == "gate" })
    XCTAssertEqual(rows.first { $0.id == "es8.out7" }?.selectable, true)
    XCTAssertNil(PortTable.reserved("es8.out7", in: ports))
    XCTAssertEqual(PortTable.reserved("es8.out7", in: try migrated()), "ES-5 data")
    XCTAssertNil(PortTable.reserved("es9.out1", in: try migrated()), "not in the studio")
  }

  func testNoSlotMakesNothingSelectable() throws {
    let rows = PortTable.rows(ports: try migrated(), thisInstance: 0)
    XCTAssertTrue(rows.allSatisfy { !$0.selectable })
    // An owner with id 0 is never "this instance".
    let owned = PortTable.rows(ports: try migrated(["es8.out1": PortOwner(instanceId: 0, label: "?", role: "clock", signal: "clock")]),
                               thisInstance: 0)
    XCTAssertEqual(owned.first?.title, "ES-8 out 1 · ±10 V — taken by ? (Clock)")
  }

  func testPickerRowsKeepTheCurrentChoiceVisible() throws {
    let rows = PortTable.rows(ports: try migrated(), thisInstance: 1)
    XCTAssertEqual(PortTable.pickerRows(rows, selected: nil).count, 16)
    XCTAssertEqual(PortTable.pickerRows(rows, selected: "es5.gate2").count, 16, "a port of the table: its own row")
    let unknown = PortTable.pickerRows(rows, selected: "es9.out1")
    XCTAssertEqual(unknown.count, 17)
    XCTAssertEqual(unknown.last?.id, "es9.out1")
    XCTAssertEqual(unknown.last?.title, "es9.out1 — unknown port")
    XCTAssertEqual(unknown.last?.selectable, false)
    let why = PortTable.pickerRows(rows, selected: "es9.out1", unresolved: ["es9.out1": "not in this studio"])
    XCTAssertEqual(why.last?.title, "es9.out1 — not in this setup", "the studio's reason")
  }

  func testErrorLineSaysWhoHoldsThePort() throws {
    let ports = try migrated()
    XCTAssertEqual(PortTable.errorLine(port: "es5.gate1", reason: "taken by Main Clock (clock)", in: ports),
                   "ES-5 gate 1 is taken by Main Clock (Clock)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out2", reason: "taken by Clock (A) (reset)", in: ports),
                   "ES-8 out 2 is taken by Clock (A) (Reset)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out2", reason: "same port as run", in: ports),
                   "ES-8 out 2 is already used for Run")
    XCTAssertEqual(PortTable.errorLine(port: "es5.gate3", reason: "ES-5 disabled", in: ports),
                   "ES-5 gate 3 needs the ES-5, which is off (Rack › Hardware)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out7", reason: "ES-5 data", in: ports),
                   "ES-8 out 7 carries the ES-5's data")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "boom"), "Port: boom")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "same port as clock"), "Port is already used for Clock")
    XCTAssertEqual(PortTable.errorLine(port: "es9.out1", reason: "not in this studio", in: ports), "es9.out1: not in this setup")
  }

  /// The Ports page: one line per output of the instance's device, whoever holds it, in ordinal order.
  func testListing() throws {
    let ports = try migrated([
      "es8.out1": PortOwner(instanceId: 2, label: "Bass", role: "voice", signal: "pitch1"),
      "es5.gate3": PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "reset"),
    ])
    let rows = PortTable.listing(ports: ports, thisInstance: 1, device: "dev1")
    XCTAssertEqual(rows.count, 16)
    XCTAssertEqual(rows[0], PortTable.Listing(id: "es8.out1", name: "ES-8 out 1 · ±10 V", holder: "Bass", role: "voice", signal: "Pitch 1", note: nil, mine: false, device: "dev1", group: "ES-8", module: "es8"))
    XCTAssertEqual(rows[6], PortTable.Listing(id: "es8.out7", name: "ES-8 out 7 · ±10 V", holder: "", role: "", signal: "", note: "ES-5 data", mine: false, device: "dev1", group: "ES-8", module: "es8"))
    XCTAssertEqual(rows[10], PortTable.Listing(id: "es5.gate3", name: "ES-5 gate 3", holder: "Clock", role: "clock", signal: "Reset", note: nil, mine: true, device: "dev1", group: "ES-5", module: "es5"))
    XCTAssertEqual(rows[1], PortTable.Listing(id: "es8.out2", name: "ES-8 out 2 · ±10 V", holder: "", role: "", signal: "", note: nil, mine: false, device: "dev1", group: "ES-8", module: "es8"))
    // A reserved port lists its reason, not a holder.
    let stale = PortTable.listing(ports: try migrated(["es8.out7": PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "clock")]),
                                  thisInstance: 1)
    XCTAssertEqual(stale[6], PortTable.Listing(id: "es8.out7", name: "ES-8 out 7 · ±10 V", holder: "", role: "", signal: "", note: "ES-5 data", mine: false, device: "dev1", group: "ES-8", module: "es8"))
    // No slot: nothing is this instance's, even a port owned by instance 0.
    let noSlot = PortTable.listing(ports: try migrated(["es8.out1": PortOwner(instanceId: 0, label: "?", role: "clock", signal: "clock")]),
                                   thisInstance: 0)
    XCTAssertEqual(noSlot[0].holder, "?")
    XCTAssertFalse(noSlot[0].mine)
    // Topology A: the instance's device only (ES-8, ES-3, ES-5 on dev1), labels from the table.
    let a = try Fixture.snapshot(Fixture.studioA)
    let listed = PortTable.listing(ports: a.studio.ports, thisInstance: a.instanceId, device: a.instanceDevice)
    XCTAssertEqual(listed.count, 24)
    XCTAssertEqual(listed.first { $0.id == "es3.out2" }, PortTable.Listing(id: "es3.out2", name: "ES-3 out 2 · ±10 V", holder: "Mod", role: "cv",
                                                                          signal: "CV 1", note: nil, mine: true, device: "dev1", group: "ES-3", module: "es3"))
  }

  /// The Ports page tints each row by what holds it; "mine" does not change the tint (the row is bold instead).
  func testTintByHolder() throws {
    func row(role: String = "", holder: String = "", note: String? = nil, mine: Bool = false) -> PortTable.Listing {
      PortTable.Listing(id: "es8.out1", name: "ES-8 out 1", holder: holder, role: role, signal: "", note: note, mine: mine)
    }
    XCTAssertEqual(PortTable.tint(for: row()), .none)
    XCTAssertEqual(PortTable.tint(for: row(role: "voice", holder: "Bass")), .voice)
    XCTAssertEqual(PortTable.tint(for: row(role: "clock", holder: "Clock")), .clock)
    XCTAssertEqual(PortTable.tint(for: row(role: "cv", holder: "Mod")), .cv)
    XCTAssertEqual(PortTable.tint(for: row(role: "calibrate", holder: "Bass")), .test)
    XCTAssertEqual(PortTable.tint(for: row(note: "ES-5 data")), .reserved)
    XCTAssertEqual(PortTable.tint(for: row(note: "not mapped")), .reserved)
    XCTAssertEqual(PortTable.tint(for: row(role: "triggers", holder: "Drums")), .other)
    XCTAssertEqual(PortTable.tint(for: row(role: "voice", holder: "Bass", mine: true)), .voice)
    XCTAssertEqual(PortTable.tint(for: row(role: "clock", holder: "Clock", mine: true)), .clock)
    // From the listing itself: a free port, a reserved one and one held by this instance.
    let rows = PortTable.listing(ports: try migrated(["es5.gate3": PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "reset")]),
                                 thisInstance: 1)
    XCTAssertEqual(rows.map(PortTable.tint(for:))[0], .none)
    XCTAssertEqual(PortTable.tint(for: rows[6]), .reserved)
    XCTAssertEqual(PortTable.tint(for: rows[10]), .clock)
    XCTAssertTrue(rows[10].mine)
    // The legend names every tint but none, in a fixed order.
    XCTAssertEqual(PortTable.Tint.legend, [.voice, .clock, .cv, .test, .reserved, .other])
    XCTAssertEqual(PortTable.Tint.legend.map(\.title), ["Voice", "Clock", "CV", "Test level", "Reserved", "Other"])
  }

  // MARK: - Task 17b: by module and port

  /// Topology A's ports in sections by module, in module order.
  func testGroupingByModule() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    let rows = PortTable.rows(ports: s.studio.ports, thisInstance: s.instanceId, device: s.instanceDevice, signal: "gate1")
    let groups = PortTable.grouped(rows)
    XCTAssertEqual(groups.map(\.module), ["ES-8", "ES-3", "ES-5"])
    XCTAssertEqual(groups.map { $0.rows.count }, [8, 8, 8])
    XCTAssertEqual(groups[1].rows.first?.id, "es3.out1")
    XCTAssertEqual(PortTable.grouped(PortTable.rows(ports: s.studio.ports, thisInstance: 4)).map(\.module),
                   ["ES-8", "ES-3", "ES-5", "MOTU UltraLite"], "every device's: the generic interface by its label")
    // A current choice the studio does not know: a section of its own.
    let picked = PortTable.pickerRows(rows, selected: "es9.out1", unresolved: s.studio.unresolved)
    XCTAssertEqual(PortTable.grouped(picked).last?.module, "Other")
    XCTAssertEqual(PortTable.grouped(picked).last?.rows.map(\.title), ["es9.out1 — not in this setup"])
  }

  /// A gate row is not offered to a continuous signal; a gate signal takes either.
  func testAGateRowIsNotOfferedToAContinuousSignal() throws {
    let ports = try migrated()
    for signal in ["pitch1", "cv3", "aux2", "velocity", "mod"] {
      XCTAssertFalse(PortTable.rows(ports: ports, thisInstance: 1, signal: signal).contains { $0.kind == "gate" }, signal)
    }
    for signal in ["gate1", "clock", "run", "reset"] {
      XCTAssertTrue(PortTable.rows(ports: ports, thisInstance: 1, signal: signal).contains { $0.kind == "gate" }, signal)
    }
  }

  /// The range on every level port ("±8.5 V": one decimal only when not whole), none on gates; "slow" on an ESX-8CV
  /// output in a gate picker.
  func testRangesAndSlowGates() {
    let ports = [
      StudioPort(name: "generic.out1", label: "MOTU out 1", kind: "level", module: "generic", device: "dev1", channel: 1, voltsFs: 8.5),
      StudioPort(name: "es8.out1", label: "ES-8 out 1", kind: "level", module: "es8", device: "dev1", channel: 9, voltsFs: 10),
      StudioPort(name: "esx8cv.out3", label: "ESX-8CV out 3", kind: "cv12", module: "esx8cv", device: "dev1"),
      StudioPort(name: "es5.gate1", label: "ES-5 gate 1", kind: "gate", module: "es5", device: "dev1"),
    ]
    let cv = Dictionary(uniqueKeysWithValues: PortTable.rows(ports: ports, thisInstance: 1, signal: "cv1").map { ($0.id, $0.title) })
    XCTAssertEqual(cv["generic.out1"], "MOTU out 1 · ±8.5 V")
    XCTAssertEqual(cv["es8.out1"], "ES-8 out 1 · ±10 V")
    XCTAssertEqual(cv["esx8cv.out3"], "ESX-8CV out 3", "a Cv12 output shows no range")
    XCTAssertNil(cv["es5.gate1"])
    let gate = Dictionary(uniqueKeysWithValues: PortTable.rows(ports: ports, thisInstance: 1, signal: "gate2").map { ($0.id, $0) })
    XCTAssertEqual(gate["esx8cv.out3"]?.title, "ESX-8CV out 3 · slow")
    XCTAssertEqual(gate["esx8cv.out3"]?.selectable, true, "slow stays selectable")
    XCTAssertEqual(gate["es5.gate1"]?.title, "ES-5 gate 1", "a gate shows no range")
    XCTAssertEqual(PortTable.rows(ports: ports, thisInstance: 1, signal: "clock").first { $0.id == "esx8cv.out3" }?.title,
                   "ESX-8CV out 3 · slow")
    XCTAssertEqual(PortTable.voltsText(8.5), "±8.5 V")
    XCTAssertEqual(PortTable.voltsText(10), "±10 V")
    XCTAssertEqual(PortTable.voltsText(2), "±2 V")
    XCTAssertEqual(PortTable.listing(ports: ports, thisInstance: 1).first?.name, "MOTU out 1 · ±8.5 V", "the Ports page too")
  }

  /// Input rows: an AC-coupled input is offered to nothing and shown with its reason; an unmapped one likewise; an
  /// unresolved current choice red with the studio's reason (an input mapped to channel 0 included).
  func testInputRowsAndUnresolvedNames() throws {
    let a = try Fixture.snapshot(Fixture.studioA)
    let all = PortTable.inputRows(ports: a.studio.ports)
    XCTAssertEqual(all.map(\.id), ["es8.in1", "es8.in2", "es8.in3", "es8.in4", "generic.in1"])
    let ac = try XCTUnwrap(all.last)
    XCTAssertFalse(ac.selectable)
    XCTAssertEqual(ac.note, "AC-coupled: cannot carry CV")
    XCTAssertEqual(ac.title, "MOTU UltraLite in 1 — AC-coupled: cannot carry CV")
    XCTAssertEqual(PortTable.grouped(all).map(\.module), ["ES-8", "MOTU UltraLite"], "kept in its module's group")
    XCTAssertEqual(PortTable.inputRows(ports: a.studio.ports, device: a.instanceDevice).count, 4, "the instance's device only")
    XCTAssertFalse(PortTable.rows(ports: a.studio.ports, thisInstance: 4).contains { $0.id == "generic.in1" }, "never an output")
    var m = try migrated()
    let i = m.firstIndex { $0.name == "es8.in2" }!
    m[i].channel = 0
    m[i].available = false
    m[i].reserved = "not mapped"
    let rows = PortTable.inputRows(ports: m, device: "dev1")
    XCTAssertEqual(rows.first { $0.id == "es8.in2" }?.title, "ES-8 in 2 — not mapped")
    XCTAssertEqual(rows.first { $0.id == "es8.in2" }?.selectable, false)
    let outputs = PortTable.rows(ports: m, thisInstance: 1, device: "dev1")
    XCTAssertEqual(PortTable.pickerRows(outputs, selected: "es8.in2", unresolved: ["es8.in2": "not mapped"]).last?.title,
                   "es8.in2 — not mapped", "a current choice the picker lacks, with the studio's reason")
  }

  /// Task 17b: the Ports page by device, then module, with holders.
  func testThePortsPageByDeviceThenModule() throws {
    let a = try Fixture.snapshot(Fixture.studioA)
    let pages = PortTable.pages(ports: a.studio.ports, devices: a.studio.devices, thisInstance: a.instanceId)
    XCTAssertEqual(pages.map(\.device), ["ES-8", "UltraLite-mk5"])
    XCTAssertEqual(pages[0].modules.map(\.module), ["ES-8", "ES-3", "ES-5"])
    // The owner's review: with several interface records each group is headed "On <interface>", never like a module.
    XCTAssertEqual(pages.map(\.heading), ["On ES-8", "On UltraLite-mk5"])
    XCTAssertEqual(pages[1].modules.map(\.module), ["MOTU UltraLite"])
    XCTAssertEqual(pages[1].modules[0].rows.map(\.name), ["MOTU UltraLite out 1 · ±8.5 V", "MOTU UltraLite out 2 · ±8.5 V"])
    XCTAssertEqual(pages[0].modules[1].rows.first { $0.id == "es3.out2" }?.holder, "Mod")
    XCTAssertFalse(pages.flatMap { $0.modules.flatMap(\.rows) }.contains { $0.id.contains(".in") }, "outputs only")
  }

  /// Review of 0.2.1: whether interface headings show is decided from the setup's interface records, not from the
  /// groups that hold outputs: a second record with only inputs, or with no module, still makes it "several".
  func testInterfaceHeadingsFollowTheRecordsNotTheOutputs() {
    let es8 = StudioPort(name: "es8.out1", label: "ES-8 out 1", kind: "level", module: "es8", device: "dev1", channel: 1, voltsFs: 10)
    let input = StudioPort(name: "generic.in1", label: "Interface in 1", kind: "input", module: "generic", device: "dev2", channel: 1, voltsFs: 10)
    let devices = [StudioDeviceStatus(id: "dev1", uid: "", name: "ES-8", status: "running"),
                   StudioDeviceStatus(id: "dev2", uid: "", name: "MOTU", status: "offline")]
    let inputsOnly = PortTable.pages(ports: [es8, input], devices: devices, thisInstance: 1)
    XCTAssertEqual(inputsOnly.map(\.device), ["ES-8"], "dev2 has no output: no group")
    XCTAssertEqual(inputsOnly.map(\.heading), ["On ES-8"], "but two records: the heading stays")
    let empty = PortTable.pages(ports: [es8], devices: devices, thisInstance: 1)
    XCTAssertEqual(empty.map(\.heading), ["On ES-8"], "dev2 without modules: still two records")
    XCTAssertEqual(PortTable.pages(ports: [es8], devices: [devices[0]], thisInstance: 1).map(\.heading), [nil])
  }

  /// T17b-3: sections by module id, not by label: two ESX-8CVs with the same label stay two sections, each title made
  /// unique by its module id; the Ports page and the output trims group the same way.
  func testSectionsByModuleNotByLabel() {
    func port(_ module: String, _ n: Int) -> StudioPort {
      StudioPort(name: "\(module).out\(n)", label: "ESX-8CV out \(n)", kind: "level", module: module, device: "dev1", channel: 0, voltsFs: 10)
    }
    let ports = [port("esx8cv", 1), port("esx8cv", 2), port("esx8cv-2", 1),
                 StudioPort(name: "es8.out1", label: "ES-8 out 1", kind: "level", module: "es8", device: "dev1", channel: 1, voltsFs: 10)]
    let groups = PortTable.grouped(PortTable.rows(ports: ports, thisInstance: 1))
    XCTAssertEqual(groups.map(\.module), ["ESX-8CV (esx8cv)", "ESX-8CV (esx8cv-2)", "ES-8"])
    XCTAssertEqual(groups.map { $0.rows.map(\.id) }, [["esx8cv.out1", "esx8cv.out2"], ["esx8cv-2.out1"], ["es8.out1"]])
    let page = PortTable.pages(ports: ports, devices: [StudioDeviceStatus(id: "dev1", uid: "", name: "ES-8", status: "running")], thisInstance: 1)
    XCTAssertEqual(page.first?.modules.map(\.module), ["ESX-8CV (esx8cv)", "ESX-8CV (esx8cv-2)", "ES-8"])
    // One interface: no interface heading (it would read "ES-8" right above the module "ES-8").
    XCTAssertEqual(page.count, 1)
    XCTAssertNil(page.first?.heading)
    var s = Snapshot()
    s.instanceDevice = "dev1"
    s.studio.ports = ports
    XCTAssertEqual(OutputTrimTarget.groups(s).map(\.module), ["ESX-8CV (esx8cv)", "ESX-8CV (esx8cv-2)", "ES-8"])
    XCTAssertEqual(OutputTrimTarget.groups(s).map { $0.rows.count }, [2, 1, 1])
  }

  /// T17b-1: a port label shortened to a width keeps its jack and loses the middle of its module part; a label that
  /// fits, or one without a jack, as `MiddleTruncation` does. Widths here: one point per character.
  func testFitLabelKeepsTheJack() {
    let w: (String) -> Double = { Double($0.count) }
    XCTAssertEqual(PortTable.fitLabel("ES-8 in 1", maxWidth: 10, width: w), "ES-8 in 1")
    XCTAssertEqual(PortTable.fitLabel("MOTU UltraLite-mk5 in 12", maxWidth: 12, width: w), "MOT\u{2026}k5 in 12")
    XCTAssertEqual(PortTable.fitLabel("MOTU UltraLite-mk5 Rack1 in 12", maxWidth: 14, width: w), "MOTU\u{2026}ck1 in 12")
    XCTAssertEqual(PortTable.fitLabel("MOTU UltraLite-mk5 out 12", maxWidth: 6, width: w), "out 12", "no room for the module")
    XCTAssertEqual(PortTable.fitLabel("MOTU UltraLite-mk5 out 12", maxWidth: 4, width: w), "MO\u{2026}2", "nor for the jack")
    XCTAssertEqual(PortTable.fitLabel("generic.in12", maxWidth: 8, width: w), "gene\u{2026}n12", "no jack: the middle goes")
    for label in ["MOTU UltraLite-mk5 Rack1 in 12", "ES-8 in 1", "x"] {
      XCTAssertLessThanOrEqual(w(PortTable.fitLabel(label, maxWidth: 10, width: w)), 10, label)
    }
  }
}
