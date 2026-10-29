import XCTest
@testable import RackBridgeUICore

final class PortTableTests: XCTestCase {
  func testPortIdsParseLikeTheEngine() {
    XCTAssertEqual(PortRef(id: "es8.out1"), PortRef(kind: .es8Out, index: 1))
    XCTAssertEqual(PortRef(id: "es5.gate8"), PortRef(kind: .es5Gate, index: 8))
    for bad in ["es8.out0", "es8.out9", "es5.gate01", "es5.gate", "es5.gate10", "es8.out+1", "ES8.out1", "", "es5.gate١"] {
      XCTAssertNil(PortRef(id: bad), bad)
    }
    XCTAssertEqual(PortRef.all.count, 16)
    XCTAssertEqual(PortRef.all.first?.id, "es8.out1")
    XCTAssertEqual(PortRef.all.last?.id, "es5.gate8")
    XCTAssertEqual(PortTable.displayName("es8.out7"), "ES-8 out 7")
    XCTAssertEqual(PortTable.displayName("es5.gate3"), "ES-5 gate 3")
    XCTAssertEqual(PortTable.displayName("weird"), "weird")
  }

  func testAvailabilityForThisInstance() {
    let ports = [
      PortStatus(id: "es5.gate1", owner: PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "clock")),
      PortStatus(id: "es5.gate2", owner: PortOwner(instanceId: 2, label: "Drums", role: "triggers", signal: "gate 1")),
      PortStatus(id: "es8.out7", reserved: "ES-5 data"),
      PortStatus(id: "es8.out1"),
    ]
    let rows = PortTable.rows(ports: ports, thisInstance: 1)
    XCTAssertEqual(rows.count, 16)
    let byId = Dictionary(uniqueKeysWithValues: rows.map { ($0.id, $0) })
    XCTAssertEqual(byId["es5.gate1"]?.title, "ES-5 gate 1 — Clock")
    XCTAssertEqual(byId["es5.gate1"]?.selectable, true)
    XCTAssertEqual(byId["es5.gate2"]?.title, "ES-5 gate 2 — taken by Drums (gate 1)")
    XCTAssertEqual(byId["es5.gate2"]?.selectable, false)
    XCTAssertEqual(byId["es8.out7"]?.title, "ES-8 out 7 — ES-5 data")
    XCTAssertEqual(byId["es8.out7"]?.selectable, false)
    XCTAssertEqual(byId["es8.out1"]?.title, "ES-8 out 1")
    XCTAssertEqual(byId["es8.out1"]?.note, nil)
    XCTAssertEqual(byId["es8.out1"]?.selectable, true)
    // Missing from the table: free.
    XCTAssertEqual(byId["es8.out2"]?.selectable, true)
    XCTAssertTrue(rows.allSatisfy { !$0.hidden })
  }

  func testOwnPortReadsItsSignalOnlyInOtherPickers() {
    let ports = [PortStatus(id: "es5.gate1", owner: PortOwner(instanceId: 5, label: "Clock", role: "clock", signal: "clock"))]
    let clockRows = PortTable.rows(ports: ports, thisInstance: 5, signal: "clock")
    XCTAssertEqual(clockRows.first { $0.id == "es5.gate1" }?.title, "ES-5 gate 1")
    let runRows = PortTable.rows(ports: ports, thisInstance: 5, signal: "run")
    XCTAssertEqual(runRows.first { $0.id == "es5.gate1" }?.title, "ES-5 gate 1 — Clock")
    XCTAssertEqual(runRows.first { $0.id == "es5.gate1" }?.selectable, false)
    XCTAssertEqual(clockRows.first { $0.id == "es5.gate1" }?.selectable, true)
  }

  /// A port this instance holds for a voice signal reads that signal's title in another signal's picker.
  func testVoiceSignalsInThePickers() {
    let ports = [PortStatus(id: "es8.out3", owner: PortOwner(instanceId: 4, label: "Bass", role: "voice", signal: "pitch1"))]
    let gateRow = PortTable.rows(ports: ports, thisInstance: 4, signal: "gate1").first { $0.id == "es8.out3" }
    XCTAssertEqual(gateRow?.title, "ES-8 out 3 — Pitch 1")
    XCTAssertEqual(gateRow?.selectable, false)
    let pitchRow = PortTable.rows(ports: ports, thisInstance: 4, signal: "pitch1").first { $0.id == "es8.out3" }
    XCTAssertEqual(pitchRow?.title, "ES-8 out 3")
    XCTAssertEqual(pitchRow?.selectable, true)
  }

  func testSignalTitlesInNotes() {
    let ports = [
      PortStatus(id: "es5.gate1", owner: PortOwner(instanceId: 5, label: "Me", role: "clock", signal: "reset")),
      PortStatus(id: "es5.gate2", owner: PortOwner(instanceId: 6, label: "Other", role: "clock", signal: "run")),
      PortStatus(id: "es5.gate3", owner: PortOwner(instanceId: 5, label: "Me", role: "triggers", signal: "gate 1")),
    ]
    let rows = PortTable.rows(ports: ports, thisInstance: 5, signal: "reset")
    let byId = Dictionary(uniqueKeysWithValues: rows.map { ($0.id, $0) })
    XCTAssertEqual(byId["es5.gate1"]?.title, "ES-5 gate 1")
    XCTAssertEqual(byId["es5.gate1"]?.selectable, true)
    XCTAssertEqual(byId["es5.gate2"]?.title, "ES-5 gate 2 — taken by Other (Run)")
    XCTAssertEqual(byId["es5.gate2"]?.selectable, false)
    XCTAssertEqual(byId["es5.gate3"]?.title, "ES-5 gate 3 — gate 1")
    XCTAssertEqual(byId["es5.gate3"]?.selectable, false)
  }

  func testEs5OnReservesOut7EvenWhenTheTableDoesNotSaySo() {
    let rows = PortTable.rows(ports: [], thisInstance: 1, es5Enabled: true)
    let out7 = rows.first { $0.id == "es8.out7" }!
    XCTAssertFalse(out7.selectable)
    XCTAssertEqual(out7.note, "ES-5 data")
    XCTAssertTrue(rows.filter { $0.kind == .es5Gate }.allSatisfy { $0.selectable && !$0.hidden })
  }

  func testEs5OffHidesAndDisablesTheGatesAndFreesOut7() {
    let ports = PortRef.all.map { ref in
      PortStatus(id: ref.id, reserved: ref.kind == .es5Gate ? "ES-5 disabled" : nil)
    }
    let rows = PortTable.rows(ports: ports, thisInstance: 1, es5Enabled: false)
    let gates = rows.filter { $0.kind == .es5Gate }
    XCTAssertEqual(gates.count, 8)
    XCTAssertTrue(gates.allSatisfy { $0.hidden && !$0.selectable && $0.note == "ES-5 disabled" })
    XCTAssertEqual(rows.first { $0.id == "es8.out7" }?.selectable, true)
    // Derived from the config alone too.
    let derived = PortTable.rows(ports: [], thisInstance: 1, es5Enabled: false)
    XCTAssertTrue(derived.filter { $0.kind == .es5Gate }.allSatisfy { $0.hidden && !$0.selectable })
  }

  func testNoSlotMakesNothingSelectable() {
    let rows = PortTable.rows(ports: [], thisInstance: 0)
    XCTAssertTrue(rows.allSatisfy { !$0.selectable })
    // An owner with id 0 is never "this instance".
    let owned = PortTable.rows(ports: [PortStatus(id: "es8.out1", owner: PortOwner(instanceId: 0, label: "?", role: "clock", signal: "clock"))],
                               thisInstance: 0)
    XCTAssertEqual(owned.first?.title, "ES-8 out 1 — taken by ? (Clock)")
  }

  func testPickerRowsKeepTheCurrentChoiceVisible() {
    let rows = PortTable.rows(ports: [], thisInstance: 1, es5Enabled: false)
    XCTAssertEqual(PortTable.pickerRows(rows, selected: nil).count, 8)
    let withGate = PortTable.pickerRows(rows, selected: "es5.gate2")
    XCTAssertEqual(withGate.count, 9)
    XCTAssertEqual(withGate.first { $0.id == "es5.gate2" }?.selectable, false)
    let unknown = PortTable.pickerRows(rows, selected: "es9.out1")
    XCTAssertEqual(unknown.last?.id, "es9.out1")
    XCTAssertEqual(unknown.last?.selectable, false)
  }

  func testErrorLineSaysWhoHoldsThePort() {
    XCTAssertEqual(PortTable.errorLine(port: "es5.gate1", reason: "taken by Main Clock (clock)"),
                   "ES-5 gate 1 is taken by Main Clock (Clock)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out2", reason: "taken by Clock (A) (reset)"),
                   "ES-8 out 2 is taken by Clock (A) (Reset)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out2", reason: "same port as run"),
                   "ES-8 out 2 is already used for Run")
    XCTAssertEqual(PortTable.errorLine(port: "es5.gate3", reason: "ES-5 disabled"),
                   "ES-5 gate 3 needs the ES-5, which is off (Device page)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out7", reason: "ES-5 data"),
                   "ES-8 out 7 carries the ES-5's data")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "boom"), "Port: boom")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "same port as clock"), "Port is already used for Clock")
  }

  /// The Ports page: one line per port, whoever holds it, in registry order.
  func testListing() {
    let ports = [
      PortStatus(id: "es8.out1", owner: PortOwner(instanceId: 2, label: "Bass", role: "voice", signal: "pitch1")),
      PortStatus(id: "es8.out7", reserved: "ES-5 data"),
      PortStatus(id: "es5.gate3", owner: PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "reset")),
    ]
    let rows = PortTable.listing(ports: ports, thisInstance: 1, es5Enabled: true)
    XCTAssertEqual(rows.count, 16)
    XCTAssertEqual(rows[0], PortTable.Listing(id: "es8.out1", name: "ES-8 out 1", holder: "Bass", role: "voice", signal: "Pitch 1", note: nil, mine: false))
    XCTAssertEqual(rows[6], PortTable.Listing(id: "es8.out7", name: "ES-8 out 7", holder: "", role: "", signal: "", note: "ES-5 data", mine: false))
    XCTAssertEqual(rows[10], PortTable.Listing(id: "es5.gate3", name: "ES-5 gate 3", holder: "Clock", role: "clock", signal: "Reset", note: nil, mine: true))
    XCTAssertEqual(rows[1], PortTable.Listing(id: "es8.out2", name: "ES-8 out 2", holder: "", role: "", signal: "", note: nil, mine: false))
    let off = PortTable.listing(ports: [], thisInstance: 1, es5Enabled: false)
    XCTAssertEqual(off[8].note, "ES-5 disabled")
    XCTAssertEqual(off[6].note, nil)
    // A stale table (out 7 held, no reserved string) still lists the ES-5's data, not the holder.
    let stale = PortTable.listing(ports: [PortStatus(id: "es8.out7", owner: PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "clock"))],
                                  thisInstance: 1, es5Enabled: true)
    XCTAssertEqual(stale[6], PortTable.Listing(id: "es8.out7", name: "ES-8 out 7", holder: "", role: "", signal: "", note: "ES-5 data", mine: false))
    // No slot: nothing is this instance's, even a port owned by instance 0.
    let noSlot = PortTable.listing(ports: [PortStatus(id: "es8.out1", owner: PortOwner(instanceId: 0, label: "?", role: "clock", signal: "clock"))],
                                   thisInstance: 0, es5Enabled: true)
    XCTAssertEqual(noSlot[0].holder, "?")
    XCTAssertFalse(noSlot[0].mine)
  }

  /// The Ports page tints each row by what holds it; "mine" does not change the tint (the row is bold instead).
  func testTintByHolder() {
    func row(role: String = "", holder: String = "", note: String? = nil, mine: Bool = false) -> PortTable.Listing {
      PortTable.Listing(id: "es8.out1", name: "ES-8 out 1", holder: holder, role: role, signal: "", note: note, mine: mine)
    }
    XCTAssertEqual(PortTable.tint(for: row()), .none)
    XCTAssertEqual(PortTable.tint(for: row(role: "voice", holder: "Bass")), .voice)
    XCTAssertEqual(PortTable.tint(for: row(role: "clock", holder: "Clock")), .clock)
    XCTAssertEqual(PortTable.tint(for: row(role: "cv", holder: "Mod")), .cv)
    XCTAssertEqual(PortTable.tint(for: row(role: "calibrate", holder: "Bass")), .test)
    XCTAssertEqual(PortTable.tint(for: row(note: "ES-5 data")), .reserved)
    XCTAssertEqual(PortTable.tint(for: row(note: "ES-5 disabled")), .reserved)
    XCTAssertEqual(PortTable.tint(for: row(role: "triggers", holder: "Drums")), .other)
    XCTAssertEqual(PortTable.tint(for: row(role: "voice", holder: "Bass", mine: true)), .voice)
    XCTAssertEqual(PortTable.tint(for: row(role: "clock", holder: "Clock", mine: true)), .clock)
    // From the listing itself: a free port, a reserved one and one held by this instance.
    let rows = PortTable.listing(ports: [PortStatus(id: "es5.gate3", owner: PortOwner(instanceId: 1, label: "Clock", role: "clock", signal: "reset"))],
                                 thisInstance: 1, es5Enabled: true)
    XCTAssertEqual(rows.map(PortTable.tint(for:))[0], .none)
    XCTAssertEqual(PortTable.tint(for: rows[6]), .reserved)
    XCTAssertEqual(PortTable.tint(for: rows[10]), .clock)
    XCTAssertTrue(rows[10].mine)
    // The legend names every tint but none, in a fixed order.
    XCTAssertEqual(PortTable.Tint.legend, [.voice, .clock, .cv, .test, .reserved, .other])
    XCTAssertEqual(PortTable.Tint.legend.map(\.title), ["Voice", "Clock", "CV", "Test level", "Reserved", "Other"])
  }
}
