import XCTest
@testable import RackBridgeUICore

final class OutputTrimFitTests: XCTestCase {
  func testFitFromTwoReadings() throws {
    let a = try XCTUnwrap(OutputTrimFit.fit(vPlus: 5.1, vMinus: -4.9))
    XCTAssertEqual(a.scale, 1.0, accuracy: 1e-12)
    XCTAssertEqual(a.offset, -0.01, accuracy: 1e-12)
    let b = try XCTUnwrap(OutputTrimFit.fit(vPlus: 5.05, vMinus: -5.05))
    XCTAssertEqual(b.scale, 10.0 / 10.1, accuracy: 1e-12)
    XCTAssertEqual(b.offset, 0, accuracy: 1e-12)
    let c = try XCTUnwrap(OutputTrimFit.fit(vPlus: 4.8, vMinus: -5.0))
    XCTAssertEqual(c.scale, 10.0 / 9.8, accuracy: 1e-12)
    XCTAssertEqual(c.offset, 0.1 * c.scale / 10, accuracy: 1e-12)
  }

  func testRefusesWhatThePlugInWouldClamp() {
    XCTAssertNil(OutputTrimFit.fit(vPlus: 5, vMinus: 5), "no swing")
    XCTAssertNil(OutputTrimFit.fit(vPlus: -5, vMinus: 5), "inverted")
    XCTAssertNil(OutputTrimFit.fit(vPlus: 6, vMinus: -4), "offset 0.1 FS, beyond ±0.05")
    XCTAssertNil(OutputTrimFit.fit(vPlus: 6, vMinus: -6), "scale 0.833, below 0.9")
    XCTAssertNil(OutputTrimFit.fit(vPlus: 4.4, vMinus: -4.4), "scale 1.136, above 1.1")
    XCTAssertNil(OutputTrimFit.fit(vPlus: .nan, vMinus: -5))
    XCTAssertNil(OutputTrimFit.fit(vPlus: .infinity, vMinus: -5))
  }

  func testTexts() {
    XCTAssertEqual(OutputTrimFit.scaleText(1), "1.0000")
    XCTAssertEqual(OutputTrimFit.scaleText(0.990099), "0.9901")
    XCTAssertEqual(OutputTrimFit.offsetText(-0.01), "-100 mV")
    XCTAssertEqual(OutputTrimFit.offsetText(0), "0 mV")
    XCTAssertEqual(OutputTrimFit.offsetText(0.0012), "+12 mV")
    XCTAssertEqual(OutputTrimFit.reading("5.12"), 5.12)
    XCTAssertEqual(OutputTrimFit.reading(" -4.9 "), -4.9)
    XCTAssertEqual(OutputTrimFit.reading("5,1"), 5.1, "a decimal comma is accepted")
    XCTAssertEqual(OutputTrimFit.reading("5.1\n"), 5.1)
    XCTAssertEqual(OutputTrimFit.reading("\u{2212}4.9"), -4.9, "the typographic minus")
    XCTAssertNil(OutputTrimFit.reading("0x5"), "no hexadecimal")
    XCTAssertNil(OutputTrimFit.reading("5 V"))
    XCTAssertNil(OutputTrimFit.reading(""))
  }
}
