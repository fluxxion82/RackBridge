import XCTest
@testable import RackBridgeUICore

/// M6 (review D1): one numeric field's text and parsing, shared by the fields and the knobs' type-in.
final class NumericFormatTests: XCTestCase {
  func testMillisecondsReadUnitSmartAndAcceptSeconds() {
    let f = NumericFormat.milliseconds
    XCTAssertEqual(f.text(0.5), "0.50 ms")
    XCTAssertEqual(f.text(4.5), "4.50 ms")
    XCTAssertEqual(f.text(45), "45.0 ms")
    XCTAssertEqual(f.text(450), "450 ms")
    XCTAssertEqual(f.text(999.6), "1.00 s", "rounded to three digits before the unit is chosen")
    XCTAssertEqual(f.text(1200), "1.20 s")
    XCTAssertEqual(f.text(30_000), "30.0 s")
    XCTAssertEqual(f.parse("450"), 450)
    XCTAssertEqual(f.parse("450 ms"), 450)
    XCTAssertEqual(f.parse("450ms"), 450)
    XCTAssertEqual(f.parse("1.2 s"), 1200)
    XCTAssertEqual(f.parse(" 1,2S "), 1200)
    XCTAssertNil(f.parse("1.2 min"))
    XCTAssertNil(f.parse(""))
    XCTAssertNil(f.parse("ms"))
  }

  func testHertzPercentDegreesVolts() {
    XCTAssertEqual(NumericFormat.hertz.text(0.015), "0.015 Hz")
    XCTAssertEqual(NumericFormat.hertz.text(0.25), "0.25 Hz")
    XCTAssertEqual(NumericFormat.hertz.text(5), "5.00 Hz")
    XCTAssertEqual(NumericFormat.hertz.text(12.5), "12.5 Hz")
    XCTAssertEqual(NumericFormat.hertz.text(100), "100 Hz")
    XCTAssertEqual(NumericFormat.hertz.parse("5 Hz"), 5)
    XCTAssertEqual(NumericFormat.hertz.parse("0.5hz"), 0.5)
    XCTAssertEqual(NumericFormat.percent.text(70), "70 %")
    XCTAssertEqual(NumericFormat.percent.parse("70%"), 70)
    XCTAssertEqual(NumericFormat.percent.parse("70 %"), 70)
    XCTAssertEqual(NumericFormat.degrees.text(90), "90°")
    XCTAssertEqual(NumericFormat.degrees.parse("90°"), 90)
    XCTAssertEqual(NumericFormat.degrees.parse("90 deg"), 90)
    let v = NumericFormat.volts()
    XCTAssertEqual(v.text(2.5), "+2.50 V")
    XCTAssertEqual(v.text(0), "0.00 V")
    XCTAssertEqual(v.parse("2.5 V"), 2.5)
    XCTAssertEqual(v.parse("−2500 mV"), -2.5)
    XCTAssertEqual(v.parse("2.5"), 2.5)
  }

  /// Codex gate 1 #4, review 1-5 #9: a time or a rate reads at the three significant digits the log knob sends,
  /// never fewer decimals than its range's padding.
  func testTimesAndRatesShowThreeSignificantDigits() {
    let ms = NumericFormat.milliseconds
    XCTAssertEqual(ms.text(0.512), "0.512 ms")
    XCTAssertEqual(ms.text(0.51), "0.51 ms", "padding kept, no trailing zero added")
    XCTAssertEqual(ms.text(0.5), "0.50 ms")
    XCTAssertEqual(ms.text(0.9996), "1.00 ms")
    let hz = NumericFormat.hertz
    XCTAssertEqual(hz.text(0.125), "0.125 Hz")
    XCTAssertEqual(hz.text(0.0123), "0.0123 Hz")
    XCTAssertEqual(hz.text(0.01), "0.010 Hz")
    XCTAssertEqual(hz.text(0.0999), "0.0999 Hz")
    XCTAssertEqual(hz.text(1.25), "1.25 Hz")
  }

  func testCurveReadsLogLinExp() {
    let f = NumericFormat.curve
    XCTAssertEqual(f.text(0), "lin")
    XCTAssertEqual(f.text(0.004), "lin")
    XCTAssertEqual(f.text(-0.5), "log 0.50")
    XCTAssertEqual(f.text(1), "exp 1.00")
    XCTAssertEqual(f.parse("lin"), 0)
    XCTAssertEqual(f.parse("LOG 0.5"), -0.5)
    XCTAssertEqual(f.parse("exp 0.25"), 0.25)
    XCTAssertEqual(f.parse("-0.3"), -0.3)
    XCTAssertNil(f.parse("logarithmic"))
  }

  func testSignedDepths() {
    let st = NumericFormat.signed(unit: "st", decimals: 2)
    XCTAssertEqual(st.text(1.2), "+1.20 st")
    XCTAssertEqual(st.text(-0.004), "0.00 st")
    XCTAssertEqual(st.text(-2), "-2.00 st")
    XCTAssertEqual(st.text(12.34), "+12.3 st", "fable round 1 #14: one decimal from 10, so the readout stays narrow")
    XCTAssertEqual(st.text(9.99), "+9.99 st")
    XCTAssertEqual(NumericFormat.signed(unit: "%", decimals: 1).text(25), "+25.0 %", "a one-decimal unit keeps it")
    XCTAssertEqual(st.parse("+1.2 st"), 1.2)
    XCTAssertEqual(st.parse("−1,5"), -1.5)
  }

  func testDraftRules() {
    let f = NumericFormat.milliseconds
    XCTAssertNil(NumericDraft.edited("450 ms", value: 450, format: f), "the value's own text is no draft")
    XCTAssertEqual(NumericDraft.edited("1.5 s", value: 450, format: f), "1.5 s")
    XCTAssertEqual(NumericDraft.committed("1.5 s", format: f), 1500)
    XCTAssertNil(NumericDraft.committed("soon", format: f))
    XCTAssertNil(NumericDraft.committed(nil, format: f))
  }
}
