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
    XCTAssertEqual(byId["es8.out7"]?.title, "ES-8 out 7 — ES-5 data", "the table's reservation")
    XCTAssertEqual(byId["es8.out7"]?.selectable, false)
    XCTAssertEqual(byId["es8.out1"]?.title, "ES-8 out 1")
    XCTAssertEqual(byId["es8.out1"]?.note, nil)
    XCTAssertEqual(byId["es8.out1"]?.selectable, true)
    XCTAssertEqual(byId["es8.out1"]?.kind, "level")
  }

  /// Topology A (snapshot-studio-a.json): the instance's device's outputs only; an unavailable port carries its reason.
  func testOnlyTheInstanceDevicesPortsAndTheirReasons() throws {
    let s = try Fixture.snapshot(Fixture.studioA)
    let rows = PortTable.rows(ports: s.studio.ports, thisInstance: s.instanceId, device: s.instanceDevice, signal: "cv1")
    XCTAssertEqual(rows.count, 24, "ES-8 outs, ES-3 outs, ES-5 gates on dev1; not the MOTU on dev2")
    XCTAssertFalse(rows.contains { $0.id.hasPrefix("generic") })
    XCTAssertEqual(rows.first { $0.id == "es3.out2" }?.title, "ES-3 out 2", "held for this picker's signal")
    XCTAssertEqual(rows.first { $0.id == "es3.out1" }?.title, "ES-3 out 1 — taken by Drums é (Clock)")
    // Every device's ports with no device given.
    XCTAssertEqual(PortTable.rows(ports: s.studio.ports, thisInstance: 4).count, 26)
    var unavailable = s.studio.ports
    let i = unavailable.firstIndex { $0.name == "es3.out8" }!
    unavailable[i].available = false
    unavailable[i].reserved = nil
    XCTAssertEqual(PortTable.rows(ports: unavailable, thisInstance: 4).first { $0.id == "es3.out8" }?.title,
                   "ES-3 out 8 — not mapped")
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
    XCTAssertEqual(gateRow?.title, "ES-8 out 3 — Pitch 1")
    XCTAssertEqual(gateRow?.selectable, false)
    let pitchRow = PortTable.rows(ports: ports, thisInstance: 4, signal: "pitch1").first { $0.id == "es8.out3" }
    XCTAssertEqual(pitchRow?.title, "ES-8 out 3")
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
    XCTAssertEqual(owned.first?.title, "ES-8 out 1 — taken by ? (Clock)")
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
    XCTAssertEqual(why.last?.title, "es9.out1 — not in this studio", "the studio's reason")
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
                   "ES-5 gate 3 needs the ES-5, which is off (Device page)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out7", reason: "ES-5 data", in: ports),
                   "ES-8 out 7 carries the ES-5's data")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "boom"), "Port: boom")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "same port as clock"), "Port is already used for Clock")
    XCTAssertEqual(PortTable.errorLine(port: "es9.out1", reason: "not in this studio", in: ports), "es9.out1: not in this studio")
  }

  /// The Ports page: one line per output of the instance's device, whoever holds it, in ordinal order.
  func testListing() throws {
    let ports = try migrated([
      "es8.out1": PortOwner(instanceId: 2, label: "Bass", role: "voice", signal: "pitch1"),
      "es5.gate3": PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "reset"),
    ])
    let rows = PortTable.listing(ports: ports, thisInstance: 1, device: "dev1")
    XCTAssertEqual(rows.count, 16)
    XCTAssertEqual(rows[0], PortTable.Listing(id: "es8.out1", name: "ES-8 out 1", holder: "Bass", role: "voice", signal: "Pitch 1", note: nil, mine: false))
    XCTAssertEqual(rows[6], PortTable.Listing(id: "es8.out7", name: "ES-8 out 7", holder: "", role: "", signal: "", note: "ES-5 data", mine: false))
    XCTAssertEqual(rows[10], PortTable.Listing(id: "es5.gate3", name: "ES-5 gate 3", holder: "Clock", role: "clock", signal: "Reset", note: nil, mine: true))
    XCTAssertEqual(rows[1], PortTable.Listing(id: "es8.out2", name: "ES-8 out 2", holder: "", role: "", signal: "", note: nil, mine: false))
    // A reserved port lists its reason, not a holder.
    let stale = PortTable.listing(ports: try migrated(["es8.out7": PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "clock")]),
                                  thisInstance: 1)
    XCTAssertEqual(stale[6], PortTable.Listing(id: "es8.out7", name: "ES-8 out 7", holder: "", role: "", signal: "", note: "ES-5 data", mine: false))
    // No slot: nothing is this instance's, even a port owned by instance 0.
    let noSlot = PortTable.listing(ports: try migrated(["es8.out1": PortOwner(instanceId: 0, label: "?", role: "clock", signal: "clock")]),
                                   thisInstance: 0)
    XCTAssertEqual(noSlot[0].holder, "?")
    XCTAssertFalse(noSlot[0].mine)
    // Topology A: the instance's device only (ES-8, ES-3, ES-5 on dev1), labels from the table.
    let a = try Fixture.snapshot(Fixture.studioA)
    let listed = PortTable.listing(ports: a.studio.ports, thisInstance: a.instanceId, device: a.instanceDevice)
    XCTAssertEqual(listed.count, 24)
    XCTAssertEqual(listed.first { $0.id == "es3.out2" }, PortTable.Listing(id: "es3.out2", name: "ES-3 out 2", holder: "Mod", role: "cv",
                                                                          signal: "CV 1", note: nil, mine: true))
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
}
