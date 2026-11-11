import XCTest
@testable import RackBridgeUICore

final class SignalsTests: XCTestCase {
  func testIdsAndTitles() {
    XCTAssertEqual(Signal.pitch(1), "pitch1")
    XCTAssertEqual(Signal.gate(4), "gate4")
    XCTAssertEqual(Signal.cv(8), "cv8")
    XCTAssertEqual(Signal.table(2), "table2")
    XCTAssertEqual(Signal.title("clock"), "Clock")
    XCTAssertEqual(Signal.title("run"), "Run")
    XCTAssertEqual(Signal.title("reset"), "Reset")
    XCTAssertEqual(Signal.title("pitch1"), "Pitch 1")
    XCTAssertEqual(Signal.title("gate3"), "Gate 3")
    XCTAssertEqual(Signal.title("velocity"), "Velocity")
    XCTAssertEqual(Signal.title("mod"), "Mod")
    XCTAssertEqual(Signal.title("cv5"), "CV 5")
    XCTAssertEqual(Signal.title("test"), "Test")
    XCTAssertEqual(Signal.title("table2"), "Table 2")
    XCTAssertEqual(Signal.title("gate 1"), "gate 1", "an id the editor does not know is shown as is")
    XCTAssertEqual(Signal.title("pitch0"), "pitch0")
    XCTAssertEqual(Signal.title("cv9"), "cv9")
    XCTAssertEqual(Signal.aux(2), "aux2")              // M5
    XCTAssertEqual(Signal.title("aux2"), "Aux 2")
    XCTAssertEqual(Signal.title("aux5"), "aux5")
  }

  func testContinuousSignalsNeedAnEs8Output() {
    for id in ["pitch1", "pitch4", "velocity", "mod", "cv1", "cv8", "aux1", "aux4"] { XCTAssertTrue(Signal.continuous(id), id) }
    for id in ["clock", "run", "reset", "gate1", "gate4", "test", "table1"] { XCTAssertFalse(Signal.continuous(id), id) }
  }

  /// The port table's owners are titled through the same function (M1 used ClockSignal).
  func testPortTableUsesSignalTitles() {
    XCTAssertEqual(PortTable.signalTitle("cv3"), "CV 3")
    XCTAssertEqual(PortTable.signalTitle("clock"), "Clock")
    let ports = try! Fixture.snapshot(Fixture.noDevice).studio.ports   // schema 7: the labels come from the studio
    XCTAssertEqual(PortTable.errorLine(port: "es8.out2", reason: "taken by Bass (pitch1)", in: ports), "ES-8 out 2 is taken by Bass (Pitch 1)")
    XCTAssertEqual(PortTable.errorLine(port: "es8.out2", reason: "same port as gate1", in: ports), "ES-8 out 2 is already used for Gate 1")
    XCTAssertEqual(PortTable.errorLine(port: nil, reason: "no such table"), "Port: no such table")
  }
}
