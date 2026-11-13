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

  /// Task 17b (Codex item 77): each port tests at T = min(5, voltsFs / 2); the fit is made at T.
  func testPerPortLevels() throws {
    XCTAssertEqual(OutputTrimFit.testVolts(voltsFs: 10), 5)
    XCTAssertEqual(OutputTrimFit.testVolts(voltsFs: 8.5), 4.25)
    XCTAssertEqual(OutputTrimFit.testVolts(voltsFs: 2), 1)
    XCTAssertEqual(OutputTrimFit.testVolts(voltsFs: 20), 5)
    XCTAssertEqual(OutputTrimFit.testVolts(voltsFs: 0), 5)
    XCTAssertEqual(OutputTrimFit.testVolts(voltsFs: nil), 5, "a Cv12 output (no voltsFs) as 10 V")
    // Every ±5 V case unchanged through the default.
    XCTAssertEqual(OutputTrimFit.fit(vPlus: 5.1, vMinus: -4.9), OutputTrimFit.fit(vPlus: 5.1, vMinus: -4.9, testVolts: 5))
    // An accurate ±2 V port: its ±5 V test clamped at ±2 V gives scale 2.5, refused; at its own T it fits exactly.
    XCTAssertNil(OutputTrimFit.fit(vPlus: 2, vMinus: -2))
    let exact = try XCTUnwrap(OutputTrimFit.fit(vPlus: 1, vMinus: -1, testVolts: 1))
    XCTAssertEqual(exact.scale, 1, accuracy: 1e-12)
    XCTAssertEqual(exact.offset, 0, accuracy: 1e-12)
    let motu = try XCTUnwrap(OutputTrimFit.fit(vPlus: 4.30, vMinus: -4.20, testVolts: 4.25))
    XCTAssertEqual(motu.scale, 1, accuracy: 1e-12)
    XCTAssertEqual(motu.offset, -0.005, accuracy: 1e-12)
    let small = try XCTUnwrap(OutputTrimFit.fit(vPlus: 1.02, vMinus: -0.98, testVolts: 1))
    XCTAssertEqual(small.offset, -0.002, accuracy: 1e-12)
    XCTAssertEqual(OutputTrimFit.offsetText(small.offset), "-20 mV", "the offset stays in nominal fractions of 10 V")
    XCTAssertEqual(OutputTrimFit.levelText(4.25), "+4.25 V")
    XCTAssertEqual(OutputTrimFit.levelText(5), "+5 V")
    XCTAssertEqual(OutputTrimFit.levelText(-4.25), "\u{2212}4.25 V")
    XCTAssertEqual(OutputTrimFit.levelText(0), "0 V")
    XCTAssertEqual(OutputTrimFit.rangeText(4.25), "±4.25 V")
  }

  /// Task 17b (Codex item 83): a pending fit applies only at its level, the row's T and the readings' level.
  func testAFitAppliesOnlyAtItsLevel() {
    XCTAssertTrue(OutputTrimFit.applicable(fitLevel: 5, testVolts: 5, readingLevel: 5))
    XCTAssertFalse(OutputTrimFit.applicable(fitLevel: 5, testVolts: 4.25, readingLevel: 5), "the port's volts changed to 8.5")
    XCTAssertFalse(OutputTrimFit.applicable(fitLevel: 5, testVolts: 5, readingLevel: 4.25), "the readings' level changed alone")
    XCTAssertFalse(OutputTrimFit.applicable(fitLevel: nil, testVolts: 5, readingLevel: 5))
    XCTAssertEqual(OutputTrimFit.staleLine(.init(vPlus: "5.01", vMinus: "", level: 5), testVolts: 4.25),
                   "Read at ±5 V; this output now tests at ±4.25 V: test and read again")
    XCTAssertNil(OutputTrimFit.staleLine(.init(vPlus: "", vMinus: "", level: 5), testVolts: 4.25), "nothing read")
    XCTAssertNil(OutputTrimFit.staleLine(.init(vPlus: "4.3", vMinus: "", level: 4.25), testVolts: 4.25))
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

  /// Task 17b: the Calibrate page's trim rows: every level and Cv12 output of the instance's device, by module, each at
  /// its own test level; gates and other devices' ports left out; a reserved port listed with its reason.
  func testTrimRowsByModule() throws {
    var s = try Fixture.snapshot(Fixture.studioA)
    s.studio.ports.append(StudioPort(name: "esx8cv.out1", label: "ESX-8CV out 1", kind: "cv12", module: "esx8cv", device: "dev1"))
    let groups = OutputTrimTarget.groups(s)
    XCTAssertEqual(groups.map(\.module), ["ES-8", "ES-3", "ESX-8CV"])
    XCTAssertEqual(groups[1].rows.first, OutputTrimTarget(port: "es3.out1", title: "ES-3 out 1 · ±10 V", testVolts: 5, reserved: nil))
    XCTAssertEqual(groups[2].rows, [OutputTrimTarget(port: "esx8cv.out1", title: "ESX-8CV out 1", testVolts: 5, reserved: nil)])
    XCTAssertFalse(OutputTrimTarget.ports(s).contains { $0.hasPrefix("es5.") || $0.hasPrefix("generic.") })
    s.instanceDevice = "dev2"   // the MOTU's 8.5 V outputs
    XCTAssertEqual(OutputTrimTarget.groups(s).first?.rows.first?.testVolts, 4.25)
    XCTAssertEqual(OutputTrimTarget.groups(s).first?.rows.first?.title, "MOTU UltraLite out 1 · ±8.5 V")
    let migrated = try Fixture.snapshot(Fixture.noDevice)
    XCTAssertEqual(OutputTrimTarget.ports(migrated), (1...8).map { "es8.out\($0)" })
    XCTAssertEqual(OutputTrimTarget.groups(migrated)[0].rows[6].reserved, "ES-5 data")
  }
}
