import XCTest
@testable import RackBridgeUICore

/// M4 fixes: exact slider values (a typed readout, stepper and arrow steps).
final class ParamReadoutTests: XCTestCase {
  func testTypedCvVoltsMapToThePercentOfTheRange() {
    let pm10 = ParamReadout.cv(range: "pm10")
    XCTAssertEqual(pm10.parse("+3.00 V"), 65)
    XCTAssertEqual(pm10.parse("3"), 65)
    XCTAssertEqual(pm10.parse(" −3,00 v "), 35)
    XCTAssertEqual(pm10.parse("0"), 50)
    XCTAssertEqual(pm10.parse("12 V"), 100, "clamped to the range")
    XCTAssertNil(pm10.parse("3 volts"))
    XCTAssertNil(pm10.parse(""))
    XCTAssertEqual(pm10.text(65), "+3.00 V")
    XCTAssertEqual(ParamReadout.cv(range: "0to5").parse("2.5"), 50)
    XCTAssertEqual(ParamReadout.cv(range: "0to5").parse("-1"), 0)
    XCTAssertEqual(ParamReadout.cv(range: "pm5").parse("+5 V"), 100)
    XCTAssertEqual(ParamReadout.cv(range: "0to10").parse("7.5"), 75)
  }

  func testFineAndPulseWidth() {
    XCTAssertEqual(ParamReadout.fine.parse("+12 ct"), 12)
    XCTAssertEqual(ParamReadout.fine.parse("-7"), -7)
    XCTAssertEqual(ParamReadout.fine.text(12), "+12 ct")
    XCTAssertEqual(ParamReadout.pulseWidth.parse("5.0 ms"), 5)
    XCTAssertEqual(ParamReadout.pulseWidth.text(5), "5.0 ms")
  }

  func testSteps() {
    let cv = ParamScale.cvPercent
    XCTAssertEqual(cv.stepped(65, by: 1), 65.1, accuracy: 1e-9)    // 0.02 V on ±10 V
    XCTAssertEqual(cv.stepped(65, by: -10), 64, accuracy: 1e-9)    // Shift: ten steps
    XCTAssertEqual(cv.stepped(99.95, by: 1), 100)                  // clamped
    XCTAssertEqual(ParamScale.fine.stepped(0, by: 1), 1)
    XCTAssertEqual(ParamScale.pulseWidthMs.stepped(5, by: -1), 4.9, accuracy: 1e-9)
    XCTAssertEqual(ParamScale(min: 0, max: 1, step: 0).stepped(0.5, by: 1), 0.51, accuracy: 1e-9)
  }

  /// Review of 2c269ec, finding 4: every step (0.1 %: 0.005 V on 0–5 V) changes the readout.
  func testEveryCvStepChangesTheReadout() {
    for range in ["0to5", "pm5", "0to10", "pm10", "unknown"] {
      let readout = ParamReadout.cv(range: range)
      var v = 0.0
      var shown = readout.text(v)
      for _ in 0..<1000 {
        v = ParamScale.cvPercent.stepped(v, by: 1)
        let next = readout.text(v)
        XCTAssertNotEqual(next, shown, "\(range) at \(v) %")
        shown = next
      }
      XCTAssertEqual(v, 100)
    }
    XCTAssertEqual(ParamReadout.cv(range: "0to5").text(50.1), "+2.505 V")
    XCTAssertEqual(ParamReadout.cv(range: "0to5").text(0), "0.000 V")
    XCTAssertEqual(ParamReadout.cv(range: "0to5").parse("+2.505 V")!, 50.1, accuracy: 1e-9)
    XCTAssertEqual(ParamReadout.cv(range: "pm10").text(50.1), "+0.02 V")
  }

  /// Review of 2c269ec, findings 5 and 6: the readout field's draft. Return, leaving the field and the editor closing
  /// apply a draft that parses; ↑ / ↓ step from the typed value (committing it) rather than throw it away.
  func testDraftCommit() {
    let pm10 = ParamReadout.cv(range: "pm10")
    XCTAssertNil(ParamDraft.committed(nil, readout: pm10), "nothing typed: nothing sent")
    XCTAssertNil(ParamDraft.committed("three", readout: pm10), "not a number: the field restores")
    XCTAssertEqual(ParamDraft.committed("+3 V", readout: pm10), 65)
  }

  func testDraftStep() {
    let pm10 = ParamReadout.cv(range: "pm10")
    let cv = ParamScale.cvPercent
    XCTAssertEqual(ParamDraft.stepped(nil, shown: 50, by: 1, readout: pm10, scale: cv), 50.1, accuracy: 1e-9)
    XCTAssertEqual(ParamDraft.stepped("+3 V", shown: 50, by: 1, readout: pm10, scale: cv), 65.1, accuracy: 1e-9,
                   "steps from the typed value")
    XCTAssertEqual(ParamDraft.stepped("+3 V", shown: 50, by: -10, readout: pm10, scale: cv), 64, accuracy: 1e-9)
    XCTAssertEqual(ParamDraft.stepped("three", shown: 50, by: 1, readout: pm10, scale: cv), 50.1, accuracy: 1e-9,
                   "a draft that is not a number steps from the shown value")
    XCTAssertEqual(ParamDraft.stepped("+12 V", shown: 50, by: 1, readout: pm10, scale: cv), 100,
                   "a typed value outside the range is clamped first")
    XCTAssertEqual(ParamDraft.stepped("+7 ct", shown: 0, by: 1, readout: .fine, scale: .fine), 8)
  }
}
